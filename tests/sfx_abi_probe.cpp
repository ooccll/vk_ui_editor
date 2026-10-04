// Read installed-client PDB layouts without executing engine code.
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
#include <vector>
#include <string>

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
        if (SymGetTypeInfo(process, base, id, TI_GET_OFFSET, &offset))
            std::printf("  offset=%lu name=%ls\n", offset, childName);
        LocalFree(childName);
    }
    return true;
}

int main() {
    HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    if (!SymInitialize(process, "G:\\HD\\sword3-products\\client\\DebugFiles\\bin64", FALSE)) return 1;
    const DWORD64 base = SymLoadModuleEx(process, nullptr,
        "G:\\HD\\sword3-products\\client\\bin64\\KG3DEngineDX11EX64.dll", nullptr, 0, 0, nullptr, 0);
    if (!base) { std::printf("load failed: %lu\n", GetLastError()); return 2; }
    bool complete = printType(process, base, "KG3D_ENGINE_INIT_PARAM");
    complete = printType(process, base, "KG3D_ENGINE_OPTION") && complete;
    complete = printType(process, base, "KG3D_ENGINE_CONFIG") && complete;
    IMAGEHLP_MODULE64 info{}; info.SizeOfStruct = sizeof(info);
    if (SymGetModuleInfo64(process, base, &info)) {
        std::printf("PDB=%s unmatched=%d symbols=%d\n", info.LoadedPdbName, info.PdbUnmatched, info.SymType);
        complete = complete && !info.PdbUnmatched && info.SymType == SymPdb;
    } else complete = false;
    SymCleanup(process);
    return complete ? 0 : 3;
}
