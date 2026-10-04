// Disposable-process experiment. No Classic KG3D_ENGINE_INIT_PARAM crosses the DLL boundary.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <cstdio>
#include <cstring>
#include <string>

// Only the common prefix from Include/KG3DEngine/KG3DInterface.h is used.
// This is an experimental ABI, not a declaration that the full Classic SDK is compatible.
struct AdapterPrefix {
    virtual BOOL SetDebugFlag() = 0;
    virtual HRESULT Init(unsigned mode, unsigned flags, HWND base, HWND render,
                         HWND* testWindows, int testWindowCount) = 0;
};

static DWORD WINAPI watchdog(void*) {
    Sleep(45000);
    std::fputs("adapter probe timed out\n", stderr);
    TerminateProcess(GetCurrentProcess(), 124);
    return 0;
}

int main(int argc, char** argv) {
    bool initialize = false;
    std::string root = "G:\\HD\\sword3-products\\client";
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--initialize")) initialize = true;
        else if (!std::strcmp(argv[i], "--client") && i + 1 < argc) root = argv[++i];
        else { std::puts("Usage: sfx_adapter_probe [--client PATH] [--initialize]"); return 2; }
    }
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    HANDLE timer = CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr);
    if (!timer) return 2;
    CloseHandle(timer);
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    std::string bin = root + "\\bin64";
    std::wstring wideBin(bin.begin(), bin.end()); // Probe's current client path is ASCII.
    AddDllDirectory(wideBin.c_str());
    HMODULE adapter = LoadLibraryExA((bin + "\\KG3DEngineAdapterX64.dll").c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    std::printf("adapter=%p error=%lu\n", adapter, adapter ? 0UL : GetLastError()); std::fflush(stdout);
    if (!adapter) return 3;
    auto get = reinterpret_cast<HRESULT (*)(AdapterPrefix**)>(GetProcAddress(adapter, "Get3DEngineInterface"));
    auto setRoot = reinterpret_cast<HRESULT (*)(const char*)>(GetProcAddress(adapter, "SetEngineWorkingRootDirectory"));
    if (!get || !setRoot) return 4;
    AdapterPrefix* manager = nullptr;
    HRESULT hr = get(&manager);
    std::printf("interface=0x%08lx manager=%p\n", hr, manager); std::fflush(stdout);
    if (FAILED(hr) || !manager) return 5;
    auto vtable = *reinterpret_cast<void***>(manager);
    for (int i = 0; i < 3; ++i)
        std::printf("vtable[%d] rva=0x%llx\n", i,
            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(vtable[i]) - reinterpret_cast<uintptr_t>(adapter)));
    if (!initialize) { std::puts("Inspection only; --initialize starts the adapter."); return 0; }
    hr = setRoot(root.c_str());
    std::printf("set-root=0x%08lx\n", hr); std::fflush(stdout);
    if (FAILED(hr)) return 6;
    // SR editor flag disables shader-list generation and unnecessary face-make setup.
    // A null render HWND leaves target-window creation for the later rendering probe.
    hr = manager->Init(0, 0x40, nullptr, nullptr, nullptr, 0);
    std::printf("adapter-init=0x%08lx\n", hr); std::fflush(stdout);
    if (FAILED(hr)) ExitProcess(7);
    HMODULE engineDll = GetModuleHandleA("KG3DEngineDX11EX64.dll");
    auto getEngine = reinterpret_cast<HRESULT (*)(void**)>(GetProcAddress(engineDll, "KG3D_GetEngine"));
    auto getDevice = reinterpret_cast<HRESULT (*)(void*, ID3D11Device**)>(GetProcAddress(engineDll,
        "?GetDevice@KG3D_Engine@@UEAAJPEAPEAUID3D11Device@@@Z"));
    if (!getEngine || !getDevice) ExitProcess(8);
    void* engine = nullptr;
    hr = getEngine(&engine);
    std::printf("engine=0x%08lx %p\n", hr, engine); std::fflush(stdout);
    if (FAILED(hr) || !engine) ExitProcess(9);
    ID3D11Device* device = nullptr;
    hr = getDevice(engine, &device);
    std::printf("device=0x%08lx %p\n", hr, device); std::fflush(stdout);
    bool ok = SUCCEEDED(hr) && device;
    if (device) device->Release();
    ExitProcess(ok ? 0 : 10);
}
