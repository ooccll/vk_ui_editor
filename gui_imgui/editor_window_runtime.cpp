#include "editor_window_runtime.h"
#include "editor_context.h"
#include "editor_platform.h"
#include "editor_theme.h"
#include "editor_options.h"

namespace editor {
bool initializeGuiWindow(Application& app, const ApplicationOptions& options, GuiWindow& window) {
    ImGui_ImplWin32_EnableDpiAwareness();
    auto& wc = window.windowClass;
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hIconSm = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.lpszClassName = L"prefab_gui_imgui";
    RegisterClassExW(&wc);
    // 先按 96 DPI 基准算出初始尺寸建窗口（此时还没有窗口，窗框只能用估算值），位置取工作区正中；
    // 建好后立刻按真实 DPI 重算尺寸/位置并修正（那一次会用实测窗框）。窗口建出来是隐藏的，
    // 真正显示在 ImGui_ImplWin32_Init 里，所以用户看到的就是修正后的居中位置。
    int createW = 0, createH = 0;
    windowSizeForScale(app, 1.0f, createW, createH);
    int createX = 0, createY = 0;
    centeredWindowPos(app, createW, createH, createX, createY);
    HWND hwnd = window.hwnd = CreateWindowExW(0, wc.lpszClassName, L"Prefab预览",
                                WS_OVERLAPPEDWINDOW, createX, createY, createW, createH, nullptr,
                                nullptr, wc.hInstance, &app);
    if (hwnd == nullptr) return false;
    // 按显示器 DPI 确定窗口尺寸（物理像素），否则 4K 屏上字会显得很小
    const float uiScale = (options.uiScaleOverride > 0.0f) ? options.uiScaleOverride : queryDpiScale(hwnd);
    app.platform.window = hwnd;
    DragAcceptFiles(hwnd, TRUE);
    int winW = 0, winH = 0;
    windowSizeForScale(app, uiScale, winW, winH);
    int winX = 0, winY = 0;
    centeredWindowPos(app, winW, winH, winX, winY);
    if (winW != createW || winH != createH || winX != createX || winY != createY) {
        SetWindowPos(hwnd, nullptr, winX, winY, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (!initD3D(app, hwnd)) return false;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    applyUiScale(app, uiScale);   // 含 applyStyle()：基准尺寸 + DPI 缩放 + FontScaleMain
    app.theme.baseScale = uiScale;   // 记下基准，供 Ctrl+`+`/`-` 在其上做用户微调
    loadCjkFont();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(app.platform.device, app.platform.context);
    window.imguiInitialized = true;

    return true;
}

void shutdownGuiWindow(Application& app, const GuiWindow& window) {
    if (window.imguiInitialized) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    cleanupRenderTarget(app);
    if (app.platform.swapChain) { app.platform.swapChain->Release(); app.platform.swapChain = nullptr; }
    if (app.platform.context) { app.platform.context->Release(); app.platform.context = nullptr; }
    if (app.platform.device) { app.platform.device->Release(); app.platform.device = nullptr; }
    if (window.hwnd) DestroyWindow(window.hwnd);
    app.platform.window = nullptr;
    UnregisterClassW(window.windowClass.lpszClassName, window.windowClass.hInstance);
}
}
