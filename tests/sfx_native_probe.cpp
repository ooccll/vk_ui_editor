// Disposable process: prove the installed client's SDK ABI before integrating it.
#define NOMINMAX
#define KG3D_NO_CPP_REFLECTION
#include <windows.h>
#include <cfloat>
#include <cstring>
#include <vector>
#include <functional>
#include <cstdio>
namespace DirectX { constexpr float XM_PI = 3.14159265358979323846f; }
#include "native_engine_api.h"

int main(int argc, char** argv) {
    std::printf("init-size=%zu option-size=%zu direction-offset=%zu\n", sizeof(KG3D_ENGINE_INIT_PARAM),
                sizeof(KG3D_ENGINE_OPTION), offsetof(KG3D_ENGINE_INIT_PARAM, szDirection));
    if (argc != 2 || std::strcmp(argv[1], "--initialize") != 0) {
        std::puts("Layout only. --initialize attempts engine startup in this disposable process.");
        return 0;
    }
    // The default HD client reads szDirection at 3972; the Classic SDK uses 2860.
    // Do not repeat the out-of-bounds ABI experiment. The adapter owns HD initialization.
    if (sizeof(KG3D_ENGINE_INIT_PARAM) != 4256 || sizeof(KG3D_ENGINE_OPTION) != 3880 ||
        offsetof(KG3D_ENGINE_INIT_PARAM, szDirection) != 3972) {
        std::puts("SDK layout does not match the installed HD client. Use sfx_adapter_probe instead.");
        return 5;
    }
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    AddDllDirectory(L"G:\\HD\\sword3-products\\client\\bin64");
    auto dll = LoadLibraryExW(L"G:\\HD\\sword3-products\\client\\bin64\\KG3DEngineDX11EX64.dll", nullptr,
                             LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    std::printf("load=%p error=%lu\n", dll, GetLastError()); std::fflush(stdout);
    if (!dll) return 1;
    using Create = HRESULT (STDMETHODCALLTYPE*)(const KG3D_ENGINE_INIT_PARAM*, IKG3D_Engine**);
    auto create = reinterpret_cast<Create>(GetProcAddress(dll, "KG3D_CreateEngine"));
    if (!create) return 2;
    KG3D_ENGINE_INIT_PARAM init{};
    init.Option.nEngineHostType = KG3D_ENGINE_HOST_PARTICLE_EDITOR;
    init.Option.bEnableShowDebugMessageBox = FALSE;
    init.Option.bEnablePostRender = TRUE;
    init.Option.bEnableAsyncParticleSimulate = FALSE;
    init.Option.bEnableWater = FALSE;
    init.bNoDefaultSoundShell = TRUE;
    init.dwMainThreadId = GetCurrentThreadId();
    init.uMaxLodCount = 5;
    strcpy_s(init.szDirection, "G:\\HD\\sword3-products\\client");
    IKG3D_Engine* engine = nullptr;
    std::fflush(stdout);
    HRESULT hr = create(&init, &engine);
    std::printf("create=0x%08lx engine=%p\n", hr, engine); std::fflush(stdout);
    if (FAILED(hr) || !engine) return 3;
    ID3D11Device* device = nullptr;
    hr = engine->GetDevice(&device);
    std::printf("device=0x%08lx %p\n", hr, device); std::fflush(stdout);
    if (device) device->Release();
    // Process teardown isolates all client global state; no DLL unloading with live engine objects.
    ExitProcess(FAILED(hr) ? 4 : 0);
}
