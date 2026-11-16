#include "sfx_native.h"
#include "sfx_cache.h"
#include "sfx_render.h"
#include "win_process.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <set>
#include <chrono>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>

namespace pr {
namespace {
template<class T> T api(HMODULE dll, const char* name) {
    auto fn = reinterpret_cast<T>(GetProcAddress(dll, name));
    if (!fn) throw std::runtime_error(std::string("原生接口不存在: ") + name);
    return fn;
}
void check(HRESULT hr, const char* step) {
    if (FAILED(hr)) {
        char code[32]; std::snprintf(code, sizeof(code), " (0x%08lx)", hr);
        throw std::runtime_error(std::string(step) + code);
    }
}
struct Adapter { virtual HRESULT Init(unsigned, unsigned, HWND, HWND) = 0; };
struct Cancelled {};
struct RefCount {
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
    virtual ULONG GetRefCount() const = 0;
};
struct ScreenSfx : RefCount {
    virtual HRESULT SetScreen3DSFX(void*) = 0;
    virtual HRESULT SetRect(RECT*) = 0;
    virtual HRESULT SetTransform(const float*) = 0;
};
std::string enginePath(const std::string& utf8) {
    auto wide = utf8ToWide(utf8);
    BOOL replaced = FALSE;
    int count = WideCharToMultiByte(936, WC_NO_BEST_FIT_CHARS, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, &replaced);
    std::string result(count, '\0');
    if (!count || !WideCharToMultiByte(936, WC_NO_BEST_FIT_CHARS, wide.data(), static_cast<int>(wide.size()),
        result.data(), count, nullptr, &replaced) || replaced)
        throw std::runtime_error("客户端引擎无法表示此资源路径，请使用 GBK 可表示的路径");
    std::replace(result.begin(), result.end(), '/', '\\');
    return result;
}
void preparePython(const std::filesystem::path& root) {
    const auto source = root / "data/rcdata/PythonLib";
    if (!std::filesystem::is_regular_file(source / "encodings/__init__.py"))
        throw std::runtime_error("客户端缺少 data/rcdata/PythonLib/encodings/__init__.py");
    // The engine overrides Py_SetPath with relative paths. Copy only into the worker's private cwd.
    const auto target = std::filesystem::current_path() / "data/rcdata/PythonLib";
    for (const auto& item : std::filesystem::recursive_directory_iterator(source)) {
        if (!item.is_regular_file() || item.path().extension() != L".py") continue;
        auto dest = target / item.path().lexically_relative(source);
        std::filesystem::create_directories(dest.parent_path());
        std::filesystem::copy_file(item.path(), dest, std::filesystem::copy_options::overwrite_existing);
    }
}
}

struct NativeSfxRenderer::Impl {
    std::function<bool()> cancelled;
    std::function<bool(SfxPreviewState)> progress;
    SfxDllCache cache;
    void checkCancelled() { if (cancelled && cancelled()) throw Cancelled{}; }
    nlohmann::json metrics = nlohmann::json::object();
    HMODULE dll = nullptr;
    void* engine = nullptr;
    void* window = nullptr;
    void* scene = nullptr;
    ScreenSfx* screen = nullptr;
    void* actorBase = nullptr; // borrowed virtual BaseActor, lifetime owned by screen
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* dc = nullptr;
    ID3D11Texture2D* back = nullptr;
    ID3D11Texture2D* staging = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    std::string root, pss;
    int width = 0, height = 0;
    UINT epoch = 0;
    double time = 0;
    bool failed = false;
    bool sampledActor = false;
    std::set<std::string> prepared;
    uint64_t workspace = 0, generation = 0, target = 0;
    int node = -1;
    HWND outputHwnd = nullptr;
    using Step = HRESULT (*)(void*);
    Step frame = nullptr, tick = nullptr, windowFrame = nullptr, begin = nullptr, end = nullptr;
    HRESULT (*now)(void*, UINT) = nullptr;
    HRESULT (*elapsed)(void*, float) = nullptr;
    HRESULT (*draw)(void*, void*, void*) = nullptr;
    HRESULT (*renderScene)(void*, void*) = nullptr;

    // Engine globals and DLLs live until worker exit. Never unload a DLL with live engine objects.
    ~Impl() {
        if (rtv) rtv->Release();
        if (staging) staging->Release();
        if (back) back->Release();
        if (dc) dc->Release();
        if (device) device->Release();
    }
    void initialize(const SfxFrameRequest& r) {
        const auto started = GetTickCount64();
        root = r.clientRoot; width = r.width; height = r.height;
        const auto base = std::filesystem::u8path(root);
        if (progress) progress(SfxPreviewState::caching);
        cache.prepare(base, [&] { return progress && progress(SfxPreviewState::caching); });
        metrics["cachePrepareMs"] = GetTickCount64() - started;
        if (progress) progress(SfxPreviewState::starting);
        const auto bin = cache.bin();
        // Only our version directory and Windows system directories participate in DLL lookup.
        SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!AddDllDirectory(bin.c_str())) throw std::runtime_error("设置客户端 DLL 搜索目录失败");
        std::set<std::filesystem::path> dependencyDirs;
        for (const auto& source : cache.sources()) dependencyDirs.insert((bin / std::filesystem::u8path(source.at("relative").get<std::string>())).parent_path());
        for (const auto& dir : dependencyDirs) if (dir != bin && !AddDllDirectory(dir.c_str()))
            throw std::runtime_error("设置特效依赖目录失败: " + dir.u8string());
        dll = LoadLibraryExW((bin / "KG3DEngineDX11EX64.dll").c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) throw std::runtime_error("加载客户端引擎及依赖失败，Windows 错误 " + std::to_string(GetLastError()));
        cache.pinUntilProcessExit();
        HMODULE adapterDll = LoadLibraryExW((bin / "KG3DEngineAdapterX64.dll").c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!adapterDll) throw std::runtime_error("加载客户端适配层失败，Windows 错误 " + std::to_string(GetLastError()));
        metrics["dllMs"] = GetTickCount64() - started - metrics["cachePrepareMs"].get<uint64_t>();
        const auto pythonStart = GetTickCount64();
        preparePython(base);
        metrics["pythonMs"] = GetTickCount64() - pythonStart;
        // Updated client shaders may be recompiled during Init. ShaderSet writes
        // their FXO files relative to cwd via fopen_s, not the client resource
        // root, and fails initialization if the output directory is missing.
        // Keep these generated files inside the worker's private directory.
        std::filesystem::create_directories(std::filesystem::current_path() /
            "data/material/Shader_DX11_HD/Base/FXO/ShaderMap");
        const auto initStart = GetTickCount64();
        Adapter* adapter = nullptr;
        check(api<HRESULT (*)(Adapter**)>(adapterDll, "Get3DEngineInterface")(&adapter), "取得客户端适配接口失败");
        if (!adapter) throw std::runtime_error("客户端适配接口为空");
        check(api<HRESULT (*)(const char*)>(adapterDll, "SetEngineWorkingRootDirectory")(enginePath(root).c_str()), "设置客户端根目录失败");
        HWND initWindow = CreateWindowExW(0, L"STATIC", L"Prefab SFX worker", WS_POPUP,
            0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!initWindow) throw std::runtime_error("创建原生隐藏窗口失败");
        check(adapter->Init(0, 0x40, initWindow, initWindow), "客户端适配层初始化失败");
        metrics["engineInitMs"] = GetTickCount64() - initStart;
        check(api<HRESULT (*)(void**)>(dll, "KG3D_GetEngine")(&engine), "取得原生引擎失败");
        if (!engine) throw std::runtime_error("原生引擎为空");
        check(api<HRESULT (*)(void*, ID3D11Device**)>(dll,
            "?GetDevice@KG3D_Engine@@UEAAJPEAPEAUID3D11Device@@@Z")(engine, &device), "取得原生设备失败");
        device->GetImmediateContext(&dc);
        HWND hwnd = CreateWindowExW(0, L"STATIC", L"Prefab SFX output", WS_POPUP,
            0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        outputHwnd = hwnd;
        if (!hwnd) throw std::runtime_error("创建原生输出窗口失败");
        check(api<HRESULT (*)(void*, HWND, void**)>(dll,
            "?CreateTargetWindow@KG3D_Engine@@UEAAJPEAUHWND__@@PEAPEAUIKG3D_Window@@@Z")(engine, hwnd, &window), "创建原生目标失败");
        check(api<HRESULT (*)(void*, void**)>(dll,
            "?Create2DScene@KG3D_Engine@@UEAAJPEAPEAUIKG3D_2DScene@@@Z")(engine, &scene), "创建原生界面场景失败");
        check(api<HRESULT (*)(void*, void*, int, BOOL)>(dll,
            "?AddSceneView@KG3D_Window@@UEAAJPEAUIUnknown@@W4KG3D_SCENE_VIEWPORT_SOURCE@@H@Z")(window, scene, 0, TRUE), "绑定原生场景失败");
        check(api<HRESULT (*)(void*, void*)>(dll,
            "?SetActiveWindow@KG3D_Engine@@UEAAJPEAUIKG3D_Window@@@Z")(engine, window), "激活原生目标失败");
        rtv = api<ID3D11RenderTargetView* (*)(void*)>(dll,
            "?GetSwapChainRTV@KG3D_Window@@UEAAPEAUID3D11RenderTargetView@@XZ")(window);
        auto swap = api<IDXGISwapChain* (*)(void*)>(dll,
            "?GetSwapChain@KG3D_Window@@UEAAPEAUIDXGISwapChain@@XZ")(window);
        if (!swap || !rtv) throw std::runtime_error("原生渲染目标为空");
        check(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)), "取得原生帧缓冲失败");
        swap->Release();
        D3D11_TEXTURE2D_DESC desc{}; back->GetDesc(&desc);
        if (desc.Width != UINT(width) || desc.Height != UINT(height) || desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || desc.SampleDesc.Count != 1)
            throw std::runtime_error("原生帧缓冲格式不支持");
        desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(device->CreateTexture2D(&desc, nullptr, &staging), "创建原生读回纹理失败");
        frame = api<Step>(dll, "?FrameMove@KG3D_Engine@@UEAAJXZ");
        tick = api<Step>(dll, "?AddEngintTimerMainFrameID@KG3D_Engine@@UEAAJXZ");
        windowFrame = api<Step>(dll, "?FrameMove@KG3D_Window@@UEAAJXZ");
        begin = api<Step>(dll, "?BeginPaint@KG3D_Window@@UEAAJXZ");
        end = api<Step>(dll, "?EndPaint@KG3D_Window@@UEAAJXZ");
        now = api<HRESULT (*)(void*, UINT)>(dll, "?SetEngineNowTime@KG3D_Engine@@UEAAJI@Z");
        elapsed = api<HRESULT (*)(void*, float)>(dll, "?SetEngineElapsedTime@KG3D_Engine@@UEAAJM@Z");
        renderScene = api<HRESULT (*)(void*, void*)>(dll, "?RenderScene@KG3D_Window@@UEAAJPEAUIUnknown@@@Z");
        // Verified HD profile: 3 IUnknown slots, then DrawScreen3DSFX at method 20.
        draw = reinterpret_cast<decltype(draw)>((*reinterpret_cast<void***>(scene))[23]);
        check(api<HRESULT (*)(void*, BOOL)>(dll, "?SetEngineTimerUpdateState@KG3D_Engine@@UEAAJH@Z")(engine, FALSE), "切换原生计时失败");
        metrics["cachedModules"] = cache.auditModules(base);
    }
    void reset(const SfxFrameRequest& r) {
        sampledActor = false;
        actorBase = nullptr;
        if (screen) { screen->Release(); screen = nullptr; }
        epoch = GetTickCount(); time = 0;
        workspace = r.workspace; generation = r.generation; node = r.node; target = r.target;
        check(now(engine, epoch), "重置特效时间失败");
        check(elapsed(engine, 0), "重置特效步长失败");
        void* actor = nullptr;
        check(api<HRESULT (*)(void*, const char*, const char*, void**, ULONG, const void*)>(dll,
            "?CreateActorFromFile@KG3D_Engine@@UEAAJPEBD0PEAPEAUIKG3D_Actor@@KPEBUKG3D_MODEL_CREATION_OPTIONS@@@Z")
            (engine, enginePath(r.pssPath).c_str(), nullptr, &actor, 0, nullptr), "加载原生 PSS 失败");
        if (!actor) throw std::runtime_error("原生 PSS 对象为空");
        check(api<HRESULT (*)(void*, ScreenSfx**)>(dll,
            "?CreateScreen3DSFX@KG3D_Engine@@UEAAJPEAPEAUIKG3D_Screen3DSFX@@@Z")(engine, &screen), "创建原生屏幕特效失败");
        check(screen->SetScreen3DSFX(actor), "绑定原生 PSS 失败");
        // MSVC virtual base conversion validated by the profile and the actor-lifetime probe.
        const auto vbtable = *reinterpret_cast<const int**>(static_cast<char*>(actor) + 32);
        if (vbtable[0] != -32 || vbtable[1] < 0 || vbtable[1] > 65536)
            throw std::runtime_error("原生 PSS 虚基类布局不匹配");
        auto baseActor = reinterpret_cast<RefCount*>(static_cast<char*>(actor) + 32 + vbtable[1]);
        actorBase = baseActor;
        baseActor->Release(); // screen owns the remaining reference, including on rewind.
        RECT rect{0, 0, width, height}; check(screen->SetRect(&rect), "设置特效裁剪失败");
        pss = r.pssPath;
        transform(r);
        metrics["cachedModules"] = cache.auditModules(std::filesystem::u8path(root));
    }
    void transform(const SfxFrameRequest& r) {
        const double angle = r.rotation * 3.14159265358979323846 / 180.0;
        const float c = float(std::cos(angle)), s = float(std::sin(angle));
        // Default native billboards average X/Z for horizontal particle size.
        // Map UI X to both axes so equal UI scales preserve circles. r.z below
        // is the depth position, independent of this depth-axis scale.
        float m[16] = {float(r.scaleX)*c,float(r.scaleX)*s,0,0,
            -float(r.scaleY)*s,float(r.scaleY)*c,0,0, 0,0,float(r.scaleX),0,
            float(r.anchorX-width*0.5),float(r.anchorY-height*0.5),float(r.z),1};
        check(screen->SetTransform(m), "设置原生特效变换失败");
        // HD DrawScreen3DSFX copies ScreenSfx's matrix to the actor only in movie-editor mode.
        // Client mode requires setting the actor itself. Its orthographic world origin is the
        // viewport centre, with Y up; one world unit is one output pixel.
        auto setLocal = reinterpret_cast<HRESULT (*)(void*, const float*)>(
            (*reinterpret_cast<void***>(actorBase))[5]); // IKG3D_BaseActor::SetLocal
        check(setLocal(actorBase, m), "设置原生粒子对象变换失败");
    }
    void step(double delta) {
        checkCancelled();
        time += delta;
        check(now(engine, epoch + UINT(std::llround(time * 1000))), "设置原生时间失败");
        check(frame(engine), "推进原生引擎失败");
        // FrameMove clears elapsed when automatic timing is disabled.
        check(elapsed(engine, float(delta * 1000)), "设置原生步长失败");
        check(tick(engine), "推进原生帧编号失败");
        check(windowFrame(window), "推进原生目标失败");
        check(begin(window), "开始原生绘制失败");
        const float transparent[4]{}; dc->ClearRenderTargetView(rtv, transparent);
        check(draw(scene, screen, nullptr), "提交原生特效失败");
        check(renderScene(window, scene), "绘制原生特效失败");
        check(end(window), "结束原生绘制失败");
    }
    std::string assetKey(const SfxFrameRequest& r) {
        auto path = std::filesystem::u8path(root) / std::filesystem::u8path(r.pssPath);
        std::error_code ec;
        auto stamp = std::filesystem::last_write_time(path, ec);
        return r.pssPath + (ec ? "" : std::to_string(static_cast<long long>(stamp.time_since_epoch().count())));
    }
    void resize(const SfxFrameRequest& r) {
        if (width == r.width && height == r.height) return;
        dc->ClearState(); dc->Flush(); // release bound backbuffer views before ResizeBuffers
        if (staging) { staging->Release(); staging = nullptr; }
        if (back) { back->Release(); back = nullptr; }
        if (rtv) { rtv->Release(); rtv = nullptr; }
        SetWindowPos(outputHwnd, nullptr, 0, 0, r.width, r.height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        check(api<HRESULT (*)(void*)>(dll, "?ResizeWindow@KG3D_Window@@UEAAJXZ")(window), "调整原生目标失败");
        auto swap = api<IDXGISwapChain* (*)(void*)>(dll, "?GetSwapChain@KG3D_Window@@UEAAPEAUIDXGISwapChain@@XZ")(window);
        rtv = api<ID3D11RenderTargetView* (*)(void*)>(dll, "?GetSwapChainRTV@KG3D_Window@@UEAAPEAUID3D11RenderTargetView@@XZ")(window);
        check(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)), "取得调整后的帧缓冲失败");
        swap->Release();
        D3D11_TEXTURE2D_DESC desc{}; back->GetDesc(&desc);
        if (desc.Width != UINT(r.width) || desc.Height != UINT(r.height)) throw std::runtime_error("原生目标尺寸不匹配");
        desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(device->CreateTexture2D(&desc, nullptr, &staging), "调整读回纹理失败");
        width = r.width; height = r.height;
        if (screen) { RECT rect{0,0,width,height}; check(screen->SetRect(&rect), "调整裁剪失败"); }
    }
    bool visibleSample() {
        checkCancelled();
        dc->CopyResource(staging, back);
        D3D11_MAPPED_SUBRESOURCE map{};
        check(dc->Map(staging, 0, D3D11_MAP_READ, 0, &map), "读回特效准备采样失败");
        bool visible = false;
        // Additive particles can have zero alpha; their RGB still represents visible light.
        for (int y = 0; y < height && !visible; ++y) {
            const auto row = static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch;
            for (int x = 0; x < width; ++x) {
                const auto pixel = row + x * 4;
                if (std::max({pixel[0], pixel[1], pixel[2]}) > 1) { visible = true; break; }
            }
        }
        dc->Unmap(staging, 0);
        return visible;
    }
    void prepare(const SfxFrameRequest& r) {
        const auto key = assetKey(r);
        if (prepared.count(key)) return;
        const auto started = GetTickCount64();
        reset(r);
        // Exercise emissions to trigger deferred texture uploads, but do not hold the first
        // preview behind a full-duration rehearsal and a fixed 500 ms settling delay.
        // Visible light is only an early-exit hint, never proof that every dependency is ready.
        // Delayed, off-screen and transparent effects leave this bounded rehearsal normally;
        // their remaining resources are processed by the engine during real playback.
        constexpr uint64_t sampleBudgetMs = 750;
        constexpr double sampleSeconds = 1.0;
        bool visible = false;
        int steps = 0;
        sampledActor = true;
        while (GetTickCount64() - started < sampleBudgetMs) {
            step(std::max(0.0, std::min(1.0 / 30.0, sampleSeconds - time)));
            if (++steps % 2 == 0 && visibleSample()) { visible = true; break; }
            Sleep(1);
        }
        metrics["preparedThroughSeconds"] = time;
        metrics["prepareSampleVisible"] = visible;
        metrics["prepareSampleBudgetMs"] = sampleBudgetMs;
        prepared.insert(key);
        // Rebuild only when a real frame is requested. A background preparation often gets
        // superseded, so creating another actor here wastes work without showing any pixels.
        metrics["prepareMs"] = GetTickCount64() - started;
    }
    void render(const SfxFrameRequest& r, Image& image) {
        if (r.operation == "cancel") return; // no drawing or simulation while idle
        if (!engine && progress) progress(SfxPreviewState::starting);
        if (!engine) initialize(r);
        if (root != r.clientRoot) throw std::runtime_error("客户端目录已变更，需要另一个引擎会话");
        if (r.operation == "warmup") return;
        checkCancelled();
        if (progress) progress(SfxPreviewState::preparing);
        resize(r);
        prepare(r);
        if (r.operation == "prepare") return;
        if (progress) progress(SfxPreviewState::rendering);
        if (sampledActor || !screen || pss != r.pssPath || r.time + 1e-6 < time || workspace != r.workspace ||
            generation != r.generation || node != r.node || target != r.target) reset(r);
        transform(r);
        while (time + 1e-6 < r.time) step(std::min(1.0 / 60.0, r.time - time));
        step(0);
        dc->CopyResource(staging, back);
        D3D11_MAPPED_SUBRESOURCE map{};
        check(dc->Map(staging, 0, D3D11_MAP_READ, 0, &map), "读回原生图像失败");
        image = Image(width, height);
        const double opacity = std::clamp(r.opacity / 255.0, 0.0, 1.0);
        const double tint[4] = {std::clamp(r.red / 255.0, 0.0, 1.0)*opacity,
            std::clamp(r.green / 255.0, 0.0, 1.0)*opacity, std::clamp(r.blue / 255.0, 0.0, 1.0)*opacity, opacity};
        for (int y = 0; y < height; ++y) {
            const auto row = static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch;
            auto dest = image.at(0, y);
            for (int x = 0; x < width * 4; ++x) {
                dest[x] = uint8_t(std::lround(row[x] * tint[x % 4]));
            }
        }
        dc->Unmap(staging, 0);
        cache.auditModules(std::filesystem::u8path(root));
    }
};
NativeSfxRenderer::NativeSfxRenderer() : impl_(new Impl) {}
NativeSfxRenderer::~NativeSfxRenderer() = default;
nlohmann::json NativeSfxRenderer::timings() const {
    auto result = impl_->metrics;
    if (!impl_->cache.bin().empty()) {
        result["cacheBin"] = impl_->cache.bin().u8string();
        if (result.contains("cachePrepareMs")) result["sourceFiles"] = impl_->cache.sources();
    }
    result["fatal"] = impl_->failed;
    return result;
}
bool NativeSfxRenderer::render(const SfxFrameRequest& r, Image& image, std::vector<std::string>& warnings, std::string& error, const std::function<bool()>& cancelled, const std::function<bool(SfxPreviewState)>& progress) {
    try {
        if (impl_->failed) throw std::runtime_error("原生后端初始化或渲染已失败，请重试以启动新进程");
        if (r.perspective) throw std::runtime_error("当前原生屏幕特效仅验证了正交投影，尚不支持透视模式");
        impl_->cancelled = cancelled;
        impl_->progress = progress;
        impl_->metrics = nlohmann::json::object();
        impl_->render(r, image);
        warnings.push_back("客户端原生屏幕特效；尚未传入界面背景与深度，背景扭曲和软粒子效果未验证");
        return true;
    } catch (const Cancelled&) { image = Image(); error = "特效请求已取消"; return false; }
    catch (const std::exception& e) { impl_->failed = true; image = Image(); error = e.what(); return false; }
}
}
#else
namespace pr {
struct NativeSfxRenderer::Impl {};
NativeSfxRenderer::NativeSfxRenderer() : impl_(new Impl) {}
NativeSfxRenderer::~NativeSfxRenderer() = default;
nlohmann::json NativeSfxRenderer::timings() const { return nlohmann::json::object(); }
bool NativeSfxRenderer::render(const SfxFrameRequest&, Image&, std::vector<std::string>&, std::string& error, const std::function<bool()>&, const std::function<bool(SfxPreviewState)>&) {
    error = "客户端原生特效仅支持 Windows"; return false;
}
}
#endif
