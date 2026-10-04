// Experimental HD screen-SFX readback, used only by the disposable adapter probe.
#include <vector>
#include <stdexcept>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../third_party/stb/stb_image_write.h"

template<class T> static T nativeExport(HMODULE dll, const char* name) {
    auto fn = reinterpret_cast<T>(GetProcAddress(dll, name));
    if (!fn) throw std::runtime_error(std::string("missing export: ") + name);
    return fn;
}
static void nativeCheck(HRESULT hr, const char* step) {
    if (FAILED(hr)) { std::printf("%s=0x%08lx\n", step, hr); throw std::runtime_error(step); }
}
struct ScreenSfxPrefix {
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
    virtual ULONG GetRefCount() const = 0;
    virtual HRESULT SetScreen3DSFX(void*) = 0;
    virtual HRESULT SetRect(RECT*) = 0;
    virtual HRESULT SetTransform(const float*) = 0;
};

static void renderNativePss(HMODULE dll, void* engine, ID3D11Device* device,
                            const char* pss, const char* output) {
    auto timerUpdate = nativeExport<HRESULT (*)(void*, BOOL)>(dll, "?SetEngineTimerUpdateState@KG3D_Engine@@UEAAJH@Z");
    auto now = nativeExport<HRESULT (*)(void*, UINT)>(dll, "?SetEngineNowTime@KG3D_Engine@@UEAAJI@Z");
    auto elapsed = nativeExport<HRESULT (*)(void*, float)>(dll, "?SetEngineElapsedTime@KG3D_Engine@@UEAAJM@Z");
    auto tick = nativeExport<HRESULT (*)(void*)>(dll, "?AddEngintTimerMainFrameID@KG3D_Engine@@UEAAJXZ");
    nativeCheck(timerUpdate(engine, FALSE), "manual-timer");
    const UINT startTime = GetTickCount();
    nativeCheck(now(engine, startTime), "reset-time");
    nativeCheck(elapsed(engine, 0), "reset-elapsed");
    auto createActor = nativeExport<HRESULT (*)(void*, const char*, const char*, void**, ULONG, const void*)>(dll,
        "?CreateActorFromFile@KG3D_Engine@@UEAAJPEBD0PEAPEAUIKG3D_Actor@@KPEBUKG3D_MODEL_CREATION_OPTIONS@@@Z");
    void* actor = nullptr;
    nativeCheck(createActor(engine, pss, nullptr, &actor, 0, nullptr), "create-pss");
    if (!actor) throw std::runtime_error("null PSS actor");
    std::printf("pss-actor=%p path=%s\n", actor, pss); std::fflush(stdout);

    auto createScreen = nativeExport<HRESULT (*)(void*, ScreenSfxPrefix**)>(dll,
        "?CreateScreen3DSFX@KG3D_Engine@@UEAAJPEAPEAUIKG3D_Screen3DSFX@@@Z");
    ScreenSfxPrefix* screen = nullptr;
    nativeCheck(createScreen(engine, &screen), "create-screen-sfx");
    nativeCheck(screen->SetScreen3DSFX(actor), "set-screen-sfx");
    // IKG3D_Actor's virtual IKG3D_BaseActor base uses the MSVC vbtable at +32.
    auto vbtable = *reinterpret_cast<const int**>(static_cast<char*>(actor) + 32);
    std::printf("actor-vbtable=%p offsets=%d,%d\n", vbtable, vbtable[0], vbtable[1]); std::fflush(stdout);
    auto baseActor = reinterpret_cast<ScreenSfxPrefix*>(static_cast<char*>(actor) + 32 + vbtable[1]);
    std::printf("actor-refcount=%lu\n", baseActor->GetRefCount()); std::fflush(stdout);
    baseActor->Release(); // screen now owns the actor reference for this probe.
    RECT rect{0, 0, 512, 512};
    nativeCheck(screen->SetRect(&rect), "set-sfx-rect");
    float transform[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 256,256,0.5f,1};
    nativeCheck(screen->SetTransform(transform), "set-sfx-transform");

    HWND hwnd = CreateWindowExW(0, L"STATIC", L"SFX readback", WS_POPUP,
        0, 0, 512, 512, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) throw std::runtime_error("create readback window");
    auto createWindow = nativeExport<HRESULT (*)(void*, HWND, void**)>(dll,
        "?CreateTargetWindow@KG3D_Engine@@UEAAJPEAUHWND__@@PEAPEAUIKG3D_Window@@@Z");
    void* window = nullptr;
    nativeCheck(createWindow(engine, hwnd, &window), "create-target-window");
    auto create2D = nativeExport<HRESULT (*)(void*, void**)>(dll,
        "?Create2DScene@KG3D_Engine@@UEAAJPEAPEAUIKG3D_2DScene@@@Z");
    void* scene = nullptr;
    nativeCheck(create2D(engine, &scene), "create-2d-scene");
    auto addScene = nativeExport<HRESULT (*)(void*, void*, int, BOOL)>(dll,
        "?AddSceneView@KG3D_Window@@UEAAJPEAUIUnknown@@W4KG3D_SCENE_VIEWPORT_SOURCE@@H@Z");
    nativeCheck(addScene(window, scene, 0, TRUE), "add-2d-scene");
    auto setActive = nativeExport<HRESULT (*)(void*, void*)>(dll,
        "?SetActiveWindow@KG3D_Engine@@UEAAJPEAUIKG3D_Window@@@Z");
    nativeCheck(setActive(engine, window), "set-active-window");
    auto frame = nativeExport<HRESULT (*)(void*)>(dll, "?FrameMove@KG3D_Engine@@UEAAJXZ");
    auto windowFrame = nativeExport<HRESULT (*)(void*)>(dll, "?FrameMove@KG3D_Window@@UEAAJXZ");
    auto begin = nativeExport<HRESULT (*)(void*)>(dll, "?BeginPaint@KG3D_Window@@UEAAJXZ");
    auto end = nativeExport<HRESULT (*)(void*)>(dll, "?EndPaint@KG3D_Window@@UEAAJXZ");
    auto renderScene = nativeExport<HRESULT (*)(void*, void*)>(dll,
        "?RenderScene@KG3D_Window@@UEAAJPEAUIUnknown@@@Z");
    auto getRTV = nativeExport<ID3D11RenderTargetView* (*)(void*)>(dll,
        "?GetSwapChainRTV@KG3D_Window@@UEAAPEAUID3D11RenderTargetView@@XZ");
    ID3D11DeviceContext* dc = nullptr; device->GetImmediateContext(&dc);
    // HD editor PDB: IUnknown's 3 methods + DrawScreen3DSFX at declared method 20.
    auto draw = reinterpret_cast<HRESULT (*)(void*, void*, void*)>((*reinterpret_cast<void***>(scene))[23]);
    for (int i = 0; i < 60; ++i) {
        nativeCheck(now(engine, startTime + (i + 1) * 16), "set-time");
        nativeCheck(frame(engine), "engine-frame");
        nativeCheck(elapsed(engine, 16), "set-elapsed");
        nativeCheck(tick(engine), "advance-frame-id");
        nativeCheck(windowFrame(window), "window-frame");
        nativeCheck(begin(window), "begin-paint");
        const float transparent[4] = {0,0,0,0};
        dc->ClearRenderTargetView(getRTV(window), transparent);
        nativeCheck(draw(scene, screen, nullptr), "draw-screen-sfx");
        nativeCheck(renderScene(window, scene), "render-scene");
        nativeCheck(end(window), "end-paint");
        Sleep(16); // Allow asynchronous resource jobs to complete during this diagnostic run.
    }

    auto getSwapChain = nativeExport<IDXGISwapChain* (*)(void*)>(dll,
        "?GetSwapChain@KG3D_Window@@UEAAPEAUIDXGISwapChain@@XZ");
    IDXGISwapChain* swap = getSwapChain(window);
    if (!swap) throw std::runtime_error("null swap chain");
    ID3D11Texture2D* texture = nullptr;
    nativeCheck(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture)), "get-backbuffer");
    D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
    std::printf("backbuffer=%ux%u format=%u samples=%u\n", desc.Width, desc.Height, desc.Format, desc.SampleDesc.Count);
    if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
        throw std::runtime_error("unsupported readback format");
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    nativeCheck(device->CreateTexture2D(&desc, nullptr, &staging), "create-staging");
    dc->CopyResource(staging, texture);
    D3D11_MAPPED_SUBRESOURCE map{};
    nativeCheck(dc->Map(staging, 0, D3D11_MAP_READ, 0, &map), "map-staging");
    std::vector<unsigned char> pixels(size_t(desc.Width) * desc.Height * 4);
    size_t lit = 0;
    for (UINT y = 0; y < desc.Height; ++y) {
        auto row = pixels.data() + size_t(y) * desc.Width * 4;
        std::memcpy(row, static_cast<unsigned char*>(map.pData) + size_t(y) * map.RowPitch, desc.Width * 4);
        for (UINT x = 0; x < desc.Width; ++x) {
            if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) std::swap(row[x*4], row[x*4+2]);
            if (row[x*4] || row[x*4+1] || row[x*4+2]) ++lit;
        }
    }
    dc->Unmap(staging, 0);
    if (!stbi_write_png(output, desc.Width, desc.Height, 4, pixels.data(), desc.Width * 4))
        throw std::runtime_error("write PNG");
    std::printf("readback=%s nonblack-pixels=%zu\n", output, lit); std::fflush(stdout);
    dc->Release(); staging->Release(); texture->Release();
    if (!lit) throw std::runtime_error("readback has no visible particles");
}
