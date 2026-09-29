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
#include "slice_exporter.h"
#include "slice_manifest.h"

#include <d3d11.h>
#include <shellapi.h>
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <set>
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

    // 命中测试（由骨架 bounds 构建；顺序：优先绘制组件、越晚绘制越靠上、面积小者优先）
    struct HitNode {
        std::vector<int> path;
        std::string name, kind, type;
        float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;
        int order = 0;       // 预序序号：越大越晚绘制
        int priority = 9;    // 0=sprite，1=label/richtext，2=其它
    };
    std::vector<HitNode> hits;
    int selHit = -1;                    // hits 下标
    std::vector<int> selPath;           // 选中节点路径（树/画布同步）
    std::vector<int> hoverCands;        // 当前悬停点候选（自上而下排序）
    int hoverIdx = 0;
    bool autoRender = true;             // 选中即渲染
    // 按节点隐藏 / 强制显示（对应原版的 _hidden_preview_nodes / _forced_visible_preview_nodes）
    std::set<int> hiddenNodes;          // 键 = Node::idx
    std::set<int> forcedVisibleNodes;
    pr::Image lastImage;                // 最近一次渲染结果（保存 PNG 用）

    float leftW = 300.0f;       // 左侧列表宽度（可拖动分隔条调整）
    float rightW = 380.0f;      // 右侧节点树宽度（常驻面板）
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

// ---------------- 命中测试 ----------------
constexpr float kMinZoom = 0.05f;
constexpr float kMaxZoom = 8.0f;

// renderer._node_is_visible：hidden 一票否决；forcedVisible 可覆盖 active=false
bool nodeVisibleWith(const std::set<int>& hidden, const std::set<int>& forced, int idx, bool active) {
    if (!hidden.empty() && hidden.count(idx) > 0) return false;
    if (!active && forced.count(idx) == 0) return false;
    return true;
}

// 递归收集节点包围盒（文档坐标，右/下为含边界）；不可见节点（含其后代）不参与命中
void collectHits(const ordered_json& entry, std::vector<int>& path, int& order,
                 std::vector<AppState::HitNode>& out, const AppState& st, bool parentVisible) {
    const int idx = pr::intOr(pr::member(entry, "itemIndex"), -1);
    const bool active = pr::truthy(pr::member(entry, "active"));
    const bool visible = parentVisible && nodeVisibleWith(st.hiddenNodes, st.forcedVisibleNodes, idx, active);
    if (!visible) return;
    AppState::HitNode h;
    h.path = path;
    h.name = pr::strOr(pr::member(entry, "name"), "");
    h.kind = pr::strOr(pr::member(entry, "kind"), "");
    h.type = pr::strOr(pr::member(entry, "type"), "");
    const ordered_json& b = pr::member(entry, "bounds");
    h.l = static_cast<float>(pr::numOr(pr::member(b, "left"), 0.0));
    h.t = static_cast<float>(pr::numOr(pr::member(b, "top"), 0.0));
    h.r = h.l + static_cast<float>(pr::numOr(pr::member(b, "width"), 0.0));
    h.b = h.t + static_cast<float>(pr::numOr(pr::member(b, "height"), 0.0));
    h.order = order++;
    h.priority = (h.kind == "sprite") ? 0 : ((h.kind == "label" || h.kind == "richtext") ? 1 : 2);
    out.push_back(std::move(h));
    const ordered_json& children = pr::member(entry, "children");
    if (children.is_array()) {
        for (int i = 0; i < static_cast<int>(children.size()); i++) {
            path.push_back(i);
            collectHits(children[i], path, order, out, st, visible);
            path.pop_back();
        }
    }
}

// 自上而下：优先级 → 晚绘制 → 面积小
bool hitLess(const AppState::HitNode& a, const AppState::HitNode& b) {
    if (a.priority != b.priority) return a.priority < b.priority;
    if (a.order != b.order) return a.order > b.order;
    const float areaA = (a.r - a.l) * (a.b - a.t);
    const float areaB = (b.r - b.l) * (b.b - b.t);
    return areaA < areaB;
}

void selectHit(AppState& st, int index) {
    if (index < 0 || index >= static_cast<int>(st.hits.size())) return;
    st.selHit = index;
    st.selPath = st.hits[index].path;
    char buf[256];
    std::snprintf(buf, sizeof(buf), "选中 %s (%s/%s)", st.hits[index].name.c_str(),
                  st.hits[index].kind.c_str(), st.hits[index].type.c_str());
    st.status = buf;
}

void selectByPath(AppState& st, const std::vector<int>& path) {
    for (int i = 0; i < static_cast<int>(st.hits.size()); i++) {
        if (st.hits[i].path == path) { selectHit(st, i); return; }
    }
}

// 取某路径的祖先链（根→自身）上的 (idx, active)
std::vector<std::pair<int, bool>> ancestorChain(const AppState& st, const std::vector<int>& path) {
    std::vector<std::pair<int, bool>> chain;
    const ordered_json* cur = &st.skeleton;
    for (size_t i = 0; i < path.size(); i++) {
        if (i > 0) {
            const ordered_json& kids = pr::member(*cur, "children");
            if (!kids.is_array() || path[i] >= static_cast<int>(kids.size())) break;
            cur = &kids[path[i]];
        }
        chain.emplace_back(pr::intOr(pr::member(*cur, "itemIndex"), -1),
                           pr::truthy(pr::member(*cur, "active")));
    }
    return chain;
}

// 对应 gui.py 的 _toggle_preview_node_visibility：
//   可见 → 隐藏它；不可见 → 沿祖先链清除 hidden，并对 active=false 的祖先登记 forcedVisible
void toggleNodeVisibility(AppState& st, const std::vector<int>& path) {
    const std::vector<std::pair<int, bool>> chain = ancestorChain(st, path);
    if (chain.empty()) return;
    bool visible = true;
    for (const auto& kv : chain) {
        if (!nodeVisibleWith(st.hiddenNodes, st.forcedVisibleNodes, kv.first, kv.second)) {
            visible = false;
            break;
        }
    }
    if (visible) {
        st.hiddenNodes.insert(chain.back().first);
        st.forcedVisibleNodes.erase(chain.back().first);
        char buf[256];
        std::snprintf(buf, sizeof(buf), "已隐藏节点 idx=%d", chain.back().first);
        st.status = buf;
    } else {
        for (const auto& kv : chain) {
            st.hiddenNodes.erase(kv.first);
            if (!kv.second) st.forcedVisibleNodes.insert(kv.first);
        }
        char buf[256];
        std::snprintf(buf, sizeof(buf), "已显示节点 idx=%d", chain.back().first);
        st.status = buf;
    }
}

bool isPrefixPath(const std::vector<int>& prefix, const std::vector<int>& full) {
    if (prefix.size() > full.size()) return false;
    for (size_t i = 0; i < prefix.size(); i++) {
        if (prefix[i] != full[i]) return false;
    }
    return true;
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
    ro.hiddenNodes = st.hiddenNodes;
    ro.forcedVisibleNodes = st.forcedVisibleNodes;
    const std::vector<int> keepSelPath = st.selPath;   // 重渲染后尽量保持选中
    pr::Image image;
    pr::RenderStats stats;
    if (!pr::renderPreview(tree.root, index, atlas, ro, image, stats, err)) {
        logLine(st, "[错误] 渲染失败：" + err);
        return false;
    }
    uploadImage(st, image);
    st.skeleton = pr::collectSliceSkeleton(tree.root, 900.0, nullptr);
    st.lastImage = image;
    st.hits.clear();
    {
        std::vector<int> path{0};
        int order = 0;
        collectHits(st.skeleton, path, order, st.hits, st, true);
    }
    st.selHit = -1;
    st.selPath.clear();
    st.hoverCands.clear();
    st.hoverIdx = 0;
    if (!keepSelPath.empty()) selectByPath(st, keepSelPath);

    char buf[256];
    std::snprintf(buf, sizeof(buf), "渲染 %dx%d，%llu ms，缺失精灵帧 %d", image.width, image.height,
                  static_cast<unsigned long long>(GetTickCount64() - t0), stats.missingSpriteFrames);
    st.status = buf;
    logLine(st, st.status);
    return true;
}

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

// ---------------- 输出（保存 PNG / 导出节点 / 打开目录）----------------
std::string outputDir() {
    wchar_t exePath[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path dir = (n > 0) ? std::filesystem::path(exePath).parent_path()
                                        : std::filesystem::current_path();
    dir /= "out";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir.u8string();
}

void savePng(AppState& st) {
    if (!st.hasImage) { logLine(st, "还没有可保存的渲染结果"); return; }
    std::string name = "preview.png";
    if (st.selected >= 0 && st.selected < static_cast<int>(st.rels.size())) {
        name = std::filesystem::path(u8path(st.rels[st.selected])).stem().u8string() + ".png";
    }
    const std::string path = outputDir() + "/" + name;
    std::string err;
    if (pr::writePngRgba(path, st.lastImage, err)) logLine(st, "已保存 " + path);
    else logLine(st, "保存失败：" + err);
}

// 按选中路径从骨架取回该节点条目
const ordered_json* nodeEntryByPath(const AppState& st, const std::vector<int>& path) {
    const ordered_json* cur = &st.skeleton;
    for (size_t i = 1; i < path.size(); i++) {
        const ordered_json& kids = pr::member(*cur, "children");
        if (!kids.is_array() || path[i] >= static_cast<int>(kids.size())) return cur;
        cur = &kids[path[i]];
    }
    return cur;
}

void exportNodePng(AppState& st) {
    if (st.selected < 0 || st.selected >= static_cast<int>(st.rels.size())) return;
    if (st.selHit < 0 || st.selHit >= static_cast<int>(st.hits.size())) return;
    const ordered_json* entry = nodeEntryByPath(st, st.hits[st.selHit].path);
    const int itemIndex = pr::intOr(pr::member(*entry, "itemIndex"), -1);
    if (itemIndex < 0) { logLine(st, "该节点没有 itemIndex，无法导出"); return; }
    pr::SliceExportOptions opt;
    opt.prefabPath = absPathOf(st, st.selected);
    opt.outputDir = outputDir() + "/node_png";
    const ordered_json res = pr::exportPrefabNodeSlices(opt, std::to_string(itemIndex), "raw");
    if (res.value("ok", false)) {
        logLine(st, "节点 PNG 导出到 " + res.value("output_dir", std::string()) + "（文件数 " +
                        std::to_string(res.value("exported_files", 0)) + "）");
    } else {
        logLine(st, "导出失败：" + res.value("error", std::string()));
    }
}

void openOutputDir() {
    const std::wstring w = u8path(outputDir()).wstring();
    ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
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
void drawNode(AppState& st, const ordered_json& entry, std::vector<int>& path, bool parentVisible,
              std::vector<int>& toggleRequest) {
    const std::string name = pr::strOr(pr::member(entry, "name"), "(unnamed)");
    const std::string kind = pr::strOr(pr::member(entry, "kind"), "");
    const std::string type = pr::strOr(pr::member(entry, "type"), "");
    const ordered_json& children = pr::member(entry, "children");
    const bool leaf = !children.is_array() || children.empty();
    const int idx = pr::intOr(pr::member(entry, "itemIndex"), -1);
    const bool active = pr::truthy(pr::member(entry, "active"));
    const bool selfVisible = nodeVisibleWith(st.hiddenNodes, st.forcedVisibleNodes, idx, active);
    const bool visible = parentVisible && selfVisible;

    // 稳定 ID 用路径：骨架每帧重建，用对象地址会导致展开状态丢失
    std::string key;
    for (size_t i = 0; i < path.size(); i++) {
        if (i > 0) key += "/";
        key += std::to_string(path[i]);
    }

    if (!leaf && path.size() < st.selPath.size() && isPrefixPath(path, st.selPath)) {
        ImGui::SetNextItemOpen(true, ImGuiCond_Always);   // 展开到选中节点
    }
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
    if (leaf) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (!st.selPath.empty() && path == st.selPath) flags |= ImGuiTreeNodeFlags_Selected;

    ImGui::PushID(key.c_str());
    if (ImGui::SmallButton(visible ? "●" : "○")) toggleRequest = path;   // 可见性开关
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(visible ? "点击隐藏该节点及其子树" : "点击显示该节点");
    ImGui::SameLine();
    if (!visible) ImGui::PushStyleColor(ImGuiCol_Text, palette::kTextFaint);
    const bool open = ImGui::TreeNodeEx("node", flags, "%s  %s / %s", name.c_str(), kind.c_str(),
                                       type.c_str());
    if (!visible) ImGui::PopStyleColor();
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) selectByPath(st, path);
    if (open && !leaf) {
        for (int i = 0; i < static_cast<int>(children.size()); i++) {
            path.push_back(i);
            drawNode(st, children[i], path, visible, toggleRequest);
            path.pop_back();
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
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

    // 左：prefab 列表
    ImGui::BeginChild("##list", ImVec2(st.leftW, availH), ImGuiChildFlags_Borders);
    for (int i = 0; i < static_cast<int>(st.rels.size()); i++) {
        const bool sel = (i == st.selected);
        if (ImGui::Selectable(st.rels[i].c_str(), sel)) {
            st.selected = i;
            st.fitPending = true;
            if (st.autoRender) {
                const std::string abs = absPathOf(st, i);
                if (!abs.empty()) renderPrefab(st, abs);
            }
        }
    }
    ImGui::EndChild();

    splitterBar("##splitL", &st.leftW, 160.0f, 700.0f, availH, +1.0f);

    // 中：画布 + 工具条
    ImGui::BeginChild("##canvascol", ImVec2(ImGui::GetContentRegionAvail().x - st.rightW, availH),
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
    ImGui::SameLine();
    ImGui::Checkbox("选中即渲染", &st.autoRender);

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
        const ImVec2 imgOrg(canvasPos.x + canvasSize.x * 0.5f + st.pan.x - st.imgW * st.zoom * 0.5f,
                            canvasPos.y + canvasSize.y * 0.5f + st.pan.y - st.imgH * st.zoom * 0.5f);
        if (hovered && st.hasImage) {
            const float wheel = ImGui::GetIO().MouseWheel;
            const bool ctrl = ImGui::GetIO().KeyCtrl;
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            if (wheel != 0.0f && ctrl) {
                // Ctrl+滚轮：以光标为锚缩放（与原版一致）
                const ImVec2 center(canvasPos.x + canvasSize.x * 0.5f + st.pan.x,
                                    canvasPos.y + canvasSize.y * 0.5f + st.pan.y);
                const float oldZoom = st.zoom;
                st.zoom = std::max(kMinZoom, std::min(kMaxZoom, st.zoom * std::pow(1.15f, wheel)));
                const float k = st.zoom / oldZoom;
                st.pan.x = (st.pan.x + (mouse.x - center.x)) * k - (mouse.x - center.x);
                st.pan.y = (st.pan.y + (mouse.y - center.y)) * k - (mouse.y - center.y);
            }
            // 命中测试（文档坐标）
            const float dx = (mouse.x - imgOrg.x) / st.zoom;
            const float dy = (mouse.y - imgOrg.y) / st.zoom;
            st.hoverCands.clear();
            for (int i = 0; i < static_cast<int>(st.hits.size()); i++) {
                const AppState::HitNode& n = st.hits[i];
                if (dx >= n.l && dx <= n.r && dy >= n.t && dy <= n.b) st.hoverCands.push_back(i);
            }
            std::stable_sort(st.hoverCands.begin(), st.hoverCands.end(),
                             [&](int a, int b) { return hitLess(st.hits[a], st.hits[b]); });
            if (st.hoverIdx >= static_cast<int>(st.hoverCands.size())) st.hoverIdx = 0;
            if (wheel != 0.0f && !ctrl && st.hoverCands.size() > 1) {
                // 滚轮：在重叠候选间轮换（与原版一致）
                const int n = static_cast<int>(st.hoverCands.size());
                st.hoverIdx = ((st.hoverIdx + (wheel > 0.0f ? 1 : -1)) % n + n) % n;
            }
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f) ||
                ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f)) {
                st.pan.x += ImGui::GetIO().MouseDelta.x;
                st.pan.y += ImGui::GetIO().MouseDelta.y;
            }
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !st.hoverCands.empty()) {
                selectHit(st, st.hoverCands[st.hoverIdx]);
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
            // 悬停/选中高亮（文档坐标 → 屏幕）
            auto outline = [&](const AppState::HitNode& n, ImU32 col, float thick) {
                const ImVec2 a(imgOrg.x + n.l * st.zoom, imgOrg.y + n.t * st.zoom);
                const ImVec2 b(imgOrg.x + n.r * st.zoom, imgOrg.y + n.b * st.zoom);
                dl->AddRect(a, b, col, 0.0f, 0, thick);
            };
            if (!st.hoverCands.empty()) {
                const AppState::HitNode& hn = st.hits[st.hoverCands[st.hoverIdx]];
                outline(hn, IM_COL32(0xb8, 0x6b, 0x23, 0xff), 1.5f);   // 原版“选中关键词”橙
                char hint[512];
                std::snprintf(hint, sizeof(hint), "%s  (%d/%d)", hn.name.c_str(), st.hoverIdx + 1,
                              static_cast<int>(st.hoverCands.size()));
                dl->AddText(ImVec2(canvasPos.x + 8, canvasPos.y + 8),
                            IM_COL32(0xe0, 0xe8, 0xf0, 0xff), hint);
            }
            if (st.selHit >= 0 && st.selHit < static_cast<int>(st.hits.size())) {
                outline(st.hits[st.selHit], IM_COL32(0x35, 0x80, 0xb8, 0xff), 2.0f);  // 强调蓝
            }
        }
        dl->PopClipRect();
    }
    ImGui::EndChild();
    ImGui::EndChild();

    // 右：节点树（常驻面板；拖动右移即加宽）
    splitterBar("##splitR", &st.rightW, 200.0f, 900.0f, availH, -1.0f);
    ImGui::BeginChild("##tree", ImVec2(0, availH), ImGuiChildFlags_Borders);
    ImGui::TextColored(ImColor(palette::kTextDim), "节点树（常驻 · 左侧圆点切换可见性）");
    ImGui::Separator();
    if (st.skeleton.is_object()) {
        std::vector<int> rootPath{0};
        std::vector<int> toggleRequest;
        drawNode(st, st.skeleton, rootPath, true, toggleRequest);
        if (!toggleRequest.empty()) {
            toggleNodeVisibility(st, toggleRequest);
            const std::string abs = absPathOf(st, st.selected);
            if (!abs.empty()) renderPrefab(st, abs);   // 切换可见性后立即重渲染
        }
    } else {
        ImGui::TextColored(ImColor(palette::kTextFaint), "（渲染后显示）");
    }
    ImGui::EndChild();

    // 底部：选中节点信息 + 操作 + 日志
    ImGui::BeginChild("##log", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (st.selHit >= 0 && st.selHit < static_cast<int>(st.hits.size())) {
        const AppState::HitNode& n = st.hits[st.selHit];
        ImGui::TextColored(ImColor(palette::kTextStrong), "选中：%s", n.name.c_str());
        ImGui::SameLine();
        ImGui::TextColored(ImColor(palette::kTextFaint), "%s / %s  [%.1f,%.1f %.1fx%.1f]",
                           n.kind.c_str(), n.type.c_str(), n.l, n.t, n.r - n.l, n.b - n.t);
        ImGui::SameLine();
        if (ImGui::Button("复制名称")) ImGui::SetClipboardText(n.name.c_str());
        ImGui::SameLine();
        if (ImGui::Button("导出节点PNG")) exportNodePng(st);
    } else {
        ImGui::TextColored(ImColor(palette::kTextFaint),
                           "（未选中节点：画布上单击选中；滚轮在重叠候选间轮换）");
    }
    ImGui::SameLine();
    if (ImGui::Button("保存PNG")) savePng(st);
    ImGui::SameLine();
    if (ImGui::Button("打开输出目录")) openOutputDir();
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
    std::vector<int> preHidden;
    int shotFrames = 3;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--selftest" && i + 1 < argc) selftestPrefab = argv[++i];
        else if (a == "--selftest-out" && i + 1 < argc) selftestOut = argv[++i];
        else if (a == "--prefab-root" && i + 1 < argc) rootOverride = argv[++i];
        else if (a == "--open" && i + 1 < argc) autoOpen = argv[++i];
        else if (a == "--shot" && i + 1 < argc) shotPath = argv[++i];
        else if (a == "--shot-frames" && i + 1 < argc) shotFrames = std::atoi(argv[++i]);
        else if (a == "--hide" && i + 1 < argc) preHidden.push_back(std::atoi(argv[++i]));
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
    for (int idx : preHidden) st.hiddenNodes.insert(idx);
    std::snprintf(st.rootBuf, sizeof(st.rootBuf), "%s", st.prefabRoot.c_str());

    if (!selftestPrefab.empty()) {
        // 无界面自检：进程内渲染 + 骨架树，打印结果后退出
        const std::string abs = selftestPrefab;
        const bool ok = renderPrefab(st, abs);
        // collectSliceSkeleton 返回的就是根条目（对应 manifest 的 layers[0]）
        const int kids = static_cast<int>(pr::member(st.skeleton, "children").size());
        // 命中测试核对：文档中心 (800,450) 处的候选（无鼠标也能验证排序与包围盒）
        std::vector<int> cands;
        for (int i = 0; i < static_cast<int>(st.hits.size()); i++) {
            const AppState::HitNode& n = st.hits[i];
            if (800.0f >= n.l && 800.0f <= n.r && 450.0f >= n.t && 450.0f <= n.b) cands.push_back(i);
        }
        std::stable_sort(cands.begin(), cands.end(),
                         [&](int a, int b) { return hitLess(st.hits[a], st.hits[b]); });
        std::printf("hits=%d centerCands=%d top=%s", static_cast<int>(st.hits.size()),
                    static_cast<int>(cands.size()),
                    cands.empty() ? "(none)" : st.hits[cands[0]].name.c_str());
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
            // 出图用：自动选中文档中心的命中节点，便于展示高亮与信息栏
            std::vector<int> cands;
            for (int i = 0; i < static_cast<int>(st.hits.size()); i++) {
                const AppState::HitNode& n = st.hits[i];
                if (800.0f >= n.l && 800.0f <= n.r && 450.0f >= n.t && 450.0f <= n.b) cands.push_back(i);
            }
            std::stable_sort(cands.begin(), cands.end(),
                             [&](int a, int b) { return hitLess(st.hits[a], st.hits[b]); });
            if (!cands.empty()) selectHit(st, cands[0]);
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