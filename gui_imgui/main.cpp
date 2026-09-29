// gui_imgui/main.cpp — 探针：ImGui(Win32 + D3D11) 前端，**进程内**调用内核渲染
//
// 设计要点（与 Qt 路线的对比实验）：
//   * 与内核同工具链（zig c++ / MSVC ABI）→ 内核源码直接静态链入，单进程、单个 exe。
//   * 不依赖任何第三方 DLL：文本后端用内核里已编译的 freetype（不用 libSkiaSharp.dll）。
//   * 深色主题取自参考实现 gui.py 的 ttk 配色（clam 主题，#1e1e24 底 + #d4dce8 字）。
//   * 画布直接把内核产出的 RGBA 缓冲上传为 D3D11 纹理，滚轮缩放 / 中键拖动平移。
#include "imgui.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"

#include "asset_index.h"
#include "json_util.h"
#include "pipeline.h"
#include "prefab_tree.h"
#include "render_node.h"
#include "slice_manifest.h"

#include <d3d11.h>
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

// imgui_impl_win32.h 把该声明放在 #if 0 里（避免拖入 <windows.h>），按官方指引在此前置声明
// （必须在全局作用域：放进匿名命名空间会变成局部声明而链接不到实现）
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ---- 参考实现 gui.py 的配色（ttk clam 主题）----
namespace palette {
const ImU32 kWindowBg = IM_COL32(0x1e, 0x1e, 0x24, 0xff);   // 主底色
const ImU32 kPanelBg = IM_COL32(0x1a, 0x1a, 0x22, 0xff);    // 列表/树 底色
const ImU32 kFieldBg = IM_COL32(0x2b, 0x2b, 0x35, 0xff);    // 输入框/表头
const ImU32 kButton = IM_COL32(0x3a, 0x3a, 0x48, 0xff);
const ImU32 kButtonHover = IM_COL32(0x50, 0x50, 0x68, 0xff);
const ImU32 kAccent = IM_COL32(0x2a, 0x64, 0x96, 0xff);     // 强调/选中
const ImU32 kAccentHover = IM_COL32(0x35, 0x80, 0xb8, 0xff);
const ImU32 kText = IM_COL32(0xd4, 0xdc, 0xe8, 0xff);
const ImU32 kTextStrong = IM_COL32(0xe0, 0xe8, 0xf0, 0xff);
const ImU32 kTextDim = IM_COL32(0xa0, 0xb0, 0xc0, 0xff);
const ImU32 kTextFaint = IM_COL32(0x70, 0x88, 0x9c, 0xff);
const ImU32 kBorder = IM_COL32(0x2e, 0x2e, 0x3a, 0xff);
} // namespace palette

namespace {

const char* kDefaultPrefabRoot =
    "G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab";

// ---------------- D3D11 ----------------
ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;

void createRenderTarget() {
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) && back != nullptr) {
        g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}

bool initD3D(HWND hwnd, int w, int h) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = static_cast<UINT>(w);
    sd.BufferDesc.Height = static_cast<UINT>(h);
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL fl{};
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                             nullptr, 0, D3D11_SDK_VERSION, &sd, &g_swap, &g_dev,
                                             &fl, &g_ctx))) {
        return false;
    }
    createRenderTarget();
    return g_rtv != nullptr;
}

void cleanupRenderTarget() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

// ---------------- 应用状态 ----------------
struct AppState {
    std::string prefabRoot = kDefaultPrefabRoot;
    char rootBuf[512];
    char filterBuf[128] = "";
    std::vector<std::string> rels;      // 相对 prefab 根
    int selected = -1;

    // 当前渲染结果
    bool hasImage = false;
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    int imgW = 0, imgH = 0;

    // 画布视图
    float zoom = 1.0f;
    ImVec2 pan{0.0f, 0.0f};
    bool fitPending = false;

    // 节点树
    ordered_json skeleton = ordered_json();

    bool injectLua = false;
    bool noText = false;
    std::string status = "就绪";

    std::vector<std::string> log;
};

void logLine(AppState& st, const std::string& s) {
    st.log.push_back(s);
    if (st.log.size() > 200) st.log.erase(st.log.begin(), st.log.begin() + 50);
}

void releaseTexture(AppState& st) {
    if (st.srv) { st.srv->Release(); st.srv = nullptr; }
    if (st.tex) { st.tex->Release(); st.tex = nullptr; }
    st.hasImage = false;
}

void uploadImage(AppState& st, const pr::Image& image) {
    releaseTexture(st);
    if (image.empty()) return;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(image.width);
    td.Height = static_cast<UINT>(image.height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{};
    sd.pSysMem = image.pixels.data();
    sd.SysMemPitch = static_cast<UINT>(image.width) * 4;
    if (FAILED(g_dev->CreateTexture2D(&td, &sd, &st.tex))) return;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = td.Format;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    if (FAILED(g_dev->CreateShaderResourceView(st.tex, &sv, &st.srv))) {
        releaseTexture(st);
        return;
    }
    st.imgW = image.width;
    st.imgH = image.height;
    st.hasImage = true;
    st.fitPending = true;
}

// ---------------- prefab 列表 ----------------
void refreshList(AppState& st) {
    st.rels.clear();
    st.selected = -1;
    std::error_code ec;
    const std::filesystem::path root(u8path(st.prefabRoot).wstring());
    if (!std::filesystem::is_directory(root, ec)) {
        logLine(st, "[错误] 目录不存在：" + st.prefabRoot);
        return;
    }
    const std::string filter = st.filterBuf;
    int shown = 0;
    for (std::filesystem::recursive_directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file(ec)) continue;
        const std::string p = it->path().u8string();
        if (p.size() < 7 || p.compare(p.size() - 7, 7, ".prefab") != 0) continue;
        std::string rel = std::filesystem::relative(it->path(), root, ec).u8string();
        if (!filter.empty() && rel.find(filter) == std::string::npos) continue;
        st.rels.push_back(rel);
        if (++shown >= 3000) break;
    }
    std::sort(st.rels.begin(), st.rels.end());
    char buf[128];
    std::snprintf(buf, sizeof(buf), "列出 %d 个 prefab", static_cast<int>(st.rels.size()));
    st.status = buf;
    logLine(st, st.status);
}

std::string absPathOf(const AppState& st, int index) {
    if (index < 0 || index >= static_cast<int>(st.rels.size())) return "";
    const std::filesystem::path root(u8path(st.prefabRoot).wstring());
    return (root / u8path(st.rels[index]).wstring()).u8string();
}

// ---------------- 进程内渲染 ----------------
bool renderPrefab(AppState& st, const std::string& abs) {
    if (abs.empty()) return false;
    const ULONGLONG t0 = GetTickCount64();
    pr::PrefabTree tree;
    std::string err;
    if (!pr::loadPrefabTree(u8path(abs), tree, err)) {
        logLine(st, "[错误] " + err);
        return false;
    }
    pr::PipelineOptions po;
    po.canvasW = 1600.0;
    po.canvasH = 900.0;
    po.cocosCanvas = true;                       // 与 render 子命令同口径
    pr::preparePrefabLayout(tree, abs, po);

    const pr::AssetIndex& index = pr::AssetIndex::forPrefab(abs);
    pr::AtlasCache atlas(index);
    pr::RenderOptions ro;
    ro.canvasWidth = 1600;
    ro.canvasHeight = 900;
    ro.scale = 1.0;
    ro.showBackground = false;
    ro.showText = !st.noText;
    ro.sprites = true;
    ro.lua = st.injectLua;
    ro.textRasterBackend = "freetype";           // 零外部依赖（skia 需 libSkiaSharp.dll）
    pr::Image image;
    pr::RenderStats stats;
    if (!pr::renderPreview(tree.root, index, atlas, ro, image, stats, err)) {
        logLine(st, "[错误] 渲染失败：" + err);
        return false;
    }
    uploadImage(st, image);
    st.skeleton = pr::collectSliceSkeleton(tree.root, 900.0, nullptr);

    char buf[256];
    std::snprintf(buf, sizeof(buf), "渲染 %dx%d，%llu ms，缺失精灵帧 %d", image.width, image.height,
                  static_cast<unsigned long long>(GetTickCount64() - t0), stats.missingSpriteFrames);
    st.status = buf;
    logLine(st, st.status);
    return true;
}

// ---------------- 字体 ----------------
void loadCjkFont() {
    ImGuiIO& io = ImGui::GetIO();
    const char* candidates[] = {"C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/simhei.ttf",
                                "C:/Windows/Fonts/simsun.ttc"};
    ImFontConfig cfg;
    cfg.FontNo = 0;
    for (const char* path : candidates) {
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) continue;
        if (io.Fonts->AddFontFromFileTTF(path, 16.0f, &cfg,
                                         io.Fonts->GetGlyphRangesChineseSimplifiedCommon()) != nullptr) {
            return;
        }
    }
    io.Fonts->AddFontDefault();
}

void applyStyle() {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0.0f;
    s.ChildRounding = 0.0f;
    s.FrameRounding = 2.0f;
    s.GrabRounding = 2.0f;
    s.ScrollbarRounding = 2.0f;
    s.WindowBorderSize = 0.0f;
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

// ---------------- 节点树绘制 ----------------
void drawNode(const ordered_json& entry) {
    const std::string name = pr::strOr(pr::member(entry, "name"), "(unnamed)");
    const std::string kind = pr::strOr(pr::member(entry, "kind"), "");
    const std::string type = pr::strOr(pr::member(entry, "type"), "");
    const ordered_json& children = pr::member(entry, "children");
    const bool leaf = !children.is_array() || children.empty();

    char label[512];
    std::snprintf(label, sizeof(label), "%s##%p  %s / %s", name.c_str(),
                  static_cast<const void*>(&entry), kind.c_str(), type.c_str());
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
    if (leaf) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (ImGui::TreeNodeEx(label, flags)) {
        if (!leaf) {
            for (const ordered_json& child : children) drawNode(child);
            ImGui::TreePop();
        }
    }
}

// ---------------- 主界面 ----------------
void drawUi(AppState& st, bool& wantQuit) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("##main", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);

    // 顶部：路径 + 状态
    ImGui::TextColored(ImColor(palette::kTextStrong), "Prefab 路径");
    ImGui::SameLine();
    ImGui::TextColored(ImColor(palette::kTextFaint), "%s", st.status.c_str());
    ImGui::SetNextItemWidth(-160.0f);
    if (ImGui::InputText("##root", st.rootBuf, sizeof(st.rootBuf),
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
        st.prefabRoot = st.rootBuf;
        refreshList(st);
    }
    ImGui::SameLine();
    if (ImGui::Button("刷新列表", ImVec2(140, 0))) refreshList(st);

    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::InputText("##filter", st.filterBuf, sizeof(st.filterBuf),
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
        refreshList(st);
    }
    ImGui::SameLine();
    ImGui::TextColored(ImColor(palette::kTextDim), "过滤（回车应用）");

    const float footerH = 132.0f;
    const float availH = ImGui::GetContentRegionAvail().y - footerH;
    const float leftW = 300.0f;
    const float rightW = 360.0f;

    // 左：prefab 列表
    ImGui::BeginChild("##list", ImVec2(leftW, availH), ImGuiChildFlags_Borders);
    for (int i = 0; i < static_cast<int>(st.rels.size()); i++) {
        const bool sel = (i == st.selected);
        if (ImGui::Selectable(st.rels[i].c_str(), sel)) st.selected = i;
    }
    ImGui::EndChild();

    ImGui::SameLine();

    // 中：画布 + 工具条
    ImGui::BeginChild("##canvascol", ImVec2(ImGui::GetContentRegionAvail().x - rightW, availH),
                      ImGuiChildFlags_Borders);
    if (ImGui::Button("渲染")) {
        const std::string abs = absPathOf(st, st.selected);
        if (abs.empty()) logLine(st, "请先在左侧选择一个 prefab");
        else renderPrefab(st, abs);
    }
    ImGui::SameLine();
    if (ImGui::Button("适配窗口")) st.fitPending = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("##zoom", &st.zoom, 0.05f, 4.0f, "缩放 %.2f");
    ImGui::SameLine();
    ImGui::Checkbox("Lua 动态", &st.injectLua);
    ImGui::SameLine();
    ImGui::Checkbox("不渲染文本", &st.noText);

    ImGui::BeginChild("##canvas", ImVec2(0, 0), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const ImVec2 canvasPos = ImGui::GetCursorScreenPos();
    const ImVec2 canvasSize = ImGui::GetContentRegionAvail();
    if (canvasSize.x > 1.0f && canvasSize.y > 1.0f) {
        ImGui::InvisibleButton("##canvasbtn", canvasSize,
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle |
                                   ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = ImGui::IsItemHovered();
        if (st.fitPending && st.hasImage) {
            const float s = std::min(canvasSize.x / static_cast<float>(st.imgW),
                                     canvasSize.y / static_cast<float>(st.imgH));
            st.zoom = std::max(0.05f, std::min(4.0f, s * 0.98f));
            st.pan = ImVec2(0, 0);
            st.fitPending = false;
        }
        if (hovered && st.hasImage) {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f) {
                // 以鼠标位置为锚点缩放
                const ImVec2 mouse = ImGui::GetIO().MousePos;
                const ImVec2 center(canvasPos.x + canvasSize.x * 0.5f + st.pan.x,
                                    canvasPos.y + canvasSize.y * 0.5f + st.pan.y);
                const float oldZoom = st.zoom;
                st.zoom = std::max(0.05f, std::min(4.0f, st.zoom * (1.0f + wheel * 0.12f)));
                const float k = st.zoom / oldZoom;
                st.pan.x = (st.pan.x + (mouse.x - center.x)) * k - (mouse.x - center.x);
                st.pan.y = (st.pan.y + (mouse.y - center.y)) * k - (mouse.y - center.y);
            }
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) {
                st.pan.x += ImGui::GetIO().MouseDelta.x;
                st.pan.y += ImGui::GetIO().MouseDelta.y;
            }
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y), true);
        // 棋盘底，示意透明区域
        dl->AddRectFilled(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y),
                          IM_COL32(0x14, 0x14, 0x18, 0xff));
        if (st.hasImage && st.srv != nullptr) {
            const float w = st.imgW * st.zoom;
            const float h = st.imgH * st.zoom;
            const ImVec2 p0(canvasPos.x + canvasSize.x * 0.5f + st.pan.x - w * 0.5f,
                            canvasPos.y + canvasSize.y * 0.5f + st.pan.y - h * 0.5f);
            dl->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(st.srv)), p0,
                         ImVec2(p0.x + w, p0.y + h));
        }
        dl->PopClipRect();
    }
    ImGui::EndChild();
    ImGui::EndChild();

    ImGui::SameLine();

    // 右：节点树
    ImGui::BeginChild("##tree", ImVec2(0, availH), ImGuiChildFlags_Borders);
    ImGui::TextColored(ImColor(palette::kTextDim), "节点树（manifest 骨架字段）");
    ImGui::Separator();
    if (st.skeleton.is_object()) {
        drawNode(st.skeleton);
    } else {
        ImGui::TextColored(ImColor(palette::kTextFaint), "（渲染后显示）");
    }
    ImGui::EndChild();

    // 底部：日志
    ImGui::BeginChild("##log", ImVec2(0, 0), ImGuiChildFlags_Borders);
    ImGui::TextColored(ImColor(palette::kTextDim), "日志");
    ImGui::Separator();
    for (const std::string& line : st.log) ImGui::TextWrapped("%s", line.c_str());
    ImGui::EndChild();

    ImGui::End();
    (void)wantQuit;
}

// ---------------- Win32 窗口过程 ----------------
LRESULT WINAPI wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) return true;
    switch (msg) {
        case WM_SIZE: {
            if (g_dev != nullptr && wParam != SIZE_MINIMIZED) {
                cleanupRenderTarget();
                g_swap->ResizeBuffers(0, static_cast<UINT>(LOWORD(lParam)),
                                      static_cast<UINT>(HIWORD(lParam)), DXGI_FORMAT_UNKNOWN, 0);
                createRenderTarget();
            }
            return 0;
        }
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int main(int argc, char** argv) {
    std::string selftestPrefab;
    std::string selftestOut;
    std::string rootOverride;
    std::string autoOpen;
    std::string shotPath;
    int shotFrames = 3;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--selftest" && i + 1 < argc) selftestPrefab = argv[++i];
        else if (a == "--selftest-out" && i + 1 < argc) selftestOut = argv[++i];
        else if (a == "--prefab-root" && i + 1 < argc) rootOverride = argv[++i];
        else if (a == "--open" && i + 1 < argc) autoOpen = argv[++i];
        else if (a == "--shot" && i + 1 < argc) shotPath = argv[++i];
        else if (a == "--shot-frames" && i + 1 < argc) shotFrames = std::atoi(argv[++i]);
    }

    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"prefab_gui_imgui";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Prefab 切片预览（ImGui 探针）",
                                WS_OVERLAPPEDWINDOW, 60, 40, 1500, 950, nullptr, nullptr,
                                wc.hInstance, nullptr);
    if (hwnd == nullptr) return 1;
    if (!initD3D(hwnd, 1500, 950)) return 1;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    applyStyle();
    loadCjkFont();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    AppState st;
    bool runningDummy = false;
    if (!rootOverride.empty()) st.prefabRoot = rootOverride;
    std::snprintf(st.rootBuf, sizeof(st.rootBuf), "%s", st.prefabRoot.c_str());

    if (!selftestPrefab.empty()) {
        // 无界面自检：进程内渲染 + 骨架树，打印结果后退出
        const std::string abs = selftestPrefab;
        const bool ok = renderPrefab(st, abs);
        // collectSliceSkeleton 返回的就是根条目（对应 manifest 的 layers[0]）
        const int kids = static_cast<int>(pr::member(st.skeleton, "children").size());
        std::printf("selftest ok=%d inproc=%d render=%dx%d children=%d\n", ok ? 1 : 0,
                    st.hasImage ? 1 : 0, st.imgW, st.imgH, kids);
        for (const std::string& l : st.log) std::printf("  %s\n", l.c_str());
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        cleanupRenderTarget();
        return ok ? 0 : 1;
    }


    if (!shotPath.empty()) {
        // 自出帧：跑若干帧后把后备缓冲读回并写成 PNG（不依赖外部截屏）
        refreshList(st);
        if (!autoOpen.empty()) {
            for (int i = 0; i < static_cast<int>(st.rels.size()); i++) {
                if (std::filesystem::path(u8path(st.rels[i])).filename().u8string() ==
                    std::filesystem::path(u8path(autoOpen)).filename().u8string()) {
                    st.selected = i;
                    break;
                }
            }
            renderPrefab(st, autoOpen);
        }
        for (int frame = 0; frame < shotFrames; frame++) {
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();
            drawUi(st, runningDummy);
            ImGui::Render();
            const float clear[4] = {0x1e / 255.0f, 0x1e / 255.0f, 0x24 / 255.0f, 1.0f};
            g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
            g_ctx->ClearRenderTargetView(g_rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            g_swap->Present(0, 0);
        }
        ID3D11Texture2D* back = nullptr;
        if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) && back != nullptr) {
            D3D11_TEXTURE2D_DESC bd{};
            back->GetDesc(&bd);
            D3D11_TEXTURE2D_DESC sd2 = bd;
            sd2.Usage = D3D11_USAGE_STAGING;
            sd2.BindFlags = 0;
            sd2.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            sd2.MiscFlags = 0;
            ID3D11Texture2D* staging = nullptr;
            if (SUCCEEDED(g_dev->CreateTexture2D(&sd2, nullptr, &staging)) && staging != nullptr) {
                g_ctx->CopyResource(staging, back);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(g_ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
                    pr::Image img(static_cast<int>(bd.Width), static_cast<int>(bd.Height));
                    for (UINT y = 0; y < bd.Height; y++) {
                        std::memcpy(img.pixels.data() + static_cast<size_t>(y) * bd.Width * 4,
                                    static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                                    static_cast<size_t>(bd.Width) * 4);
                    }
                    g_ctx->Unmap(staging, 0);
                    std::string werr;
                    const bool wrote = pr::writePngRgba(shotPath, img, werr);
                    const ImVec4 wb = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
                    std::printf("shot wrote=%d %ux%u windowBg=(%.3f,%.3f,%.3f,%.3f)", wrote ? 1 : 0,
                                bd.Width, bd.Height, wb.x, wb.y, wb.z, wb.w);
                    std::fflush(stdout);
                }
                staging->Release();
            }
            back->Release();
        }
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        cleanupRenderTarget();
        return 0;
    }
    refreshList(st);
    if (!autoOpen.empty()) {
        // 自动选中（若在列表内）并渲染，便于直接看效果
        const std::filesystem::path want = u8path(autoOpen);
        const std::string wantName = want.filename().u8string();
        for (int i = 0; i < static_cast<int>(st.rels.size()); i++) {
            if (std::filesystem::path(u8path(st.rels[i])).filename().u8string() == wantName) {
                st.selected = i;
                break;
            }
        }
        renderPrefab(st, autoOpen);
    }
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    bool running = true;
    while (running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        drawUi(st, running);
        ImGui::Render();

        const float clear[4] = {0x1e / 255.0f, 0x1e / 255.0f, 0x24 / 255.0f, 1.0f};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
    }

    releaseTexture(st);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanupRenderTarget();
    if (g_swap) g_swap->Release();
    if (g_ctx) g_ctx->Release();
    if (g_dev) g_dev->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}