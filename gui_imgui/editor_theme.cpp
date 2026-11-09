#include "editor_context.h"
#include "editor_log.h"
#include "editor_theme.h"
#include "imgui_internal.h"
#include "misc/freetype/imgui_freetype.h"

namespace editor {

static void applyStyle();

// ---------------- 可拖动分隔条 ----------------
// dragSign: +1 = 右移增大 *size；-1 = 右移减小 *size
void splitterBar(const char* id, float* size, float minSize, float maxSize, float height,
                 float dragSign) {
    ImGui::SameLine();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(6.0f, height));
    const bool active = ImGui::IsItemActive();
    if (active) {
        *size = std::max(minSize, std::min(maxSize, *size + dragSign * ImGui::GetIO().MouseDelta.x));
    }
    if (active || ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    ImGui::GetWindowDrawList()->AddRectFilled(
        p, ImVec2(p.x + 6.0f, p.y + height),
        active ? ImColor(palette::kAccent) : ImColor(palette::kBorder));
    ImGui::SameLine();
}

bool horizontalSplitterBar(const char* id, float* size, float minSize, float maxSize,
                           float width, float thickness) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(width, thickness));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    const float previous = *size;
    if (active) {
        *size = std::clamp(*size - ImGui::GetIO().MouseDelta.y, minSize, maxSize);
    }
    if (active || hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    ImGui::GetWindowDrawList()->AddRectFilled(
        p, ImVec2(p.x + width, p.y + thickness),
        ImColor(active ? palette::kAccent : hovered ? palette::kAccentHover : palette::kBorder));
    return *size != previous;
}

// 字号取 kBaseFontPx；实际像素 = 它 × 界面缩放
// （1.92 起字形按最终尺寸按需重光栅，所以这里给的是「96 DPI / 缩放 1.0」下的基准）。
void loadCjkFont() {
    ImGuiIO& io = ImGui::GetIO();
    // FreeType 的库生命周期由图集管理；普通文字仍显式使用原来的 stb 加载器。
    io.Fonts->SetFontLoader(ImGuiFreeType::GetFontLoader());
    const char* candidates[] = {"C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/simhei.ttf",
                                "C:/Windows/Fonts/simsun.ttc"};
    ImFontConfig cfg;
    cfg.FontNo = 0;
    cfg.FontLoader = ImFontAtlasGetFontLoaderForStbTruetype();
    ImFont* baseFont = nullptr;
    for (const char* path : candidates) {
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) continue;
        baseFont = io.Fonts->AddFontFromFileTTF(path, kBaseFontPx, &cfg,
                                              io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
        if (baseFont) break;
    }
    if (!baseFont) {
        ImFontConfig fallbackCfg;
        fallbackCfg.FontLoader = cfg.FontLoader;
        fallbackCfg.PixelSnapH = true; // 保持 AddFontDefault() 的默认设置。
        baseFont = io.Fonts->AddFontDefault(&fallbackCfg);
        ImGui::GetStyle().FontSizeBase = kBaseFontPx;   // 兜底字体（13px）也要按同一基准
    }
    // 主字体优先；Emoji 按需加载系统字体的彩色图层，保留其自身颜色。
    const char* emojiPath = "C:/Windows/Fonts/seguiemj.ttf";
    if (baseFont && GetFileAttributesA(emojiPath) != INVALID_FILE_ATTRIBUTES) {
        ImFontConfig emojiCfg;
        emojiCfg.MergeMode = true;
        emojiCfg.DstFont = baseFont;
        emojiCfg.FontLoaderFlags = ImGuiFreeTypeLoaderFlags_LoadColor;
        // 继承主字体字号，也兼容默认回退字体的隐式参考字号。
        io.Fonts->AddFontFromFileTTF(emojiPath, 0.0f, &emojiCfg);
    }
}

static void applyStyle() {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    // 以下都是「96 DPI 下的基准尺寸」；实际缩放由 applyUiScale() 统一施加
    s.WindowRounding = 0.0f;
    s.ChildRounding = 0.0f;
    s.FrameRounding = 2.0f;
    s.GrabRounding = 2.0f;
    s.ScrollbarRounding = 2.0f;
    s.WindowBorderSize = 0.0f;
    // 现无子窗口用 ImGuiChildFlags_Borders（用户要求面板都不画外框），此值留着不产生任何绘制；
    // 将来谁再给某个 child 加上 Borders，它就按 1px（× uiScale）生效
    s.ChildBorderSize = 1.0f;
    s.FrameBorderSize = 0.0f;
    s.WindowPadding = ImVec2(10, 8);
    s.FramePadding = ImVec2(8, 5);
    s.ItemSpacing = ImVec2(8, 6);
    s.ScrollbarSize = 12.0f;
    auto& c = s.Colors;
    c[ImGuiCol_WindowBg] = ImColor(palette::kWindowBg);
    c[ImGuiCol_ChildBg] = ImColor(palette::kPanelBg);
    c[ImGuiCol_PopupBg] = ImColor(palette::kPanelBg);
    c[ImGuiCol_Border] = ImColor(palette::kBorder);
    c[ImGuiCol_Text] = ImColor(palette::kText);
    c[ImGuiCol_TextDisabled] = ImColor(palette::kTextFaint);
    c[ImGuiCol_FrameBg] = ImColor(palette::kFieldBg);
    c[ImGuiCol_FrameBgHovered] = ImColor(palette::kButton);
    c[ImGuiCol_FrameBgActive] = ImColor(palette::kButtonHover);
    c[ImGuiCol_Button] = ImColor(palette::kButton);
    c[ImGuiCol_ButtonHovered] = ImColor(palette::kButtonHover);
    c[ImGuiCol_ButtonActive] = ImColor(palette::kAccent);
    c[ImGuiCol_Header] = ImColor(palette::kAccent);
    c[ImGuiCol_HeaderHovered] = ImColor(palette::kAccentHover);
    c[ImGuiCol_HeaderActive] = ImColor(palette::kAccent);
    c[ImGuiCol_Separator] = ImColor(palette::kBorder);
    c[ImGuiCol_ScrollbarBg] = ImColor(palette::kPanelBg);
    c[ImGuiCol_ScrollbarGrab] = ImColor(palette::kButton);
    c[ImGuiCol_ScrollbarGrabHovered] = ImColor(palette::kButtonHover);
    c[ImGuiCol_CheckMark] = ImColor(palette::kAccentHover);
    c[ImGuiCol_SliderGrab] = ImColor(palette::kAccent);
    c[ImGuiCol_SliderGrabActive] = ImColor(palette::kAccentHover);
    c[ImGuiCol_TitleBg] = ImColor(palette::kPanelBg);
    c[ImGuiCol_TitleBgActive] = ImColor(palette::kFieldBg);
}

// 待调整窗口尺寸（在帧间处理，避免帧中途换后备缓冲）
float queryDpiScale(HWND hwnd) {
    // 后端助手内部动态加载 shcore，不需要 Windows SDK 头；异常值一律回落到 1.0
    const float s = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
    return (s > 0.01f && s < 8.0f) ? s : 1.0f;
}

// 把窗口按目标尺寸放到主显示器工作区正中（放不下时由 windowSizeForScale 先夹过，这里只负责居中）
void centeredWindowPos(Application& app, int w, int h, int& x, int& y) {
    x = 60;
    y = 40;   // 拿不到工作区信息时的回落
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(app.platform.window, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
        y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2;
    }
}

// 窗口尺寸（物理像素）= 目标画布区 + 界面占用×缩放 + 窗框；超出显示器工作区就夹到工作区内
// （缩放比不变，只是窗口小一点——4K 屏 300% 下必然如此）
void windowSizeForScale(Application& app, float scale, int& w, int& h) {
    const float clientW = kPreviewCanvasW + kStageOverheadW * scale;
    const float clientH = kPreviewCanvasH + kStageOverheadH * scale;
    float frameW = kFrameEstimateW;
    float frameH = kFrameEstimateH;
    RECT wr{}, cr{};
    if (app.platform.window != nullptr && GetWindowRect(app.platform.window, &wr) && GetClientRect(app.platform.window, &cr)) {
        // 窗口已存在：用实测窗框，免得估算偏差把画布挤小或撑大
        frameW = static_cast<float>((wr.right - wr.left) - (cr.right - cr.left));
        frameH = static_cast<float>((wr.bottom - wr.top) - (cr.bottom - cr.top));
    }
    w = static_cast<int>(clientW + frameW + 0.5f);
    h = static_cast<int>(clientH + frameH + 0.5f);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(app.platform.window, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        const int maxW = (mi.rcWork.right - mi.rcWork.left) - 40;
        const int maxH = (mi.rcWork.bottom - mi.rcWork.top) - 40;
        if (maxW > 320 && w > maxW) w = maxW;
        if (maxH > 240 && h > maxH) h = maxH;
    }
}

// 按当前缩放调整窗口大小（保持左上角不动；最大化/最小化时不打扰用户）
void fitWindowToUiScale(Application& app) {
    if (app.platform.window == nullptr || IsZoomed(app.platform.window) || IsIconic(app.platform.window)) return;
    RECT rc{};
    if (!GetWindowRect(app.platform.window, &rc)) return;
    int w = 0, h = 0;
    windowSizeForScale(app, app.theme.scale, w, h);
    SetWindowPos(app.platform.window, nullptr, rc.left, rc.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void applyUiScale(Application& app, float scale) {
    if (!(scale > 0.01f && scale < 8.0f)) scale = 1.0f;
    applyStyle();                       // 颜色 + 本程序显式指定的基准尺寸
    ImGuiStyle& s = ImGui::GetStyle();
    if (!app.theme.baseStyleReady) {
        app.theme.baseStyle = s;                // 首次：存档未缩放的基准（含颜色）
        app.theme.baseStyleReady = true;
    } else {
        s = app.theme.baseStyle;                // 之后每次都从基准出发，而不是在上一轮的缩放结果上再乘
    }
    s.ScaleAllSizes(scale);
    s.FontScaleMain = scale;
    app.theme.scale = scale;
}

// 设定基准缩放（拖动到另一块屏时由 WM_DPICHANGED 调用），保留用户倍数
void setUiScaleBase(Application& app, float base) {
    app.theme.baseScale = (base > 0.01f && base < 8.0f) ? base : 1.0f;
    applyUiScale(app, app.theme.baseScale * app.theme.userScale);
}

// 用户微调：dir > 0 放大、< 0 缩小、0 复位到基准
void nudgeUiScale(Application& app, int dir) {
    if (dir == 0) {
        app.theme.userScale = 1.0f;
    } else {
        app.theme.userScale *= (dir > 0) ? kUiScaleUserStep : (1.0f / kUiScaleUserStep);
        app.theme.userScale = std::min(kUiScaleUserMax, std::max(kUiScaleUserMin, app.theme.userScale));
    }
    applyUiScale(app, app.theme.baseScale * app.theme.userScale);
    app.platform.pendingWindowFit = true;   // 窗口跟着一起缩放（在帧间执行）
}

void reportUiScale(Application& app, WorkspaceState& st) {
    // 字号按图集里的基准字号 × 缩放推算（口径同 --selftest 打印的 effFontPx，便于与自检对拍）
    const ImGuiStyle& sty = ImGui::GetStyle();
    const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    float basePx = sty.FontSizeBase;
    if (!(basePx > 0.0f) && atlas != nullptr && !atlas->Fonts.empty() &&
        atlas->Fonts[0] != nullptr) {
        basePx = atlas->Fonts[0]->LegacySize;
    }
    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "界面缩放 %.0f%%（基准 %.0f%% × 微调 %.2fx）  字号 %.0fpx  Ctrl+0 复位",
                  app.theme.scale * 100.0f, app.theme.baseScale * 100.0f, app.theme.userScale, basePx * app.theme.scale);
    st.logging.status = buf;
    logLine(st, st.logging.status);
}
}
