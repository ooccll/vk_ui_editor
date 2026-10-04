// Read installed-client PDB layouts without executing engine code.
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
#include <vector>
#include <string>

static std::wstring typeName(HANDLE process, DWORD64 base, ULONG id, int depth = 0) {
    if (depth > 8) return L"...";
    wchar_t* name = nullptr;
    if (SymGetTypeInfo(process, base, id, TI_GET_SYMNAME, &name)) {
        std::wstring result(name); LocalFree(name); return result;
    }
    DWORD tag = 0, next = 0, basic = 0;
    ULONG64 size = 0;
    SymGetTypeInfo(process, base, id, TI_GET_SYMTAG, &tag);
    SymGetTypeInfo(process, base, id, TI_GET_LENGTH, &size);
    if (SymGetTypeInfo(process, base, id, TI_GET_TYPEID, &next) && next != id)
        return typeName(process, base, next, depth + 1) + (tag == 14 ? L"*" : L"");
    SymGetTypeInfo(process, base, id, TI_GET_BASETYPE, &basic);
    return L"basic" + std::to_wstring(basic) + L"/" + std::to_wstring(size);
}

static bool printType(HANDLE process, DWORD64 base, const char* name) {
    alignas(SYMBOL_INFO) char memory[sizeof(SYMBOL_INFO) + MAX_SYM_NAME]{};
    auto symbol = reinterpret_cast<SYMBOL_INFO*>(memory);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO); symbol->MaxNameLen = MAX_SYM_NAME;
    if (!SymGetTypeFromName(process, base, name, symbol)) {
        std::printf("type %s unavailable: %lu\n", name, GetLastError()); return false;
    }
    ULONG64 length = 0;
    SymGetTypeInfo(process, base, symbol->TypeIndex, TI_GET_LENGTH, &length);
    DWORD count = 0;
    SymGetTypeInfo(process, base, symbol->TypeIndex, TI_GET_CHILDRENCOUNT, &count);
    std::printf("TYPE %s size=%llu children=%lu\n", name, length, count);
    std::vector<unsigned char> bytes(sizeof(TI_FINDCHILDREN_PARAMS) + count * sizeof(ULONG));
    auto children = reinterpret_cast<TI_FINDCHILDREN_PARAMS*>(bytes.data());
    children->Count = count; children->Start = 0;
    if (!SymGetTypeInfo(process, base, symbol->TypeIndex, TI_FINDCHILDREN, children)) return false;
    for (DWORD i = 0; i < count; ++i) {
        const ULONG id = children->ChildId[i];
        wchar_t* childName = nullptr;
        DWORD offset = 0, tag = 0;
        SymGetTypeInfo(process, base, id, TI_GET_SYMTAG, &tag);
        if (!SymGetTypeInfo(process, base, id, TI_GET_SYMNAME, &childName)) continue;
        if (SymGetTypeInfo(process, base, id, TI_GET_OFFSET, &offset)) {
            DWORD type = 0;
            SymGetTypeInfo(process, base, id, TI_GET_TYPEID, &type);
            std::printf("  offset=%lu name=%ls type=%ls\n", offset, childName, typeName(process, base, type).c_str());
        }
        else if (tag == 5) { // SymTagFunction; also useful for checking adapter interface prefixes.
            DWORD type = 0, args = 0;
            SymGetTypeInfo(process, base, id, TI_GET_TYPEID, &type);
            SymGetTypeInfo(process, base, type, TI_GET_COUNT, &args);
            std::printf("  method=%ls args=%lu", childName, args);
            DWORD params = 0;
            SymGetTypeInfo(process, base, type, TI_GET_CHILDRENCOUNT, &params);
            std::vector<unsigned char> storage(sizeof(TI_FINDCHILDREN_PARAMS) + params * sizeof(ULONG));
            auto list = reinterpret_cast<TI_FINDCHILDREN_PARAMS*>(storage.data());
            list->Count = params; list->Start = 0;
            if (SymGetTypeInfo(process, base, type, TI_FINDCHILDREN, list))
                for (DWORD n = 0; n < params; ++n)
                    std::printf(" %ls", typeName(process, base, list->ChildId[n]).c_str());
            std::puts("");
        }
        LocalFree(childName);
    }
    return true;
}

int main(int argc, char** argv) {
    const char* dll = "G:\\HD\\sword3-products\\client\\bin64\\KG3DEngineDX11EX64.dll";
    const char* symbols = "G:\\HD\\sword3-products\\client\\DebugFiles\\bin64";
    std::vector<const char*> types;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if ((arg == "--dll" || arg == "--symbols" || arg == "--type") && i + 1 < argc) {
            const char* value = argv[++i];
            if (arg == "--dll") dll = value;
            else if (arg == "--symbols") symbols = value;
            else types.push_back(value);
        } else {
            std::puts("Usage: sfx_abi_probe [--dll PATH] [--symbols DIRECTORY] [--type NAME ...]");
            return arg == "--help" ? 0 : 1;
        }
    }
    if (types.empty()) types = {"KG3D_ENGINE_INIT_PARAM", "KG3D_ENGINE_OPTION", "KG3D_ENGINE_CONFIG"};
    HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_EXACT_SYMBOLS | SYMOPT_FAIL_CRITICAL_ERRORS);
    if (!SymInitialize(process, symbols, FALSE)) return 1;
    const DWORD64 base = SymLoadModuleEx(process, nullptr, dll, nullptr, 0, 0, nullptr, 0);
    if (!base) { std::printf("load failed: %lu\n", GetLastError()); return 2; }
    bool complete = true;
    for (const char* type : types) complete = printType(process, base, type) && complete;
    IMAGEHLP_MODULE64 info{}; info.SizeOfStruct = sizeof(info);
    if (SymGetModuleInfo64(process, base, &info)) {
        std::printf("PDB=%s unmatched=%d symbols=%d\n", info.LoadedPdbName, info.PdbUnmatched, info.SymType);
        complete = complete && !info.PdbUnmatched && info.SymType == SymPdb;
    } else complete = false;
    SymCleanup(process);
    return complete ? 0 : 3;
}
