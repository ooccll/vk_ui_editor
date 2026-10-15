// gui_imgui/main.cpp — 探针：ImGui(Win32 + D3D11) 前端，**进程内**调用内核渲染
//
// 设计要点（与 Qt 路线的对比实验）：
//   * 与内核同工具链（zig c++ / MSVC ABI）→ 内核源码直接静态链入，单进程、单个 exe。
//   * 不依赖任何第三方 DLL：文本后端用内核里已编译的 freetype（不用 libSkiaSharp.dll）。
//   * 深色主题取自参考实现 gui.py 的 ttk 配色（clam 主题，#1e1e24 底 + #d4dce8 字）。
//   * 画布直接把内核产出的 RGBA 缓冲上传为 D3D11 纹理，滚轮缩放 / 中键拖动平移。
#include "imgui.h"
#include "imgui_internal.h"
#include "inspector.h"
#include "node_clipboard.h"
#include "move_gizmo.h"
#include "reference_scene.h"
#include "ccreator_export.h"
#include "atlas_tools.h"
#include "ai_session.h"
#include "ai_transport.h"
#include "editor_commands.h"
#include "ui_widgets.h"
#include "app_icon_resource.h"
#include "node_drag_cursor.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"

#include "asset_index.h"
#include "cocos_clipboard.h"
#include "dynamic_widgets.h"
#include "animation_clip.h"
#include "gpu_preview.h"
#include "font_names.h"
#include "index_binary.h"
#include "json_util.h"
#include "pipeline.h"
#include "prefab_cli.h"
#include "prefab_tree.h"
#include "prof.h"
#include "render_node.h"
#include "sfx_render.h"
#include "sfx_preview.h"
#include "search_index.h"
#include "sha256.h"
#include "slice_exporter.h"
#include "slice_manifest.h"

#include <d3d11.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <windows.h>
#include <chrono>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <future>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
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
const ImU32 kCheckboxBg = IM_COL32(0x3a, 0x3a, 0x48, 0xff); // 未勾选方框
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
extern HWND g_hwnd;
bool g_gpuPreviewEnabled = true;
IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
bool g_closeRequested = false;
ui::NodeDragCursor g_nodeDragCursor;

// IME 提交候选词的 Enter 可能与 END COMPOSITION 在同一帧到达。
// 在 ImGui 接收消息前跟踪组合状态，并保护释放帧，避免它同时发送 AI 草稿。
bool g_aiImeComposing = false;
bool g_aiImeEnterHeld = false;
ULONGLONG g_aiImeEnterBlockedUntil = 0;
bool aiImeComposing() { return g_aiImeComposing; }
bool aiImeEnterBlocked() {
    return g_aiImeComposing || g_aiImeEnterHeld || GetTickCount64() < g_aiImeEnterBlockedUntil;
}
void aiHandleImeMessage(UINT message, WPARAM key = 0) {
    switch (message) {
    case WM_IME_STARTCOMPOSITION:
        g_aiImeComposing = true;
        break;
    case WM_IME_ENDCOMPOSITION:
        g_aiImeComposing = false;
        g_aiImeEnterBlockedUntil = GetTickCount64() + 150;
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (key == VK_RETURN && aiImeEnterBlocked()) g_aiImeEnterHeld = true;
        break;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (key == VK_RETURN && g_aiImeEnterHeld) {
            g_aiImeEnterHeld = false;
            g_aiImeEnterBlockedUntil = GetTickCount64() + 150;
        }
        break;
    case WM_KILLFOCUS:
        g_aiImeComposing = g_aiImeEnterHeld = false;
        g_aiImeEnterBlockedUntil = 0;
        break;
    }
}

void createRenderTarget() {
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) && back != nullptr) {
        g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}

bool initD3D(HWND hwnd) {
    // 后备缓冲按**客户区**尺寸创建：原先用「请求的窗口尺寸」，它比客户区大一圈窗框
    // （本机实测大 22x56），于是首帧的可视区域与第一张 --shot 出图都比实际客户区大，
    // 一旦窗口尺寸变过（Ctrl+加减、拖分隔条等）才由 WM_SIZE 对齐到客户区。
    // 这里直接取客户区，两种情形就一致了。
    RECT client{};
    GetClientRect(hwnd, &client);
    const UINT clientW = static_cast<UINT>(std::max<LONG>(1, client.right - client.left));
    const UINT clientH = static_cast<UINT>(std::max<LONG>(1, client.bottom - client.top));
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = clientW;
    sd.BufferDesc.Height = clientH;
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
constexpr float kFooterBaseH = 82.0f;      // 默认底部预留（96 DPI）：分隔条 + 约三行日志
// 结果列表行（目录浏览 / 关键词 / 精灵名 / 相似度 共用同一模型，对应 gui.py 的
// _search_results；列表列口径：预制 / 描述——「预制」列只显示文件名，完整相对路径在悬停提示里）
struct ResultRow {
    std::string name;         // 列 Prefab
    std::string scoreText;    // 列 匹配度
    std::string relPath;      // rel_path（排序用；列表里不直接显示）
    std::string fileName;     // 列 预制：rel_path 的文件名部分（**不含** .prefab；右键复制同一值）
    std::string relShow;      // rel_path + " | reasons"（悬停提示用；提示里还会再换行附上 desc）
    std::string reasons;      // 诊断理由（joined）
    std::string desc;         // 列 描述（tab_descs 以 " / " 连接）
    std::string path;         // 绝对路径（选中即加载、渲染）
    double score = 0.0;       // 匹配度（整数打分）
    double scoreFloat = 0.0;  // 排序用：优先 score_float，缺省回落到 score
    int typePriority = 2;     // panel=0 / widget=1 / 其它=2（对应 _result_type_priority）
    bool isSprite = false;    // 精灵名命中（携带 sprite_matches）
    std::vector<ordered_json> spriteMatches;
};

// 动态 Widget 列表行（对应 gui.py 的 _dynamic_widget_tree：左栏结果列表下方）
struct DynamicRow {
    std::string id, name, text, host;   // text = 列表显示名（含同名/条件后缀），host = 宿主列
    std::string path, luaPath;          // 动态控件来源 prefab / 引用它的 lua
    int hostItemIndex = -1;             // 宿主节点 idx（= itemIndex），用于联动选中
    bool conditional = false;           // conditional（决定叠加标签前缀 [Cond]/[Dynamic]）
};

// 动态控件在文档坐标下的包围盒（画布命中/高亮用；对应 snapshot.dynamic_widget_rects）
struct DynGeom {
    std::string id;
    int rowIndex = -1;                  // 对应 dynRows 下标
    float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;
};

// 画布测距使用的文档坐标矩形。top/bottom 与 skeleton.bounds 一样，均以画布左上角为原点。
struct MeasureBounds {
    float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;
};

struct MeasureTarget {
    MeasureBounds control;
    MeasureBounds visual;
    bool hasVisual = false;
    bool dynamic = false;
    int id = -1;
    std::string name;
};

struct MeasureSegment {
    ImVec2 a{};
    ImVec2 b{};
    float value = 0.0f;
};

// 节点在输出像素空间的包围盒（闭区间 [x0,x1]×[y0,y1]）
struct NodeScreenRect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool operator==(const NodeScreenRect& o) const {
        return x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1;
    }
    bool operator!=(const NodeScreenRect& o) const { return !(*this == o); }
};

using inspector::NodeDragPayload;
using inspector::kNodeDragType;
struct NodeMoveRequest {
    NodeDragPayload source;
    int target = -1;
    uint64_t targetToken = 0;
    inspector::NodeMovePlacement placement = inspector::NodeMovePlacement::AsChild;
    std::map<int, uint64_t> nodes;
    int step = 0;
};

struct PrefabGuides {
    bool visible = true;
    std::vector<float> horizontal, vertical;
};

struct AnimationClipEntry {
    std::string ref;
    std::string name;
    std::string error;
    std::string path;
    pr::AnimationClipInfo info;
    ordered_json clip;
    bool available = false;
};

using TempReferenceNode = reference::Node;

struct AppState {
    uint64_t workspaceId = 1;
    uint64_t directoryGeneration = 0;
    float appliedUiScale = 0;
    bool indexExplicit = false;
    bool autoIndex = true;
    bool workspaceReady = false;
    bool restoringResults = false;
    bool pendingTabClose = false;
    bool previewInvalidated = false;
    ordered_json restoreWorkspace;
    std::string executedQuery, similarSource;
    std::string prefabRoot = kDefaultPrefabRoot;
    char searchBuf[256] = "";
    // 界面结构/功能共用单选组，空串 =「不限」；CLI 兼容两个关键词同时指定。
    std::string selStructure;
    std::string selFunction;

    // 结果列表（左栏主体）
    std::vector<ResultRow> results;
    int selResult = -1;
    int keyboardSelectionAnchor = -1; // 最近一次按名称定位到的结果；下一次方向键从此处开始
    std::string resultMode;      // directory / query / sprite / similar
    std::string resultInfo;      // 左栏标题行
    bool directoryView = false;  // false = 平铺结果表，true = 按相对路径显示目录树
    bool directoryExpansionInitialized = false;
    std::set<std::string> expandedDirectories;
    int directoryRevealFrames = 0; // 一次定位请求跨两帧等待展开后的内容高度稳定，隐藏时不消费
    std::string selDirectory;       // 目录视图中键盘定位到的目录路径（正斜杠）
    std::string scrollDirectoryTarget; // 目录视图中待滚动到的目录路径
    bool resultListFocused = false;
    ImGuiID searchInputId = 0;      // 当前帧搜索输入框；列表收起时清零
    int listFocusTarget = 0;        // 1=预制结果列表，2=动态 Widget 列表

    // 搜索索引（schema v9，进程内直连内核 search_index）
    std::string indexPath;
    std::string indexMsg;
    bool indexLoaded = false;
    ordered_json index;
    // 目录浏览用的描述表：rel_path（正斜杠）→ tab_descs 连接串。
    // 目录扫描本身没有描述，靠索引补；与搜索结果共用同一份描述口径。
    bool descByRelBuilt = false;
    std::unordered_map<std::string, std::string> descByRel;
    // descByRel 的键是「索引构建时的根」下的相对路径，可能与当前所选根不同
    // （浏览索引根的子目录、或反过来），查找时按它重算键（见 descKeyFor）。
    std::string descKeyRoot;

    // 已落盘 prefab 的绝对路径；未命名文档保持为空，资源解析另用 documentContextPath。
    std::string currentAbs;
    std::shared_ptr<inspector::EditDocument> editDocument = std::make_shared<inspector::EditDocument>();
    inspector::Inspector inspectorUi;
    uint64_t renderedRevision = 0;
    int selectedNodeId = -1;
    reference::Scene references;
    std::map<std::string, reference::Scene> tempReferencePools;
    std::string tempReferencePath;
    int nextTempReferenceId = -2; // -1 is the no-selection sentinel
    std::deque<std::string> referenceFileChoices; // Scripted file dialog results for GUI tests.
    std::map<int, uint64_t> selectedNodes;
    int selectionAnchor = -1;
    uint64_t selectionAnchorToken = 0;
    int pendingSelectionClick = -1;
    uint64_t pendingSelectionToken = 0;
    bool pendingSelectionCtrl = false, pendingSelectionShift = false, pendingSelectionDouble = false;
    std::map<int, uint64_t> draggedNodes;
    uint64_t nodeDragBatch = 0;
    int nodeSelectionAfterRemoval = -1;
    // 增量重绘基准：上一次成功渲染时各节点的屏幕包围盒（Node::idx → 闭区间像素盒）。
    // 节点几何变化（含 Widget/同级联动位移）通过它与本次布局结果逐一比对得到脏区。
    std::map<int, NodeScreenRect> lastNodeRects;
    bool showInspector = false;
    bool inspectorDocked = false; // 标题开关：右侧并排常驻；关闭时沿用双击切换
    bool inspectorConflictClick = false;
    bool inspectorOpenRequested = false;
    bool focusInspectorPending = false;
    bool nodePanelCollapsed = false;
    bool listPanelCollapsed = false;
    bool aiPanelSelected = false;
    bool focusCanvasPending = false;
    bool restoreInspectorScroll = false;
    float inspectorScrollY = 0;
    bool deferOpen = false;
    bool pendingAction = false;
    bool pendingClose = false;
    bool actionApproved = false;
    bool unsavedPopup = false;
    bool saveRequested = false;
    bool ccreatorRequested = false;
    int historyRequested = 0;  // -1 撤销，+1 重做；在当前帧属性提交后执行。
    NodeMoveRequest nodeMoveRequest;
    std::weak_ptr<inspector::EditDocument> treeStateDocument;
    std::map<uint64_t, bool> treeNodeOpen;
    char nodeSearchBuf[512] = {};
    std::set<int> nodeSearchVisible; // 仅名称命中的节点，保持骨架原始路径。
    ImGuiID nodeSearchInputId = 0;
    bool treeFocused = false;
    bool canvasFocused = false;
    bool inspectorFocused = false;
    bool navigationTextInputBlocked = false;
    bool focusTreePending = false;
    ImGuiID treeKeyOwner = 0;
    ImGuiID canvasKeyOwner = 0;
    std::vector<std::vector<int>> treeVisiblePaths;
    bool treeKeyboardBlocked = false;
    int ensureTreeSelectionVisibleFrames = 0; // 预览选中保留两帧，等待祖先展开后的滚动范围更新。
    // 节点树内联改名：按对象令牌锁定目标，避免树重建或文档切换后误写其他节点。
    std::weak_ptr<inspector::EditDocument> renameDocument;
    int renameNodeId = -1;
    uint64_t renameNodeToken = 0;
    std::string renameOriginal;
    std::string renameBuffer;
    bool renameFocusPending = false;
    bool revealTreeSelection = false, scrollTreeSelection = false;
    uint64_t nodeDragHoverToken = 0;
    double nodeDragHoverStarted = 0;
    bool nodeDragHoverSeen = false, nodeDragCancelledUntilRelease = false;
    std::string pendingOpenPath;
    bool restoreTreeScroll = false;
    float treeScrollY = 0;
    std::map<std::string, ImVec4> testControls;
    std::vector<ordered_json> testEvents;
    float inspectorScrollRequest = -1;
    std::string currentRel;
    std::string currentName;
    std::string pendingRestore;   // 启动时从 gui_state.json 恢复的「上次打开的 prefab」
    std::string statePath;        // gui_state.json 位置覆盖（测试用）
    bool disableState = false;    // 关闭状态读写（测试/出图用；子实例也会带上）
    std::string spawnProbe;       // 测试用：新开子实例时让它把解析结果写入该文件（子侧 --probe-dump）

    // 节点右键菜单（对应 gui.py._show_preview_node_context_menu）
    std::vector<int> ctxPath;      // 菜单目标节点路径
    std::vector<int> ctxRequest;   // 本帧请求打开菜单的节点路径
    bool nodePasteRequest = false;
    int nodePasteParent = -1;
    uint64_t nodePasteParentToken = 0;
    std::weak_ptr<inspector::EditDocument> nodePasteDocument;
    std::set<std::string> nodePasteSelection;
    std::string nodePasteError, nodeClipboardError;
    ULONGLONG nodePasteRefreshAt = 0;

    // 动态 Widget 列表（Lua 动态开启且实际解析到控件时显示；对应 _dynamic_widget_tree）
    std::vector<DynamicRow> dynRows;
    int selDyn = -1;
    std::string dynTitle;
    int dynCtxRequest = -1;   // 本帧请求打开动态控件菜单的行号
    int dynCtxIndex = -1;     // 菜单目标行号
    // 画布上的动态控件命中（对应 gui.py._find_dynamic_widgets_at；晚者优先、按 id 去重）
    std::vector<DynGeom> dynGeom;
    std::vector<int> dynHoverCands;
    int dynHoverIdx = 0;

    // 快捷键：焦点面板（0=无 1=结果列表 2=画布 3=节点树）与结果列表滚动请求
    int focusPanel = 0;
    bool scrollResults = false;
    int ensureResultVisibleFrames = 0; // 方向键仅滚到可见；两帧等待目录展开后的滚动范围稳定
    int ensureResultVisibleIndex = -1; // 延迟打开完成前，不消费旧选中行的滚动请求
    bool scrollResultsToTop = false;   // 搜索/相似搜索结束后把结果列表滚回顶部
    bool restoreResultsScroll = false;
    bool restoreDynamicScroll = false;
    float resultsScrollY = 0.0f;
    float dynamicScrollY = 0.0f;
    // 只在一次选择动作后展开到目标；消费后允许用户手动收起祖先节点。
    std::vector<int> expandTreePath;
    bool expandTreePending = false;
    bool treeSelectedRowSeen = false;     // 树里出现过并选中了当前选中行（测试用）
    float treeScrollX = 0.0f;             // 节点树横向滚动位置/上限（测试用，配合 --shift-wheel）
    float treeScrollMaxX = 0.0f;
    std::string lastHoverName;            // 最后一帧的悬停节点/动态控件名（测试用）
    float lastHoverDocX = 0.0f;           // 最后一帧悬停点的文档坐标（测试用）
    float lastHoverDocY = 0.0f;
    std::string hoverBatch;               // --hover-batch：批量核对默认悬停项
    bool hoverBatchDone = false;


    // 当前渲染结果
    bool hasImage = false;
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    std::unique_ptr<GpuPreview> gpuPreview;
    bool gpuFrame = false;
    bool previewPixelsStale = false;
    std::string gpuFallbackReason;
    double previewCpuMs = 0;
    int imgW = 0, imgH = 0;
    ID3D11Texture2D* inspectorPreviewTex = nullptr;
    ID3D11ShaderResourceView* inspectorPreviewSrv = nullptr;
    uint64_t inspectorPreviewSerial = 0;
    std::map<std::string, ID3D11ShaderResourceView*> inspectorThumbnails;
    uint64_t inspectorThumbnailGeneration = 0;

    // 画布视图
    float zoom = 1.0f;
    ImVec2 pan{0.0f, 0.0f};
    bool fitPending = false;
    ImVec2 lastCanvasSize{0.0f, 0.0f};   // 上一帧画布尺寸；变化时按比例缩放预览

    // 画布标尺与辅助线。坐标以当前图片左上角为原点，单位为图片像素；
    // 辅助线按 prefab 共享；拖动、悬停和标尺显示仍属于当前分页。
    bool showRuler = true;
    std::shared_ptr<PrefabGuides> guides = std::make_shared<PrefabGuides>();
    // 显示选中节点与悬停节点之间的控件/视觉测距（菜单「查看 → 间距」，快捷键 Alt+H；默认关闭，需要时用菜单或 Alt+H 打开）
    bool showSpacing = false;
    bool moveToolEnabled = true;
    bool movePlacementReady = false;
    std::string movePlacementPath;
    pr::PreviewPlacement movePlacement;
    struct MoveDrag {
        std::shared_ptr<inspector::EditDocument> document;
        std::unique_ptr<inspector::EditDocument::HistoryTransaction> transaction;
        gizmo::MovePlan plan;
        bool reference = false;
        ImVec2 startMouse{};
        float zoom = 1;
        int handle = 0; // 1=X，2=Y，3=XY
    };
    std::unique_ptr<MoveDrag> moveDrag;
    ImVec2 moveAnchor{};
    bool moveVisible = false;
    int moveHover = 0;
    std::string moveError;
    int guideDragAxis = 0;              // 1=水平线，2=垂直线
    int guideDragIndex = -1;
    float guideDragPosition = 0.0f;
    int guideHoverAxis = 0;             // 悬停中的线：1=水平线，2=垂直线，0=无
    int guideHoverIndex = -1;

    // 节点树
    ordered_json skeleton = ordered_json();

    // 命中测试（由骨架 bounds 构建；支持小包围盒优先与渲染组件优先）
    struct HitNode {
        std::vector<int> path;
        std::string name, kind, type;
        float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;
        int order = 0;       // 预序序号（= 绘制顺序，越大越晚画）
        int depth = 0;       // 层级深度（对应 _preview_node_depth）
        int itemIndex = -1;  // 节点 idx（末位并列时按 id 字符串比较，同原版）
        float area = 0.0f;   // 面积（越小越优先）
        int priority = 1;    // 3=可渲染组件 2=可交互组件 1=其他（对应 _preview_node_hit_priority）
    };
    std::vector<HitNode> hits;
    int selHit = -1;                    // hits 下标
    std::vector<int> selPath;           // 选中节点路径（树/画布同步）
    std::vector<int> hoverCands;        // 当前悬停点候选（自上而下排序）
    int hoverIdx = 0;
    // 本帧节点树悬停的节点路径（由 drawNodePanel 填充，每帧重建）。与画布悬停互斥：
    // 鼠标在节点树上时画布悬停已被清空，测距叠加据此选择数据源。
    std::vector<int> treeHoverPath;
    // 节点自身精灵/文字非透明像素边界（文档坐标）；没有记录时回退到控件 bounds。
    // **按需填充的缓存**：探测一个节点要跑一次全画布渲染（见 collectNodeVisualBounds），
    // 而每帧只消费选中/悬停这两个节点，故打开 prefab 时不再全量预计算，改由
    // lookupVisualBounds 在真正要用时探测并缓存（含探测失败的空结果，避免反复重试）。
    std::map<int, MeasureBounds> visualBounds;
    // 惰性探测所需的常驻上下文：它们必须比单次 renderPrefab 活得久，否则缓存里的
    // 结果无法在后续帧复用。previewTree 是 move-only 的解析树（Node 在堆上，
    // 树移动后 Node* 地址不变），byIdx 直接给出 idx → Node*。
    std::unique_ptr<pr::PrefabTree> previewTree;
    std::shared_ptr<const pr::AssetIndex> visualProbeIndex;  // 保证 AtlasCache 的 index_ 引用有效
    std::unique_ptr<pr::AtlasCache> visualProbeAtlas;        // 常驻图集缓存：跨次渲染复用已解码贴图
    // 常驻文本栅格后端：跨次渲染复用 FreeType 库与字体句柄，省掉每次重开的开销。
    // 仅在 UI 线程的主预览渲染中使用；后台的检视器预览另建实例，不共享。
    std::unique_ptr<pr::ITextRaster> previewTextRaster;
    // 按节点隐藏 / 强制显示（对应原版的 _hidden_preview_nodes / _forced_visible_preview_nodes）
    std::set<int> hiddenNodes;          // 键 = Node::idx
    std::set<int> forcedVisibleNodes;
    pr::RenderOptions previewRenderOptions;
    pr::Image lastImage;                // 最近一次渲染结果（保存 PNG 用）

    float leftW = 300.0f;       // 左侧列表展开时的宽度，收起时保留
    float rightW = 300.0f;      // 节点树宽度，收起时保留
    float inspectorWidthBase = 360.0f; // 属性栏偏好宽度（96 DPI），窗口夹取不覆盖偏好
    float rightPanelBudget = 0.0f;
    float nodeLayoutW = 0.0f, inspectorLayoutW = 0.0f; // 本帧实际宽度
    bool logVisible = true;
    float logHeightBase = kFooterBaseH; // 用户指定的底部高度（96 DPI），小窗口临时夹取不覆盖偏好
    float logLayoutH = 0.0f;    // 本帧实际底部预留高度（测试报告）
    // 预览渲染开关（对应原版 chk_* 与 _current_render_options）
    bool preferVisibleRenderable = false; // 画布默认优先小包围盒、深层节点
    bool injectLua = false;     // chk_lua（Lua 动态Widget）
    bool noText = false;        // !chk_show_text（显示文字）
    bool showBackground = true; // chk_show_background（显示背景图）；本版默认开（用户要求）
    bool sprites = true;        // chk_sprites（渲染精灵）
    bool dynamicOverlay = true; // !chk_hide_dynamic_border（动态控件填充/边框）
    // 界面上「动态控件填充/边框」已并入「Lua 动态Widget」一个开关（勾选即同时打开两者）。
    // 仍保留独立字段与 CLI 开关：一是 `--lua` / `--no-dynamic-overlay` 的逐字节对拍要用，
    // 二是没有注入 Lua 时 dynamicOverlay 本就是空转（动态控件几何为空）。
    // chk_cocos_canvas（界面标签「根节点坐标生效」）：是否把根节点自身 x/y 计入摆放。
    // 勾选=采用（与 CLI render / Cocos 口径一致）；不勾=根节点坐标视为 (0,0)，内容居中。
    // 注意：要完全等于 Cocos 位置还需同时关掉下面的 centerContentByBounds（GUI 默认开）。
    // 本版默认**不勾**（用户要求）：预览以「按内容包围盒居中」为准，与 CLI render 对拍时显式勾上。
    bool cocosCanvas = false;
    // 仅预览用：按整棵树的内容包围盒居中（默认开）。关掉则回到参考实现的「锚点居中」口径，
    // 便于对照——根锚点不是 (0.5,0.5)、或根节点带 cc.Widget 贴边摆放的 prefab 在关掉后会有一部分
    // 伸出画布被裁。
    bool centerContentByBounds = true;
    // 线框/名称：本版为**画布叠加**（近似），不进入渲染图、不影响保存/导出（见 README 差异段）
    bool showWireframe = false; // chk_wireframe
    bool showNames = false;     // chk_names
    std::string status = "就绪";

    // ---------------- SFX 独立进程预览 ----------------
    // 选中带 cc.SFX 的节点时自动开启预览（每个节点各自的时间轴）；默认不播放、停在 t=0。
    bool sfxEnabled = false;                    // 每帧由「选中节点是否带 SFX」推导
    std::map<int, float> sfxNodeTimes;          // 各 SFX 节点的时间（缺省 0）
    int sfxSelectedId = -1;                     // 当前选中且带 SFX 的节点 idx（renderPrefab 每帧更新）
    int sfxLastSelected = -1;                   // 用于感知「选中节点变化」
    bool sfxPlaying = false;                    // 是否正在播放
    bool sfxLoop = true;                        // 当前 cc.SFX.loop
    bool sfxRequested = false;
    bool sfxRetry = false;
    int sfxOwnerNode = -1;
    std::string sfxOwnerDocument;
    uint64_t sfxGeneration = 0;
    bool sfxWasRequested = false, sfxPreparePending = false, sfxPrepared = false;
    ULONGLONG sfxPrepareAt = 0;
    pr::SfxFrameRequest sfxCandidate;
    double sfxLastRequestMs = 0;
    std::shared_ptr<pr::SfxPreview> sfxService;
    pr::Image sfxFrame;
    std::string sfxRequestKey;
    std::string sfxIdentityKey;
    std::string sfxBackendError;
    std::vector<std::string> sfxBackendWarnings;
    std::vector<double> sfxReferenceBounds;
    std::string sfxBoundsDocument, sfxBoundsRoot, sfxBoundsPath;
    int sfxBoundsNode = -1;
    float sfxPlayAccum = 0.0f;                  // 播放节流累加
    float sfxDuration = 1.0f;                   // 当前选中特效的时长（inspector 滑块上限）
    bool sfxDevForceAll = false;                // --sfx：渲染全部 SFX 节点（截图/脚本用）
    float sfxDevTime = 0.0f;                    // --sfx-time
    std::string sfxRoot;                        // 特效数据根（含 data 目录的客户端根，自动推导）
    std::string sfxRootAbs;                     // 推导时所依据的 prefab 绝对路径（变化时重推导）
    bool sfxRootOverride = false;               // --sfx-root 显式覆盖时置位，跳过自动推导
    std::vector<std::string> sfxWarnings;       // 最近一次渲染收集到的提示
    std::set<std::string> sfxLoggedWarnings;    // 已写进日志的提示（去重）
    std::string sfxForcedAbs;                   // 已收集「强制显示 SFX 节点」的文档
    std::set<int> sfxForcedNodes;               // 带 cc.SFX 的节点 idx（按文档缓存，--sfx 全量用）

    // ---------------- AnimationClip 列表播放 ----------------
    std::vector<AnimationClipEntry> animationClips;
    std::string animationClipListKey;
    std::map<int, float> animationNodeTimes;
    int animationNode = -1;
    bool animationPlaying = false;
    std::chrono::steady_clock::time_point animationLastTick = std::chrono::steady_clock::now();
    bool animationEnabled = false;
    std::string animationRef;
    std::string animationPath;
    std::string animationError;
    pr::AnimationClipInfo animationInfo;
    ordered_json animationClip;

    std::vector<std::string> log;
    // 有新日志行时置为要连续请求贴底的帧数（绘制日志时递减；见日志绘制处为什么不止一帧）
    int logScrollToEnd = 0;
    // 日志面板的整块文本（只读多行输入框的缓冲；选中/复制由它提供，见日志绘制处）。
    // 行有变动才重建（logLine 置脏），末尾多留一个 '\0' 作输入框的 null 终止符。
    std::string logText;
    bool logTextDirty = true;
};

struct WorkspaceRequest {
    std::string kind, path;
    uint64_t id = 0;
    std::string root;
};
// 未命名文档的上下文仅用于资源解析，不是保存路径，也不在磁盘创建文件。
std::string documentContextPath(const AppState& st) {
    if (!st.currentAbs.empty()) return st.currentAbs;
    if (!st.editDocument->isUntitled()) return {};
    return (u8path(st.prefabRoot) / ("__untitled_" + st.editDocument->identity() + ".prefab")).u8string();
}
struct PrefabSaveChoice {
    std::string path, error;
    bool overwrite = false;
};
// --edit-script 可注入系统保存对话框的返回值，其余保存逻辑与交互式入口一致。
std::deque<PrefabSaveChoice> g_testPrefabSaveChoices;
struct RecentModifiedPrefab {
    std::string path, root;
};
struct SfxSessionEngine {
    std::shared_ptr<pr::SfxPreview> service;
    std::string error;
    double warmupMs = 0;
};
struct SessionState {
    std::map<std::string, SfxSessionEngine> sfxEngines;
    std::string lastSfxRoot, explicitSfxRoot;
    ULONGLONG firstFrameMs = 0;
    bool sfxBackgroundStarted = false;
    ordered_json sfxTimings = ordered_json::array();
    inspector::ComponentClipboard componentClipboard;
    inspector::NodeClipboard nodeClipboard;
    inspector::InspectorLanguage inspectorLanguage = inspector::InspectorLanguage::English;
    std::vector<std::unique_ptr<AppState>> workspaces;
    std::unique_ptr<AppState> retiredInitial;
    AppState* startup = nullptr;
    std::unordered_map<std::string, std::weak_ptr<inspector::EditDocument>> documents;
    std::map<std::string, std::shared_ptr<PrefabGuides>> prefabGuides;
    std::deque<WorkspaceRequest> requests;
    std::vector<RecentModifiedPrefab> recentModified;
    std::vector<ordered_json> events;
    std::vector<uint64_t> pendingOrder;
    ordered_json restoreState;
    std::string cliIndexPath;
    uint64_t activeId = 1, nextId = 2, approvedCloseId = 0;
    uint64_t selectPendingId = 1;
    uint64_t nextUntitled = 1;
    bool initialized = false, exitRequested = false, forceTabOrder = false;
};
SessionState* g_session = nullptr;
struct ReferenceDropSurface {
    ImVec4 bounds{};
    uint64_t workspace = 0;
    std::weak_ptr<inspector::EditDocument> document;
} g_referenceDropSurface;
struct PendingReferenceDrop {
    uint64_t workspace = 0, rootToken = 0;
    int root = -1;
    // 落点，客户区坐标：与 g_referenceDropSurface.bounds（ImGui 坐标，本身即客户区坐标）同一空间。
    POINT clientPoint{};
    uint64_t receivedMs = 0;    // 入队时刻，用于画布迟迟未就绪时兜底丢弃
    std::weak_ptr<inspector::EditDocument> document;
    std::vector<std::string> paths;
};
std::deque<PendingReferenceDrop> g_referenceDrops;
// 等到这么久画布还没画出来（窗口/布局异常等），就把请求丢掉，免得队首永久阻塞后续拖入。
constexpr uint64_t kReferenceDropSurfaceWaitMs = 2000;


std::string atlasProjectRoot(const AppState& st) {
    auto context = documentContextPath(st);
    if (context.empty()) context = (u8path(st.prefabRoot) / "__atlas_context.prefab").u8string();
    return pr::detectProjectPaths(context).projectRoot;
}

void invalidateResourcePreviews(AppState& fallback, bool keepActivePicker = false) {
    pr::AssetIndex::invalidateAll();
    auto invalidate = [&](AppState& view) {
        if (!keepActivePicker || &view != &fallback) view.inspectorUi.invalidateAssets();
        view.visualProbeAtlas.reset();
        view.visualProbeIndex.reset();
        if (view.gpuPreview) view.gpuPreview->invalidate();
        // External resource updates have no document dirty nodes. Discard the incremental
        // baseline so unchanged geometry cannot leave pixels from the previous texture.
        view.lastImage = pr::Image();
        view.lastNodeRects.clear();
        view.previewInvalidated = true;
    };
    if (g_session && !g_session->workspaces.empty()) {
        for (auto& view : g_session->workspaces) invalidate(*view);
    } else invalidate(fallback);
}

std::string normalizeSfxRoot(const std::string& root) {
    std::error_code ec;
    auto path = std::filesystem::weakly_canonical(u8path(root), ec);
    if (ec) path = std::filesystem::absolute(u8path(root), ec).lexically_normal();
    auto wide = path.wstring();
    if (!wide.empty()) CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
    return std::filesystem::path(wide).u8string();
}
std::string resolveSfxRoot(const AppState& st) {
    if (st.sfxRootOverride && !st.sfxRoot.empty()) return normalizeSfxRoot(st.sfxRoot);
    if (g_session && !g_session->explicitSfxRoot.empty()) return normalizeSfxRoot(g_session->explicitSfxRoot);
    const auto context = documentContextPath(st);
    const auto derived = pr::detectSfxRootFromPrefab(context.empty() ? st.prefabRoot : context);
    if (!derived.empty()) return normalizeSfxRoot(derived);
    if (g_session && !g_session->lastSfxRoot.empty()) return normalizeSfxRoot(g_session->lastSfxRoot);
    return normalizeSfxRoot("G:/HD/sword3-products/client");
}
std::shared_ptr<pr::SfxPreview> sessionSfxEngine(const std::string& root) {
    auto& entry = g_session->sfxEngines[normalizeSfxRoot(root)];
    if (!entry.service) {
        entry.service = std::make_shared<pr::SfxPreview>();
        pr::SfxFrameRequest r; r.clientRoot = normalizeSfxRoot(root); r.operation = "warmup";
        entry.service->request(r);
    }
    return entry.service;
}
void invalidateSfxPreview(AppState& st, bool cancelWork = true) {
    ++st.sfxGeneration;
    if (cancelWork && st.sfxService) st.sfxService->cancel(st.workspaceId, st.sfxGeneration);
    st.sfxFrame = pr::Image(); st.sfxPrepared = false; st.sfxPreparePending = false;
    st.sfxRequestKey.clear();
}

bool selectedSfxReferenceRect(const AppState& st, ImVec4& rect) {
    if (st.sfxPlaying || !st.previewTree || st.sfxReferenceBounds.size() != 4 ||
        st.sfxBoundsNode != st.selectedNodeId || st.sfxBoundsDocument != st.currentAbs ||
        st.sfxBoundsRoot != st.sfxCandidate.clientRoot || st.sfxBoundsPath != st.sfxCandidate.pssPath) return false;
    const auto it = st.previewTree->byIdx.find(st.selectedNodeId);
    if (it == st.previewTree->byIdx.end() || !it->second->getEnabledComponent("cc.SFX")) return false;
    const auto& node = *it->second;
    const double angle = node.worldRotationZ * 3.14159265358979323846 / 180.0;
    const double c = std::cos(angle), s = std::sin(angle);
    double left = INFINITY, top = INFINITY, right = -INFINITY, bottom = -INFINITY;
    for (int i = 0; i < 4; ++i) {
        const double x = st.sfxReferenceBounds[(i & 1) ? 2 : 0] * node.worldScaleX;
        const double y = st.sfxReferenceBounds[(i & 2) ? 3 : 1] * node.worldScaleY;
        const double px = node.worldAnchorX + x*c - y*s;
        const double py = st.imgH - (node.worldAnchorY + x*s + y*c);
        left = std::min(left, px); right = std::max(right, px);
        top = std::min(top, py); bottom = std::max(bottom, py);
    }
    if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) || !std::isfinite(bottom)) return false;
    rect = ImVec4(float(left), float(top), float(right), float(bottom));
    return true;
}

void startBackgroundSfx(AppState& selected) {
    g_session->sfxBackgroundStarted = true;
    sessionSfxEngine(resolveSfxRoot(selected));
    // Restored selection is already stable. Queue its assets immediately after first present,
    // even if no subsequent input/redraw occurs (or the window is minimized).
    if (!selected.inspectorUi.pssPicker().isOpen() && selected.sfxPreparePending && !selected.sfxRequested && selected.sfxSelectedId >= 0 &&
        selected.sfxCandidate.node == selected.sfxSelectedId && !selected.sfxCandidate.pssPath.empty()) {
        selected.sfxService = sessionSfxEngine(selected.sfxCandidate.clientRoot);
        auto request = selected.sfxCandidate; request.operation = "prepare";
        selected.sfxService->request(request);
        selected.sfxPreparePending = false;
    }
    selected.previewInvalidated = true;
}

std::string workspacePathKey(const std::string& path);
std::shared_ptr<inspector::EditDocument> acquireDocument(const std::string& path, std::string& error);
void broadcastDocumentChanges();
bool findPathByItemIndex(const ordered_json& entry, std::vector<int>& path, int want);
bool hasOtherDocumentViews(const AppState& st);
void discardWorkspaceChanges(AppState& st);
void requestWorkspace(const std::string& kind, uint64_t id, const std::string& path = "", const std::string& root = "");
void recordRecentlyModified(const inspector::EditDocument& document);
void loadRecentModified(const ordered_json& config);
ordered_json recentModifiedJson();
void drawRecentModifiedMenu(AppState& st);
void drawWorkspaceTabs(AppState& st);
void initializeWorkspaces(AppState& st);
void prepareWorkspace(AppState& st);
void drawSessionUi(AppState& st, bool& running);
AppState& activeWorkspace(AppState& fallback);
void applyWorkspaceConfig(AppState& st, const ordered_json& config);
ordered_json workspaceStateJson(const AppState& st);
void bindPrefabGuides(AppState& st, const std::string& path);
void finishGuideDrag(AppState& st, bool persist = true);
void loadPrefabGuides(const ordered_json& config);
ordered_json sessionStateJson(const AppState& fallback);
ordered_json workspaceTestReport();
void configureWorkspaceIndex(AppState& st);
void recordUiControl(AppState& st, const std::string& name);
bool aiDocumentBusy(const AppState& st);
void cancelAiTask();
void pollAiTasks();
ordered_json aiPreferences();
void loadAiPreferences(const ordered_json& value);

void finishMoveDrag(AppState& st) { st.moveDrag.reset(); }

void logLine(AppState& st, const std::string& s) {
    st.log.push_back(s);
    if (st.log.size() > 200) st.log.erase(st.log.begin(), st.log.begin() + 50);
    st.logScrollToEnd = 2;   // 连请求两帧贴底（见日志绘制处的说明）
    st.logTextDirty = true;
}

// 把日志行拼成整块文本：行间 '\n'，末尾 '\0'（输入框要求以 null 结尾；buf_size 取 size()）
void buildLogText(AppState& st) {
    std::string t;
    for (size_t i = 0; i < st.log.size(); i++) {
        if (i != 0) t.push_back('\n');
        t += st.log[i];
    }
    t.push_back('\0');
    st.logText.swap(t);
    st.logTextDirty = false;
}

// 只读多行输入框用 std::string 当缓冲时，ImGui 变长会走这个回调扩容（本面板只读，实际用不到）
int logTextResizeCb(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        std::string* s = static_cast<std::string*>(data->UserData);
        s->resize(data->BufSize);
        data->Buf = s->data();
    }
    return 0;
}

void releaseTexture(AppState& st) {
    if (st.srv) { st.srv->Release(); st.srv = nullptr; }
    if (st.tex) { st.tex->Release(); st.tex = nullptr; }
    st.hasImage = false;
    st.gpuFrame = false;
    st.previewPixelsStale = false;
}

bool ensurePreviewPixels(AppState& st) {
    if (!st.previewPixelsStale) return true;
    std::string error;
    if (!st.gpuPreview || !st.gpuPreview->readback(st.lastImage,error)) {
        logLine(st,"[GPU] 读取画面失败："+error); return false;
    }
    st.previewPixelsStale=false;
    return true;
}

void previewPremultipliedBlend(const ImDrawList*, const ImDrawCmd* cmd) {
    auto* renderer=static_cast<GpuPreview*>(cmd->UserCallbackData);
    g_ctx->OMSetBlendState(renderer->presentationBlend(),nullptr,0xffffffff);
}

void uploadImage(AppState& st, const pr::Image& image, const NodeScreenRect* dirty = nullptr) {
    if (image.empty()) { releaseTexture(st); return; }
    // 增量：尺寸未变且已有纹理时，只把脏区写回 GPU，避免重建整张纹理并整幅上传。
    if (dirty != nullptr && st.tex != nullptr && st.hasImage &&
        st.imgW == image.width && st.imgH == image.height) {
        const int x0 = std::max(0, std::min(dirty->x0, image.width));
        const int x1 = std::max(0, std::min(dirty->x1, image.width));
        const int y0 = std::max(0, std::min(dirty->y0, image.height));
        const int y1 = std::max(0, std::min(dirty->y1, image.height));
        if (x1 <= x0 || y1 <= y0) return;
        D3D11_BOX box{};
        box.left = static_cast<UINT>(x0);
        box.top = static_cast<UINT>(y0);
        box.front = 0;
        box.right = static_cast<UINT>(x1);
        box.bottom = static_cast<UINT>(y1);
        box.back = 1;
        const uint8_t* src = image.pixels.data() +
                             (static_cast<size_t>(y0) * image.width + x0) * 4;
        g_ctx->UpdateSubresource(st.tex, 0, &box, src, static_cast<UINT>(image.width) * 4, 0);
        st.fitPending = false;   // 尺寸未变，无需重新适配视图
        return;
    }
    // 尺寸未变且已有纹理时，沿用旧纹理整幅覆盖，避免重复 CreateTexture2D/创建 SRV
    // （画布固定 1600x900，同一会话内连续打开不同文件几乎总能命中）。
    if (st.tex != nullptr && st.hasImage && st.imgW == image.width && st.imgH == image.height) {
        g_ctx->UpdateSubresource(st.tex, 0, nullptr, image.pixels.data(),
                                 static_cast<UINT>(image.width) * 4, 0);
        st.fitPending = true;   // 与全量路径一致：新文档仍需按尺寸适配视图
        return;
    }
    releaseTexture(st);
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

TempReferenceNode* tempReference(AppState& st, int id) {
    auto it = st.references.nodes.find(id);
    return it == st.references.nodes.end() ? nullptr : &it->second;
}
const TempReferenceNode* tempReference(const AppState& st, int id) {
    auto it = st.references.nodes.find(id);
    return it == st.references.nodes.end() ? nullptr : &it->second;
}
bool isTempReference(const AppState& st, int id) { return tempReference(st, id) != nullptr; }
uint64_t nodeSelectionToken(const AppState& st, int id) {
    if (const auto* temp = tempReference(st, id))
        return UINT64_C(0x8000000000000000) ^ static_cast<uint64_t>(-static_cast<int64_t>(temp->id));
    return st.editDocument ? st.editDocument->objectToken(id) : 0;
}
std::string pickReferenceImageFile(HWND owner, const std::string& initial) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    struct FinishCom { HRESULT result; ~FinishCom() { if (SUCCEEDED(result)) CoUninitialize(); } } cleanup{initialized};
    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dialog));
    if (FAILED(hr)) return {};
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                       FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR);
    const COMDLG_FILTERSPEC filters[] = {
        {L"图片文件", L"*.png;*.jpg;*.jpeg;*.tga;*.dds"},
        {L"所有文件", L"*.*"}
    };
    dialog->SetFileTypes(2, filters);
    dialog->SetTitle(L"选择参考图");
    if (!initial.empty()) {
        IShellItem* folder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(u8path(initial).parent_path().c_str(), nullptr,
                                                   IID_PPV_ARGS(&folder)))) {
            dialog->SetFolder(folder); folder->Release();
        }
    }
    std::string result;
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = fs::path(path).u8string(); CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dialog->Release();
    return result;
}

bool createTempReferenceFromFile(AppState& st, int parentId, const std::string& path) {
    if ((!st.editDocument->validObject(parentId) || !isNode(st.editDocument->doc.arr[parentId])) &&
        !isTempReference(st, parentId)) {
        st.status = "创建参考图失败：挂载的目标节点已失效"; logLine(st, st.status); return false;
    }
    if (path.empty()) return false;
    TempReferenceNode node;
    node.id = st.nextTempReferenceId--;
    node.parentId = parentId; node.parentToken = nodeSelectionToken(st, parentId);
    node.path = path;
    node.name = "参考图 · " + u8path(path).filename().u8string();
    std::string error;
    auto decoded = std::make_shared<pr::Image>();
    if (!pr::decodeImage(path, *decoded, error) || decoded->empty()) {
        st.status = "创建参考图失败：" + error; logLine(st, st.status); return false;
    }
    node.image = decoded;
    node.width = float(decoded->width); node.height = float(decoded->height);
    if (!st.previewTree || !st.previewTree->byIdx.count(parentId)) {
        st.status = "创建参考图失败：预览树尚未就绪，请重试"; logLine(st, st.status); return false;
    }
    const auto* parent = st.previewTree->byIdx.at(parentId);
    const double det = parent->linA * parent->linD - parent->linB * parent->linC;
    if (!std::isfinite(det) || std::fabs(det) < 1e-12) {
        st.status = "父节点变换不可逆，无法放置参考图"; logLine(st, st.status); return false;
    }
    const double dx = st.imgW * .5 - parent->worldAnchorX;
    const double dy = st.imgH * .5 - parent->worldAnchorY;
    node.x = float((parent->linD * dx - parent->linC * dy) / det);
    node.y = float((parent->linA * dy - parent->linB * dx) / det);
    st.references.nodes.emplace(node.id, std::move(node));
    st.references.reconcile(*st.editDocument);
    st.treeNodeOpen[node.parentToken] = true; st.revealTreeSelection = true;
    st.selectedNodeId = node.id; st.selectedNodes.clear();
    st.selectedNodes[node.id] = nodeSelectionToken(st, node.id);
    st.selHit = -1; st.selPath.clear(); st.previewInvalidated = true;
    st.status = "已创建临时参考图节点"; logLine(st, st.status + "：" + path);
    return true;
}

bool createTempReference(AppState& st, int parentId) {
    std::string path;
    if (!st.referenceFileChoices.empty()) {
        path = st.referenceFileChoices.front(); st.referenceFileChoices.pop_front();
    } else path = pickReferenceImageFile(g_hwnd, {});

    return createTempReferenceFromFile(st, parentId, path);
}

void removeTempReference(AppState& st, int id) {
    st.references.remove(id);
    if (st.selectedNodeId == id || (st.selectedNodeId < -1 && !isTempReference(st, st.selectedNodeId))) {
        st.selectedNodeId = -1; st.selectedNodes.clear(); st.selHit = -1; st.selPath.clear();
    }
    if (st.gpuPreview) st.gpuPreview->invalidate();
    st.previewInvalidated = true;
}
void switchTempReferenceDocument(AppState& st, const std::string& path) {
    if (st.tempReferencePath == path) return;
    if (!st.tempReferencePath.empty())
        st.tempReferencePools[st.tempReferencePath] = std::move(st.references);
    auto it = st.tempReferencePools.find(path);
    if (it != st.tempReferencePools.end()) {
        st.references = std::move(it->second); st.tempReferencePools.erase(it);
    } else st.references = {};
    st.tempReferencePath = path;
    st.selectedNodeId = -1; st.selectedNodes.clear();
}
bool canStepTempReference(const AppState& st, int id, int direction) {
    return st.references.canStep(*st.editDocument, id, direction);
}
void stepTempReference(AppState& st, int id, int direction) {
    if (st.references.step(*st.editDocument, id, direction)) {
        st.previewInvalidated = true; st.revealTreeSelection = true;
    }
}
bool previewNodeVisible(const AppState& st, int id) {
    if (!st.previewTree || !st.previewTree->byIdx.count(id)) return false;
    for (auto* n=st.previewTree->byIdx.at(id);n;n=n->parent)
        if (st.hiddenNodes.count(n->idx) || (!n->active && !st.forcedVisibleNodes.count(n->idx))) return false;
    return true;
}

// ---------------- 命中测试 ----------------
constexpr float kMinZoom = 0.05f;
constexpr float kMaxZoom = 8.0f;
// 画布区小于此边长时视为「退化尺寸」（窗口被最小化/挤到不可用），不参与预览的等比换算：
// 最小化时客户区为 0，而布局仍会把画布区算成「宽有效、高只剩几像素」（实测 390x4），
// 这种尺寸一旦记进基准，恢复窗口时 390x4 → 1594x1191 的比值约 224 倍，会把 zoom 顶到上限。
constexpr float kMinCanvasSideForZoom = 16.0f;
// 标尺厚度（逻辑像素，再乘 g_uiScale）。刻度数字单独用更小字号绘制（见 kRulerLabelPx），
// 所以这里可以取得比数字行高更窄，把更多空间留给预览图。
constexpr float kRulerThickness = 18.0f;
constexpr float kRulerLabelPx = 12.0f;   // 刻度数字字号（再乘 g_uiScale）；不受界面其他字体影响
constexpr float kRulerLabelSpacingPx = 80.0f;   // 相邻刻度数字的目标屏幕间距（量化到 1/2/5×10ⁿ）

// renderer._node_is_visible：hidden 一票否决；forcedVisible 可覆盖 active=false
bool nodeVisibleWith(const std::set<int>& hidden, const std::set<int>& forced, int idx, bool active) {
    if (!hidden.empty() && hidden.count(idx) > 0) return false;
    if (!active && forced.count(idx) == 0) return false;
    return true;
}

// 命中优先级（定义见下方 hitPriority；此处前置声明供 collectHits 使用）
int hitPriority(const ordered_json& entry);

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
    h.depth = static_cast<int>(path.size()) - 1;
    h.itemIndex = idx;
    h.area = (h.r - h.l) * (h.b - h.t);
    h.priority = hitPriority(entry);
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

// 对应 gui.py._preview_node_hit_priority：粗略优先「有启用的可渲染组件」（3）/「可交互组件」（2）
// 1=其他。注：骨架的 components 含未启用组件，故 Mask/Graphics/Button 等无法判别启用与否——
// 精灵/文本以骨架的 sprite/text 字段为准（这两个字段只在**启用**时才出现）。
int hitPriority(const ordered_json& entry) {
    static const std::set<std::string> kRender = {
        "cc.Sprite", "cc.Label", "cc.RichText", "cc.Mask", "cc.Graphics",
        "cc.ParticleSystem", "cc.ParticleSystem3D", "cc.TiledMap", "cc.VideoPlayer",
        "cc.WebView", "sp.Skeleton", "dragonBones.ArmatureDisplay"};
    static const std::set<std::string> kInteract = {
        "cc.Button", "cc.Toggle", "cc.EditBox", "cc.ScrollView", "cc.Slider",
        "cc.PageView", "cc.Scrollbar", "cc.ProgressBar"};
    bool render = pr::member(entry, "sprite").is_object() || pr::member(entry, "text").is_object();
    bool interact = false;
    for (const ordered_json& c : pr::member(entry, "components")) {
        if (!c.is_string()) continue;
        const std::string t = c.get<std::string>();
        if (kRender.count(t) > 0) render = true;
        if (kInteract.count(t) > 0) interact = true;
    }
    if (render) return 3;
    if (interact) return 2;
    return 1;
}

// 勾选时保留旧的组件优先规则；默认优先小包围盒，再选更深的节点。
bool hitPreferredGreater(const AppState::HitNode& a, const AppState::HitNode& b,
                         bool preferVisibleRenderable) {
    if (preferVisibleRenderable) {
        if (a.priority != b.priority) return a.priority > b.priority;
        if (a.order != b.order) return a.order > b.order;
    }
    if (a.area != b.area) return a.area < b.area;
    if (a.depth != b.depth) return a.depth > b.depth;
    if (a.order != b.order) return a.order > b.order;
    return std::to_string(a.itemIndex) > std::to_string(b.itemIndex);
}

void singleNodeSelection(AppState& st, int id) {
    st.selectedNodeId = id;
    st.selectedNodes.clear();
    const auto token = nodeSelectionToken(st, id);
    if (token) st.selectedNodes[id] = token;
    st.selectionAnchor = id; st.selectionAnchorToken = token;
    st.pendingSelectionClick = -1;
}
void repairNodeSelection(AppState& st) {
    for (auto it = st.selectedNodes.begin(); it != st.selectedNodes.end();) {
        const bool valid = isTempReference(st, it->first)
            ? nodeSelectionToken(st, it->first) == it->second
            : (it->second && st.editDocument->validObject(it->first) &&
               st.editDocument->objectToken(it->first) == it->second &&
               isNode(st.editDocument->doc.arr[it->first]));
        if (!valid) it = st.selectedNodes.erase(it);
        else ++it;
    }
    if (!st.selectedNodes.empty() && !st.selectedNodes.count(st.selectedNodeId))
        st.selectedNodeId = st.selectedNodes.begin()->first;
    if (st.selectedNodes.empty()) {
        if (isTempReference(st, st.selectedNodeId) ||
            (st.editDocument->validObject(st.selectedNodeId) && isNode(st.editDocument->doc.arr[st.selectedNodeId])))
            st.selectedNodes[st.selectedNodeId] = nodeSelectionToken(st, st.selectedNodeId);
        else st.selectedNodeId = -1;
    }
    if (!st.selectionAnchorToken || nodeSelectionToken(st, st.selectionAnchor) != st.selectionAnchorToken) {
        st.selectionAnchor = st.selectedNodeId;
        st.selectionAnchorToken = nodeSelectionToken(st, st.selectionAnchor);
    }
}
std::vector<int> selectedNodeIds(const AppState& st, int fallback) {
    std::vector<int> ids;
    if (st.selectedNodes.count(fallback)) {
        for (const auto& entry : st.selectedNodes)
            ids.push_back(nodeSelectionToken(st, entry.first) == entry.second ? entry.first : -1);
    } else if (fallback >= 0 || isTempReference(st, fallback)) ids.push_back(fallback);
    return ids;
}
void selectHit(AppState& st, int index, bool revealTree = true, bool commitEdits = true) {
    if (index < 0 || index >= static_cast<int>(st.hits.size())) return;
    if (commitEdits && st.selectedNodeId != st.hits[index].itemIndex) st.inspectorUi.commitAll(*st.editDocument);
    st.ensureTreeSelectionVisibleFrames = 0;
    st.selHit = index;
    st.selPath = st.hits[index].path;
    singleNodeSelection(st, st.hits[index].itemIndex);
    if (revealTree) {
        st.expandTreePath = st.selPath;
        st.expandTreePending = true;
    }
    char buf[256];
    std::snprintf(buf, sizeof(buf), "选中 %s (%s/%s)", st.hits[index].name.c_str(),
                  st.hits[index].kind.c_str(), st.hits[index].type.c_str());
    st.status = buf;
}

void selectByPath(AppState& st, const std::vector<int>& path, bool revealTree = true, bool commitEdits = true) {
    for (int i = 0; i < static_cast<int>(st.hits.size()); i++) {
        if (st.hits[i].path == path) { selectHit(st, i, revealTree, commitEdits); return; }
    }
    const auto chain = [&]() {
        const ordered_json* item = &st.skeleton;
        for (size_t i = 1; i < path.size(); ++i) {
            if (!item->contains("children") || !(*item)["children"].is_array() || path[i] < 0 || path[i] >= int((*item)["children"].size()))
                return static_cast<const ordered_json*>(nullptr);
            item = &(*item)["children"][path[i]];
        }
        return item;
    }();
    if (chain && chain->is_object()) {
        const int nextNode = chain->value("itemIndex", -1);
        if (commitEdits && st.selectedNodeId != nextNode) st.inspectorUi.commitAll(*st.editDocument);
        st.ensureTreeSelectionVisibleFrames = 0;
        st.selPath = path; st.selHit = -1;
        singleNodeSelection(st, nextNode);
        if (revealTree) {
            st.expandTreePath = path;
            st.expandTreePending = true;
        }
    }
}

void selectPrimaryNode(AppState& st, int id, bool reveal = false) {
    const auto selection = st.selectedNodes;
    const int anchor = st.selectionAnchor;
    const auto anchorToken = st.selectionAnchorToken;
    std::vector<int> path{0};
    if (findPathByItemIndex(st.skeleton, path, id)) selectByPath(st, path, reveal);
    else {
        if (st.selectedNodeId != id) st.inspectorUi.commitAll(*st.editDocument);
        st.selectedNodeId = id; st.selPath.clear(); st.selHit = -1;
    }
    st.selectedNodes = selection;
    st.selectionAnchor = anchor; st.selectionAnchorToken = anchorToken;
}
void collectTreeSelectionPaths(AppState& st, const ordered_json& entry, std::vector<int>& path);
void treeSelectNode(AppState& st, int id, bool ctrl, bool shift) {
    // 独立遍历完整展开树，不能使用绘制到当前行时尚未收集完的列表。
    auto drawn = std::move(st.treeVisiblePaths);
    st.treeVisiblePaths.clear();
    std::vector<int> path{0};
    collectTreeSelectionPaths(st, st.skeleton, path);
    const auto rows = std::move(st.treeVisiblePaths);
    st.treeVisiblePaths = std::move(drawn);
    std::vector<int> visible;
    for (const auto& row : rows) {
        const ordered_json* item = &st.skeleton;
        for (size_t i = 1; i < row.size(); ++i) item = &(*item)["children"][row[i]];
        visible.push_back(item->value("itemIndex", -1));
    }
    auto anchor = std::find(visible.begin(), visible.end(), st.selectionAnchor);
    auto target = std::find(visible.begin(), visible.end(), id);
    if (shift && anchor != visible.end() && target != visible.end() &&
        nodeSelectionToken(st, st.selectionAnchor) == st.selectionAnchorToken) {
        if (!ctrl) st.selectedNodes.clear();
        for (auto it = std::min(anchor, target); it <= std::max(anchor, target); ++it)
            st.selectedNodes[*it] = nodeSelectionToken(st, *it);
    } else {
        if (!ctrl) st.selectedNodes.clear();
        if (ctrl && !shift && st.selectedNodes.count(id)) st.selectedNodes.erase(id);
        else st.selectedNodes[id] = nodeSelectionToken(st, id);
        st.selectionAnchor = id; st.selectionAnchorToken = nodeSelectionToken(st, id);
    }
    const int primary = st.selectedNodes.count(id) ? id :
        (st.selectedNodes.count(st.selectedNodeId) ? st.selectedNodeId :
            (st.selectedNodes.empty() ? -1 : st.selectedNodes.begin()->first));
    selectPrimaryNode(st, primary);
    st.pendingSelectionClick = -1;
}
// 画布左键点空白：取消选中（节点 + 动态控件，否则会留下「节点已取消、控件还亮着」的半截状态）
void clearSelection(AppState& st) {
    st.ensureTreeSelectionVisibleFrames = 0;
    if (st.selHit < 0 && st.selPath.empty() && st.selDyn < 0) return;   // 本来就没选中
    st.inspectorUi.commitAll(*st.editDocument);
    st.selHit = -1;
    st.selPath.clear();
    singleNodeSelection(st, -1);
    st.selDyn = -1;
    st.status = "已取消选中";
}

// 画布「空白」判定（只给画布交互用，不动 collectHitsAt 的命中规则）：
//   无候选，或候选只有根节点、且根节点自身没有可渲染内容（priority < 3）。
// 根节点的包围盒≈整张设计图，点它肉眼上就是「没点到东西」，所以按空白处理——
// 悬停不画「点击后将被选中」的虚线框，左键改为取消选中。根节点仍可在节点树里点选。
bool isBlankCanvasHit(const AppState& st) {
    if (st.hoverCands.empty()) return true;
    if (st.hoverCands.size() != 1) return false;
    const AppState::HitNode& n = st.hits[st.hoverCands[0]];
    return n.path.size() == 1 && n.path[0] == 0 && n.priority < 3;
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
    for (const auto& entry : chain) if (auto* n = tempReference(st, entry.first)) {
        n->visible = !st.hiddenNodes.count(n->id) && (entry.second || st.forcedVisibleNodes.count(n->id));
        st.hiddenNodes.erase(n->id); st.forcedVisibleNodes.erase(n->id);
    }

}

bool isPrefixPath(const std::vector<int>& prefix, const std::vector<int>& full) {
    if (prefix.size() > full.size()) return false;
    for (size_t i = 0; i < prefix.size(); i++) {
        if (prefix[i] != full[i]) return false;
    }
    return true;
}

// ---------------- 结果列表 ----------------
std::string exeDir() {
    wchar_t buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return "";
    return std::filesystem::path(std::wstring(buf, n)).parent_path().u8string();
}

std::string joinJsonStrings(const ordered_json& arr, const char* sep) {
    if (!arr.is_array()) return "";
    std::string out;
    for (const ordered_json& v : arr) {
        if (!v.is_string()) continue;
        if (!out.empty()) out += sep;
        out += v.get<std::string>();
    }
    return out;
}

// ---------------- 结构/功能关键词过滤（对应 gui.py 的 STRUCTURE/FUNCTION_FILTER_RULES）----------------
struct KeywordOption {
    const char* value;   // 传给查询与规则表的键（原版 (value, label) 的第一项）
    const char* label;   // 界面显示文案
};

// search_index.STRUCTURE_KEYWORD_OPTIONS
const KeywordOption kStructureKeywordOptions[] = {
    {"全屏", "全屏（fullscreen）"},     {"弹窗", "弹窗（popup）"},
    {"左侧", "左侧（left side）"},      {"右侧", "右侧（right side）"},
    {"中部内容", "中部内容（middle content）"}, {"底部导航", "底部导航（bottom nav）"},
    {"页签", "页签（tab）"},            {"列表", "列表（list）"},
    {"表格视图", "表格视图（LuaTableView）"}, {"滚动区", "滚动区（scrollview）"},
    {"蒙版/遮罩", "蒙版/遮罩（mask）"}, {"单选切换", "单选切换（toggle）"},
    {"输入框", "输入框（editbox）"},     {"树状", "树状（tree）"},
    {"进度", "进度（progress）"},        {"滑动条", "滑动条（slider）"},
    {"翻页", "翻页（pageview）"},
};
// search_index.FUNCTION_KEYWORD_OPTIONS
const KeywordOption kFunctionKeywordOptions[] = {
    {"按钮", "按钮（button）"}, {"奖励", "奖励（reward）"}, {"帮助", "帮助（help）"},
    {"货币", "货币（currency）"}, {"头像", "头像（head）"}, {"下载", "下载（download）"},
    {"背包", "背包（bag）"},     {"确认", "确认（confirmation）"},
};

struct FilterRule {
    std::vector<std::string> types, tags, tokens;
};
using FilterRuleTable = std::map<std::string, FilterRule>;

// gui.py.STRUCTURE_FILTER_RULES
const FilterRuleTable& structureFilterRules() {
    static const FilterRuleTable table = {
        {"全屏", {{}, {"fullscreen"}, {}}},
        {"弹窗", {{}, {"popup"}, {}}},
        {"左侧", {{}, {"left_side"}, {}}},
        {"右侧", {{}, {"right_side"}, {}}},
        {"中部内容", {{}, {"middle_content"}, {}}},
        {"底部导航", {{}, {"bottom_nav"}, {}}},
        {"页签", {{}, {"tab"}, {}}},
        {"列表", {{}, {"list"}, {}}},
        {"表格视图", {{}, {"tableview"}, {}}},
        {"滚动区", {{}, {"scrollview"}, {}}},
        {"蒙版/遮罩", {{}, {"mask"}, {}}},
        {"单选切换", {{}, {"toggle"}, {}}},
        {"输入框", {{"editbox"}, {"editbox", "input"}, {}}},
        {"树状", {{}, {"tree"}, {}}},
        {"进度", {{"progressbar"}, {"progress"}, {}}},
        {"滑动条", {{"slider"}, {"slider"}, {}}},
        {"翻页", {{}, {"pageview"}, {}}},
    };
    return table;
}

// gui.py.FUNCTION_FILTER_RULES
const FilterRuleTable& functionFilterRules() {
    static const FilterRuleTable table = {
        {"按钮", {{"button"}, {"button"}, {"btn", "button"}}},
        {"奖励", {{}, {"reward"}, {"reward", "award"}}},
        {"帮助", {{}, {"help"}, {"help", "rule", "statement"}}},
        {"货币", {{}, {"currency"}, {"currency", "coin", "money"}}},
        {"头像", {{}, {"head"}, {"head", "portrait"}}},
        {"下载", {{}, {"download"}, {"download"}}},
        {"背包", {{}, {"bag"}, {"bag"}}},
        {"确认", {{}, {"confirmation"}, {"confirm", "confirmation"}}},
    };
    return table;
}

// 对应 _selected_keyword_filters：返回值不在规则表内时明确报错（选项值都在表内，不应发生）
std::vector<FilterRule> selectedKeywordFilters(const AppState& st, std::string& err) {
    std::vector<FilterRule> rules;
    if (!st.selStructure.empty()) {
        auto it = structureFilterRules().find(st.selStructure);
        if (it == structureFilterRules().end()) { err = "结构关键词不在规则表：" + st.selStructure; return {}; }
        rules.push_back(it->second);
    }
    if (!st.selFunction.empty()) {
        auto it = functionFilterRules().find(st.selFunction);
        if (it == functionFilterRules().end()) { err = "功能关键词不在规则表：" + st.selFunction; return {}; }
        rules.push_back(it->second);
    }
    return rules;
}

// 对应 gui.py._item_matches_keyword_filters（多个规则之间是「与」，规则内 types/tags/tokens 是「或」）
bool itemMatchesKeywordFilters(const ordered_json& item, const std::vector<FilterRule>& filters) {
    if (filters.empty()) return true;
    std::set<std::string> itemTags;
    std::set<std::string> itemTokens;
    for (const ordered_json& t : pr::member(item, "tags")) {
        if (t.is_string()) itemTags.insert(t.get<std::string>());
    }
    for (const ordered_json& t : pr::member(item, "tokens")) {
        if (t.is_string()) itemTokens.insert(t.get<std::string>());
    }
    const std::string itemType = pr::asciiLower(pr::strOr(pr::member(item, "type"), ""));
    std::string uiTextBlob;
    for (const ordered_json& s : pr::member(item, "ui_texts")) {
        if (s.is_string()) uiTextBlob += pr::asciiLower(s.get<std::string>()) + " ";
    }
    for (const FilterRule& rule : filters) {
        bool matched = false;
        for (const std::string& t : rule.types) {
            if (itemType == t) { matched = true; break; }
        }
        if (!matched) {
            for (const std::string& t : rule.tags) {
                if (pr::itemMatchesEffectiveTag(item, t)) { matched = true; break; }
            }
        }
        if (!matched && !rule.tokens.empty()) {
            for (const std::string& t : rule.tokens) {
                if (itemTokens.count(t) > 0) { matched = true; break; }
            }
            if (!matched) {
                for (const std::string& t : rule.tokens) {
                    if (uiTextBlob.find(t) != std::string::npos) { matched = true; break; }
                }
            }
        }
        if (!matched) return false;
    }
    return true;
}

// 对应 _compose_search_query：文本 + 已选关键词值，以空格连接
std::string composeSearchQuery(const AppState& st) {
    std::string q;
    auto add = [&](const std::string& v) {
        if (v.empty()) return;
        if (!q.empty()) q += " ";
        q += v;
    };
    std::string text = st.searchBuf;
    size_t b = text.find_first_not_of(" \t\r\n");
    size_t e = text.find_last_not_of(" \t\r\n");
    text = (b == std::string::npos) ? std::string() : text.substr(b, e - b + 1);
    add(text);
    add(st.selStructure);
    add(st.selFunction);
    return q;
}

// 对应 gui.py._result_type_priority（先看 prefab_kind/type，再看名字前缀）
// 对应 gui.py._result_type_priority：kind 命中 panel/widget，或名字以 panel/widget 开头
int kindTypePriority(const std::string& kindLower, const std::string& nameLower) {
    if (kindLower == "panel" || nameLower.rfind("panel", 0) == 0) return 0;
    if (kindLower.find("widget") != std::string::npos || nameLower.rfind("widget", 0) == 0) return 1;
    return 2;
}

int resultTypePriority(const ordered_json& item) {
    return kindTypePriority(pr::asciiLower(pr::strOr(
                                pr::member(item, "prefab_kind"),
                                pr::strOr(pr::member(item, "type"), ""))),
                            pr::asciiLower(pr::strOr(pr::member(item, "name"), "")));
}

// 结果列表「预制」列只显示文件名（目录名靠悬停提示给）；rel 用 '/' 或 '\' 分隔都能取。
// **去掉 .prefab 扩展名**——列里与右键「复制文件名」用同一个值，口径与 Ctrl+C 一致
// （同参考实现 _copy_selected_result_filename 的 os.path.splitext(...)[0]）。
std::string fileNameOfRel(const std::string& rel) {
    return std::filesystem::path(u8path(rel)).stem().u8string();
}

// 由索引条目构造结果行（对应 gui.py._populate_results 的列口径）
ResultRow makeResultRow(const ordered_json& item) {
    ResultRow r;
    r.name = pr::strOr(pr::member(item, "name"), "(unnamed)");
    r.path = pr::strOr(pr::member(item, "path"), "");
    r.relPath = pr::strOr(pr::member(item, "rel_path"), "");
    r.fileName = fileNameOfRel(r.relPath);
    r.desc = joinJsonStrings(pr::member(item, "tab_descs"), " / ");
    r.reasons = joinJsonStrings(pr::member(item, "reasons"), ", ");
    r.relShow = r.relPath;
    if (!r.reasons.empty()) r.relShow += " | " + r.reasons;   // 同原版：reasons 附在路径列
    if (pr::member(item, "score").is_number()) {
        r.score = pr::numOr(pr::member(item, "score"), 0.0);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(r.score));
        r.scoreText = buf;
    } else {
        r.scoreText = "-";
    }
    // 排序用：优先 score_float（精灵名命中有该字段），否则用 score
    r.scoreFloat = pr::member(item, "score_float").is_number()
                       ? pr::numOr(pr::member(item, "score_float"), r.score)
                       : r.score;
    r.typePriority = resultTypePriority(item);
    const ordered_json& sm = pr::member(item, "sprite_matches");
    if (sm.is_array() && !sm.empty()) {
        r.isSprite = true;
        for (const ordered_json& m : sm) r.spriteMatches.push_back(m);
    }
    return r;
}

// 展示排序：-score_float → 类型优先级 → rel_path（对应 gui.py._prepare_results_for_display）
void sortResultsForDisplay(std::vector<ResultRow>& rows) {
    std::stable_sort(rows.begin(), rows.end(), [](const ResultRow& a, const ResultRow& b) {
        if (a.scoreFloat != b.scoreFloat) return a.scoreFloat > b.scoreFloat;
        if (a.typePriority != b.typePriority) return a.typePriority < b.typePriority;
        return a.relPath < b.relPath;
    });
}

// 目录浏览（原版「仅看指定目录」）：按 prefab 根递归扫描
bool ensureIndex(AppState& st);   // 定义在下方；目录浏览靠它取索引里的描述
std::string resolveIndexPath(const std::string& overridePath);
bool samePrefabPath(const std::string& a, const std::string& b);

// 目录扫描得到的相对路径是 Windows 反斜杠形式，索引里存的是正斜杠，比较前统一
std::string toSlashPath(std::string s) {
    for (char& c : s)
        if (c == '\\') c = '/';
    return s;
}

std::string resultRelativePath(const ResultRow& row) {
    std::string rel = toSlashPath(row.relPath);
    if (rel.empty()) rel = toSlashPath(row.fileName);
    return rel;
}

int currentPrefabResult(const AppState& st) {
    if (st.currentAbs.empty()) return -1;
    for (int i = 0; i < static_cast<int>(st.results.size()); ++i)
        if (samePrefabPath(st.results[i].path, st.currentAbs)) return i;
    return -1;
}

void addResultAncestors(AppState& st, const ResultRow& row) {
    const std::string rel = resultRelativePath(row);
    size_t slash = rel.find('/');
    while (slash != std::string::npos) {
        st.expandedDirectories.insert(rel.substr(0, slash));
        slash = rel.find('/', slash + 1);
    }
}

void initializeDirectoryExpansion(AppState& st) {
    if (st.directoryExpansionInitialized) return;
    st.expandedDirectories.clear();
    st.selResult = currentPrefabResult(st);
    if (st.selResult >= 0) addResultAncestors(st, st.results[st.selResult]);
    st.directoryExpansionInitialized = true;
    st.directoryRevealFrames = 2;
}

void expandResultAncestors(AppState& st, const ResultRow& row) {
    if (!st.directoryView) return;
    initializeDirectoryExpansion(st);
    addResultAncestors(st, row);
}

// 描述表的键是「索引构建时的根」下的相对路径，而目录列表按当前所选根列出；
// 浏览索引根的子目录（或反过来）时两者不同，故按索引自己的根重算一次键。
// 文件不在索引根下（或索引根未知）时退回按所选根算出的相对路径。
std::string descKeyFor(const AppState& st, const std::filesystem::path& absFile) {
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(absFile, ec);
    auto relTo = [&](const std::string& rootU8) -> std::string {
        if (rootU8.empty()) return {};
        const std::filesystem::path root(u8path(rootU8).wstring());
        const std::filesystem::path r = abs.lexically_relative(std::filesystem::absolute(root, ec));
        if (ec || r.empty()) return {};
        return toSlashPath(r.u8string());
    };
    if (!st.descKeyRoot.empty()) {
        const std::string s = relTo(st.descKeyRoot);
        if (!s.empty() && s.rfind("..", 0) != 0) return s;   // 在索引根下：按索引根算键
    }
    const std::string fb = relTo(st.prefabRoot);
    return fb.empty() ? toSlashPath(absFile.filename().u8string()) : fb;
}

// 目录列表的描述来源：PBIX 索引走轻量视图（只读 item 表的 rel_path/tab_descs，不物化整份索引），
// 其余格式（schema v9 JSON）退回完整加载。这样目录刷新不会为了几十 KB 描述去解析整库。
void buildDescByRel(AppState& st) {
    st.descByRelBuilt = true;
    st.descKeyRoot.clear();       // 键的基准根随索引重设，避免沿用上一份索引的根
    if (st.indexPath.empty()) st.indexPath = resolveIndexPath(st.indexPath);
    if (!st.indexPath.empty() && pr::isBinaryIndex(u8path(st.indexPath))) {
        pr::BinaryIndex bi;
        std::string err;
        if (bi.open(u8path(st.indexPath), err)) {
            st.descKeyRoot = bi.prefabRoot();
            for (size_t i = 0; i < bi.itemCount(); i++) {
                const std::string rel = toSlashPath(std::string(bi.relPath(i)));
                if (rel.empty()) continue;
                std::string desc;
                for (std::string_view d : bi.tabDescs(i)) {
                    if (!desc.empty()) desc += " / ";
                    desc.append(d.data(), d.size());
                }
                st.descByRel.emplace(rel, desc);
            }
            return;
        }
        logLine(st, "[警告] 读取 PBIX 索引失败，回退 JSON：" + err);
    }
    if (ensureIndex(st)) {
        st.descKeyRoot = pr::strOr(pr::member(st.index, "prefab_root"), "");
        const ordered_json& items = pr::member(st.index, "items");
        if (items.is_array()) {
            for (const ordered_json& item : items) {
                const std::string rp = toSlashPath(pr::strOr(pr::member(item, "rel_path"), ""));
                if (!rp.empty()) st.descByRel.emplace(rp, joinJsonStrings(pr::member(item, "tab_descs"), " / "));
            }
        }
    }
}

void refreshList(AppState& st) {
    st.ensureResultVisibleFrames = 0;
    st.results.clear();
    st.selResult = -1;
    st.keyboardSelectionAnchor = -1;
    st.selDirectory.clear();
    st.scrollDirectoryTarget.clear();
    st.resultMode = "directory";
    std::error_code ec;
    const std::filesystem::path root(u8path(st.prefabRoot).wstring());
    if (!std::filesystem::is_directory(root, ec)) {
        st.resultInfo = "目录不存在：" + st.prefabRoot;
        logLine(st, "[错误] " + st.resultInfo);
        return;
    }
    // 目录本身不带描述，从索引按 rel_path 建一张描述表补齐（索引可能不存在，那就留空）
    if (!st.descByRelBuilt) buildDescByRel(st);
    for (std::filesystem::recursive_directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file(ec)) continue;
        const std::string p = it->path().u8string();
        if (p.size() < 7 || p.compare(p.size() - 7, 7, ".prefab") != 0) continue;
        std::string rel = std::filesystem::relative(it->path(), root, ec).u8string();
        ResultRow r;
        r.name = std::filesystem::path(u8path(rel)).stem().u8string();
        r.relPath = rel;
        r.fileName = fileNameOfRel(rel);
        r.relShow = rel;
        r.scoreText = "-";
        r.path = it->path().u8string();
        const auto dit = st.descByRel.find(descKeyFor(st, it->path()));
        if (dit != st.descByRel.end()) r.desc = dit->second;
        // 对应 gui.py._collect_directory_prefabs 的排序键 (type_priority, rel_path)：目录扫描没有
        // 索引项，按文件名前缀判 kind——与索引里的 prefab_kind 等价（_detect_prefab_kind 只看
        // basename 前缀）
        r.typePriority = kindTypePriority(std::string(), pr::asciiLower(r.name));
        st.results.push_back(std::move(r));
    }
    std::stable_sort(st.results.begin(), st.results.end(),
                     [](const ResultRow& a, const ResultRow& b) {
                         if (a.typePriority != b.typePriority) return a.typePriority < b.typePriority;
                         // rel_path 统一成正斜杠再比（Python 索引里的 rel_path 用 '/'，Windows 的
                         // '\' 在与其它字符比较时次序会不同）
                         return toSlashPath(a.relPath) < toSlashPath(b.relPath);
                     });
    char buf[160];
    std::snprintf(buf, sizeof(buf), "目录列表：%d 个 prefab", static_cast<int>(st.results.size()));
    st.resultInfo = buf;
    st.status = buf;
    logLine(st, st.resultInfo);
}

// ---------------- 搜索索引 ----------------
// 索引定位：环境变量 PREFAB_SEARCH_INDEX → exe 同级 → 相对本工程的 ../prefab_preview/
// （原版把索引放在工具目录下：tools/prefab_preview/prefab_search_index.json）
std::string resolveIndexPath(const std::string& overridePath) {
    if (!overridePath.empty()) return overridePath;
    const char* env = std::getenv("PREFAB_SEARCH_INDEX");
    if (env != nullptr && env[0] != '\0') return env;
    const std::string dir = exeDir();
    if (dir.empty()) return "";
    const std::filesystem::path base(u8path(dir).wstring());
    // 每个候选目录先找 PBIX（C++ 原生紧凑格式），再退回 schema v9 JSON
    const std::filesystem::path dirs[] = {
        base,
        base / ".." / ".." / ".." / "prefab_preview",
        base / ".." / ".." / "prefab_preview",
        base / ".." / "prefab_preview",
    };
    std::error_code ec;
    for (const std::filesystem::path& d : dirs) {
        const std::filesystem::path candidates[] = {d / "prefab_search_index.pbi",
                                                    d / "prefab_search_index.json"};
        for (const std::filesystem::path& c : candidates) {
            if (std::filesystem::is_regular_file(c, ec)) return c.lexically_normal().u8string();
        }
    }
    return "";
}

bool ensureIndex(AppState& st) {
    if (st.indexLoaded) return true;
    if (st.indexPath.empty()) st.indexPath = resolveIndexPath(st.indexPath);
    if (st.indexPath.empty()) {
        st.indexMsg = "未找到 prefab_search_index.json（可用 --index 或环境变量 PREFAB_SEARCH_INDEX 指定）";
        logLine(st, "[错误] " + st.indexMsg);
        return false;
    }
    std::string err;
    if (!pr::loadSearchIndex(u8path(st.indexPath), st.index, err)) {
        st.indexMsg = "索引加载失败：" + err;
        logLine(st, "[错误] " + st.indexMsg);
        return false;
    }
    st.indexLoaded = true;
    const int total = pr::intOr(pr::member(st.index, "total_prefabs"), 0);
    char buf[256];
    std::snprintf(buf, sizeof(buf), "索引已加载（%d 个 prefab）：%s", total, st.indexPath.c_str());
    st.indexMsg = buf;
    logLine(st, st.indexMsg);
    return true;
}

// ---------------- 检索 ----------------
// 选中结果行：加载并渲染该 prefab（定义见下，这里先声明供结果收尾复用）
void selectResult(AppState& st, int i);

// 结果列表填充完成后的统一收尾：列表滚回顶部并选中第一条。
// 搜索/相似搜索都是「命中即可见」的动作，落到列表中间或停在旧滚动位置会让首条结果看不见。
void focusFirstResult(AppState& st) {
    if (st.restoringResults) return;
    st.scrollResultsToTop = true;
    if (st.results.empty()) return;
    // 选中会加载并渲染，renderPrefab 会把状态行改写成「渲染 WxH，N ms，缺失精灵帧 N」；
    // 这里在选中后把状态行还原成搜索摘要（原交互口径：状态行给的是本次搜索的条数/耗时，
    // 渲染那行仍照常进日志面板）。
    const std::string info = st.resultInfo;
    const std::string status = st.status;
    selectResult(st, 0);
    st.resultInfo = info;
    st.status = status;
}

// 关键词搜索：先按精灵名（对应 search_prefabs_by_sprite_name），命中即用；
// 否则退回文本打分（search_prefabs）。与原版 _search_worker 的分派一致。
// 查询串 = 文本 + 已选结构/功能关键词（_compose_search_query）；
// 关键词过滤只作用于文本/相似两种模式（原版：apply_keyword_filter = 非目录 且 非精灵名搜索）。
void runSearch(AppState& st) {
    st.ensureResultVisibleFrames = 0;
    const std::string query = composeSearchQuery(st);
    if (query.empty()) { logLine(st, "请输入搜索关键词或选择结构/功能关键词"); return; }
    if (!ensureIndex(st)) return;
    st.executedQuery = st.searchBuf;
    const ULONGLONG t0 = GetTickCount64();
    std::vector<ordered_json> sprite = pr::searchPrefabsBySpriteName(st.index, query);
    std::vector<ordered_json> hits;
    if (!sprite.empty()) {
        st.resultMode = "sprite";
        hits = std::move(sprite);
    } else {
        st.resultMode = "query";
        // limit=0：不限条数，命中多少显示多少
        hits = pr::searchPrefabs(st.index, query, 0);
    }
    st.results.clear();
    st.selResult = -1;
    st.keyboardSelectionAnchor = -1;
    st.selDirectory.clear();
    st.scrollDirectoryTarget.clear();
    // 精灵名搜索不套用关键词过滤（同原版）
    std::string ruleErr;
    std::vector<FilterRule> rules;
    if (st.resultMode == "query") {
        rules = selectedKeywordFilters(st, ruleErr);
        if (!ruleErr.empty()) { logLine(st, "[错误] " + ruleErr); return; }
    }
    int filteredOut = 0;
    for (const ordered_json& item : hits) {
        if (!itemMatchesKeywordFilters(item, rules)) { filteredOut++; continue; }
        st.results.push_back(makeResultRow(item));
    }
    sortResultsForDisplay(st.results);
    char buf[320];
    const int shownCount = static_cast<int>(st.results.size());
    const unsigned long long elapsedMs = static_cast<unsigned long long>(GetTickCount64() - t0);
    if (rules.empty()) {
        // 没选结构/功能关键词（或精灵名搜索）时规则为空，必然过滤掉 0 条，提示里就不再占位
        std::snprintf(buf, sizeof(buf), "搜索「%s」：%s %d 条（%llu ms）", query.c_str(),
                      st.resultMode == "sprite" ? "精灵名" : "关键词", shownCount, elapsedMs);
    } else {
        std::snprintf(buf, sizeof(buf), "搜索「%s」：%s %d 条（过滤掉 %d，%llu ms）", query.c_str(),
                      st.resultMode == "sprite" ? "精灵名" : "关键词", shownCount, filteredOut, elapsedMs);
    }
    st.resultInfo = buf;
    st.status = buf;
    logLine(st, st.resultInfo);
    // 摘要先进日志再选中：渲染日志排在搜索结果行之后，日志时序更自然；
    // 状态行由 focusFirstResult 在选中后还原为这条摘要
    focusFirstResult(st);
}

// 相似度搜索：以当前加载的 prefab 为模板（对应 find_similar_prefabs）
void runFindSimilar(AppState& st) {
    st.ensureResultVisibleFrames = 0;
    if (st.currentAbs.empty()) { logLine(st, "请先加载一个 prefab，再查找相似"); return; }
    if (!ensureIndex(st)) return;
    st.similarSource = st.currentAbs;
    const std::string prefabRoot =
        pr::strOr(pr::member(st.index, "prefab_root"), st.prefabRoot);
    const ULONGLONG t0 = GetTickCount64();
    pr::PrefabTree tree;
    std::string err;
    if (!pr::parsePrefabTreeData(st.editDocument->doc.arr, tree, err)) {
        logLine(st, "[错误] " + err);
        return;
    }
    ordered_json target;
    try {
        target = pr::analyzePrefab(tree, u8path(st.currentAbs), u8path(prefabRoot),
                                   pr::canonicalPrefabRoot(u8path(prefabRoot)));
    } catch (const std::exception& e) {
        logLine(st, std::string("[错误] 分析目标 prefab 失败：") + e.what());
        return;
    }
    // limit=0：不限条数，命中多少显示多少
    const std::vector<ordered_json> hits = pr::findSimilarPrefabs(st.index, target, 0);
    st.resultMode = "similar";
    st.results.clear();
    st.selResult = -1;
    st.keyboardSelectionAnchor = -1;
    st.selDirectory.clear();
    st.scrollDirectoryTarget.clear();
    std::string ruleErr;
    const std::vector<FilterRule> rules = selectedKeywordFilters(st, ruleErr);
    if (!ruleErr.empty()) { logLine(st, "[错误] " + ruleErr); return; }
    int filteredOut = 0;
    for (const ordered_json& item : hits) {
        if (!itemMatchesKeywordFilters(item, rules)) { filteredOut++; continue; }   // 相似模式同样套用过滤
        st.results.push_back(makeResultRow(item));
    }
    sortResultsForDisplay(st.results);
    char buf[320];
    const int shownCount = static_cast<int>(st.results.size());
    const unsigned long long elapsedMs = static_cast<unsigned long long>(GetTickCount64() - t0);
    if (rules.empty()) {
        // 同搜索：没选结构/功能关键词时不必显示「过滤掉 0」
        std::snprintf(buf, sizeof(buf), "与「%s」相似：%d 条（%llu ms）", st.currentName.c_str(),
                      shownCount, elapsedMs);
    } else {
        std::snprintf(buf, sizeof(buf), "与「%s」相似：%d 条（过滤掉 %d，%llu ms）", st.currentName.c_str(),
                      shownCount, filteredOut, elapsedMs);
    }
    st.resultInfo = buf;
    st.status = buf;
    logLine(st, st.resultInfo);
    focusFirstResult(st);
}

// ---------------- 动态 Widget 列表 ----------------
// 由 collectDynamicWidgetRecords 的产物构造列表行；口径对应 gui.py
// _dynamic_widget_list_text / _dynamic_widget_host_label（同名加宿主后缀、条件标记）
void buildDynamicRows(AppState& st, const ordered_json& records, const std::string& prefabAbs) {
    const std::string selectedId = samePrefabPath(st.currentAbs, prefabAbs) &&
        st.selDyn >= 0 && st.selDyn < static_cast<int>(st.dynRows.size()) ? st.dynRows[st.selDyn].id : "";
    st.dynRows.clear();
    st.selDyn = -1;
    st.dynTitle.clear();
    if (!records.is_array()) return;
    // 按 id 去重（对应 _dynamic_widget_item_map 的键集合）
    std::vector<const ordered_json*> items;
    std::set<std::string> seen;
    for (const ordered_json& r : records) {
        const std::string id = pr::strOr(pr::member(r, "id"), "");
        if (id.empty() || seen.count(id) > 0) continue;
        seen.insert(id);
        items.push_back(&r);
    }
    if (items.empty()) return;
    std::map<std::string, int> nameCounts;
    for (const ordered_json* it : items) nameCounts[pr::strOr(pr::member(*it, "name"), "")]++;
    for (const ordered_json* it : items) {
        DynamicRow row;
        row.id = pr::strOr(pr::member(*it, "id"), "");
        row.name = pr::strOr(pr::member(*it, "name"), "");
        const std::string hostNodeName = pr::strOr(pr::member(*it, "host_node_name"), "");
        const std::string parentVar = pr::strOr(pr::member(*it, "parent_var"), "");
        row.host = hostNodeName.empty() ? parentVar : hostNodeName;
        row.path = pr::strOr(pr::member(*it, "path"), "");
        row.luaPath = pr::strOr(pr::member(*it, "lua_path"), "");
        const ordered_json& hid = pr::member(*it, "host_node_id");
        row.hostItemIndex = hid.is_string() ? std::atoi(hid.get<std::string>().c_str())
                                            : pr::intOr(hid, -1);
        std::string suffixes;
        auto addSuffix = [&](const std::string& s) {
            if (s.empty()) return;
            if (!suffixes.empty()) suffixes += " / ";
            suffixes += s;
        };
        if (nameCounts[row.name] > 1) addSuffix(row.host.empty() ? row.id : row.host);
        row.conditional = pr::truthy(pr::member(*it, "conditional"));
        if (row.conditional) addSuffix("条件");
        row.text = suffixes.empty() ? row.name : row.name + " (" + suffixes + ")";
        if (!selectedId.empty() && row.id == selectedId) st.selDyn = static_cast<int>(st.dynRows.size());
        st.dynRows.push_back(std::move(row));
    }
    st.dynTitle = std::filesystem::path(u8path(prefabAbs)).filename().u8string() + " 动态加载了：";
}

// 由 collectDynamicWidgetGeometry 构造画布命中矩形（bottom → top，口径同 boundsToManifest）
void buildDynamicGeometry(AppState& st, const ordered_json& geometry, double canvasH) {
    st.dynGeom.clear();
    st.dynHoverCands.clear();
    st.dynHoverIdx = 0;
    if (!geometry.is_array()) return;
    for (const ordered_json& g : geometry) {
        const std::string id = pr::strOr(pr::member(g, "id"), "");
        if (id.empty()) continue;
        int rowIndex = -1;
        for (int i = 0; i < static_cast<int>(st.dynRows.size()); i++) {
            if (st.dynRows[i].id == id) { rowIndex = i; break; }
        }
        if (rowIndex < 0) continue;   // 与列表口径保持一致：不可显示的不参与命中
        const ordered_json& jl = pr::member(g, "left");
        const ordered_json& jb = pr::member(g, "bottom");
        const ordered_json& jw = pr::member(g, "width");
        const ordered_json& jh = pr::member(g, "height");
        if (!jl.is_number() || !jb.is_number() || !jw.is_number() || !jh.is_number()) continue;
        DynGeom dg;
        dg.id = id;
        dg.rowIndex = rowIndex;
        dg.l = static_cast<float>(pr::numOr(jl, 0.0));
        dg.t = static_cast<float>(canvasH - pr::numOr(jb, 0.0) - pr::numOr(jh, 0.0));
        dg.r = dg.l + static_cast<float>(pr::numOr(jw, 0.0));
        dg.b = dg.t + static_cast<float>(pr::numOr(jh, 0.0));
        st.dynGeom.push_back(dg);
    }
}

// ---- 索引重建（后台线程，避免阻塞界面；对应原版「重建索引」）----
// 用 new 泄漏式持有，避免进程退出时静态析构与后台线程竞争
struct RebuildState {
    uint64_t ownerId = 0, generation = 0;
    std::string root, output;
    std::atomic<bool> running{false};
    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
    std::atomic<bool> reloaded{false};   // 索引文件确实被回写了才需要重新加载
    std::mutex m;
    std::string msg;
};
struct IndexRequest { uint64_t ownerId, generation; std::string root, output; };
std::deque<IndexRequest> g_indexRequests;
RebuildState& rebuildState() {
    static RebuildState* s = new RebuildState();
    return *s;
}

void startRebuildIndex(AppState& st) {
    RebuildState& rb = rebuildState();
    configureWorkspaceIndex(st);
    if (rb.running.load() || rb.done.load()) {
        if (rb.root == st.prefabRoot && rb.output == st.indexPath) return;
        for (const auto& request : g_indexRequests)
            if (request.root == st.prefabRoot && request.output == st.indexPath) return;
        g_indexRequests.push_back({st.workspaceId, st.directoryGeneration, st.prefabRoot, st.indexPath});
        logLine(st, "索引重建已排队"); return;
    }
    std::string out = st.indexPath.empty() ? resolveIndexPath("") : st.indexPath;
    if (!st.indexExplicit) out = userDataDir() + "/indexes/" + pr::sha256Hex(workspacePathKey(st.prefabRoot)) + ".pbi";
    if (out.empty()) { logLine(st, "[错误] 无法确定索引输出路径（可用 --index 指定）"); return; }
    // 重建默认写 PBIX（C++ 原生紧凑格式）；若当前指向的是旧的 schema v9 JSON，
    // 换成同目录同名的 .pbi，避免把 33MB 的美化 JSON 再写一遍。
    {
        std::string ext = u8path(out).extension().u8string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".json") out = out.substr(0, out.size() - 5) + ".pbi";
    }
    if (st.indexPath != out) {
        st.indexLoaded = st.descByRelBuilt = false; st.descByRel.clear();
    }
    st.indexPath = out;
    std::string root = st.prefabRoot;
    if (st.indexExplicit) {
        pr::BinaryIndex binary;
        std::string error;
        if (pr::isBinaryIndex(u8path(out)) && binary.open(u8path(out), error)) root = binary.prefabRoot();
        else if (ensureIndex(st)) root = st.index.value("prefab_root", root);
    }
    rb.ownerId = st.workspaceId; rb.generation = st.directoryGeneration;
    rb.root = st.prefabRoot; rb.output = out;
    {
        std::lock_guard<std::mutex> lk(rb.m);
        rb.msg = "正在重建索引：" + root;
    }
    rb.ok.store(false);
    rb.done.store(false);
    rb.running.store(true);
    logLine(st, "开始重建索引（后台）→ " + out);
    std::thread([root, out]() {
        ordered_json built;
        std::string err;
        pr::BuildStats stats;
        // 增量重建：以目标索引上已有的 PBIX 为基线，只重算变化的 prefab；
        // 内容完全没变时不回写文件（此时 rebuiltPaths 为空，轮询方不需要重新加载）
        const bool o = pr::buildSearchIndexIncremental(u8path(root), u8path(out), built, &stats, err);
        RebuildState& r = rebuildState();
        {
            std::lock_guard<std::mutex> lk(r.m);
            if (o) {
                char buf[256];
                if (!stats.wroteIndex) {
                    std::snprintf(buf, sizeof(buf), "索引无需重建（%d 个 prefab 均未变化）",
                                  stats.reused);
                } else {
                    std::snprintf(buf, sizeof(buf),
                                  "重建完成：%d 个 prefab（复用 %d / 重算 %d / 移除 %d，失败 %d）",
                                  pr::intOr(pr::member(built, "total_prefabs"), 0), stats.reused,
                                  stats.analyzed, stats.removed,
                                  pr::intOr(pr::member(built, "failed_count"), 0));
                }
                r.msg = buf;
                r.reloaded = stats.wroteIndex;
            } else {
                r.msg = err;
                r.reloaded = false;
            }
        }
        r.ok.store(o);
        r.done.store(true);
        r.running.store(false);
    }).detach();
}

// 索引重建/重载后，就地把目录列表每行的描述补上。只改行的描述字段、不重建列表
// （refreshList 会清掉 selResult），因此启动时刚恢复并渲染的那条选中不会被取消。
void applyIndexDescsToRows(AppState& st) {
    if (st.resultMode != "directory" || st.results.empty()) return;
    if (!st.descByRelBuilt) buildDescByRel(st);
    for (ResultRow& r : st.results) {
        const std::string key =
            r.path.empty() ? toSlashPath(r.relPath) : descKeyFor(st, u8path(r.path));
        const auto it = st.descByRel.find(key);
        r.desc = (it != st.descByRel.end()) ? it->second : std::string();
    }
}

// 每帧轮询重建结果；完成后重新加载索引
void pollRebuild(AppState& st) {
    RebuildState& rb = rebuildState();
    if (rb.ownerId != st.workspaceId || rb.generation != st.directoryGeneration) return;
    if (!rb.done.exchange(false)) return;
    std::string msg;
    {
        std::lock_guard<std::mutex> lk(rb.m);
        msg = rb.msg;
    }
    if (rb.ok.load()) {
        if (rb.reloaded.load()) {
            st.indexLoaded = false;
            st.descByRelBuilt = false;      // 描述表也要跟着新索引重建
            st.descByRel.clear();
            ensureIndex(st);
            applyIndexDescsToRows(st);      // 目录列表的描述列随之刷新（否则会一直空着）
            invalidateResourcePreviews(st);
            logLine(st, msg + "；索引已重新加载，资源预览已请求更新");
        } else {
            logLine(st, msg);               // 索引没变，不必重新加载
        }
    } else {
        st.indexMsg = "索引重建失败：" + msg;
        logLine(st, "[错误] " + st.indexMsg);
    }
}

// ---------------- 进程内渲染 ----------------
// 后台预热字体显示名的完成数（后台线程写、界面每帧取走并记日志，避免跨线程碰界面状态）
std::atomic<int> g_fontWarmQueried{0};

// 启动预热：把该工程里所有字体的显示名在后台查好并落盘。字体名要起 PowerShell 查（约 220ms/个），
// 落盘缓存只在「该字体首次被用到」时才建立，于是新环境/换工程时每开到一个用新字体的界面都要现等
// 一次。这里在索引就绪后一次性补全，之后任何界面打开都直接命中缓存。
// 每个工程只跑一次；线程持有 indexRef 保证索引在预热期间不被释放。
void warmFontNamesInBackground(const std::shared_ptr<const pr::AssetIndex>& indexRef) {
    if (indexRef == nullptr) return;
    static std::mutex warmMutex;
    static std::set<std::string> warmedProjects;
    const pr::ProjectPaths& paths = indexRef->paths();
    const std::string key = paths.projectRoot + "|" + paths.atlasRoot;
    {
        const std::lock_guard<std::mutex> lock(warmMutex);
        if (!warmedProjects.insert(key).second) return;   // 这个工程已经预热过
    }
    std::vector<std::string> fonts = indexRef->fontFiles();
    if (fonts.empty()) return;
    std::thread([indexRef, fonts = std::move(fonts)] {
        const size_t queried = pr::warmFontDisplayNames(fonts);
        if (queried > 0) g_fontWarmQueried.fetch_add(static_cast<int>(queried));
    }).detach();
}

bool samePrefabPath(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    if (a == b) return true;
    std::error_code ec;
    return std::filesystem::equivalent(u8path(a), u8path(b), ec) && !ec;
}

void releaseInspectorPreview(AppState& st) {
    if (st.inspectorPreviewSrv) { st.inspectorPreviewSrv->Release(); st.inspectorPreviewSrv = nullptr; }
    if (st.inspectorPreviewTex) { st.inspectorPreviewTex->Release(); st.inspectorPreviewTex = nullptr; }
}

void uploadInspectorPreview(AppState& st, const pr::Image& image) {
    releaseInspectorPreview(st);
    if (image.empty()) return;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(image.width); td.Height = static_cast<UINT>(image.height);
    td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{}; sd.pSysMem = image.pixels.data(); sd.SysMemPitch = static_cast<UINT>(image.width) * 4;
    if (FAILED(g_dev->CreateTexture2D(&td, &sd, &st.inspectorPreviewTex))) return;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = td.Format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    if (FAILED(g_dev->CreateShaderResourceView(st.inspectorPreviewTex, &sv, &st.inspectorPreviewSrv)) ) releaseInspectorPreview(st);
}

void syncInspectorPreview(AppState& st) {
    pr::Image pssImage;
    auto& pssPicker = st.inspectorUi.pssPicker();
    if (pssPicker.takeImage(pssImage)) uploadInspectorPreview(st,pssImage);
    if (pssPicker.isOpen()) {
        pssPicker.setTexture(reinterpret_cast<ImTextureID>(st.inspectorPreviewSrv));
        return;
    }
    const auto info = st.inspectorUi.previewInfo();
    if (info.serial != st.inspectorPreviewSerial) {
        pr::Image image;
        uint64_t serial = st.inspectorPreviewSerial;
        if (st.inspectorUi.takePreviewImage(serial, image)) {
            uploadInspectorPreview(st, image);
            st.inspectorPreviewSerial = serial;
        }
    }
    st.inspectorUi.setPreviewTexture(reinterpret_cast<ImTextureID>(st.inspectorPreviewSrv));
    const uint64_t generation = st.inspectorUi.thumbnailGeneration();
    const auto keys = st.inspectorUi.thumbnailKeys();
    const std::set<std::string> cached(keys.begin(), keys.end());
    for (auto it = st.inspectorThumbnails.begin(); it != st.inspectorThumbnails.end();) {
        if (generation != st.inspectorThumbnailGeneration || !cached.count(it->first)) {
            it->second->Release(); it = st.inspectorThumbnails.erase(it);
        } else ++it;
    }
    st.inspectorThumbnailGeneration = generation;
    for (auto& item : st.inspectorUi.takeThumbnailImages()) {
        if (item.generation != generation) continue;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = item.image.width; td.Height = item.image.height;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = item.image.pixels.data(); data.SysMemPitch = item.image.width * 4;
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* view = nullptr;
        if (SUCCEEDED(g_dev->CreateTexture2D(&td, &data, &texture))) {
            g_dev->CreateShaderResourceView(texture, nullptr, &view);
            texture->Release();
        }
        if (view) {
            auto& old = st.inspectorThumbnails[item.uuid];
            if (old) old->Release();
            old = view;
        }
        st.inspectorUi.setThumbnailTexture(item.uuid, generation, reinterpret_cast<ImTextureID>(view));
    }
}

bool measureBoundsValid(const MeasureBounds& b) {
    return std::isfinite(b.l) && std::isfinite(b.t) && std::isfinite(b.r) && std::isfinite(b.b)
        && b.r > b.l && b.b > b.t;
}

// 采集节点自身图片/文字层的非透明像素边界，并转换为 GUI skeleton 的文档坐标。
// 采样画布与 commands_query 的 F07 口径一致：不含子节点、不施加 Mask、不做视口裁剪。
bool collectNodeVisualBounds(pr::Node& node, const pr::AssetIndex& index, pr::AtlasCache& atlas,
                             bool renderSprites, bool renderText, MeasureBounds& out) {
    const bool hasImage = bool(node.externalImage) || (renderSprites && node.sprite() != nullptr);
    const bool hasText = renderText && (node.label() != nullptr || node.richText() != nullptr);
    if (!hasImage && !hasText) return false;

    bool found = false;
    int minX = 0, minY = 0, maxX = -1, maxY = -1;
    auto sample = [&](bool imageLayer) {
        pr::RenderOptions options;
        options.canvasWidth = 1600;
        options.canvasHeight = 900;
        options.scale = 1.0;
        options.showBackground = false;
        options.showText = !imageLayer;
        options.sprites = imageLayer;
        options.textRasterBackend = "freetype";
        options.probeSelfImageOnly = imageLayer;
        options.probeSelfTextOnly = !imageLayer;
        pr::Image layer;
        std::string err;
        if (!pr::renderNodeLayer(node, index, atlas, options, layer, err)) return;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!pr::alphaBounds(layer, 32, x0, y0, x1, y1)) return;
        if (!found) {
            minX = x0; minY = y0; maxX = x1; maxY = y1; found = true;
        } else {
            minX = std::min(minX, x0); minY = std::min(minY, y0);
            maxX = std::max(maxX, x1); maxY = std::max(maxY, y1);
        }
    };
    if (hasImage) sample(true);
    if (hasText) sample(false);
    if (!found) return false;

    // renderNodeLayer 的采样画布为 3200x1800，整图 1600x900 居中放置。
    // 渲染器的 absLeft/absBottom 已经是画布文档坐标，因此这里只减去采样视口偏移，
    // 不再重复换算到以画布中心为原点的世界坐标。
    constexpr double sampleOffsetX = 800.0;
    constexpr double sampleOffsetY = 450.0;
    out.l = static_cast<float>(static_cast<double>(minX) - sampleOffsetX);
    out.r = static_cast<float>(static_cast<double>(maxX + 1) - sampleOffsetX);
    out.t = static_cast<float>(static_cast<double>(minY) - sampleOffsetY);
    out.b = static_cast<float>(static_cast<double>(maxY + 1) - sampleOffsetY);
    return measureBoundsValid(out);
}

// 测距数据源：按需探测某节点的视觉边界。缓存命中（含探测失败的空结果）直接返回，
// 否则用常驻的探测上下文算一次再存入缓存。返回 nullptr 表示该节点没有可用的视觉边界，
// 调用方应回退到控件 bounds。每帧只会有选中/悬停这两个节点落到这里。
const MeasureBounds* lookupVisualBounds(AppState& st, int idx) {
    if (idx < 0) return nullptr;
    auto it = st.visualBounds.find(idx);
    if (it == st.visualBounds.end()) {
        MeasureBounds bounds;
        bool ok = false;
        pr::Node* node = nullptr;
        if (st.previewTree) {
            const auto nit = st.previewTree->byIdx.find(idx);
            if (nit != st.previewTree->byIdx.end()) node = nit->second;
        }
        if (node != nullptr && st.visualProbeIndex && st.visualProbeAtlas) {
            ok = collectNodeVisualBounds(*node, *st.visualProbeIndex,
                                         *st.visualProbeAtlas, st.sprites, !st.noText, bounds);
        }
        it = st.visualBounds.emplace(idx, bounds).first;
        if (!ok) return nullptr;   // 失败也留在缓存里，避免每帧重复探测
    }
    return measureBoundsValid(it->second) ? &it->second : nullptr;
}

// 诊断开关（不改默认行为）：置 PREFAB_FORCE_FULL_PREVIEW=1 时属性编辑也走全量重绘，
// 用于对拍「增量局部重绘」与「全量重绘」的显示结果是否逐字节一致。
bool forceFullPreview() {
    static const bool on = [] {
        const char* env = std::getenv("PREFAB_FORCE_FULL_PREVIEW");
        return env != nullptr && env[0] == '1';
    }();
    return on;
}

// ---------------- 增量重绘：脏区计算 ----------------

// 节点子树（含自身）屏幕包围盒的并集
NodeScreenRect subtreeScreenBounds(const pr::Node& node, const pr::Viewport& vp) {
    NodeScreenRect r;
    pr::nodeScreenBounds(node, vp, r.x0, r.y0, r.x1, r.y1);
    for (const pr::Node* child : node.children) {
        const NodeScreenRect c = subtreeScreenBounds(*child, vp);
        r.x0 = std::min(r.x0, c.x0); r.y0 = std::min(r.y0, c.y0);
        r.x1 = std::max(r.x1, c.x1); r.y1 = std::max(r.y1, c.y1);
    }
    return r;
}

// 是否含启用的反相 cc.Mask：反相遮罩覆盖整个视口，脏区无法界定，只能整图重绘。
bool subtreeHasInvertedMask(pr::Node& node) {
    pr::Comp* mask = node.getEnabledComponent("cc.Mask");
    if (mask != nullptr) {
        const ordered_json& data = mask->json();
        const ordered_json& inv = pr::member(data, "_N$inverted");
        if (inv.is_null() ? pr::truthy(pr::member(data, "_inverted")) : pr::truthy(inv)) return true;
    }
    for (const pr::Node* child : node.children)
        if (subtreeHasInvertedMask(*const_cast<pr::Node*>(child))) return true;
    return false;
}

// 收集主树每个节点的屏幕包围盒（Node::idx → 盒），供下一帧做几何 diff。
// 只记录 byIdx 中确有同一指针的节点，避免与注入子树（另一个 PrefabTree）的 idx 撞号。
void collectNodeRects(const pr::Node& node, const pr::Viewport& vp,
                      const std::map<int, pr::Node*>& byIdx, std::map<int, NodeScreenRect>& out) {
    const auto it = byIdx.find(node.idx);
    if (it != byIdx.end() && it->second == &node) {
        NodeScreenRect r;
        pr::nodeScreenBounds(node, vp, r.x0, r.y0, r.x1, r.y1);
        out[node.idx] = r;
    }
    for (const pr::Node* child : node.children) collectNodeRects(*child, vp, byIdx, out);
}

std::vector<std::string> animationClipRefs(const ordered_json& prefab, int nodeId) {
    std::vector<std::string> refs;
    if (nodeId < 0 || nodeId >= static_cast<int>(prefab.size()) || !prefab[nodeId].is_object()) return refs;
    for (const int componentId : compIds(prefab, nodeId)) {
        if (componentId < 0 || componentId >= static_cast<int>(prefab.size())) continue;
        const std::string type = prefab[componentId].value("__type__", "");
        if (type != "cc.Animation" && type != "cc.SkeletonAnimation") continue;
        const auto clips = prefab[componentId].value("_clips", ordered_json::array());
        if (!clips.is_array()) continue;
        for (const auto& value : clips) {
            if (!value.is_object()) { refs.emplace_back(); continue; }
            refs.push_back(value.value("__uuid__", ""));
        }
    }
    return refs;
}

std::string animationClipListKey(const std::vector<std::string>& refs) {
    std::string key;
    for (const auto& ref : refs) {
        key += std::to_string(ref.size());
        key.push_back(':');
        key += ref;
        key.push_back('|');
    }
    return key;
}

void rebuildAnimationClipList(AppState& st, const std::string& prefabPath,
                              const std::vector<std::string>& refs) {
    st.animationClips.clear();
    st.animationClips.reserve(refs.size());
    for (const auto& ref : refs) {
        AnimationClipEntry entry;
        entry.ref = ref;
        if (ref.empty()) {
            entry.name = "None";
            entry.error = "动画片段引用为空";
            st.animationClips.push_back(std::move(entry));
            continue;
        }
        std::string error;
        if (!pr::loadAnimationClip(prefabPath, ref, entry.clip, entry.info, error)) {
            entry.name = ref;
            entry.error = error;
        } else {
            entry.name = entry.info.name.empty() ? ref : entry.info.name;
            entry.path = entry.info.path;
            entry.available = entry.info.duration > 0.0 && entry.clip.is_object();
            if (!entry.available) entry.error = "AnimationClip 时长无效";
        }
        st.animationClips.push_back(std::move(entry));
    }
}

AnimationClipEntry* findAnimationClip(AppState& st, const std::string& ref) {
    for (auto& entry : st.animationClips) if (entry.ref == ref) return &entry;
    return nullptr;
}

void playAnimationClip(AppState& st, const std::string& ref) {
    AnimationClipEntry* entry = findAnimationClip(st, ref);
    if (entry == nullptr || !entry->available) return;
    st.animationRef = ref;
    st.animationPath = entry->path;
    st.animationError = entry->error;
    st.animationInfo = entry->info;
    st.animationClip = entry->clip;
    st.animationEnabled = true;
    st.animationPlaying = true;
    st.animationLastTick = std::chrono::steady_clock::now();
    st.animationNodeTimes[st.animationNode] = 0.0f;
    st.previewInvalidated = true;
}

void stopAnimationClip(AppState& st, const std::string& ref) {
    if (st.animationRef != ref) return;
    st.animationPlaying = false;
    st.animationLastTick = std::chrono::steady_clock::now();
    st.animationNodeTimes[st.animationNode] = 0.0f;
    st.previewInvalidated = true;
}

bool renderPrefab(AppState& st, const std::string& requestedPath, bool allowIncremental = false) {
    const bool untitled = requestedPath.empty() && st.editDocument->isUntitled();
    if (requestedPath.empty() && !untitled) return false;
    const std::string abs = untitled ? documentContextPath(st) : requestedPath;
    switchTempReferenceDocument(st, abs);
    const bool keepMovePlacement = untitled || samePrefabPath(abs, st.currentAbs);
    const bool sameMoveDocument = samePrefabPath(abs, st.movePlacementPath);
    const bool captureMovePlacement = st.moveToolEnabled && (!sameMoveDocument || !st.movePlacementReady);
    const bool keepMoveAnchor = captureMovePlacement && keepMovePlacement && st.previewTree && st.previewTree->root;
    double moveRootX = keepMoveAnchor ? st.previewTree->root->worldAnchorX : 0;
    double moveRootY = keepMoveAnchor ? st.previewTree->root->worldAnchorY : 0;
    if (!keepMovePlacement) finishMoveDrag(st);
    if (!sameMoveDocument) st.movePlacementReady = false;
    const ULONGLONG t0 = GetTickCount64();
    const auto cpuStart = std::chrono::steady_clock::now();
    const bool animationOnlyFrame = st.animationEnabled && st.animationNodeTimes[st.animationNode] > 0
        && st.renderedRevision == st.editDocument->revision;
    // 预览树常驻 AppState：测距的视觉边界按需探测，缓存要能跨帧复用，而探测需要
    // Node*（经 tree.byIdx 取），故树不能随本函数返回而销毁。每次渲染重建一棵新树。
    st.previewTree = std::make_unique<pr::PrefabTree>();
    st.visualBounds.clear();   // 树重建 → 旧的像素边界全部失效
    pr::PrefabTree& tree = *st.previewTree;
    std::string err;
    const bool sameDocument = untitled || (samePrefabPath(abs, st.currentAbs) && st.editDocument->hasDocument());
    auto next = sameDocument ? st.editDocument : acquireDocument(abs, err);
    if (!next) { logLine(st, "[错误] " + err); return false; }
    // 动画只作用于本帧的内存副本。这样 Inspector 的属性编辑、撤销/重做和保存
    // 仍然针对原始文档，预览不会把采样后的关键帧写回 Prefab。
    ordered_json renderDocument = next->doc.arr;
    ordered_json layoutDocument = next->doc.arr;
    pr::AnimationApplyReport animationReport;
    bool animationOverridesReady = false;
    const int selectedAnimationNode = st.selectedNodeId;
    const auto selectedAnimationRefs = animationClipRefs(renderDocument, selectedAnimationNode);
    const std::string selectedAnimationListKey = animationClipListKey(selectedAnimationRefs);
    if (selectedAnimationNode != st.animationNode || selectedAnimationListKey != st.animationClipListKey) {
        st.animationNode = selectedAnimationNode;
        st.animationClipListKey = selectedAnimationListKey;
        st.animationClips.clear();
        st.animationPlaying = false;
        st.animationEnabled = false;
        st.animationRef.clear();
        st.animationPath.clear();
        st.animationError.clear();
        st.animationClip = ordered_json();
        st.animationInfo = pr::AnimationClipInfo{};
        st.animationNodeTimes[selectedAnimationNode] = 0.0f;
        rebuildAnimationClipList(st, abs, selectedAnimationRefs);
    }
    AnimationClipEntry* activeAnimation = findAnimationClip(st, st.animationRef);
    if (activeAnimation == nullptr || !activeAnimation->available) {
        st.animationPlaying = false;
        st.animationEnabled = false;
        st.animationRef.clear();
        st.animationClip = ordered_json();
        st.animationInfo = pr::AnimationClipInfo{};
        st.animationError.clear();
    } else {
        st.animationEnabled = true;
        st.animationClip = activeAnimation->clip;
        st.animationInfo = activeAnimation->info;
        st.animationPath = activeAnimation->path;
        st.animationError = activeAnimation->error;
    }
    const float animationTime = st.animationNodeTimes[st.animationNode];
    // 进入带动画节点时保留静态编辑画面。只有点击播放，或已经在时间轴上
    // 定位/暂停到非零时间，才把 AnimationClip 采样结果叠加到预览树；
    // 这样开场关键帧为空的动画不会遮住节点原本的编辑画面。
    const bool applyAnimation = st.animationEnabled &&
        (st.animationPlaying || animationTime > 0.000001f);
    if (applyAnimation) {
        const float time = animationTime;
        std::string animationError;
        if (!pr::applyAnimationClip(renderDocument, st.animationClip, time,
                                    st.animationInfo, animationReport, animationError,
                                    selectedAnimationNode)) {
            st.animationError = animationError;
        } else {
            animationOverridesReady = true;
            if (st.animationError.empty() && !animationReport.warnings.empty()) {
                st.animationError = animationReport.warnings.front();
            }
        }
    }
    const auto& document = animationOverridesReady ? layoutDocument : renderDocument;
    const uint64_t inputRevision = next->revision;
    const float keepZoom = st.zoom;
    const ImVec2 keepPan = st.pan;
    const int keepSelectionId = sameDocument ? st.selectedNodeId : -1;
    const auto keepNodeSelection = st.selectedNodes;
    const int keepAnchor = st.selectionAnchor;
    const auto keepAnchorToken = st.selectionAnchorToken;
    const int keepPendingClick = st.pendingSelectionClick;
    const auto keepPendingToken = st.pendingSelectionToken;
    const int keepTreeVisibleFrames = st.ensureTreeSelectionVisibleFrames;
    if (true) {
    pr::ProfScope _p("gui.loadPrefabTree");
    if (!pr::parsePrefabTreeData(document, tree, err)) {
        logLine(st, "[错误] " + err);
        return false;
    }
    if (!sameDocument && st.editDocument->hasDocument()) {
        st.hiddenNodes.clear(); st.forcedVisibleNodes.clear();
    }
    broadcastDocumentChanges();
    }
    pr::PipelineOptions po;
    po.canvasW = 1600.0;
    po.canvasH = 900.0;
    po.cocosCanvas = st.cocosCanvas;             // 与 render 子命令同口径（本版默认 false，见 AppState 注释）
    // 预览专用：按整棵树的内容包围盒居中。根锚点不是 (0.5,0.5) 的 prefab（如列表 cell）按参考
    // 口径会有一半伸出画布被裁掉；根节点自带 cc.Widget(left/right/top/bottom) 时，根节点的贴边
    // 摆放还会压掉按根节点自身包围盒居中的结果（例：WidgetPartnerListCell 被钉在画布右下角）。
    // 两种情形都由「全布局结束后按整棵树的联合包围盒整体平移」解决。
    // CLI 与对拍路径不受影响。
    po.centerContentByBounds = st.centerContentByBounds;
    {
        pr::ProfScope _p("gui.prepareLayout");
        if (captureMovePlacement) {
            if (!keepMoveAnchor) {
                pr::preparePrefabLayout(tree, abs, po);
                moveRootX = tree.root->worldAnchorX; moveRootY = tree.root->worldAnchorY;
                if (!pr::parsePrefabTreeData(document, tree, err)) { logLine(st, "[错误] " + err); return false; }
            }
            st.movePlacement = pr::PreviewPlacement{};
            po.previewPlacement = &st.movePlacement;
            pr::preparePrefabLayout(tree, abs, po);
            st.movePlacement.x = moveRootX - tree.root->worldAnchorX;
            st.movePlacement.y = moveRootY - tree.root->worldAnchorY;
            pr::translateTree(tree.root, st.movePlacement.x, st.movePlacement.y);
            st.movePlacementReady = true;
            st.movePlacementPath = abs;
        } else {
            if (st.moveToolEnabled) po.previewPlacement = &st.movePlacement;
            pr::preparePrefabLayout(tree, abs, po);
        }
    }
    if (animationOverridesReady) {
        std::string animationError;
        if (!pr::applyAnimationOverrides(tree, animationReport, animationError)) {
            st.animationError = animationError;
            logLine(st, "[AnimationClip] " + animationError);
            return false;
        }
    }

    // Lua 动态：注入动态子控件后再渲染，并收集列表记录（对应 gui.py 的 no_lua=False 路径；
    // 与 CLI `render --lua` / `dynamic` 同一调用顺序：布局 → 注入 → 渲染）
    if (st.injectLua) {
        pr::ProfScope _p("gui.injectLua");
        pr::InjectOptions inject;
        inject.showConditional = true;
        pr::injectDynamicWidgetsRecursive(tree.root, tree, abs, inject);
        buildDynamicRows(st, pr::collectDynamicWidgetRecords(tree.root), abs);
        // 传当前隐藏集合：宿主不可见时其动态控件不出几何，画布上的名称标签/悬停框/选中框/命中
        // 随之一起消失（与底图渲染口径一致；左侧列表仍完整，对应 Python 的列表口径）
        buildDynamicGeometry(st, pr::collectDynamicWidgetGeometry(tree.root, st.hiddenNodes,
                                                                  st.forcedVisibleNodes),
                             po.canvasH);
    } else {
        st.dynRows.clear();
        st.selDyn = -1;
        st.dynTitle.clear();
        st.dynGeom.clear();
        st.dynHoverCands.clear();
        st.dynHoverIdx = 0;
    }

    const std::shared_ptr<const pr::AssetIndex> indexRef = pr::AssetIndex::forPrefab(abs);
    const pr::AssetIndex& index = *indexRef;
    warmFontNamesInBackground(indexRef);   // 索引就绪即开始后台补全字体名（每个工程一次）
    // 图集缓存常驻：既让测距的惰性探测能在后续帧复用已解码贴图，也让改属性后的重渲染
    // 不必重新解码全部贴图。AtlasCache 持有 index 的引用，故索引变化时必须重建。
    if (st.visualProbeIndex.get() != indexRef.get() || !st.visualProbeAtlas) {
        st.visualProbeIndex = indexRef;
        st.visualProbeAtlas = std::make_unique<pr::AtlasCache>(index);
    }
    pr::AtlasCache& atlas = *st.visualProbeAtlas;
    pr::RenderOptions ro;
    ro.canvasWidth = 1600;
    ro.canvasHeight = 900;
    ro.scale = 1.0;
    ro.showBackground = st.showBackground;
    ro.showText = !st.noText;
    ro.sprites = st.sprites;
    ro.lua = st.injectLua;
    ro.dynamicOverlay = st.dynamicOverlay;
    ro.textRasterBackend = "freetype";           // 零外部依赖（skia 需 libSkiaSharp.dll）
    // 复用常驻文本后端（UI 线程独占）：省掉每次渲染重开 FreeType 库与字体句柄。
    if (!st.previewTextRaster) {
        std::string rasterErr;
        st.previewTextRaster = pr::createTextRaster(ro.textRasterBackend, rasterErr);
    }
    ro.textRaster = st.previewTextRaster.get();
    ro.hiddenNodes = st.hiddenNodes;
    ro.forcedVisibleNodes = st.forcedVisibleNodes;
    // 选中 cc.SFX 仅展示控制；播放或拖动时间轴后才启动后端。--sfx 保留开发导出入口。
    int sfxSelId = -1;
    {
        const auto sit = tree.byIdx.find(st.selectedNodeId);
        if (sit != tree.byIdx.end() && sit->second != nullptr
            && sit->second->getEnabledComponent("cc.SFX") != nullptr) {
            sfxSelId = sit->second->idx;
        }
    }
    st.sfxEnabled = st.sfxDevForceAll || sfxSelId >= 0;
    st.sfxSelectedId = st.sfxDevForceAll ? -1 : sfxSelId;
    if (st.sfxOwnerDocument != abs || st.sfxOwnerNode != sfxSelId) {
        invalidateSfxPreview(st);
        st.sfxRequested = false; st.sfxRetry = false;
        st.sfxRequestKey.clear(); st.sfxBackendError.clear(); st.sfxBackendWarnings.clear();
        st.sfxIdentityKey.clear();
        st.sfxPlaying = false;
        st.sfxDuration = 1.0f;
        st.sfxOwnerDocument = abs; st.sfxOwnerNode = sfxSelId;
    }
    st.sfxLoop = true;
    if (st.sfxSelectedId < 0) st.sfxPlaying = false;   // 选中非特效节点则停止播放
    // 特效数据根从 prefab 自动推导（显式 --sfx-root 覆盖时不再推导）
    if (st.sfxEnabled && !st.sfxRootOverride && st.sfxRootAbs != abs) {
        const std::string derived = resolveSfxRoot(st);
        st.sfxRootAbs = abs;
        if (derived != st.sfxRoot) {
            st.sfxRoot = derived;
            pr::clearSfxCache();
            st.sfxLoggedWarnings.clear();
        }
    }
    ro.sfxEnabled = st.sfxEnabled && !st.sfxRoot.empty() && (st.sfxRequested || st.sfxDevForceAll);
    ro.sfxRoot = st.sfxRoot;
    ro.sfxAllNodes = st.sfxDevForceAll;
    ro.sfxNodeId = sfxSelId;
    if (st.sfxDevForceAll) {
        ro.sfxTime = static_cast<double>(st.sfxDevTime);
    } else if (sfxSelId >= 0) {
        const auto tit = st.sfxNodeTimes.find(sfxSelId);
        ro.sfxTime = static_cast<double>(tit == st.sfxNodeTimes.end() ? 0.0f : tit->second);
    }
    st.sfxWarnings.clear();
    ro.sfxWarnings = &st.sfxWarnings;
    // 特效节点多为 active=false、运行时才激活：预览时强制显示
    if (ro.sfxEnabled) {
        if (st.sfxDevForceAll) {
            if (st.sfxForcedAbs != abs) {
                st.sfxForcedAbs = abs;
                st.sfxForcedNodes.clear();
                pr::collectSfxNodeIds(tree.root, st.sfxForcedNodes);
            }
            for (int id : st.sfxForcedNodes) ro.forcedVisibleNodes.insert(id);
        } else if (sfxSelId >= 0) {
            ro.forcedVisibleNodes.insert(sfxSelId);
        }
    }
    // 当前选中特效的时长（供 inspector 的播放/滑块使用）
    if (!st.sfxDevForceAll && sfxSelId >= 0 && !st.sfxRoot.empty()) {
        const auto sit = tree.byIdx.find(sfxSelId);
        pr::Comp* c = sit != tree.byIdx.end() && sit->second != nullptr
            ? sit->second->getEnabledComponent("cc.SFX") : nullptr;
        if (c != nullptr) {
            const auto& sfxJson = c->json();
            st.sfxLoop = pr::member(sfxJson, "loop").is_null()
                ? true : pr::truthy(pr::member(sfxJson, "loop"));
        }
    }
    // 本次布局后各节点的屏幕包围盒
    pr::Viewport vp;
    vp.imgW = static_cast<int>(ro.canvasWidth * ro.scale);
    vp.imgH = static_cast<int>(ro.canvasHeight * ro.scale);
    vp.scale = ro.scale;
    vp.offsetX = 0.0;
    vp.offsetY = 0.0;
    if (!st.sfxDevForceAll) {
        ro.sfxExternalFrame = true;
        if (!st.sfxRequested && st.sfxWasRequested) {
            invalidateSfxPreview(st);
            st.sfxBackendError.clear(); st.sfxBackendWarnings.clear();
        }
        st.sfxWasRequested = st.sfxRequested;
        if (sfxSelId >= 0 && !st.sfxRoot.empty()) {
            pr::Node* node = tree.byIdx.at(sfxSelId);
            const auto& data = node->getEnabledComponent("cc.SFX")->json();
            pr::SfxFrameRequest request;
            request.clientRoot = st.sfxRoot;
            request.pssPath = pr::strOr(pr::member(data, "pssPath"), "");
            request.width = vp.imgW; request.height = vp.imgH; request.time = ro.sfxTime;
            request.anchorX = node->worldAnchorX; request.anchorY = node->worldAnchorY;
            request.scaleX = node->worldScaleX; request.scaleY = node->worldScaleY;
            request.rotation = node->worldRotationZ;
            request.opacity = node->opacity;
            for (pr::Node* ancestor = node->parent; ancestor != nullptr; ancestor = ancestor->parent)
                request.opacity *= ancestor->opacity / 255.0;
            request.red = node->colorR; request.green = node->colorG; request.blue = node->colorB;
            request.z = pr::numOr(pr::member(data, "z"), 0.5);
            request.perspective = pr::truthy(pr::member(data, "isPerspective"));
            request.loop = st.sfxLoop;
            request.clientRoot = normalizeSfxRoot(st.sfxRoot);
            request.workspace = st.workspaceId; request.node = sfxSelId;
            auto identity = pr::sfxRequestJson(request);
            identity.erase("time"); identity.erase("generation");
            const std::string identityKey = identity.dump();
            if (identityKey != st.sfxIdentityKey) {
                invalidateSfxPreview(st);
                st.sfxBackendError.clear(); st.sfxBackendWarnings.clear();
                st.sfxIdentityKey = identityKey;
                st.sfxPreparePending = true; st.sfxPrepareAt = GetTickCount64() + 150;
            }
            if (g_session->sfxBackgroundStarted) st.sfxService = sessionSfxEngine(request.clientRoot);
            const bool restart = st.sfxRetry;
            if (restart) {
                // New playback generation discards old pixels, but does not abort preparation
                // of this same asset. The worker can finish it before rendering time zero.
                invalidateSfxPreview(st, false);
                st.sfxBackendError.clear(); st.sfxBackendWarnings.clear(); st.sfxRetry = false;
            }
            request.generation = st.sfxGeneration;
            st.sfxCandidate = request;
            const std::string key = pr::sfxRequestJson(request).dump();
            if (!st.inspectorUi.pssPicker().isOpen() && st.sfxRequested && st.sfxService && st.sfxBackendError.empty() && key != st.sfxRequestKey) {
                if (restart && st.sfxService->state() == pr::SfxPreviewState::failed) st.sfxService->retry(request);
                else st.sfxService->request(request);
                st.sfxPreparePending = false; st.sfxRequestKey = key;
            }
            ro.sfxFrame = st.sfxRequested ? &st.sfxFrame : nullptr;
        }
        st.sfxWarnings = st.sfxBackendWarnings;
        if (!st.sfxBackendError.empty()) st.sfxWarnings.push_back(st.sfxBackendError);
    }
    st.references.inject(tree, *next);
    if (!st.references.nodes.empty()) st.references.owner = next;
    st.previewRenderOptions = ro;
    std::map<int, NodeScreenRect> nodeRects;
    collectNodeRects(*tree.root, vp, tree.byIdx, nodeRects);

    // 增量重绘判定：仅属性编辑（allowIncremental）且各项前提成立时走局部重绘。
    bool incremental = false;
    NodeScreenRect dirty;
    if (!g_gpuPreviewEnabled && !st.gpuFrame && allowIncremental && !forceFullPreview() && sameDocument && st.hasImage && !st.lastImage.empty() &&
        !next->dirtyAll && !st.injectLua && st.references.nodes.empty() &&
        std::none_of(st.lastNodeRects.begin(), st.lastNodeRects.end(), [](const auto& entry) { return entry.first < -1; }) &&  // Lua 动态子树几何随宿主联动，脏区难以界定，整图重绘
        st.lastImage.width == vp.imgW && st.lastImage.height == vp.imgH &&
        !subtreeHasInvertedMask(*tree.root) &&
        // SFX 预览的粒子随时间变化，脏区无法界定，强制整图重绘
        !(st.sfxEnabled && !st.sfxRoot.empty())) {
        bool any = false;
        auto expand = [&](const NodeScreenRect& r) {
            if (!any) { dirty = r; any = true; return; }
            dirty.x0 = std::min(dirty.x0, r.x0); dirty.y0 = std::min(dirty.y0, r.y0);
            dirty.x1 = std::max(dirty.x1, r.x1); dirty.y1 = std::max(dirty.y1, r.y1);
        };
        // 内容脏节点（文档记录）：取其子树包围盒（含几何未变但内容/颜色的改动）
        for (int id : next->dirtyNodeIds) {
            const auto it = tree.byIdx.find(id);
            if (it != tree.byIdx.end()) expand(subtreeScreenBounds(*it->second, vp));
        }
        // 几何 diff：包围盒发生变化（含新增节点）的，取旧盒 ∪ 新盒；
        // 页面整体居中平移（centerContentByBounds）会让所有节点同时移动，这里会被全部覆盖到。
        for (const auto& kv : nodeRects) {
            const auto it = st.lastNodeRects.find(kv.first);
            if (it == st.lastNodeRects.end() || it->second != kv.second) {
                expand(kv.second);
                if (it != st.lastNodeRects.end()) expand(it->second);
            }
        }
        if (any) {
            const int pad = 4;
            dirty.x0 = std::max(0, dirty.x0 - pad);
            dirty.y0 = std::max(0, dirty.y0 - pad);
            dirty.x1 = std::min(vp.imgW, dirty.x1 + pad);
            dirty.y1 = std::min(vp.imgH, dirty.y1 + pad);
            const long long area = static_cast<long long>(std::max(0, dirty.x1 - dirty.x0)) *
                                   std::max(0, dirty.y1 - dirty.y0);
            const long long canvas = static_cast<long long>(vp.imgW) * vp.imgH;
            // 脏区接近整幅时增量无收益，直接全量（阈值 90%）。
            if (dirty.x1 > dirty.x0 && dirty.y1 > dirty.y0 && area * 10 < canvas * 9) {
                ro.clip.active = true;
                ro.clip.x0 = dirty.x0; ro.clip.y0 = dirty.y0;
                ro.clip.x1 = dirty.x1; ro.clip.y1 = dirty.y1;
                ro.reuseTarget = true;
                incremental = true;
            }
        }
    }

    pr::Image fresh;
    pr::RenderStats stats;
    bool gpuRendered = false;
    if (g_gpuPreviewEnabled) {
        pr::ProfScope timer("gui.renderPreview(gpu)");
        if (!st.gpuPreview) st.gpuPreview = std::make_unique<GpuPreview>(g_dev,g_ctx);
        std::string gpuError;
        gpuRendered = st.gpuPreview->render(tree.root,index,atlas,ro,stats,gpuError);
        if (gpuRendered) {
            if (st.tex != st.gpuPreview->texture()) {
                releaseTexture(st);
                st.tex=st.gpuPreview->texture(); st.tex->AddRef();
                st.srv=st.gpuPreview->view(); st.srv->AddRef();
            }
            st.imgW=vp.imgW; st.imgH=vp.imgH; st.hasImage=true;
            st.gpuFrame=true; st.previewPixelsStale=true;
            st.gpuFallbackReason.clear();
            st.fitPending=!sameDocument;
        } else {
            if (st.gpuFallbackReason!=gpuError) logLine(st,"[GPU] 回退 CPU："+gpuError);
            st.gpuFallbackReason=gpuError;
            stats=pr::RenderStats{};
        }
    }
    if (!gpuRendered) {
        pr::Image* target = incremental ? &st.lastImage : &fresh;
        pr::ProfScope timer(incremental ? "gui.renderPreview(incr)" : "gui.renderPreview");
        if (!pr::renderPreview(tree.root,index,atlas,ro,*target,stats,err)) {
            if (incremental) st.lastImage=pr::Image();
            logLine(st,"[错误] 渲染失败："+err); return false;
        }
        if (st.gpuFrame) releaseTexture(st);
        uploadImage(st,*target,incremental?&dirty:nullptr);
        st.gpuFrame=false; st.previewPixelsStale=false;
    }
    if (sameDocument) { st.zoom=keepZoom;st.pan=keepPan;st.fitPending=false; }
    // SFX 提示去重写入日志（缺资源 / 含不可还原模块等）
    for (const std::string& w : st.sfxWarnings) {
        if (st.sfxLoggedWarnings.insert(w).second) logLine(st, "[特效] " + w);
    }
    {
        pr::ProfScope _p("gui.collectSliceSkeleton");
        // 传真实 index：骨架才会带 sprite/text 字段（线框填充与节点名的判定需要）
        st.skeleton = pr::collectSliceSkeleton(tree.root, 900.0, &index);
    }
    // 视觉边界不再在打开时全量预计算：每个带精灵/文字的节点都要跑一次全画布渲染
    // （3200x1800 帧缓冲 + 全图像素扫描），上千节点的面板会因此卡住数秒到数十秒。
    // 改为由 lookupVisualBounds 在真正要显示测距时按需探测并缓存（见 AppState::visualBounds）。
    if (!gpuRendered && !incremental) st.lastImage = std::move(fresh);   // 增量时已就地改写 st.lastImage
    // 本帧整图已与本次布局一致：刷新增量基准并清空脏标记（下一帧才可继续增量）。
    // 全量渲染（含刚打开的文档）同样是合法基准，故无条件清脏。
    st.lastNodeRects = std::move(nodeRects);
    next->clearDirty();
    st.hits.clear();
    {
        pr::ProfScope _p("gui.collectHits");
        std::vector<int> path{0};
        int order = 0;
        collectHits(st.skeleton, path, order, st.hits, st, true);
    }
    st.selHit = -1;
    st.selPath.clear();
    st.selectedNodeId = -1;
    st.hoverCands.clear();
    st.hoverIdx = 0;
    if (sameDocument && st.nodeSelectionAfterRemoval >= 0) {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.skeleton, path, st.nodeSelectionAfterRemoval)) selectByPath(st, path, true, false);
    } else if (keepSelectionId >= 0 || isTempReference(st, keepSelectionId)) {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.skeleton, path, keepSelectionId)) {
            // 重绘后重新绑定选择并非用户切换节点，不应结束仍有焦点的文字编辑。
            selectByPath(st, path, st.revealTreeSelection, false);
            if (st.revealTreeSelection) st.scrollTreeSelection = true;
        }
    }
    // 选中特效引发的重绘会重新绑定同一选择，保留尚未消费的可见性请求。
    st.ensureTreeSelectionVisibleFrames = st.selectedNodeId != -1 && st.selectedNodeId == keepSelectionId
        ? keepTreeVisibleFrames : 0;
    st.revealTreeSelection = false;
    st.nodeSelectionAfterRemoval = -1;
    if (sameDocument) {
        st.selectedNodes = keepNodeSelection;
        st.selectionAnchor = keepAnchor; st.selectionAnchorToken = keepAnchorToken;
        st.pendingSelectionClick = keepPendingClick; st.pendingSelectionToken = keepPendingToken;
        repairNodeSelection(st);
    } else singleNodeSelection(st, -1);
    if (!sameDocument) {
        finishGuideDrag(st);
        bindPrefabGuides(st, abs);
        st.editDocument = next;
        if (ImGui::GetActiveID() == st.nodeSearchInputId) ImGui::ClearActiveID();
        st.nodeSearchBuf[0] = '\0';
        st.nodeSearchVisible.clear();
        st.inspectorUi.reset();
        if (!st.inspectorDocked) st.showInspector = false;
        st.treeScrollX = st.treeScrollY = 0; st.restoreTreeScroll = true;
    }
    st.renderedRevision = inputRevision;
    st.previewInvalidated = false;
    st.currentAbs = untitled ? std::string() : abs;
    if (!untitled) st.currentName = std::filesystem::path(u8path(abs)).stem().u8string();
    {
        std::error_code rec;
        const auto rel = std::filesystem::relative(u8path(abs), u8path(st.prefabRoot), rec);
        st.currentRel = untitled || rec ? std::string() : rel.u8string();
    }

    // 状态/日志行带上本次打开的 prefab **绝对路径**：日志里同名 prefab（不同目录）才分得清。
    // 路径可能很长（中文路径 UTF-8 一字 3 字节），故用 std::string 拼而不用固定 buf。
    char buf[256];
    std::snprintf(buf, sizeof(buf), "渲染 %dx%d，%llu ms，缺失精灵帧 %d：", st.imgW, st.imgH,
                  static_cast<unsigned long long>(GetTickCount64() - t0), stats.missingSpriteFrames);
    st.status = std::string(buf) + (untitled ? st.currentName : abs);
    if (!animationOnlyFrame) logLine(st, st.status);
    st.previewCpuMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-cpuStart).count();
    return true;
}

// 选中结果行：加载并渲染该 prefab（对应 gui.py._on_result_selected）；
// 精灵名命中时尝试在画布/树中选中被命中的节点（按 node_name 匹配骨架节点名）
void selectResult(AppState& st, int i) {
    if (i < 0 || i >= static_cast<int>(st.results.size())) return;
    if (i != st.ensureResultVisibleIndex) st.ensureResultVisibleFrames = 0;
    st.keyboardSelectionAnchor = -1;
    const ResultRow row = st.results[i];   // 渲染可能重建 results 之外的状态，这里先复制
    if (row.path.empty()) { logLine(st, "该结果没有绝对路径，无法加载"); return; }
    if (st.deferOpen && !samePrefabPath(row.path, st.currentAbs)) {
        st.pendingOpenPath = row.path; st.pendingClose = false;
        st.pendingAction = true; st.actionApproved = false;
        return;
    }
    bool anyDrafts = st.inspectorUi.hasDrafts();
    if (g_session) for (const auto& workspace : g_session->workspaces)
        if (workspace->editDocument == st.editDocument) anyDrafts |= workspace->inspectorUi.hasDrafts();
    if (samePrefabPath(row.path, st.currentAbs) && !st.editDocument->dirty() && !anyDrafts) {
        std::string bytes, readError;
        if (readFileBin(u8path(row.path), bytes, readError) && bytes != st.editDocument->sourceBytes) {
            inspector::EditDocument updated;
            const auto error = updated.load(u8path(row.path));
            if (!error.empty()) { logLine(st, "[错误] " + error); return; }
            const auto revision = st.editDocument->revision;
            updated.onEdited = std::move(st.editDocument->onEdited);
            *st.editDocument = std::move(updated); st.editDocument->revision = revision + 1; st.renderedRevision = 0;
            st.inspectorUi.reset();
            if (!st.inspectorDocked) st.showInspector = false;
            clearSelection(st);
            st.hiddenNodes.clear(); st.forcedVisibleNodes.clear();
        }
    }
    if (!renderPrefab(st, row.path)) { st.ensureResultVisibleFrames = 0; return; }
    st.selResult = i;
    st.selDirectory.clear();
    st.scrollDirectoryTarget.clear();
    expandResultAncestors(st, row);
    if (row.isSprite) {
        for (const ordered_json& m : row.spriteMatches) {
            const std::string nodeName = pr::strOr(pr::member(m, "node_name"), "");
            if (nodeName.empty()) continue;
            bool found = false;
            for (int h = 0; h < static_cast<int>(st.hits.size()); h++) {
                if (st.hits[h].name == nodeName) { selectHit(st, h); found = true; break; }
            }
            if (found) break;
            logLine(st, "精灵命中节点未在当前骨架中找到：" + nodeName);
        }
    }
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
    std::string name = st.currentName.empty() ? std::string("preview") : st.currentName;
    name += ".png";
    const std::string path = outputDir() + "/" + name;
    std::string err;
    pr::Image exportImage;
    if (!st.references.nodes.empty() && st.previewTree && st.visualProbeIndex && st.visualProbeAtlas) {
        auto options = st.previewRenderOptions;
        options.showReferenceImages = false; options.reuseTarget = false; options.clip = {};
        pr::RenderStats stats;
        bool ok = false;
        if (st.gpuFrame) {
            GpuPreview exporter(g_dev, g_ctx);
            ok = exporter.render(st.previewTree->root, *st.visualProbeIndex, *st.visualProbeAtlas, options, stats, err) &&
                exporter.readback(exportImage, err, true);
        } else ok = pr::renderPreview(st.previewTree->root, *st.visualProbeIndex, *st.visualProbeAtlas, options, exportImage, stats, err);
        if (!ok) { logLine(st, "保存失败：" + err); return; }
    } else if (st.gpuFrame) {
        if (!st.gpuPreview->readback(exportImage,err,true)) { logLine(st,"保存失败："+err); return; }
    } else exportImage=st.lastImage;
    if (pr::writePngRgba(path, exportImage, err)) logLine(st, "已保存 " + path);
    else logLine(st, "保存失败：" + err);
}

// 按路径从骨架取回该节点条目
const ordered_json* nodeEntryByPath(const AppState& st, const std::vector<int>& path) {
    const ordered_json* cur = &st.skeleton;
    for (size_t i = 1; i < path.size(); i++) {
        const ordered_json& kids = pr::member(*cur, "children");
        if (!kids.is_array() || path[i] >= static_cast<int>(kids.size())) return cur;
        cur = &kids[path[i]];
    }
    return cur;
}

// 节点 id 即为 prefab data 数组下标（Node::idx == 骨架 itemIndex），
// 与 export_prefab_node_slices / cocos_clipboard 的 nodeId 口径一致
int nodeItemIndexOf(const AppState& st, const std::vector<int>& path) {
    return pr::intOr(pr::member(*nodeEntryByPath(st, path), "itemIndex"), -1);
}

std::string nodeNameOf(const AppState& st, const std::vector<int>& path) {
    return pr::strOr(pr::member(*nodeEntryByPath(st, path), "name"), "");
}

void openDirNative(const std::string& dir) {
    const std::wstring w = u8path(dir).wstring();
    ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void openPrefabDirectory(AppState& st, const std::filesystem::path& source) {
    std::error_code ec;
    auto prefab = std::filesystem::absolute(source, ec);
    if (ec) {
        st.status = "预制路径无法解析：" + source.u8string();
        logLine(st, st.status);
        return;
    }
    prefab = prefab.lexically_normal().make_preferred();
    const auto directory = prefab.parent_path();
    if (!std::filesystem::is_directory(directory, ec)) {
        st.status = "预制所在目录不存在或无法访问：" + directory.u8string();
        logLine(st, st.status);
        return;
    }
    HINSTANCE result;
    if (std::filesystem::is_regular_file(prefab, ec)) {
        const auto parameters = L"/select,\"" + prefab.wstring() + L"\"";
        result = ShellExecuteW(nullptr, L"open", L"explorer.exe", parameters.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        result = ShellExecuteW(nullptr, L"open", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    const auto code = reinterpret_cast<INT_PTR>(result);
    st.status = code > 32 ? "已打开预制所在目录：" + directory.u8string() :
        "打开预制所在目录失败（错误码 " + std::to_string(code) + "）：" + directory.u8string();
    logLine(st, st.status);
}

// 弹出系统「选择文件夹」对话框（Vista+ 原生 IFileDialog）；取消或失败返回空串。
// initial 非空时把浏览起点定位到该目录。COM 按调用成对初始化，未真正初始化时不反初始化。
std::string pickFolderDialog(HWND owner, const std::string& initial) {
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool needUninit = SUCCEEDED(hrInit);
    std::string picked;
    IFileDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&dlg)))) {
        DWORD opts = 0;
        if (SUCCEEDED(dlg->GetOptions(&opts))) {
            dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        }
        if (!initial.empty()) {
            // SHCreateItemFromParsingName 只认原生反斜杠路径：正斜杠或尾部斜杠会直接
            // 返回 E_INVALIDARG（默认根目录 "G:/HD/..." 就是正斜杠写法），那样 SetFolder
            // 根本不会被调用，弹窗会落到系统默认位置。这里先规范化再解析。
            std::filesystem::path startPath = u8path(initial);
            startPath.make_preferred();
            std::wstring w = startPath.wstring();
            while (w.size() > 3 && (w.back() == L'\\' || w.back() == L'/')) w.pop_back();
            IShellItem* start = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(w.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
                dlg->SetFolder(start);
                start->Release();
            }
        }
        if (SUCCEEDED(dlg->Show(owner))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item))) {
                PWSTR pw = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &pw))) {
                    picked = std::filesystem::path(std::wstring(pw)).u8string();
                    CoTaskMemFree(pw);
                }
                item->Release();
            }
        }
        dlg->Release();
    }
    if (needUninit) CoUninitialize();
    return picked;
}

PrefabSaveChoice pickPrefabSaveDialog(HWND owner, const AppState& st,
                                      const std::string& defaultName = {},
                                      const std::string& initialDir = {},
                                      const std::wstring& title = L"保存预制文件") {
    if (!g_testPrefabSaveChoices.empty()) {
        auto result = std::move(g_testPrefabSaveChoices.front());
        g_testPrefabSaveChoices.pop_front(); return result;
    }
    PrefabSaveChoice result;
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileSaveDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (SUCCEEDED(hr)) {
        DWORD options = 0;
        hr = dialog->GetOptions(&options);
        if (SUCCEEDED(hr)) hr = dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
            FOS_OVERWRITEPROMPT | FOS_STRICTFILETYPES | FOS_NOCHANGEDIR);
        const COMDLG_FILTERSPEC filters[] = {{L"预制文件 (*.prefab)", L"*.prefab"}};
        if (SUCCEEDED(hr)) hr = dialog->SetFileTypes(1, filters);
        if (SUCCEEDED(hr)) hr = dialog->SetDefaultExtension(L"prefab");
        const std::string fileName = defaultName.empty() ? st.currentName + ".prefab" : defaultName;
        if (SUCCEEDED(hr)) hr = dialog->SetFileName(u8path(fileName).c_str());
        dialog->SetTitle(title.c_str());
        auto folder = u8path(initialDir.empty() ? st.prefabRoot : initialDir); folder.make_preferred();
        IShellItem* start = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
            dialog->SetFolder(start); start->Release();
        }
        if (SUCCEEDED(hr)) hr = dialog->Show(owner);
        if (SUCCEEDED(hr)) {
            IShellItem* item = nullptr;
            hr = dialog->GetResult(&item);
            if (SUCCEEDED(hr)) {
                PWSTR path = nullptr;
                hr = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
                if (SUCCEEDED(hr)) { result.path = fs::path(path).u8string(); CoTaskMemFree(path); }
                item->Release();
            }
        }
        dialog->Release();
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        result.error = "保存对话框失败（HRESULT " + std::to_string(static_cast<long>(hr)) + "）";
    result.overwrite = true;  // 系统对话框已经完成同名覆盖确认。
    return result;
}

void openOutputDir() { openDirNative(outputDir()); }

// ---------------- GUI 状态持久化 ----------------
// 对应 gui.py 的 _load_gui_state / _save_gui_state（原版只存输入路径，落 gui_state.json）
// 落点：--state-file 覆盖 > 用户级数据目录（%LOCALAPPDATA%\PrefabPreview）> exe 同级。
// 放在用户目录而不是 exe 旁边：exe 可以单独分发，放在只读位置（Program Files、只读共享）
// 时 exe 同级写入会静默失败。
std::string guiStatePath(const AppState& st) {
    if (!st.statePath.empty()) return st.statePath;
    const std::string dir = userDataDir();
    if (!dir.empty()) return dir + "/gui_state.json";
    return exeDir() + "/gui_state.json";
}

// 旧版把状态写在 exe 同级；这里做一次性迁移读，之后只写新位置
std::string legacyGuiStatePath() { return exeDir() + "/gui_state.json"; }

void loadGuiState(AppState& st, bool preferencesOnly = false) {
    if (st.disableState) return;
    std::string path = guiStatePath(st);
    if (st.statePath.empty()) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(u8path(path), ec)) {
            const std::string legacy = legacyGuiStatePath();
            if (std::filesystem::is_regular_file(u8path(legacy), ec)) path = legacy;
        }
    }
    std::error_code ec;
    const std::filesystem::path p(u8path(path).wstring());
    if (!std::filesystem::is_regular_file(p, ec)) return;
    std::string raw;
    std::string err;
    if (!readFileBin(u8path(path), raw, err)) return;
    ordered_json doc;
    try {
        doc = ordered_json::parse(raw);
    } catch (const std::exception&) {
        return;   // 损坏的状态文件按「无状态」处理（同原版）
    }
    if (!doc.is_object()) return;
    if (doc.contains("atlas_tools")) atlas::loadPreferences(doc["atlas_tools"]);
    loadRecentModified(doc);
    loadAiPreferences(doc.value("ai", ordered_json::object()));
    loadPrefabGuides(doc);
    inspector::loadSearchHistory(doc.value("reference_search_history", ordered_json::object()));
    if (g_session) g_session->inspectorLanguage = pr::strOr(pr::member(doc, "inspector_language"), "en") == "zh"
        ? inspector::InspectorLanguage::Chinese : inspector::InspectorLanguage::English;
    if (preferencesOnly) return;
    if (g_session) g_session->lastSfxRoot = pr::strOr(pr::member(doc, "sfx_client_root"), "");
    if (g_session && pr::member(doc, "version") == 2 && doc.contains("workspaces") && doc["workspaces"].is_array()) {
        g_session->restoreState = doc;
        for (int pass = 0; pass < 2; ++pass) for (const auto& workspace : doc["workspaces"]) {
            if (!workspace.is_object() || (pass == 0 && pr::member(workspace, "id") != pr::member(doc, "active_workspace"))) continue;
            try {
                applyWorkspaceConfig(st, workspace);
                g_session->restoreState["active_workspace"] = st.workspaceId;
                return;
            } catch (const std::exception&) {
                // 类型损坏的单页记录按无效条目处理。
            }
        }
        g_session->restoreState = ordered_json();
    }
    const std::string root = pr::strOr(pr::member(doc, "prefab_root"), "");
    if (!root.empty()) {
        st.prefabRoot = root;
    }
    const std::string last = pr::strOr(pr::member(doc, "last_prefab"), "");
    if (!last.empty()) st.pendingRestore = last;
    const std::string idx = pr::strOr(pr::member(doc, "index_path"), "");
    if (!idx.empty() && st.indexPath.empty()) st.indexPath = idx;
}

void saveGuiState(const AppState& st) {
    if (st.disableState) return;
    ordered_json doc = sessionStateJson(st);
    doc["atlas_tools"] = atlas::preferences();
    doc["ai"] = aiPreferences();
    doc["reference_search_history"] = inspector::searchHistoryJson();
    if (g_session) doc["sfx_client_root"] = g_session->lastSfxRoot;
    std::string err;
    writeFileBin(u8path(guiStatePath(st)), doc.dump(2), err);   // 失败不打断界面（同原版）
}

// 切图导出目录（对应 gui.py：PNG_DIR/<prefab 基名>_png）
std::string sliceOutputDir(const AppState& st) {
    return outputDir() + "/slice/" + (st.currentName.empty() ? "prefab" : st.currentName) + "_png";
}

// 节点 PNG 导出目录（对应 gui.py：PNG_DIR/<prefab 基名>_node_png）
std::string nodePngOutputDir() { return outputDir() + "/node_png"; }

// 对应 export_prefab_node_slices（mode: raw | stretched_9slice）
void exportNodePng(AppState& st, const std::vector<int>& path, const std::string& mode) {
    if (!st.editDocument->hasDocument()) { logLine(st, "请先加载一个 prefab"); return; }
    const int itemIndex = nodeItemIndexOf(st, path);
    if (itemIndex < 0) { logLine(st, "该节点没有 itemIndex，无法导出"); return; }
    pr::SliceExportOptions opt;
    opt.prefabPath = documentContextPath(st);
    opt.document = st.editDocument->snapshot();
    opt.outputDir = nodePngOutputDir();
    ordered_json res;
    try {
        res = pr::exportPrefabNodeSlices(opt, std::to_string(itemIndex), mode);
    } catch (const std::exception& e) {
        logLine(st, std::string("导出失败：") + e.what());
        return;
    }
    if (res.value("ok", false)) {
        logLine(st, "节点 PNG 导出到 " + res.value("output_dir", std::string()) + "（文件数 " +
                        std::to_string(res.value("exported_files", 0)) + "，模式 " + mode + "）");
    } else {
        logLine(st, "导出失败：" + res.value("error", std::string()));
    }
}

// 节点菜单和 Ctrl+C 共用：内存快照、跨进程历史、UI 编辑器桥接与系统剪贴板名称。
void deleteSelectedNode(AppState& st, int nodeId);
void copyNodeToCocos(AppState& st, const std::vector<int>& path) {
    if (!st.editDocument->hasDocument()) { logLine(st, "请先加载一个 prefab"); return; }
    if (!st.inspectorUi.commitAll(*st.editDocument)) {
        st.status = "节点复制失败：请先修正无效属性"; logLine(st, st.status); return;
    }
    std::vector<inspector::NodeSnapshot> snapshots;
    auto error = st.editDocument->copyNodes(selectedNodeIds(st, nodeItemIndexOf(st, path)), snapshots);
    if (error.empty()) error = g_session->nodeClipboard.storeBatch(snapshots);
    if (!error.empty()) { st.status = "节点复制失败：" + error; logLine(st, st.status); return; }
    std::string names;
    for (const auto& snapshot : snapshots) { if (!names.empty()) names += "\n"; names += snapshot.nodeName; }
    ImGui::SetClipboardText(names.c_str());
    st.status = snapshots.size() == 1 ? "已复制节点，可粘贴到UI编辑器和节点树：" + names :
        "已复制 " + std::to_string(snapshots.size()) + " 个节点，可在本工具内批量粘贴";
    logLine(st, st.status);
    logLine(st, "[Clipboard] copied node name: " + names);
}

void cutNodeToCocos(AppState& st, const std::vector<int>& path) {
    if (aiDocumentBusy(st)) { return; }
    const int id = nodeItemIndexOf(st, path);
    const auto ids = selectedNodeIds(st, id);
    auto error = st.editDocument->canRemoveNodes(ids);
    if (error.empty() && !st.inspectorUi.commitAll(*st.editDocument)) error = "请先修正无效属性";
    std::vector<inspector::NodeSnapshot> snapshots;
    if (error.empty()) error = st.editDocument->copyNodes(ids, snapshots);
    if (error.empty()) error = g_session->nodeClipboard.storeBatch(snapshots);
    if (!error.empty()) { st.status = "节点剪切失败：" + error; logLine(st, st.status); return; }
    std::string names;
    for (const auto& snapshot : snapshots) { if (!names.empty()) names += "\n"; names += snapshot.nodeName; }
    ImGui::SetClipboardText(names.c_str());
    deleteSelectedNode(st, id);
    // 删除入口保留具体失败信息，只有整批实际删除后才报告成功。
    if (std::all_of(ids.begin(), ids.end(), [&](int node) { return !st.editDocument->validObject(node); })) {
        st.status = "已剪切 " + std::to_string(snapshots.size()) + " 个节点，可在本工具内粘贴";
        logLine(st, st.status);
    }
}

// ---- 切图导出（后台线程；对应 gui.py 的 daemon 线程 + 状态栏反馈）----
struct SliceExportState {
    uint64_t ownerId = 0;
    std::atomic<bool> running{false};
    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
    std::mutex m;
    std::string msg;
};
SliceExportState& sliceExportState() {
    static SliceExportState* s = new SliceExportState();
    return *s;
}

void startSliceExport(AppState& st) {
    if (!st.editDocument->hasDocument()) { logLine(st, "请先加载一个 prefab，再导出切图"); return; }
    SliceExportState& ss = sliceExportState();
    if (ss.running.load() || ss.done.load()) { logLine(st, "切图导出进行中，请稍候…"); return; }
    pr::SliceExportOptions opt;
    opt.prefabPath = documentContextPath(st);
    opt.document = st.editDocument->snapshot();
    opt.outputDir = sliceOutputDir(st);   // 同原版：用后端默认 1600x900 / show_text=true
    // GUI 零外部依赖：文本后端用内核内已编译的 freetype（skia 需 libSkiaSharp.dll）
    opt.textRasterBackend = "freetype";
    st.status = "切图导出中...";
    logLine(st, "开始导出切图 → " + opt.outputDir);
    ss.ok.store(false);
    ss.ownerId = st.workspaceId;
    ss.done.store(false);
    ss.running.store(true);
    std::thread([opt]() {
        ordered_json res;
        try {
            res = pr::exportPrefabSlices(opt);
        } catch (const std::exception& e) {
            res = ordered_json::object();
            res["ok"] = false;
            res["error"] = e.what();
        }
        SliceExportState& s = sliceExportState();
        {
            std::lock_guard<std::mutex> lk(s.m);
            if (res.value("ok", false)) {
                char buf[200];
                std::snprintf(buf, sizeof(buf), "切图完成: 唯一 %d / 复用 %d",
                              pr::intOr(pr::member(res, "unique_files"), 0),
                              pr::intOr(pr::member(res, "duplicate_files"), 0));
                s.msg = buf;
            } else {
                s.msg = "切图失败：" + res.value("error", std::string("unknown"));
            }
        }
        s.ok.store(res.value("ok", false));
        s.done.store(true);
        s.running.store(false);
    }).detach();
}

void pollSliceExport(AppState& st) {
    SliceExportState& ss = sliceExportState();
    if (ss.ownerId != st.workspaceId) return;
    if (!ss.done.exchange(false)) return;
    std::string msg;
    {
        std::lock_guard<std::mutex> lk(ss.m);
        msg = ss.msg;
    }
    st.status = msg;
    logLine(st, ss.ok.load() ? msg : ("[错误] " + msg));
}

// 调试用：按 itemIndex 在骨架中定位节点路径（与右键菜单同一语义，供脚本化验证）
bool findPathByItemIndex(const ordered_json& entry, std::vector<int>& path, int want) {
    if (pr::intOr(pr::member(entry, "itemIndex"), -1) == want) return true;
    const ordered_json& kids = pr::member(entry, "children");
    if (!kids.is_array()) return false;
    for (int i = 0; i < static_cast<int>(kids.size()); i++) {
        path.push_back(i);
        if (findPathByItemIndex(kids[i], path, want)) return true;
        path.pop_back();
    }
    return false;
}

void recordUiControl(AppState& st, const std::string& name);
extern float g_uiScale;
extern HWND g_hwnd;

bool pasteNodeSnapshots(AppState& st, int parent, const std::vector<inspector::NodeSnapshot>& snapshots) {
    if (aiDocumentBusy(st)) { return false; }
    if (!st.inspectorUi.commitAll(*st.editDocument)) {
        st.nodePasteError = "请先修正无效属性，再粘贴节点"; st.status = st.nodePasteError; logLine(st, st.status); return false;
    }
    const auto result = st.editDocument->pasteNodes(parent, snapshots);
    if (!result.error.empty()) { st.nodePasteError = result.error; st.status = result.error; logLine(st, result.error); return false; }
    // Append-only insertion keeps the parent's existing tree path and scroll position stable.
    std::vector<int> path{0};
    if (findPathByItemIndex(st.skeleton, path, parent)) {
        selectByPath(st, path, false);
        st.expandTreePath = path; st.expandTreePending = true;
    }
    broadcastDocumentChanges();
    st.nodePasteError.clear();
    st.status = "已粘贴 " + std::to_string(result.roots.size()) + " 个节点，保存后写回 prefab";
    logLine(st, st.status);
    return true;
}

struct CcreatorExportState {
    uint64_t ownerId = 0;
    std::string prefab;
    std::future<ordered_json> pending;
    ordered_json lastResult;
    int starts = 0;
};
CcreatorExportState& ccreatorExportState() {
    static CcreatorExportState state;
    return state;
}
bool ccreatorExportBusy() { return ccreatorExportState().pending.valid(); }
void pollWorkspaceTasks();
void pollCcreatorExport(AppState& st) {
    auto& job = ccreatorExportState();
    if (!job.pending.valid() || job.pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
    job.lastResult = job.pending.get();
    if (job.lastResult.value("ok", false)) {
        st.status = "已生成 ccreator：" + job.lastResult.value("binary_path", std::string());
        logLine(st, "配套 JSON：" + job.lastResult.value("json_path", std::string()));
        logLine(st, st.status);
        for (const auto& warning : job.lastResult.value("warnings", ordered_json::array())) logLine(st, warning.get<std::string>());
    } else {
        st.status = "预制已保存，ccreator 生成失败：" + job.prefab;
        logLine(st, "[错误] " + st.status);
        logLine(st, job.lastResult.value("error", std::string("未知错误")));
    }
}

std::string prefabFileNameFromNode(const std::string& name) {
    std::string result;
    result.reserve(name.size());
    for (unsigned char c : name) {
        if (c < 32 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' ||
            c == '\\' || c == '|' || c == '?' || c == '*') result += '_';
        else result += static_cast<char>(c);
    }
    while (!result.empty() && (result.back() == ' ' || result.back() == '.')) result.pop_back();
    if (result.empty()) result = "Node";
    return result + ".prefab";
}

void saveNodeAsPrefab(AppState& st, const std::vector<int>& nodePath) {
    if (aiDocumentBusy(st)) return;
    const int nodeId = nodeItemIndexOf(st, nodePath);
    if (!st.editDocument->validObject(nodeId) || !isNode(st.editDocument->doc.arr[nodeId])) {
        st.status = "另存节点失败：请选择有效节点"; logLine(st, st.status); return;
    }
    if (!st.inspectorUi.commitAll(*st.editDocument)) {
        st.status = "另存节点失败：请先修正无效属性"; logLine(st, st.status); return;
    }
    std::error_code ec;
    std::string initialDir = st.prefabRoot;
    if (!st.currentAbs.empty()) {
        const auto source = fs::absolute(u8path(st.currentAbs), ec);
        if (!ec) initialDir = source.parent_path().u8string();
    }
    const std::string nodeName = st.editDocument->doc.arr[nodeId].value("_name", "");
    const auto choice = pickPrefabSaveDialog(g_hwnd, st, prefabFileNameFromNode(nodeName), initialDir,
                                              L"另存节点为 prefab");
    if (!choice.error.empty()) {
        st.status = "另存节点失败：" + choice.error; logLine(st, st.status); return;
    }
    if (choice.path.empty()) return;
    auto path = u8path(choice.path);
    if (path.extension().empty()) path += L".prefab";
    auto extension = path.extension().u8string();
    for (auto& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (extension != ".prefab") {
        st.status = "另存节点失败：请选择 .prefab 文件"; logLine(st, st.status); return;
    }
    const auto key = workspacePathKey(path.u8string());
    if (g_session) for (const auto& view : g_session->workspaces) {
        const auto existing = view->currentAbs.empty() ? view->pendingRestore : view->currentAbs;
        if (!existing.empty() && workspacePathKey(existing) == key) {
            st.status = "另存节点失败：目标 prefab 已在工具中打开，请选择其他文件名";
            logLine(st, st.status); return;
        }
    }
    const std::string error = st.editDocument->saveNodeAsPrefab(nodeId, path, choice.overwrite);
    if (!error.empty()) {
        st.status = "另存节点失败：" + error; logLine(st, st.status); return;
    }
    const auto savedPath = fs::absolute(path, ec).lexically_normal().u8string();
    st.status = "已另存节点 prefab：" + savedPath;
    logLine(st, st.status);
    requestWorkspace("new", st.workspaceId, savedPath);
}

void createChildNode(AppState& st, int parentId) {
    if (aiDocumentBusy(st)) { return; }
    if (!st.inspectorUi.commitAll(*st.editDocument)) {
        st.status = "创建节点失败：请先修正无效属性"; logLine(st, st.status); return;
    }
    const auto result = st.editDocument->createNode(parentId);
    if (!result.error.empty()) { st.status = "创建节点失败：" + result.error; logLine(st, st.status); return; }
    // Appending preserves other views' tree paths and selections. Reveal only in this view.
    singleNodeSelection(st, result.nodeId);
    st.nodeSelectionAfterRemoval = -1;
    st.selPath.clear(); st.selHit = -1; st.selDyn = -1;
    st.treeHoverPath.clear(); st.hoverCands.clear(); st.hoverIdx = 0;
    st.sfxPlaying = false;
    st.revealTreeSelection = true; st.previewInvalidated = true;
    ImGui::ClearActiveID();
    broadcastDocumentChanges();
    st.status = "已创建子节点：New Node，保存后写回 prefab";
    logLine(st, st.status);
}

void duplicateSelectedNode(AppState& st, int nodeId) {
    if (aiDocumentBusy(st)) { return; }
    const auto ids = selectedNodeIds(st, nodeId);
    auto error = st.editDocument->canDuplicateNodes(ids);
    if (error.empty() && !st.inspectorUi.commitAll(*st.editDocument)) error = "请先修正无效属性，再创建副本";
    if (!error.empty()) { st.status = "创建副本失败：" + error; logLine(st, st.status); return; }
    const std::string name = st.editDocument->doc.arr[nodeId].value("_name", "");
    const auto result = st.editDocument->duplicateNodes(ids);
    if (!result.error.empty()) { st.status = "创建副本失败：" + result.error; logLine(st, st.status); return; }
    // Sibling insertion changes paths; each shared view keeps its selected object ID.
    auto update = [&](AppState& view) {
        view.selPath.clear(); view.selHit = -1; view.treeHoverPath.clear(); view.hoverCands.clear(); view.hoverIdx = 0;
        view.ctxPath.clear(); view.ctxRequest.clear(); view.expandTreePath.clear(); view.expandTreePending = false;
        view.previewInvalidated = true;
    };
    if (g_session) {
        for (const auto& view : g_session->workspaces) if (view->editDocument == st.editDocument) update(*view);
    } else update(st);
    broadcastDocumentChanges();
    st.status = "已创建节点副本：" + name + "，保存后写回 prefab";
    logLine(st, st.status);
}

void deleteSelectedNode(AppState& st, int nodeId) {
    if (aiDocumentBusy(st)) { return; }
    const auto ids = selectedNodeIds(st, nodeId);
    auto error = st.editDocument->canRemoveNodes(ids);
    if (error.empty() && !st.inspectorUi.commitAll(*st.editDocument)) error = "请先修正无效属性，再删除节点";
    if (!error.empty()) { st.status = error; logLine(st, error); return; }
    const std::string name = st.editDocument->doc.arr[nodeId].value("_name", "");
    // 为每个分页记录各自主选节点的候选位置，删除后跳过本批次中消失的兄弟。
    std::map<AppState*, std::vector<int>> fallbacks;
    auto remember = [&](AppState& view) {
        auto& candidates = fallbacks[&view];
        for (int current = view.selectedNodeId; st.editDocument->validObject(current);
             current = parentNodeId(st.editDocument->doc.arr, current)) {
            const int parent = parentNodeId(st.editDocument->doc.arr, current);
            const auto siblings = childIds(st.editDocument->doc.arr, parent);
            const auto at = std::find(siblings.begin(), siblings.end(), current);
            if (at != siblings.end()) {
                for (auto it = at + 1; it != siblings.end(); ++it) candidates.push_back(*it);
                for (auto it = at; it != siblings.begin();) candidates.push_back(*--it);
            }
            if (parent >= 0) candidates.push_back(parent);
        }
    };
    if (g_session) {
        for (const auto& view : g_session->workspaces) if (view->editDocument == st.editDocument) remember(*view);
    } else remember(st);
    const auto result = st.editDocument->removeNodes(ids);
    if (!result.error.empty()) { st.status = result.error; logLine(st, result.error); return; }
    auto updateView = [&](AppState& view) {
        const bool selectedRemoved = result.nodes.count(view.selectedNodeId) != 0;
        for (int id : result.nodes) view.selectedNodes.erase(id);
        int selected = selectedRemoved ? -1 : view.selectedNodeId;
        if (selected < 0 && !view.selectedNodes.empty()) selected = view.selectedNodes.begin()->first;
        if (selected < 0) for (int candidate : fallbacks[&view])
            if (view.editDocument->validObject(candidate)) { selected = candidate; break; }
        if (view.editDocument->validObject(selected) && isNode(view.editDocument->doc.arr[selected])) {
            view.selectedNodeId = view.nodeSelectionAfterRemoval = selected;
            view.selHit = -1; view.selPath.clear();
        }
        if (selectedRemoved) {
            if (!view.inspectorDocked) view.showInspector = false;
            view.sfxPlaying = false;
        }
        repairNodeSelection(view);
        for (int id : result.removedObjects) {
            view.hiddenNodes.erase(id); view.forcedVisibleNodes.erase(id); view.sfxNodeTimes.erase(id);
        }
        view.treeHoverPath.clear(); view.hoverCands.clear(); view.hoverIdx = 0;
        view.previewInvalidated = true;
    };
    if (g_session) {
        for (const auto& view : g_session->workspaces) if (view->editDocument == st.editDocument) updateView(*view);
    } else updateView(st);
    broadcastDocumentChanges();
    st.status = "已删除节点及子树：" + name + "（" + std::to_string(result.nodes.size()) + " 个节点），保存后写回 prefab";
    logLine(st, st.status);
}

void pasteLatestNode(AppState& st, int parent) {
    auto& clipboard = g_session->nodeClipboard;
    const auto error = clipboard.refresh();
    if (!error.empty()) { st.status = error; logLine(st, error); return; }
    if (clipboard.latestBatch().empty()) { st.status = "没有已复制的节点"; logLine(st, st.status); return; }
    pasteNodeSnapshots(st, parent, clipboard.latestBatch());
}

void requestPasteMore(AppState& st, int parent) {
    st.nodePasteParent = parent; st.nodePasteParentToken = st.editDocument->objectToken(parent);
    st.nodePasteDocument = st.editDocument; st.nodePasteSelection.clear();
    st.nodePasteError.clear(); st.nodePasteRequest = true; st.nodePasteRefreshAt = 0;
}

void drawNodePastePopup(AppState& st) {
    if (st.nodePasteRequest) { st.nodePasteRequest = false; ImGui::OpenPopup("粘贴更多节点"); }
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(860.0f * g_uiScale, viewport->WorkSize.x * 0.9f),
        std::min(480.0f * g_uiScale, viewport->WorkSize.y * 0.85f)), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(540.0f * g_uiScale, viewport->WorkSize.x * 0.9f),
        std::min(320.0f * g_uiScale, viewport->WorkSize.y * 0.85f)), viewport->WorkSize);
    bool open = true;
    if (!ImGui::BeginPopupModal("粘贴更多节点", &open, ImGuiWindowFlags_NoSavedSettings)) return;
    auto& clipboard = g_session->nodeClipboard;
    auto refresh = [&]() {
        st.nodeClipboardError = clipboard.refresh(); st.nodePasteRefreshAt = GetTickCount64() + 500;
        if (st.nodeClipboardError.empty()) {
            std::set<std::string> live;
            for (const auto& entry : clipboard.entries()) live.insert(entry.entryId);
            for (auto it = st.nodePasteSelection.begin(); it != st.nodePasteSelection.end();)
                if (!live.count(*it)) it = st.nodePasteSelection.erase(it); else ++it;
        }
    };
    if (GetTickCount64() >= st.nodePasteRefreshAt) refresh();
    const bool targetValid = st.editDocument == st.nodePasteDocument.lock() && st.editDocument->validObject(st.nodePasteParent)
        && st.editDocument->objectToken(st.nodePasteParent) == st.nodePasteParentToken;
    ImGui::TextUnformatted("已复制节点");
    ImGui::SameLine();
    ImGui::BeginDisabled(!st.nodeClipboardError.empty() || clipboard.entries().empty());
    if (ImGui::Button("清空", ImVec2(ui::dialogButtonTextWidth("清空") + ImGui::GetStyle().FramePadding.x * 2, 0))) {
        st.nodeClipboardError = clipboard.clear(); st.nodePasteSelection.clear();
    }
    recordUiControl(st, "node-clipboard-clear");
    ImGui::EndDisabled();
    const std::string message = !targetValid ? "粘贴目标已失效，请关闭弹窗重新选择节点" :
        !st.nodeClipboardError.empty() ? st.nodeClipboardError : !st.nodePasteError.empty() ? st.nodePasteError :
        "目标：" + nodePath(st.editDocument->doc.arr, st.nodePasteParent);
    const float footer = ImGui::CalcTextSize(message.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y +
        ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2;
    if (ImGui::BeginTable("##node-copy-history", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
        ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable, ImVec2(0, std::max(60.0f * g_uiScale, ImGui::GetContentRegionAvail().y - footer)))) {
        ImGui::TableSetupColumn("节点名称", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("来源预制", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("节点路径", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("复制时间", ImGuiTableColumnFlags_WidthFixed, 166.0f * g_uiScale);
        ImGui::TableSetupScrollFreeze(0, 1); ImGui::TableHeadersRow();
        if (st.nodeClipboardError.empty()) for (const auto& entry : clipboard.entries()) {
            ImGui::PushID(entry.entryId.c_str());
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            bool checked = st.nodePasteSelection.count(entry.entryId) != 0;
            if (ui::checkbox(entry.nodeName.empty() ? "(未命名)" : entry.nodeName.c_str(), &checked, g_uiScale)) {
                if (checked) st.nodePasteSelection.insert(entry.entryId); else st.nodePasteSelection.erase(entry.entryId);
            }
            recordUiControl(st, "node-paste-choice:" + entry.entryId);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", entry.nodeName.c_str());
            ImGui::TableSetColumnIndex(1);
            const bool untitledSource = entry.sourcePath.rfind("untitled:", 0) == 0;
            ImGui::TextUnformatted(untitledSource ? "未命名预制" : u8path(entry.sourcePath).stem().u8string().c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", untitledSource ? "未命名预制" : entry.sourcePath.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(entry.sourceNodePath.c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", entry.sourceNodePath.c_str());
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(entry.copiedAt.c_str());
            ImGui::PopID();
        }
        if (st.nodeClipboardError.empty() && clipboard.entries().empty()) {
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("没有已复制的节点");
        }
        ImGui::EndTable();
    }
    ImGui::TextWrapped("%s", message.c_str());
    const ui::DialogButton buttons[] = {
        {"粘贴所选", "node-paste-confirm", ui::kPrimaryButton, targetValid && st.nodeClipboardError.empty() && !st.nodePasteSelection.empty()},
        {"取消", "node-paste-cancel"}};
    const int clicked = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons);
    if (clicked == 0) {
        const auto selection = st.nodePasteSelection;
        refresh();
        if (st.nodeClipboardError.empty()) {
            std::vector<inspector::NodeSnapshot> selected;
            for (const auto& entry : clipboard.entries()) if (selection.count(entry.entryId)) selected.push_back(entry);
            if (selected.size() != selection.size()) st.nodePasteError = "所选历史已被其他窗口清除，请重新选择";
            else if (pasteNodeSnapshots(st, st.nodePasteParent, selected)) ImGui::CloseCurrentPopup();
        }
    } else if (clicked == 1 || !open || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void requestNodeMove(AppState& st, int nodeId, int target, inspector::NodeMovePlacement placement) {
    st.nodeMoveRequest = {{st.workspaceId, st.editDocument.get(), st.editDocument->objectToken(nodeId), nodeId},
        target, st.editDocument->objectToken(target), placement};
    for (int id : selectedNodeIds(st, nodeId)) st.nodeMoveRequest.nodes[id] = st.editDocument->objectToken(id);
}
void requestNodeStep(AppState& st, int nodeId, int step) {
    if (isTempReference(st, nodeId)) { stepTempReference(st, nodeId, step); return; }
    if (st.selectedNodes.size() <= 1) {
        st.references.reconcile(*st.editDocument);
        const auto siblings = st.references.children(*st.editDocument, parentNodeId(st.editDocument->doc.arr, nodeId));
        auto at = std::find(siblings.begin(), siblings.end(), nodeId);
        if (at != siblings.end()) {
            const int index = int(at - siblings.begin()) + step;
            if (index >= 0 && index < int(siblings.size()) && isTempReference(st, siblings[index])) {
                st.references.move(*st.editDocument, siblings[index], nodeId, step < 0 ?
                    inspector::NodeMovePlacement::After : inspector::NodeMovePlacement::Before);
                st.previewInvalidated = true; return;
            }
        }
    }
    if (!st.editDocument->canStepNodes(selectedNodeIds(st, nodeId), step)) return;
    requestNodeMove(st, nodeId, nodeId, inspector::NodeMovePlacement::AsChild);
    st.nodeMoveRequest.step = step;
}
bool canStepPreviewSelection(const AppState& st, int id, int step) {
    if (isTempReference(st, id)) return canStepTempReference(st, id, step);
    if (st.selectedNodes.size() <= 1 && id != rootId(st.editDocument->doc.arr)) {
        const auto siblings = st.references.children(*st.editDocument, parentNodeId(st.editDocument->doc.arr, id));
        const auto at = std::find(siblings.begin(), siblings.end(), id);
        if (at != siblings.end()) return step < 0 ? at != siblings.begin() : at + 1 != siblings.end();
    }
    return st.editDocument->canStepNodes(selectedNodeIds(st, id), step);
}
bool validNodeDrag(const AppState& st, const NodeDragPayload& source) {
    if (source.workspace != st.workspaceId || source.document != st.editDocument.get() || !source.token) return false;
    if (isTempReference(st, source.node)) {
        if (nodeSelectionToken(st, source.node) != source.token) return false;
    } else if (!st.editDocument->validObject(source.node) ||
               st.editDocument->objectToken(source.node) != source.token ||
               !isNode(st.editDocument->doc.arr[source.node])) return false;
    if (source.batch) {
        if (source.batch != st.nodeDragBatch || st.draggedNodes.empty()) return false;
        for (const auto& node : st.draggedNodes)
            if (!node.second || nodeSelectionToken(st, node.first) != node.second) return false;
    }
    return true;
}
int tempReferenceParent(const AppState& st, int id) {
    if (const auto* temp = tempReference(st, id)) return temp->parentId;
    return parentNodeId(st.editDocument->doc.arr, id);
}
void moveTempReference(AppState& st, int sourceId, int targetId, inspector::NodeMovePlacement placement) {
    if (st.references.move(*st.editDocument, sourceId, targetId, placement)) {
        st.previewInvalidated = true; st.revealTreeSelection = true;
        if (placement == inspector::NodeMovePlacement::AsChild)
            st.treeNodeOpen[nodeSelectionToken(st, targetId)] = true;
    }
}
struct ReferenceDrop {
    std::vector<int> order;
    int parent = -1, target = -1;
    inspector::NodeMovePlacement placement = inspector::NodeMovePlacement::AsChild;
    std::string error;
};
ReferenceDrop resolveReferenceDrop(const AppState& st, const std::vector<int>& ids, int target,
                                  inspector::NodeMovePlacement placement) {
    ReferenceDrop out;
    if (placement == inspector::NodeMovePlacement::AsChild) {
        out.error = "普通节点不能作为临时参考图的子节点"; return out;
    }
    out.parent = st.references.parent(*st.editDocument, target);
    if (isTempReference(st, out.parent)) { out.error = "普通节点不能挂到临时参考图下"; return out; }
    out.order = st.references.children(*st.editDocument, out.parent);
    for (int id : ids) out.order.erase(std::remove(out.order.begin(), out.order.end(), id), out.order.end());
    auto at = std::find(out.order.begin(), out.order.end(), target);
    if (at == out.order.end()) { out.error = "目标已失效"; return out; }
    if (placement == inspector::NodeMovePlacement::After) ++at;
    const int index = int(at-out.order.begin());
    out.order.insert(at, ids.begin(), ids.end());
    out.target = out.parent;
    for (size_t i=index+ids.size();i<out.order.size();++i) if (!isTempReference(st, out.order[i])) {
        out.target = out.order[i]; out.placement = inspector::NodeMovePlacement::Before; break;
    }
    out.error = st.editDocument->canMoveNodes(ids, out.target, out.placement);
    return out;
}
void performNodeMove(AppState& st) {
    if (aiDocumentBusy(st)) { st.nodeMoveRequest = {}; return; }
    const auto request = st.nodeMoveRequest; st.nodeMoveRequest = {};
    if (!validNodeDrag(st, request.source) || !request.targetToken ||
        nodeSelectionToken(st, request.target) != request.targetToken) return;
    std::vector<int> ids;
    for (const auto& node : request.nodes) {
        if (!node.second || st.editDocument->objectToken(node.first) != node.second) return;
        ids.push_back(node.first);
    }
    if (!st.inspectorUi.commitAll(*st.editDocument)) {
        st.status = "节点移动失败：请先修正无效属性"; logLine(st, st.status); return;
    }
    ReferenceDrop drop;
    const bool toReference = isTempReference(st, request.target);
    if (toReference) {
        drop = resolveReferenceDrop(st, ids, request.target, request.placement);
        if (!drop.error.empty()) { st.status = drop.error; return; }
    }
    const auto result = request.step ? st.editDocument->stepNodes(ids, request.step) :
        st.editDocument->moveNodes(ids, toReference ? drop.target : request.target,
                                   toReference ? drop.placement : request.placement);
    if (!result.error.empty()) { st.status = "节点移动失败：" + result.error; logLine(st, st.status); return; }
    if (toReference) {
        st.references.reconcile(*st.editDocument);
        auto& order = st.references.orders[drop.parent]; order.clear();
        for (int id : drop.order) order.push_back({id, nodeSelectionToken(st, id)});
    }
    if (!result.changed && !toReference) return;
    auto update = [&](AppState& view) {
        view.selPath.clear(); view.selHit = -1; view.treeHoverPath.clear(); view.hoverCands.clear(); view.hoverIdx = 0;
        view.ctxPath.clear(); view.ctxRequest.clear(); view.expandTreePath.clear(); view.expandTreePending = false;
        view.previewInvalidated = true;
    };
    if (g_session) {
        for (const auto& view : g_session->workspaces) if (view->editDocument == st.editDocument) update(*view);
    } else update(st);
    repairNodeSelection(st); st.revealTreeSelection = true;
    if (!request.step && request.placement == inspector::NodeMovePlacement::AsChild)
        st.treeNodeOpen[request.targetToken] = true;
    ImGui::ClearActiveID();
    broadcastDocumentChanges();
    st.status = "已移动节点：" + st.editDocument->doc.arr[request.source.node].value("_name", "") + "，保存后写回 prefab";
    logLine(st, st.status);
}

// ---- 节点树和画布共用的右键菜单 ----
void nodeContextMenu(AppState& st) {
    if (!st.ctxRequest.empty()) {
        st.ctxPath = st.ctxRequest;
        st.ctxRequest.clear();
        st.nodeClipboardError = g_session->nodeClipboard.refresh();
        ImGui::OpenPopup("##node_ctx");
    }
    if (!ImGui::BeginPopup("##node_ctx")) return;
    const std::string name = nodeNameOf(st, st.ctxPath);
    const int itemIndex = nodeItemIndexOf(st, st.ctxPath);
    ImGui::TextColored(ImColor(palette::kTextFaint), "%s  (idx=%d)",
                       name.empty() ? "(unnamed)" : name.c_str(), itemIndex);
    if (st.selectedNodes.size() > 1) ImGui::Text("已选 %d 个节点", int(st.selectedNodes.size()));
    ImGui::Separator();
    const bool temp = isTempReference(st, itemIndex);
    const bool valid = temp || (st.editDocument->validObject(itemIndex) && isNode(st.editDocument->doc.arr[itemIndex]));
    if (!temp) {
        if (ImGui::MenuItem("创建节点", nullptr, false, valid)) createChildNode(st, itemIndex);
        recordUiControl(st, "node-create");
        if (ImGui::MenuItem("另存节点为prefab", nullptr, false, valid)) saveNodeAsPrefab(st, st.ctxPath);
        recordUiControl(st, "node-save-prefab");
    }
    if (ImGui::MenuItem("创建参考图节点", nullptr, false, valid)) createTempReference(st, itemIndex);
    recordUiControl(st, "node-create-reference");
    if (temp && ImGui::IsItemHovered()) ImGui::SetTooltip("此节点是临时节点，用来显示参考图，不会保存到prefab中");
    if (temp) {
        if (ImGui::MenuItem("上移", "Ctrl+↑", false, canStepTempReference(st, itemIndex, -1))) stepTempReference(st, itemIndex, -1);
        recordUiControl(st, "node-reference-move-up");
        if (ImGui::MenuItem("下移", "Ctrl+↓", false, canStepTempReference(st, itemIndex, 1))) stepTempReference(st, itemIndex, 1);
        recordUiControl(st, "node-reference-move-down");
        if (ImGui::MenuItem("删除临时参考图")) removeTempReference(st, itemIndex);
        recordUiControl(st, "node-delete-reference");
        ImGui::Separator();
        ImGui::EndPopup();
        return;
    }
    ImGui::Separator();
    recordUiControl(st, "node-create-separator");
    const auto ids = selectedNodeIds(st, itemIndex);
    const auto deletionError = st.editDocument->canRemoveNodes(ids);
    if (ImGui::MenuItem("复制", "Ctrl+C", false, valid)) copyNodeToCocos(st, st.ctxPath);
    recordUiControl(st, "node-copy");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ids.size() > 1 ? "批量复制节点，可在本工具各窗口间粘贴" : "复制节点，可粘贴到UI编辑器和本工具，同时复制名称");
    if (ImGui::MenuItem("剪切", "Ctrl+X", false, valid && deletionError.empty())) cutNodeToCocos(st, st.ctxPath);
    recordUiControl(st, "node-cut");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !deletionError.empty())
        ImGui::SetTooltip("%s", deletionError.c_str());
    const auto duplicationError = st.editDocument->canDuplicateNodes(ids);
    if (ImGui::MenuItem("创建副本", "Ctrl+D", false, duplicationError.empty())) duplicateSelectedNode(st, itemIndex);
    recordUiControl(st, "node-duplicate");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", duplicationError.empty() ? "在当前节点后创建同层级副本，保留原选中项" : duplicationError.c_str());
    if (ImGui::MenuItem("粘贴", "Ctrl+V", false, valid && st.nodeClipboardError.empty() && !g_session->nodeClipboard.latestBatch().empty()))
        pasteLatestNode(st, itemIndex);
    recordUiControl(st, "node-paste");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !st.nodeClipboardError.empty())
        ImGui::SetTooltip("%s", st.nodeClipboardError.c_str());
    if (ImGui::MenuItem("粘贴更多", nullptr, false, valid)) requestPasteMore(st, itemIndex);
    recordUiControl(st, "node-paste-more");
    if (ImGui::MenuItem("删除", "Del", false, deletionError.empty())) deleteSelectedNode(st, itemIndex);
    recordUiControl(st, "node-delete");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !deletionError.empty())
        ImGui::SetTooltip("%s", deletionError.c_str());
    const bool previous = canStepPreviewSelection(st, itemIndex, -1), next = canStepPreviewSelection(st, itemIndex, 1);
    if (ImGui::MenuItem("上移", "Ctrl+↑", false, previous)) requestNodeStep(st, itemIndex, -1);
    recordUiControl(st, "node-move-up");
    if (ImGui::MenuItem("下移", "Ctrl+↓", false, next)) requestNodeStep(st, itemIndex, 1);
    recordUiControl(st, "node-move-down");
    ImGui::Separator();
    if (ImGui::MenuItem("导出png")) exportNodePng(st, st.ctxPath, "raw");
    if (ImGui::MenuItem("导出png（9宫图拉伸后）"))
        exportNodePng(st, st.ctxPath, "stretched_9slice");
    ImGui::Separator();
    std::error_code dirEc;
    const bool nodePngDirExists =
        std::filesystem::is_directory(u8path(nodePngOutputDir()), dirEc);
    if (ImGui::MenuItem("打开切图所在目录", nullptr, false, nodePngDirExists))
        openDirNative(nodePngOutputDir());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (nodePngDirExists) ImGui::SetTooltip("%s", nodePngOutputDir().c_str());
        else ImGui::SetTooltip("还没有导出过节点切图，目录尚未生成");
    }
    ImGui::EndPopup();
}

// ---------------- 预览状态（跨实例传递）+ 新开实例打开动态控件 ----------------
// 对应 gui.py 的 _current_preview_state / _preview_state_to_arg：
// 新开实例时把父窗口的预览选项传过去（键名沿用原版；原版另有 show_hierarchy /
// auto_zoom_small_widgets，本版节点树常驻且无小控件自动缩放，故不参与传递）。
ordered_json buildPreviewStateJson(const AppState& st) {
    ordered_json s = ordered_json::object();
    s["sprites"] = st.sprites;
    s["show_background"] = st.showBackground;
    s["show_text"] = !st.noText;
    s["wireframe"] = st.showWireframe;
    s["names"] = st.showNames;
    s["lua"] = st.injectLua;
    s["prefer_visible_renderable"] = st.preferVisibleRenderable;
    s["hide_dynamic_border"] = !st.dynamicOverlay;
    s["cocos_canvas"] = st.cocosCanvas;
    s["show_ruler"] = st.showRuler;
    char zoom[32];
    std::snprintf(zoom, sizeof(zoom), "%.4f", static_cast<double>(st.zoom));
    s["scale"] = zoom;
    return s;
}

void applyPreviewState(AppState& st, const ordered_json& s) {
    if (!s.is_object()) return;
    auto asBool = [&](const char* key, bool fallback) {
        const ordered_json& v = pr::member(s, key);
        if (v.is_boolean()) return v.get<bool>();
        if (v.is_number()) return v.get<double>() != 0.0;
        return fallback;
    };
    st.sprites = asBool("sprites", st.sprites);
    st.showBackground = asBool("show_background", st.showBackground);
    st.noText = !asBool("show_text", !st.noText);
    st.showWireframe = asBool("wireframe", st.showWireframe);
    st.showNames = asBool("names", st.showNames);
    st.injectLua = asBool("lua", st.injectLua);
    st.preferVisibleRenderable = asBool("prefer_visible_renderable", false);
    st.dynamicOverlay = !asBool("hide_dynamic_border", !st.dynamicOverlay);
    st.cocosCanvas = asBool("cocos_canvas", st.cocosCanvas);
    st.showRuler = asBool("show_ruler", st.showRuler);
    const ordered_json& sc = pr::member(s, "scale");
    if (sc.is_number()) {
        st.zoom = static_cast<float>(sc.get<double>());
    } else if (sc.is_string()) {
        st.zoom = static_cast<float>(std::atof(sc.get<std::string>().c_str()));
    }
    if (st.zoom < 0.01f) st.zoom = 1.0f;
}

// MSVC 文档的 Windows 命令行参数转义（正确处理内层引号与结尾反斜杠）
std::wstring quoteWindowsArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') { ++it; ++backslashes; }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

// ---------------- 启动自更新 ----------------
// 与 Python 版保持相同的交互语义：启动 GUI 时静默检查共享 exe，发现较新版本后
// 先复制到临时目录，再由独立 PowerShell 进程等待当前进程退出、覆盖并重启。
constexpr wchar_t kUpdateSourceExe[] =
    LR"(\\10.11.8.239\剑网3ui共享库\共享软件\剑网三界面辅助工具\vk_ui_editor.exe)";

std::wstring modulePathW() {
    std::vector<wchar_t> buffer(32768);
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size() - 1) return std::wstring(buffer.data(), length);
        if (buffer.size() >= 1u << 20) return {};
        buffer.resize(buffer.size() * 2);
    }
}

bool sameFilePath(const std::filesystem::path& left, const std::filesystem::path& right) {
    std::error_code ec;
    if (std::filesystem::equivalent(left, right, ec) && !ec) return true;
    ec.clear();
    const auto leftAbs = std::filesystem::absolute(left, ec).lexically_normal();
    if (ec) return false;
    ec.clear();
    const auto rightAbs = std::filesystem::absolute(right, ec).lexically_normal();
    if (ec) return false;
    return _wcsicmp(leftAbs.c_str(), rightAbs.c_str()) == 0;
}

bool stageUpdateExe(const std::filesystem::path& source, std::filesystem::path& staged) {
    wchar_t tempBuffer[MAX_PATH]{};
    const DWORD length = GetTempPathW(_countof(tempBuffer), tempBuffer);
    if (length == 0 || length >= _countof(tempBuffer)) return false;
    const std::filesystem::path updateDir =
        std::filesystem::path(tempBuffer) / L"vk_ui_editor_update";
    std::error_code ec;
    std::filesystem::create_directories(updateDir, ec);
    if (ec) return false;
    staged = updateDir / (L"vk_ui_editor-" + std::to_wstring(GetCurrentProcessId()) +
                          L"-" + std::to_wstring(GetTickCount64()) + L".exe");
    if (!CopyFileW(source.c_str(), staged.c_str(), FALSE)) {
        staged.clear();
        return false;
    }
    return true;
}

std::wstring powershellSingleQuote(const std::wstring& value) {
    std::wstring quoted = L"'";
    for (const wchar_t c : value) {
        quoted.push_back(c);
        if (c == L'\'') quoted.push_back(L'\'');
    }
    quoted.push_back(L'\'');
    return quoted;
}

bool launchUpdateHelper(const std::filesystem::path& current, const std::filesystem::path& staged) {
    const std::wstring script =
        L"$ErrorActionPreference='SilentlyContinue'; "
        L"$pidToWait=" + std::to_wstring(GetCurrentProcessId()) + L"; "
        L"$target=" + powershellSingleQuote(current.wstring()) + L"; "
        L"$source=" + powershellSingleQuote(staged.wstring()) + L"; "
        L"$workdir=" + powershellSingleQuote(current.parent_path().wstring()) + L"; "
        L"try { Wait-Process -Id $pidToWait -Timeout 30 -ErrorAction SilentlyContinue } catch {}; "
        L"$copied=$false; "
        L"for ($i=0; $i -lt 20; $i++) { "
        L"try { Copy-Item -LiteralPath $source -Destination $target -Force -ErrorAction Stop; "
        L"$copied=$true; break } catch { Start-Sleep -Milliseconds 500 } }; "
        L"if ($copied) { try { Start-Process -FilePath $target -WorkingDirectory $workdir } catch {} }; "
        L"try { Remove-Item -LiteralPath $source -Force } catch {}";
    std::wstring command = quoteWindowsArg(L"powershell.exe") +
        L" -NoLogo -NoProfile -NonInteractive -WindowStyle Hidden -Command " +
        quoteWindowsArg(script);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');
    const BOOL created = CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    if (!created) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

bool restartForAvailableUpdate() {
    const std::wstring currentText = modulePathW();
    if (currentText.empty()) return false;
    const std::filesystem::path current(currentText);
    const std::filesystem::path source(kUpdateSourceExe);
    if (sameFilePath(current, source)) return false;
    std::error_code ec;
    const auto sourceTime = std::filesystem::last_write_time(source, ec);
    if (ec) return false;
    ec.clear();
    const auto currentTime = std::filesystem::last_write_time(current, ec);
    if (ec || sourceTime <= currentTime) return false;
    std::filesystem::path staged;
    if (!stageUpdateExe(source, staged)) return false;
    if (launchUpdateHelper(current, staged)) return true;
    std::error_code removeEc;
    std::filesystem::remove(staged, removeEc);
    return false;
}

std::string exePathU8() {
    wchar_t buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return "";
    return std::filesystem::path(std::wstring(buf, n)).u8string();
}

// 对应 gui.py._open_dynamic_widget_external：**新运行一个本工具实例**打开该动态控件。
// 子实例带 --prefab-root 与 --no-state（原版靠「带初始 prefab 时禁用状态保存」达到同样目的，
// 避免子窗口退出时覆盖父窗口的 gui_state.json），并用 --preview-state 继承当前预览选项。
void openDynamicWidgetNewInstance(const AppState& st, const DynamicRow& row) {
    const std::string target = row.path.empty() ? row.luaPath : row.path;
    std::error_code ec;
    if (target.empty()
        || !std::filesystem::is_regular_file(std::filesystem::path(u8path(target).wstring()), ec)) {
        return;   // 调用方按原版文案报「动态 Widget 文件不存在」
    }
    const std::string exe = exePathU8();
    if (exe.empty()) return;
    std::wstring args = quoteWindowsArg(u8path(exe).wstring());
    args += L" " + quoteWindowsArg(L"--open") + L" " + quoteWindowsArg(u8path(target).wstring());
    if (!st.prefabRoot.empty()) {
        args += L" " + quoteWindowsArg(L"--prefab-root") + L" " +
                quoteWindowsArg(u8path(st.prefabRoot).wstring());
    }
    args += L" " + quoteWindowsArg(L"--no-state");
    const std::string stateJson = buildPreviewStateJson(st).dump(-1);
    args += L" " + quoteWindowsArg(L"--preview-state") + L" " +
            quoteWindowsArg(u8path(stateJson).wstring());
    if (!st.spawnProbe.empty()) {
        args += L" " + quoteWindowsArg(L"--probe-dump") + L" " +
                quoteWindowsArg(u8path(st.spawnProbe).wstring());
    }
    const std::wstring exeW = u8path(exe).wstring();
    const std::wstring cwdW = u8path(exeDir()).wstring();
    const HINSTANCE rc = ShellExecuteW(nullptr, L"open", exeW.c_str(), args.c_str(),
                                       cwdW.empty() ? nullptr : cwdW.c_str(), SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(rc) <= 32) {
        throw std::runtime_error("ShellExecuteW 失败 code=" +
                                 std::to_string(static_cast<long long>(
                                     reinterpret_cast<INT_PTR>(rc))));
    }
}

// 选中动态 Widget 行：联动选中其宿主节点（对应 _select_dynamic_widget → _select_dynamic_widget_host_node）
void selectDynamicRow(AppState& st, int i) {
    if (i < 0 || i >= static_cast<int>(st.dynRows.size())) return;
    st.selDyn = i;
    const DynamicRow& r = st.dynRows[i];
    st.status = "动态 Widget：" + r.name + "（宿主 " + r.host + "）";
    if (r.hostItemIndex < 0) return;
    std::vector<int> p{0};
    if (!findPathByItemIndex(st.skeleton, p, r.hostItemIndex)) {
        logLine(st, "动态 Widget 宿主节点未在当前骨架中找到：" + r.host);
        return;
    }
    selectByPath(st, p);
    if (st.selPath != p) st.selPath = p;   // 宿主被隐藏时仍高亮树节点
}

// 动态 Widget 右键菜单（对应 _show_dynamic_widget_context_menu）
void dynamicContextMenu(AppState& st) {
    if (st.dynCtxRequest >= 0) {
        st.dynCtxIndex = st.dynCtxRequest;
        st.dynCtxRequest = -1;
        ImGui::OpenPopup("##dyn_ctx");
    }
    if (!ImGui::BeginPopup("##dyn_ctx")) return;
    if (st.dynCtxIndex >= 0 && st.dynCtxIndex < static_cast<int>(st.dynRows.size())) {
        const DynamicRow& r = st.dynRows[st.dynCtxIndex];
        ImGui::TextColored(ImColor(palette::kTextFaint), "%s", r.name.c_str());
        ImGui::Separator();
        // 文案与顺序同原版 _show_dynamic_widget_context_menu：「打开」在前，「复制名称」在后
        if (ImGui::MenuItem("打开")) {
            const std::string target = r.path.empty() ? r.luaPath : r.path;
            std::error_code ec;
            if (target.empty()
                || !std::filesystem::is_regular_file(
                       std::filesystem::path(u8path(target).wstring()), ec)) {
                st.status = "动态 Widget 文件不存在: " + r.name;
                logLine(st, "[DynamicWidget][WARN] file not found: " + target);
            } else {
                try {
                    requestWorkspace("new", st.workspaceId, target);
                    st.status = "已在新分页打开动态 Widget: " + r.name;
                    logLine(st, st.status);
                } catch (const std::exception& e) {
                    st.status = "打开动态 Widget 失败: " + r.name;
                    logLine(st, std::string("[DynamicWidget][WARN] launch failed: ") + e.what());
                }
            }
        }
        recordUiControl(st, "dynamic-open");
        if (ImGui::MenuItem("复制名称")) ImGui::SetClipboardText(r.name.c_str());
    }
    ImGui::EndPopup();
}

// ---------------- 字体 ----------------
// 图集基准字号（= 原 16px × 1.2，用户要求默认字大一点）：实际像素 = 它 × 界面缩放。
// 它不参与界面缩放，只是让各缩放档位下的字都大 20%（窗口与控件尺寸不受影响）。
const float kBaseFontPx = 16.0f * 1.2f;

// 字号取 kBaseFontPx；实际像素 = 它 × 界面缩放
// （1.92 起字形按最终尺寸按需重光栅，所以这里给的是「96 DPI / 缩放 1.0」下的基准）。
void loadCjkFont() {
    ImGuiIO& io = ImGui::GetIO();
    const char* candidates[] = {"C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/simhei.ttf",
                                "C:/Windows/Fonts/simsun.ttc"};
    ImFontConfig cfg;
    cfg.FontNo = 0;
    for (const char* path : candidates) {
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) continue;
        if (io.Fonts->AddFontFromFileTTF(path, kBaseFontPx, &cfg,
                                         io.Fonts->GetGlyphRangesChineseSimplifiedCommon()) != nullptr) {
            return;
        }
    }
    io.Fonts->AddFontDefault();
    ImGui::GetStyle().FontSizeBase = kBaseFontPx;   // 兜底字体（13px）也要按同一基准
}

void applyStyle() {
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

// ---------------- 界面缩放（DPI）----------------
// 4K 屏上如果只声明 DPI 感知而不做适配，字会小到看不清：本程序原先字体固定 16px、
// 控件尺寸固定像素、窗口固定 1500x950。
// 现在按显示器 DPI 统一缩放：
//   * 字体：`style.FontScaleMain`（1.92 起取代 io.FontGlobalScale；字形按最终尺寸**按需重光栅**，
//     无需重建图集，改倍数即时生效）
//   * 控件尺寸/内边距/滚动条等：`style.ScaleAllSizes(scale)`
//   * 窗口：按 `1500*scale x 950*scale` 创建（物理像素，与 D3D11 后备缓冲 1:1）
//   * 面板宽度：随 scale 初始化，DPI 变化时按比例跟随
// 可用 `--ui-scale <f>` 强制指定（测试/出图用来固定尺寸）。
//
// 最终缩放 = 基准（DPI/--ui-scale）× 用户微调（Ctrl+`+` / Ctrl+`-`，Ctrl+`0` 复位）：
// 窗口按最终缩放同步调整（口径同启动时的 `1500*scale x 950*scale`，并夹到显示器工作区；
// 窗口已最大化/最小化时不动它），否则内容放大后顶部工具条会被窗口挤掉；
// 拖到另一块屏时 `WM_DPICHANGED` 只换基准，用户的倍数得以保留。
// （基准**字号**见上面 kBaseFontPx：比原 16px 大 20%，且不参与界面缩放。）
float g_uiScale = 1.0f;        // 当前界面缩放 = g_uiScaleBase × g_uiScaleUser
float g_uiScaleBase = 1.0f;    // 基准：显示器 DPI（或 --ui-scale）
float g_uiScaleUser = 1.0f;    // 用户微调倍数（Ctrl+`+` / Ctrl+`-`）
const float kUiScaleUserMin = 0.5f;
const float kUiScaleUserMax = 4.0f;
const float kUiScaleUserStep = 1.1f;
HWND g_hwnd = nullptr;         // 主窗口（用户微调缩放时要按比例改窗口大小）
bool g_pendingWindowFit = false;   // 待调整窗口尺寸（在帧间处理，避免帧中途换后备缓冲）

float queryDpiScale(HWND hwnd) {
    // 后端助手内部动态加载 shcore，不需要 Windows SDK 头；异常值一律回落到 1.0
    const float s = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
    return (s > 0.01f && s < 8.0f) ? s : 1.0f;
}

// ---------------- 默认窗口尺寸：让预览画布区 = 渲染画布大小 ----------------
// 渲染画布固定 1600x900（renderPrefab 的 po.canvasW/H），所以「预览区 = 画布大小」是个能精确对齐的
// 目标。窗口尺寸不再是「基准尺寸×缩放」，而是「目标画布区 + 界面占用×缩放」——这样在任意 DPI/缩放档
// 打开，画布区都 = 目标大小（屏幕放不下时由下面的工作区夹取收窄）。
// 注：适配窗口留 2% 边距（min(...)×0.98），故画布区取 1600/0.98=1634、900/0.98=920，适配缩放
// 即为 1.00——预览按原始像素显示（正好 1600x900），四周留约 2% 余量。
// kStageOverhead* 是 96 DPI 下「窗口客户区 → 画布区」除窗框外的占用合计（实测校准）：
//   宽度 = 左右面板各 300 + 两侧内边距/分隔条/间距；高度沿用原菜单栏/搜索行 + 画布工具条 + 底部预留。
//   搜索栏移入列表后保留默认窗口尺寸，原顶部搜索行释放的高度归预览区。
// 改了面板宽度、kFooterBaseH 或顶部行数后需要重新校准这两个值。
constexpr float kPreviewCanvasW = 1634.0f;   // ≈1600/0.98：适配留 2% 边距(×0.98)、画布区放大 2% 相抵，
constexpr float kPreviewCanvasH = 920.0f;    // ≈900/0.98  适配缩放落在 1.00（实测 1.0008），预览按原始像素显示
constexpr float kStageOverheadW = 648.0f;
constexpr float kStageOverheadH = 203.0f;    // 保留原默认窗口高度，移除信息行释放的高度归预览区
constexpr float kFrameEstimateW = 22.0f;     // 窗框估算；窗口已存在时用实测值（见 windowSizeForScale）
constexpr float kFrameEstimateH = 56.0f;

// 把窗口按目标尺寸放到主显示器工作区正中（放不下时由 windowSizeForScale 先夹过，这里只负责居中）
void centeredWindowPos(int w, int h, int& x, int& y) {
    x = 60;
    y = 40;   // 拿不到工作区信息时的回落
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
        y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2;
    }
}

// 窗口尺寸（物理像素）= 目标画布区 + 界面占用×缩放 + 窗框；超出显示器工作区就夹到工作区内
// （缩放比不变，只是窗口小一点——4K 屏 300% 下必然如此）
void windowSizeForScale(float scale, int& w, int& h) {
    const float clientW = kPreviewCanvasW + kStageOverheadW * scale;
    const float clientH = kPreviewCanvasH + kStageOverheadH * scale;
    float frameW = kFrameEstimateW;
    float frameH = kFrameEstimateH;
    RECT wr{}, cr{};
    if (g_hwnd != nullptr && GetWindowRect(g_hwnd, &wr) && GetClientRect(g_hwnd, &cr)) {
        // 窗口已存在：用实测窗框，免得估算偏差把画布挤小或撑大
        frameW = static_cast<float>((wr.right - wr.left) - (cr.right - cr.left));
        frameH = static_cast<float>((wr.bottom - wr.top) - (cr.bottom - cr.top));
    }
    w = static_cast<int>(clientW + frameW + 0.5f);
    h = static_cast<int>(clientH + frameH + 0.5f);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        const int maxW = (mi.rcWork.right - mi.rcWork.left) - 40;
        const int maxH = (mi.rcWork.bottom - mi.rcWork.top) - 40;
        if (maxW > 320 && w > maxW) w = maxW;
        if (maxH > 240 && h > maxH) h = maxH;
    }
}

// 按当前缩放调整窗口大小（保持左上角不动；最大化/最小化时不打扰用户）
void fitWindowToUiScale() {
    if (g_hwnd == nullptr || IsZoomed(g_hwnd) || IsIconic(g_hwnd)) return;
    RECT rc{};
    if (!GetWindowRect(g_hwnd, &rc)) return;
    int w = 0, h = 0;
    windowSizeForScale(g_uiScale, w, h);
    SetWindowPos(g_hwnd, nullptr, rc.left, rc.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

// ImGuiStyle::ScaleAllSizes 对每个字段都做 ImTrunc 取整并按**当前值**累乘，而 applyStyle()
// 只复位它显式设置的那几个字段，其余字段（IndentSpacing / WindowMinSize / GrabMinSize /
// CellPadding / ItemInnerSpacing …）在「先放大再缩小」后回不到原值：
// 例 IndentSpacing 21 →(×1.1 取整) 23 →(×1/1.1) 仍是 23，多轮之后整体比例就乱了。
// 故这里存档一份**未缩放**的基准样式，每次改缩放都从它出发再 ScaleAllSizes，
// 保证同一个 scale 永远得到同一组尺寸。
ImGuiStyle g_baseStyle;
bool g_baseStyleReady = false;

void applyUiScale(float scale) {
    if (!(scale > 0.01f && scale < 8.0f)) scale = 1.0f;
    applyStyle();                       // 颜色 + 本程序显式指定的基准尺寸
    ImGuiStyle& s = ImGui::GetStyle();
    if (!g_baseStyleReady) {
        g_baseStyle = s;                // 首次：存档未缩放的基准（含颜色）
        g_baseStyleReady = true;
    } else {
        s = g_baseStyle;                // 之后每次都从基准出发，而不是在上一轮的缩放结果上再乘
    }
    s.ScaleAllSizes(scale);
    s.FontScaleMain = scale;
    g_uiScale = scale;
}

// 设定基准缩放（拖动到另一块屏时由 WM_DPICHANGED 调用），保留用户倍数
void setUiScaleBase(float base) {
    g_uiScaleBase = (base > 0.01f && base < 8.0f) ? base : 1.0f;
    applyUiScale(g_uiScaleBase * g_uiScaleUser);
}

// 用户微调：dir > 0 放大、< 0 缩小、0 复位到基准
void nudgeUiScale(int dir) {
    if (dir == 0) {
        g_uiScaleUser = 1.0f;
    } else {
        g_uiScaleUser *= (dir > 0) ? kUiScaleUserStep : (1.0f / kUiScaleUserStep);
        g_uiScaleUser = std::min(kUiScaleUserMax, std::max(kUiScaleUserMin, g_uiScaleUser));
    }
    applyUiScale(g_uiScaleBase * g_uiScaleUser);
    g_pendingWindowFit = true;   // 窗口跟着一起缩放（在帧间执行）
}

void reportUiScale(AppState& st) {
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
                  g_uiScale * 100.0f, g_uiScaleBase * 100.0f, g_uiScaleUser, basePx * g_uiScale);
    st.status = buf;
    logLine(st, st.status);
}

// ---------------- 节点树绘制 ----------------
// 仅在本帧保存树悬停区域；不依赖会过滤隐藏节点的画布命中列表。
struct TreeHover {
    std::vector<int> path;
    ImVec4 bounds{};
};

int editableTextResizeCb(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* buffer = static_cast<std::string*>(data->UserData);
        buffer->resize(static_cast<size_t>(data->BufSize));
        data->Buf = buffer->data();
    }
    return 0;
}

bool nodeRenameTargetValid(const AppState& st) {
    return st.renameNodeId >= 0 && st.renameDocument.lock() == st.editDocument &&
        st.editDocument->validObject(st.renameNodeId) &&
        isNode(st.editDocument->doc.arr[st.renameNodeId]) &&
        st.editDocument->objectToken(st.renameNodeId) == st.renameNodeToken;
}

void clearNodeRename(AppState& st) {
    st.renameDocument.reset();
    st.renameNodeId = -1;
    st.renameNodeToken = 0;
    st.renameOriginal.clear();
    st.renameBuffer.clear();
    st.renameFocusPending = false;
}

void cancelNodeRename(AppState& st) {
    clearNodeRename(st);
    ImGui::ClearActiveID();
}

bool beginNodeRename(AppState& st) {
    if (aiDocumentBusy(st)) { return false; }
    if (st.renameNodeId >= 0 || !st.treeFocused ||
        !st.editDocument->validObject(st.selectedNodeId) ||
        !isNode(st.editDocument->doc.arr[st.selectedNodeId])) return false;
    const int id = st.selectedNodeId;
    const auto& object = st.editDocument->doc.arr[id];
    st.renameDocument = st.editDocument;
    st.renameNodeId = id;
    st.renameNodeToken = st.editDocument->objectToken(id);
    st.renameOriginal = object.contains("_name") && object["_name"].is_string()
        ? object["_name"].get<std::string>() : std::string();
    st.renameBuffer = st.renameOriginal;
    st.renameBuffer.push_back('\0');
    st.renameFocusPending = true;
    return true;
}

bool commitNodeRename(AppState& st) {
    if (aiDocumentBusy(st)) { return false; }
    if (!nodeRenameTargetValid(st)) {
        cancelNodeRename(st);
        return false;
    }
    const std::string value = st.renameBuffer.empty() ? std::string() : std::string(st.renameBuffer.c_str());
    const std::string error = st.editDocument->set(st.renameNodeId, "/_name", value);
    if (!error.empty()) {
        st.status = "改名失败：" + error;
        logLine(st, st.status);
        return false;
    }
    st.status = value.empty() ? "节点名称已清空" : "节点已改名为：" + value;
    logLine(st, st.status);
    clearNodeRename(st);
    ImGui::ClearActiveID();
    return true;
}

void cancelInvalidNodeDrag(AppState& st) {
    if ((!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseReleased(ImGuiMouseButton_Left)) ||
        ImGui::GetIO().AppFocusLost || ImGui::IsMouseDragging(ImGuiMouseButton_Left) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) st.pendingSelectionClick = -1;
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        (ImGui::GetIO().AppFocusLost || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        st.nodeDragCancelledUntilRelease = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) st.nodeDragCancelledUntilRelease = false;
    const auto* payload = ImGui::GetDragDropPayload();
    if (!payload || !payload->IsDataType(kNodeDragType)) return;
    if (payload->DataSize != sizeof(NodeDragPayload) ||
        !validNodeDrag(st, *static_cast<const NodeDragPayload*>(payload->Data)) || st.nodePanelCollapsed || (st.showInspector && !st.inspectorDocked) ||
        ImGui::GetIO().AppFocusLost || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (ImGui::GetActiveID() == payload->SourceId) ImGui::ClearActiveID();
        ImGui::ClearDragDrop();
        st.nodeDragCancelledUntilRelease = true; st.nodeDragHoverToken = 0;
    }
}

void updateNodeDragCursor(const AppState& st) {
    const auto* payload = ImGui::GetDragDropPayload();
    const bool active = payload && payload->IsDataType(kNodeDragType) &&
        payload->DataSize == sizeof(NodeDragPayload) && ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        !ImGui::GetIO().AppFocusLost && !st.nodeDragCancelledUntilRelease &&
        validNodeDrag(st, *static_cast<const NodeDragPayload*>(payload->Data));
    g_nodeDragCursor.update(active, g_uiScale);
}

void drawNodeDragDrop(AppState& st, int idx, const std::string& name, const ImVec2& start, const ImVec2& end, ImGuiID id) {
    using Placement = inspector::NodeMovePlacement;
    const uint64_t token = nodeSelectionToken(st, idx);
    const bool realNode = !isTempReference(st, idx) && token &&
        st.editDocument->validObject(idx) && isNode(st.editDocument->doc.arr[idx]);
    const bool canDrag = realNode || isTempReference(st, idx);
    if (canDrag && !st.nodeDragCancelledUntilRelease &&
        ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip |
            ImGuiDragDropFlags_SourceNoHoldToOpenOthers | ImGuiDragDropFlags_PayloadAutoExpire)) {
        if (!ImGui::GetDragDropPayload()) {
            st.draggedNodes.clear();
            for (int node : selectedNodeIds(st, idx)) st.draggedNodes[node] = nodeSelectionToken(st, node);
            ++st.nodeDragBatch;
        }
        st.pendingSelectionClick = -1;
        const NodeDragPayload source{st.workspaceId, st.editDocument.get(), token, idx, st.nodeDragBatch};
        ImGui::SetDragDropPayload(kNodeDragType, &source, sizeof(source), ImGuiCond_Once);
        // ImGui 的默认拖拽提示不限制在视口内，右侧节点树需主动把提示放到可见区域。
        const char* tip = "拖到引用输入框：设置引用\n树内上沿 / 下沿：调整顺序\n树内中间：作为子节点";
        const float wrap = 220 * g_uiScale;
        const auto nameSize = ImGui::CalcTextSize(name.c_str(), nullptr, false, wrap);
        const auto tipSize = ImGui::CalcTextSize(tip, nullptr, false, wrap);
        const auto& style = ImGui::GetStyle();
        const ImVec2 size(std::max(nameSize.x, tipSize.x) + 2 * style.WindowPadding.x,
            nameSize.y + tipSize.y + style.ItemSpacing.y + 2 * style.WindowPadding.y +
                (st.draggedNodes.size() > 1 ? ImGui::GetTextLineHeightWithSpacing() : 0));
        const auto* viewport = ImGui::GetWindowViewport();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const ImVec2 limit(viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y);
        ImVec2 position(mouse.x + 16 * g_uiScale, mouse.y + 8 * g_uiScale);
        if (position.x + size.x > limit.x) position.x = mouse.x - size.x - 16 * g_uiScale;
        position.x = std::max(viewport->WorkPos.x, position.x);
        position.y = std::max(viewport->WorkPos.y, std::min(position.y, limit.y - size.y));
        ImGui::SetNextWindowPos(position);
        if (ImGui::BeginTooltip()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            ImGui::TextUnformatted(name.c_str());
            if (st.draggedNodes.size() > 1) ImGui::Text("已选 %d 个节点", int(st.draggedNodes.size()));
            ImGui::TextUnformatted(tip);
            ImGui::PopTextWrapPos(); ImGui::EndTooltip();
        }
        ImGui::EndDragDropSource();
    }
    const auto* payload = ImGui::GetDragDropPayload();
    if ((!realNode && !isTempReference(st, idx)) || !payload || !payload->IsDataType(kNodeDragType) || payload->DataSize != sizeof(NodeDragPayload) ||
        !ImGui::BeginDragDropTargetCustom(ImRect(start, end), id)) return;
    const auto source = *static_cast<const NodeDragPayload*>(payload->Data);
    const float relativeY = (ImGui::GetIO().MousePos.y - start.y) / std::max(1.0f, end.y - start.y);
    const auto placement = relativeY < 0.25f ? Placement::Before : relativeY > 0.75f ? Placement::After : Placement::AsChild;
    std::vector<int> dragged;
    for (const auto& node : st.draggedNodes) dragged.push_back(node.first);
    const bool sourceIsTemp = isTempReference(st, source.node);
    const bool canMove = sourceIsTemp ? st.references.canMove(*st.editDocument, source.node, idx, placement).empty() :
        isTempReference(st, idx) ? resolveReferenceDrop(st, dragged, idx, placement).error.empty() :
        st.editDocument->canMoveNodes(dragged, idx, placement).empty();
    if (validNodeDrag(st, source) && canMove) {
        const auto* accepted = ImGui::AcceptDragDropPayload(kNodeDragType,
            ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
        const auto color = ImGui::GetColorU32(ImGuiCol_DragDropTarget);
        if (placement == Placement::AsChild) {
            ImGui::GetWindowDrawList()->AddRect(start, end, color, 0, 0, 2 * g_uiScale);
            st.nodeDragHoverSeen = true;
            if (st.nodeDragHoverToken != token) {
                st.nodeDragHoverToken = token; st.nodeDragHoverStarted = ImGui::GetTime();
            } else if (!st.nodeSearchBuf[0] && ImGui::GetTime() - st.nodeDragHoverStarted >= 0.5) st.treeNodeOpen[token] = true;
        } else {
            const float y = placement == Placement::Before ? start.y : end.y;
            ImGui::GetWindowDrawList()->AddLine(ImVec2(start.x, y), ImVec2(end.x, y), color, 2 * g_uiScale);
        }
        if (accepted && accepted->IsDelivery()) {
            if (sourceIsTemp) moveTempReference(st, source.node, idx, placement);
            else st.nodeMoveRequest = {source, idx, token, placement, st.draggedNodes};
        }
    } else ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
    ImGui::EndDragDropTarget();
}

bool nodePassesSearch(const AppState& st, const ordered_json& entry) {
    return !st.nodeSearchBuf[0] || st.nodeSearchVisible.count(entry.value("itemIndex", -1)) != 0;
}

void collectNodeSearchMatches(AppState& st, const ordered_json& entry, const std::string& query) {
    if (!entry.is_object()) return;
    if (pr::asciiLower(entry.value("name", "(unnamed)")).find(query) != std::string::npos)
        st.nodeSearchVisible.insert(entry.value("itemIndex", -1));
    const auto& children = pr::member(entry, "children");
    if (children.is_array()) for (const auto& child : children)
        collectNodeSearchMatches(st, child, query);
}

void refreshNodeSearch(AppState& st) {
    st.nodeSearchVisible.clear();
    if (st.nodeSearchBuf[0]) collectNodeSearchMatches(st, st.skeleton, pr::asciiLower(st.nodeSearchBuf));
}

void drawNode(AppState& st, const ordered_json& entry, std::vector<int>& path, bool parentVisible,
              std::vector<int>& toggleRequest, TreeHover& treeHover) {
    if (!nodePassesSearch(st, entry)) return;
    // 包含滚动区域外的行，但不包含折叠分支中的子节点。
    st.treeVisiblePaths.push_back(path);
    const std::string name = pr::strOr(pr::member(entry, "name"), "(unnamed)");
    const ordered_json& children = pr::member(entry, "children");
    const bool searching = st.nodeSearchBuf[0] != '\0';
    const bool leaf = searching || !children.is_array() || children.empty();
    const int idx = pr::intOr(pr::member(entry, "itemIndex"), -1);
    const bool active = pr::truthy(pr::member(entry, "active"));
    const bool selfVisible = nodeVisibleWith(st.hiddenNodes, st.forcedVisibleNodes, idx, active);
    const bool visible = parentVisible && selfVisible;

    // 行 ID 不再跟随兄弟位置；展开状态另按对象身份保存，跨父级时也能恢复。
    const uint64_t token = nodeSelectionToken(st, idx);

    const bool forceOpen = st.expandTreePending && !leaf &&
                           path.size() < st.expandTreePath.size() &&
                           isPrefixPath(path, st.expandTreePath);
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
    if (leaf) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    const bool isSelectedRow = st.selectedNodes.count(idx) != 0;
    const bool isPrimaryRow = idx == st.selectedNodeId;
    if (isSelectedRow) flags |= ImGuiTreeNodeFlags_Selected;

    ImGui::PushID(idx);
    if (ImGui::SmallButton(visible ? "●" : "○")) {
        selectByPath(st, path);
        toggleRequest = path;
    }
    {
        const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        st.testControls["visibility:" + std::to_string(idx)] = ImVec4(a.x, a.y, b.x, b.y);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("显示或隐藏节点\n仅预览图生效，不修改预制文件");
    ImGui::SameLine();
    if (!visible) ImGui::PushStyleColor(ImGuiCol_Text, palette::kTextFaint);
    // 必须紧贴 TreeNodeEx 调用：中间的 SmallButton（可见性圆点）会经 ItemAdd() 清掉这个待生效标志
    // 搜索结果平铺显示，清空后按正常状态恢复层级展开。
    const bool savedOpen = st.treeNodeOpen.count(token) && st.treeNodeOpen[token];
    ImGui::SetNextItemOpen(!searching && (forceOpen || savedOpen), ImGuiCond_Always);
    const bool renaming = nodeRenameTargetValid(st) && st.renameNodeId == idx && st.renameNodeToken == token;
    if (renaming) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    const bool open = ImGui::TreeNodeEx("node", flags, "%s", renaming ? " " : name.c_str());
    if (renaming) ImGui::PopStyleColor();
    if (!leaf) st.treeNodeOpen[token] = open;
    const bool treeNodeHovered = ImGui::IsItemHovered();
    if (treeNodeHovered && isTempReference(st, idx))
        ImGui::SetTooltip("此节点是临时节点，用来显示参考图，不会保存到prefab中");
    const bool treeNodeToggled = ImGui::IsItemToggledOpen();
    const bool treeNodeClicked = ImGui::IsItemClicked();
    const bool treeNodeRightClicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    if (treeNodeHovered) {
        const ordered_json& bounds = pr::member(entry, "bounds");
        if (pr::member(bounds, "left").is_number() && pr::member(bounds, "top").is_number() &&
            pr::member(bounds, "width").is_number() && pr::member(bounds, "height").is_number()) {
            const float l = static_cast<float>(pr::numOr(pr::member(bounds, "left"), 0.0));
            const float t = static_cast<float>(pr::numOr(pr::member(bounds, "top"), 0.0));
            treeHover.path = path;
            treeHover.bounds = ImVec4(l, t,
                l + static_cast<float>(pr::numOr(pr::member(bounds, "width"), 0.0)),
                t + static_cast<float>(pr::numOr(pr::member(bounds, "height"), 0.0)));
        }
    }
    const ImVec2 nodeStart = ImGui::GetItemRectMin();
    const ImVec2 nodeEnd = ImGui::GetItemRectMax();
    const ImGuiID nodeId = ImGui::GetItemID();
    st.testControls["node-row:" + std::to_string(idx)] = ImVec4(nodeStart.x, nodeStart.y, nodeEnd.x, nodeEnd.y);
    const float nameStart = nodeStart.x + ImGui::GetTreeNodeToLabelSpacing();
    st.testControls["node:" + std::to_string(idx)] = ImVec4(nameStart, nodeStart.y,
        nameStart + ImGui::CalcTextSize(name.c_str()).x, ImGui::GetItemRectMax().y);
    st.testControls["node-arrow:" + std::to_string(idx)] = ImVec4(nodeStart.x, nodeStart.y,
        nameStart, ImGui::GetItemRectMax().y);
    const ImVec2 rowCursor = ImGui::GetCursorScreenPos();
    bool renameSubmitted = false, renameCancelled = false, renameDeactivated = false;
    if (renaming) {
        const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        const float width = std::max(80.0f * g_uiScale,
            right - nameStart - ImGui::GetStyle().FramePadding.x);
        ImGui::SetCursorScreenPos(ImVec2(nameStart, nodeStart.y));
        ImGui::SetNextItemWidth(width);
        if (st.renameFocusPending) {
            ImGui::SetKeyboardFocusHere();
            st.renameFocusPending = false;
        }
        renameSubmitted = ImGui::InputText("##node-rename", st.renameBuffer.data(), st.renameBuffer.size(),
            ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_EnterReturnsTrue |
                ImGuiInputTextFlags_AutoSelectAll,
            editableTextResizeCb, &st.renameBuffer);
        renameCancelled = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        renameDeactivated = ImGui::IsItemDeactivated();
        ImGui::SetCursorScreenPos(rowCursor);
    }
    if (renameCancelled) cancelNodeRename(st);
    else if (renameSubmitted || renameDeactivated) commitNodeRename(st);
    if (!visible) ImGui::PopStyleColor();
    if (isSelectedRow) st.treeSelectedRowSeen = true;   // 测试用：树里确实出现并选中了该行
    if (isPrimaryRow && st.scrollTreeSelection) { ImGui::SetScrollHereY(0.5f); st.scrollTreeSelection = false; }
    if (isPrimaryRow && st.ensureTreeSelectionVisibleFrames) {
        const auto& bounds = ImGui::GetCurrentWindow()->InnerRect;
        if (nodeStart.y < bounds.Min.y) ImGui::SetScrollHereY(0.0f);
        else if (nodeEnd.y > bounds.Max.y) ImGui::SetScrollHereY(1.0f);
        --st.ensureTreeSelectionVisibleFrames;
    }
    if (treeNodeToggled && st.expandTreePending &&
        isPrefixPath(path, st.expandTreePath)) {
        // 手动收起优先于待处理的“展开到选择”请求。
        st.expandTreePending = false;
        st.expandTreePath.clear();
    }
    if (treeNodeClicked && !treeNodeToggled && ImGui::GetIO().MousePos.x >= nameStart) {
        const auto& io = ImGui::GetIO();
        st.pendingSelectionClick = idx; st.pendingSelectionToken = token;
        st.pendingSelectionCtrl = io.KeyCtrl; st.pendingSelectionShift = io.KeyShift;
        st.pendingSelectionDouble = !io.KeyCtrl && !io.KeyShift && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
            io.MousePos.x <= nodeEnd.x;
    }
    if (st.pendingSelectionClick == idx && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        const bool select = !ImGui::GetDragDropPayload() && !st.nodeDragCancelledUntilRelease &&
            token == st.pendingSelectionToken && treeNodeHovered && !treeNodeToggled &&
            ImGui::GetIO().MousePos.x >= nameStart;
        st.pendingSelectionClick = -1;
        if (select) {
            treeSelectNode(st, idx, st.pendingSelectionCtrl, st.pendingSelectionShift);
            if (st.pendingSelectionDouble) st.inspectorOpenRequested = true;
        }
    }
    if (treeNodeRightClicked) {
        if (st.selectedNodes.count(idx)) selectPrimaryNode(st, idx);
        else selectByPath(st, path, false);
        st.ctxRequest = path;
    }
    drawNodeDragDrop(st, idx, name, nodeStart, nodeEnd, nodeId);
    if (open && !leaf) {
        for (int i = 0; i < static_cast<int>(children.size()); i++) {
            path.push_back(i);
            drawNode(st, children[i], path, visible, toggleRequest, treeHover);
            path.pop_back();
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

// 搜索时跳过未命中的父行，但遍历它的孩子；路径及继承可见性仍按原树计算。
void drawNodeSearchResults(AppState& st, const ordered_json& entry, std::vector<int>& path,
                           bool parentVisible, std::vector<int>& toggleRequest, TreeHover& treeHover) {
    drawNode(st, entry, path, parentVisible, toggleRequest, treeHover);
    const int idx = pr::intOr(pr::member(entry, "itemIndex"), -1);
    const bool visible = parentVisible && nodeVisibleWith(st.hiddenNodes, st.forcedVisibleNodes, idx,
        pr::truthy(pr::member(entry, "active")));
    const auto& children = pr::member(entry, "children");
    if (children.is_array()) for (int i = 0; i < int(children.size()); ++i) {
        path.push_back(i);
        drawNodeSearchResults(st, children[i], path, visible, toggleRequest, treeHover);
        path.pop_back();
    }
}

// ---- 快捷键（对应 gui.py._bind_shortcuts / _move_search_result_selection）----
// 结果行的「复制文件名」口径同 _copy_selected_result_filename：prefab 文件名去掉扩展名
std::string resultCopyName(const AppState& st) {
    if (st.selResult < 0 || st.selResult >= static_cast<int>(st.results.size())) return "";
    const ResultRow& r = st.results[st.selResult];
    const std::string filename =
        r.path.empty() ? r.name : std::filesystem::path(u8path(r.path)).filename().u8string();
    return std::filesystem::path(u8path(filename)).stem().u8string();
}

void copySelected(AppState& st) {
    // 结果/动态控件列表：动态控件名优先，其次结果文件名
    if (st.focusPanel == 1) {
        if (st.selDyn >= 0 && st.selDyn < static_cast<int>(st.dynRows.size())) {
            const std::string n = st.dynRows[st.selDyn].name;
            ImGui::SetClipboardText(n.c_str());
            st.status = "已复制动态 Widget 名称: " + n;
            logLine(st, st.status);
            return;
        }
        const std::string n = resultCopyName(st);
        if (n.empty()) return;
        ImGui::SetClipboardText(n.c_str());
        st.status = "已复制文件名";
        st.resultInfo = "已复制到剪贴板：" + n;
        logLine(st, "[Clipboard] copied prefab filename: " + n);
        return;
    }
    // 画布 / 节点树：优先选中节点，其次选中动态控件
    if (st.editDocument->validObject(st.selectedNodeId)) {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.skeleton, path, st.selectedNodeId)) copyNodeToCocos(st, path);
        return;
    }
    if (st.selDyn >= 0 && st.selDyn < static_cast<int>(st.dynRows.size())) {
        const std::string n = st.dynRows[st.selDyn].name;
        ImGui::SetClipboardText(n.c_str());
        st.status = "已复制动态 Widget 名称: " + n;
        logLine(st, st.status);
    }
}

// 上下键移动结果选择（不循环，到边界即停；同 _move_search_result_selection 的 clamp）
int nextDirectoryResult(const AppState& st, int currentResult, int step);

void moveResultSelection(AppState& st, int step) {
    const int n = static_cast<int>(st.results.size());
    if (n <= 0) return;
    int cur = st.selResult;
    if (st.keyboardSelectionAnchor >= 0 && st.keyboardSelectionAnchor < n) {
        cur = st.keyboardSelectionAnchor;
        st.selResult = cur;
        st.keyboardSelectionAnchor = -1;
    } else if (st.keyboardSelectionAnchor != -1) {
        st.keyboardSelectionAnchor = -1;
    }
    if (cur < 0 || cur >= n) cur = (step >= 0) ? -1 : n;
    const int next = st.directoryView ? nextDirectoryResult(st, cur, step)
                                     : std::max(0, std::min(n - 1, cur + step));
    if (next < 0 || next == st.selResult) return;
    selectResult(st, next);
    if (st.selResult == next || (st.pendingAction && samePrefabPath(st.pendingOpenPath, st.results[next].path))) {
        st.scrollResults = st.scrollResultsToTop = false;
        st.directoryRevealFrames = 0;
        st.ensureResultVisibleIndex = next;
        st.ensureResultVisibleFrames = 2;
    }
}

bool performHistoryAction(AppState& st, bool redo) {
    if (aiDocumentBusy(st)) { return false; }
    finishMoveDrag(st);
    if (!st.editDocument->hasDocument()) return false;
    if (!st.inspectorUi.commitAll(*st.editDocument)) {
        st.status = std::string(redo ? "重做" : "撤销") + "失败：" + st.inspectorUi.error;
        logLine(st, st.status); return false;
    }
    auto& document = *st.editDocument;
    std::vector<std::pair<AppState*, std::vector<std::pair<int, uint64_t>>>> selections;
    auto remember = [&](AppState& view) {
        std::vector<std::pair<int, uint64_t>> chain;
        for (int id = view.selectedNodeId, count = 0; document.validObject(id) && count++ < int(document.doc.arr.size());
             id = parentNodeId(document.doc.arr, id)) chain.push_back({id, document.objectToken(id)});
        selections.push_back({&view, std::move(chain)});
    };
    if (g_session) {
        for (const auto& view : g_session->workspaces) if (view->editDocument == st.editDocument) remember(*view);
    } else remember(st);
    if (!(redo ? document.redo() : document.undo())) return false;
    st.inspectorUi.reset();
    ImGui::ClearActiveID();
    // 撤销已恢复文档，丢弃输入框延后一帧的失焦回写，避免旧文本覆盖恢复值。
    GImGui->InputTextDeactivatedState.ID = 0;
    for (const auto& selection : selections) {
        auto& view = *selection.first;
        int selected = -1;
        for (const auto& candidate : selection.second) {
            if (document.validObject(candidate.first) && isNode(document.doc.arr[candidate.first]) &&
                document.objectToken(candidate.first) == candidate.second) { selected = candidate.first; break; }
        }
        if (selected < 0 && !selection.second.empty()) selected = rootId(document.doc.arr);
        if (selected != view.selectedNodeId) {
            if (!view.inspectorDocked) view.showInspector = false;
            view.sfxPlaying = false;
        }
        view.selectedNodeId = selected;
        repairNodeSelection(view);
        view.nodeSelectionAfterRemoval = view.selectedNodeId;
        view.selHit = -1; view.selPath.clear(); view.treeHoverPath.clear(); view.hoverCands.clear(); view.hoverIdx = 0;
        for (int id : document.removedObjects) {
            view.hiddenNodes.erase(id); view.forcedVisibleNodes.erase(id); view.sfxNodeTimes.erase(id);
        }
        view.previewInvalidated = true;
    }
    broadcastDocumentChanges();
    st.status = redo ? "已重做" : "已撤销";
    logLine(st, st.status);
    return true;
}

void collectTreeSelectionPaths(AppState& st, const ordered_json& entry, std::vector<int>& path) {
    if (path.size() == 1) refreshNodeSearch(st);
    if (!entry.is_object()) return;
    if (nodePassesSearch(st, entry)) st.treeVisiblePaths.push_back(path);
    const auto& children = pr::member(entry, "children");
    if (!children.is_array() || children.empty()) return;
    const bool forceOpen = st.expandTreePending && path.size() < st.expandTreePath.size() &&
        isPrefixPath(path, st.expandTreePath);
    const auto token = nodeSelectionToken(st, pr::intOr(pr::member(entry, "itemIndex"), -1));
    const auto saved = st.treeNodeOpen.find(token);
    const bool open = st.treeStateDocument.lock() == st.editDocument &&
        saved != st.treeNodeOpen.end() && saved->second;
    if (!st.nodeSearchBuf[0] && !forceOpen && !open) return;
    for (int i = 0; i < int(children.size()); ++i) {
        path.push_back(i);
        collectTreeSelectionPaths(st, children[i], path);
        path.pop_back();
    }
}

void stepTreeSelection(AppState& st, int step, bool shift = false, bool ctrl = false) {
    // 属性页或收起面板时没有绘制树行，仍按保留的展开状态导航。
    if (st.treeVisiblePaths.empty()) {
        std::vector<int> path{0};
        collectTreeSelectionPaths(st, st.skeleton, path);
    }
    const auto& rows = st.treeVisiblePaths;
    if (rows.empty()) return;
    int position = step > 0 ? -1 : int(rows.size());
    size_t ancestorDepth = 0;
    for (int i = 0; i < int(rows.size()); ++i) {
        if (isPrefixPath(rows[i], st.selPath) && rows[i].size() > ancestorDepth) {
            position = i;
            ancestorDepth = rows[i].size();
        }
    }
    const int next = position + step;
    if (next < 0 || next >= int(rows.size())) return;
    if (shift) treeSelectNode(st, nodeItemIndexOf(st, rows[next]), ctrl, true);
    else selectByPath(st, rows[next], false);
    st.ensureTreeSelectionVisibleFrames = 1;
}

void returnToNodeTree(AppState& st);

void handleShortcuts(AppState& st) {
    if (st.moveDrag) return;
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) return;
    // 文件操作在文字输入时同样有效；保存会先提交当前属性草稿。
    if (io.KeyCtrl && !io.KeyAlt && !io.KeyShift) {
        if (ImGui::IsKeyPressed(ImGuiKey_N, false)) requestWorkspace("new-prefab", st.workspaceId);
        if (ImGui::IsKeyPressed(ImGuiKey_S, false) && st.editDocument->hasDocument()) st.saveRequested = true;
    }
    if (io.KeyCtrl && io.KeyAlt && !io.KeyShift && !io.KeySuper &&
        ImGui::IsKeyPressed(ImGuiKey_S, false) && st.editDocument->hasDocument() && !ccreatorExportBusy()) st.ccreatorRequested = true;
    // 界面整体缩放（字号 + 控件尺寸一起变）：Ctrl+`+` 放大 / Ctrl+`-` 缩小 / Ctrl+`0` 复位。
    // 需要 Ctrl，不会与打字冲突，故放在下面「输入框获得焦点就让位」之前——
    // 字太小想放大时，往往正是刚点过输入框的时候。
    // `ImGuiKey_Equal` 就是 `+`/`=` 那个物理键（Ctrl+Shift+`=` 也是它），小键盘的 `+`/`-` 一并接受。
    if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Equal, false) ||
                       ImGui::IsKeyPressed(ImGuiKey_KeypadAdd, false))) {
        nudgeUiScale(+1);
        reportUiScale(st);
    } else if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Minus, false) ||
                              ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract, false))) {
        nudgeUiScale(-1);
        reportUiScale(st);
    } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_0, false)) {
        nudgeUiScale(0);
        reportUiScale(st);
    }
    // 显示间距开关：Alt+H。放在「输入框获得焦点就让位」之前——Alt 组合不产生文字，
    // 而日志框（只读多行输入框）获得焦点时也会 WantTextInput，若放到之后这个快捷键会时灵时不灵。
    if (io.KeyAlt && !io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_H, false)) {
        st.showSpacing = !st.showSpacing;
        saveGuiState(st);
    }
    // 文件导航只接受列表或搜索框的实际焦点；搜索输入时仅放行上下键。
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool textInputActive = io.WantTextInput ||
        (g.ActiveId != 0 && g.InputTextState.ID == g.ActiveId);
    const bool searchFocused = st.searchInputId != 0 &&
        (g.ActiveId == st.searchInputId ||
         (g.ActiveId == 0 && g.NavId == st.searchInputId && st.resultListFocused));
    const bool resultFocused = st.resultListFocused && st.listFocusTarget == 1 &&
        st.focusPanel == 1 && !textInputActive;
    if (!st.listPanelCollapsed && !st.treeFocused && (searchFocused || resultFocused)) {
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false)) moveResultSelection(st, -1);
        else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false)) moveResultSelection(st, +1);
    }
    // 输入框（**含只读输入框**）正在被编辑/选择时不抢按键。
    // 只看 io.WantTextInput 不够：ImGui 1.92 起只读输入框不置该标志（imgui_widgets.cpp 里
    // ime_data->WantTextInput 的赋值带 `!is_readonly`），于是「日志框里选中文字按 Ctrl+C」会落到
    // 下面的 copySelected 变成复制节点名（并覆盖只读框自己已复制好的选中文字）。这里按
    // InputTextState 兜底——它和 ImGui 内部的 IsItemActiveAsInputText() 同一口径，只对 InputText 为真，
    // 不影响普通控件的焦点。检视器里那些只读文本框（引用预览等）同样靠这条让位。
    if (textInputActive) return;
    if (io.KeyCtrl && !io.KeyAlt && !io.KeyShift) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) st.historyRequested = -1;
        else if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) st.historyRequested = 1;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_H, false)) {
        st.guides->visible = !st.guides->visible;
        saveGuiState(st);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) copySelected(st);
    if (io.KeyCtrl && !io.KeyAlt && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_X, false) &&
        (st.focusPanel == 2 || st.focusPanel == 3) && st.editDocument->validObject(st.selectedNodeId)) {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.skeleton, path, st.selectedNodeId)) cutNodeToCocos(st, path);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false) && (st.focusPanel == 2 || st.focusPanel == 3))
        pasteLatestNode(st, st.selectedNodeId);
    if (io.KeyCtrl && !io.KeyAlt && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_D, false) &&
        (st.focusPanel == 2 || st.focusPanel == 3)) duplicateSelectedNode(st, st.selectedNodeId);
    if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Delete, false) &&
        (st.focusPanel == 2 || st.focusPanel == 3)) deleteSelectedNode(st, st.selectedNodeId);
    if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.KeySuper &&
        !st.navigationTextInputBlocked && st.renameNodeId < 0 && !ImGui::IsAnyItemActive() &&
        !ImGui::GetDragDropPayload() && st.guideDragAxis == 0 &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Middle) &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
        if ((st.canvasFocused || st.inspectorFocused) && ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) {
            returnToNodeTree(st);
            return;
        }
        if (st.canvasFocused && st.editDocument->validObject(st.selectedNodeId) &&
            isNode(st.editDocument->doc.arr[st.selectedNodeId]) &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
            st.inspectorOpenRequested = true;
    }
    const bool canvasNavigationReady = st.canvasFocused && !st.navigationTextInputBlocked &&
        !ImGui::IsAnyItemActive() && st.guideDragAxis == 0 &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Middle) &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Right);
    if (((st.treeFocused && !st.treeKeyboardBlocked) || canvasNavigationReady) &&
        st.renameNodeId < 0 && !io.KeyAlt && (!io.KeyShift || st.treeFocused) && !io.KeySuper && !ImGui::GetDragDropPayload()) {
        const ImGuiID owner = st.canvasFocused ? st.canvasKeyOwner : st.treeKeyOwner;
        int step = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, ImGuiInputFlags_None, owner)) step = -1;
        else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, ImGuiInputFlags_None, owner)) step = 1;
        if (step) {
            if (io.KeyCtrl && !io.KeyShift) requestNodeStep(st, st.selectedNodeId, step);
            else stepTreeSelection(st, step, io.KeyShift, io.KeyCtrl);
        }
    }
    if (st.treeFocused && !st.treeKeyboardBlocked && st.renameNodeId < 0) {
        if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.KeySuper &&
            ImGui::IsKeyPressed(ImGuiKey_F2, false)) beginNodeRename(st);
        if (!io.KeyAlt && !io.KeyShift && !io.KeySuper && !ImGui::GetDragDropPayload()) {
            if (!io.KeyCtrl && st.editDocument->validObject(st.selectedNodeId) &&
                isNode(st.editDocument->doc.arr[st.selectedNodeId]) &&
                (ImGui::IsKeyPressed(ImGuiKey_Enter, ImGuiInputFlags_None, st.treeKeyOwner) ||
                 ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, ImGuiInputFlags_None, st.treeKeyOwner)))
                st.inspectorOpenRequested = true;
        }
    }
}

// 开发用：把一次鼠标事件注入 ImGui 输入队列（供 --hover/--click/--rclick 脚本化验证界面交互）
// spec: "hover:x,y" / "click:x,y" / "rclick:x,y"（屏幕物理像素坐标）。
// `phase`：0=只给位置、1=按下、2=抬起。调用处把位置给最后两帧、「按下」给倒数第二帧、「抬起」
// 给最后一帧——ImGui 的 `MouseReleased` 是「上一帧按下 && 本帧抬起」算出来的，同一帧里按下+抬起
// 会被当成「没按下过」（Selectable / 右键菜单都在抬起那帧才触发）。
void injectShotMouse(const std::string& spec, int phase = 1) {
    const size_t colon = spec.find(':');
    if (colon == std::string::npos) return;
    const std::string kind = spec.substr(0, colon);
    const std::string xy = spec.substr(colon + 1);
    const size_t comma = xy.find(',');
    if (comma == std::string::npos) return;
    const float x = static_cast<float>(std::atof(xy.substr(0, comma).c_str()));
    const float y = static_cast<float>(std::atof(xy.substr(comma + 1).c_str()));
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    if (phase == 0) return;
    if (kind == "click" || kind == "rclick") {
        const ImGuiMouseButton btn =
            (kind == "rclick") ? ImGuiMouseButton_Right : ImGuiMouseButton_Left;
        io.AddMouseButtonEvent(btn, phase == 1);
    }
}

// 开发用：Shift 的按下/抬起（供 --shift-wheel）。
// ImGui 在 NewFrame 里按 `io.KeyShift` 决定「纵向滚轮算不算横向滚轮」（`io.MouseWheelRequestAxisSwap`），
// 所以 Shift 必须先于滚轮事件落定：调用处从第 0 帧起按住，滚完再松开。
void injectShotShift(bool down) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Shift, down);
    io.AddKeyEvent(ImGuiKey_LeftShift, down);
}

// 开发用：Ctrl 的按下/抬起（供 --ctrl-wheel）。
void injectShotCtrl(bool down) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, down);
    io.AddKeyEvent(ImGuiKey_LeftCtrl, down);
}

// 开发用：注入一格滚轮（纵向）。Shift 按住时 ImGui 会把它换算成横向滚动，
// 因此这一格滚的是鼠标所在窗口的横向滚动条（节点树用它复现「滚完点不中节点」）。
void injectShotWheel(float ticks) {
    ImGui::GetIO().AddMouseWheelEvent(0.0f, ticks);
}

// 开发用：把一次按键事件注入 ImGui 输入队列（供 --key 脚本化验证快捷键，无界面也能跑）。
// `down=false` 是抬起：`IsKeyPressed` 只在「上一帧没按、这一帧按下」时为真，因此同一按键
// 连按必须成对注入（`--key a;b` 由调用处自动排成 按下/抬起 交替）。
void injectShotKey(const std::string& spec, bool down = true) {
    ImGuiIO& io = ImGui::GetIO();
    ImGuiKey key = ImGuiKey_None;
    if (spec == "ctrl+c") key = ImGuiKey_C;
    else if (spec == "ctrl+n") key = ImGuiKey_N;
    else if (spec == "ctrl+s") key = ImGuiKey_S;
    else if (spec == "ctrl+alt+s") key = ImGuiKey_S;
    else if (spec == "ctrl+x") key = ImGuiKey_X;
    else if (spec == "ctrl+v") key = ImGuiKey_V;
    else if (spec == "ctrl+d") key = ImGuiKey_D;
    else if (spec == "ctrl+z") key = ImGuiKey_Z;
    else if (spec == "ctrl+y") key = ImGuiKey_Y;
    else if (spec == "ctrl+h") key = ImGuiKey_H;
    else if (spec == "ctrl+plus") key = ImGuiKey_Equal;   // 主键盘 `=`/`+` 键（Ctrl+Shift+`=` 也是它）
    else if (spec == "ctrl+minus") key = ImGuiKey_Minus;
    else if (spec == "ctrl+0") key = ImGuiKey_0;
    else if (spec == "f2") key = ImGuiKey_F2;
    else if (spec == "down" || spec == "ctrl+down") key = ImGuiKey_DownArrow;
    else if (spec == "up" || spec == "ctrl+up") key = ImGuiKey_UpArrow;
    else if (spec == "del") key = ImGuiKey_Delete;
    if (key == ImGuiKey_None) return;
    if (spec.rfind("ctrl+", 0) == 0) {
        io.AddKeyEvent(ImGuiMod_Ctrl, down);
        io.AddKeyEvent(ImGuiKey_LeftCtrl, down);
    }
    if (spec == "ctrl+alt+s") {
        io.AddKeyEvent(ImGuiMod_Alt, down);
        io.AddKeyEvent(ImGuiKey_LeftAlt, down);
    }
    io.AddKeyEvent(key, down);
}

// 按当前模式从「光标处的候选」里选出默认悬停项：
//   候选列表按文档序排列（_order_preview_hit_candidates）；默认项取元组最大者
//   （_preferred_preview_hit_candidate）；列表变化时把索引重置到默认项，
//   未变化时沿用索引并按长度取模（_update_preview_hover_candidates）。
int preferredHitIndex(const AppState& st, const std::vector<int>& cands) {
    const auto& hits = st.hits;
    int best = 0;
    for (int k = 1; k < static_cast<int>(cands.size()); k++) {
        if (hitPreferredGreater(hits[cands[k]], hits[cands[best]], st.preferVisibleRenderable)) best = k;
    }
    return best;
}

int pickHoverIndex(AppState& st, const std::vector<int>& cands, bool listChanged) {
    if (cands.empty()) return -1;
    const int best = preferredHitIndex(st, cands);
    if (listChanged) return best;
    return st.hoverIdx % static_cast<int>(cands.size());
}

// 候选按文档序（= 前序 order）排序
void sortCandidatesByDocOrder(const std::vector<AppState::HitNode>& hits,
                              std::vector<int>& cands) {
    std::sort(cands.begin(), cands.end(),
              [&](int a, int b) { return hits[a].order < hits[b].order; });
}

// 文档坐标处的候选（按文档序）与默认项下标；无命中时 preferred = -1
void collectHitsAt(const AppState& st, float dx, float dy, std::vector<int>& cands,
                   int& preferred) {
    cands.clear();
    preferred = -1;
    for (int i = 0; i < static_cast<int>(st.hits.size()); i++) {
        const AppState::HitNode& n = st.hits[i];
        // Keep reference geometry for tree selection and gizmos, but let canvas input pass through it.
        if (isTempReference(st, n.itemIndex)) continue;
        if (n.r > n.l && n.b > n.t && std::isfinite(n.area) &&
            dx >= n.l && dx <= n.r && dy >= n.t && dy <= n.b) cands.push_back(i);
    }
    if (cands.empty()) return;
    sortCandidatesByDocOrder(st.hits, cands);
    preferred = cands[preferredHitIndex(st, cands)];
}

// ---------------- 画布叠加：线框 / 名称（近似原版 renderer 的内嵌绘制）----------------
// 口径照搬 renderer.py._render_node：
//   * 线框填充：仅当该节点**没有绘制精灵纹理**时，按 OVERLAY_COLORS 给 cc.Button / cc.Toggle /
//     cc.ScrollView 铺半透明底色
//   * 线框描边：depth > 0 且屏幕宽高 > 4 时画 1px 边框（WIREFRAME_ACTIVE = 60,100,140,200）
//   * 名称：组件徽标（前 2 个，排除 Widget/SpriteExt/PrefabInfo/ClearFlag/Sprite，色 180,220,255,220）
//     与节点名（色 100,160,200,180，需 sw>50 且 sh>22 且无精灵纹理）
// 已知近似：本版用 ImDrawList **叠加在画布上**（原版画进渲染图内），字体/抗锯齿与 Pillow 不同，
// 因此保存/导出的 PNG **不含**这些叠加，也不声称逐像素等价（见 README 差异段）。
struct OverlayStats {
    int outline = 0;   // 画了描边的节点数
    int names = 0;     // 画了名称/徽标的节点数
    int fills = 0;     // 画了组件底色的次数
};

bool overlaySkipComp(const std::string& shortName) {
    static const std::set<std::string> kSkip = {"Widget", "SpriteExt", "PrefabInfo", "ClearFlag",
                                                "Sprite"};
    return kSkip.count(shortName) > 0;
}

// dl == nullptr 时只统计不绘制（供自检打印核对）
void drawOverlayNode(const ordered_json& e, int depth, const AppState& st, ImDrawList* dl,
                     const ImVec2& org, float zoom, OverlayStats& stats) {
    const bool active = pr::truthy(pr::member(e, "active"));
    const int idx = pr::intOr(pr::member(e, "itemIndex"), -1);
    if (!nodeVisibleWith(st.hiddenNodes, st.forcedVisibleNodes, idx, active)) return;
    if (!pr::truthy(pr::member(e, "effectiveVisible"))) return;

    auto rectFilled = [&](const ImVec2& p0, const ImVec2& p1, ImU32 c) {
        if (dl != nullptr) dl->AddRectFilled(p0, p1, c);
    };
    auto rect = [&](const ImVec2& p0, const ImVec2& p1, ImU32 c) {
        if (dl != nullptr) dl->AddRect(p0, p1, c);
    };
    auto text = [&](const ImVec2& p, ImU32 c, const char* s) {
        if (dl != nullptr) dl->AddText(p, c, s);
    };

    const ordered_json& b = pr::member(e, "bounds");
    const float l = static_cast<float>(pr::numOr(pr::member(b, "left"), 0.0));
    const float t = static_cast<float>(pr::numOr(pr::member(b, "top"), 0.0));
    const float r = l + static_cast<float>(pr::numOr(pr::member(b, "width"), 0.0));
    const float bo = t + static_cast<float>(pr::numOr(pr::member(b, "height"), 0.0));
    const ImVec2 a(org.x + l * zoom, org.y + t * zoom);
    const ImVec2 bb(org.x + r * zoom, org.y + bo * zoom);
    const float sw = (r - l) * zoom;
    const float sh = (bo - t) * zoom;

    const ordered_json& comps = pr::member(e, "components");
    const bool hasSprite = st.sprites && pr::member(e, "sprite").is_object();
    const bool hasLabel = pr::member(e, "text").is_object();

    if (st.showWireframe) {
        if (!hasSprite && comps.is_array()) {
            for (const ordered_json& c : comps) {
                if (!c.is_string()) continue;
                const std::string type = c.get<std::string>();
                ImU32 fill = 0;
                if (type == "cc.Button") fill = IM_COL32(80, 180, 80, 35);
                else if (type == "cc.Toggle") fill = IM_COL32(180, 130, 60, 35);
                else if (type == "cc.ScrollView") fill = IM_COL32(60, 130, 180, 35);
                if (fill == 0) continue;
                rectFilled(a, bb, fill);
                stats.fills++;
            }
        }
        if (depth > 0 && sw > 4.0f && sh > 4.0f) {
            rect(a, bb, IM_COL32(60, 100, 140, 200));   // WIREFRAME_ACTIVE
            stats.outline++;
        }
    }

    if (st.showNames && !st.noText && sw > 30.0f && sh > 12.0f && !hasLabel) {
        std::string badges;
        if (comps.is_array() && sh > 18.0f) {
            int taken = 0;
            for (const ordered_json& c : comps) {
                if (taken >= 2 || !c.is_string()) break;
                std::string shortName = c.get<std::string>();
                if (shortName.rfind("cc.", 0) == 0) shortName = shortName.substr(3);
                if (overlaySkipComp(shortName)) continue;
                if (!badges.empty()) badges += " ";
                badges += shortName;
                taken++;
            }
        }
        if (!badges.empty()) {
            text(ImVec2(a.x + 2.0f, a.y + sh - 13.0f), IM_COL32(180, 220, 255, 220), badges.c_str());
            stats.names++;
        }
        if (sw > 50.0f && sh > 22.0f && !hasSprite) {
            const std::string nodeName = pr::strOr(pr::member(e, "name"), "");
            text(ImVec2(a.x + 2.0f, a.y + 1.0f), IM_COL32(100, 160, 200, 180), nodeName.c_str());
            stats.names++;
        }
    }

    const ordered_json& kids = pr::member(e, "children");
    if (kids.is_array()) {
        for (const ordered_json& k : kids) drawOverlayNode(k, depth + 1, st, dl, org, zoom, stats);
    }
}

// 动态控件的叠加标签（原版 _draw_dynamic_label：[Dynamic]/[Cond] + 名称）
void drawDynamicLabels(const AppState& st, ImDrawList* dl, const ImVec2& org, float zoom,
                       int& labelCount) {
    if (dl == nullptr || st.noText) return;
    if (!st.showNames && !st.injectLua) return;   // 原版：show_names or show_dynamic_widget_names
    for (const DynGeom& g : st.dynGeom) {
        if (g.r <= g.l || g.b <= g.t) continue;
        const DynamicRow& row = st.dynRows[g.rowIndex];
        const ImU32 col =
            row.conditional ? IM_COL32(180, 120, 220, 200) : IM_COL32(255, 180, 50, 220);
        const std::string label =
            (row.conditional ? "[Cond] " : "[Dynamic] ") + row.name;
        dl->AddText(ImVec2(org.x + g.l * zoom + 2.0f, org.y + g.t * zoom + 1.0f), col,
                    label.c_str());
        labelCount++;
    }
}

// 白虚线矩形：ImDrawList 没有虚线图元，按 Tk `dash=(4,2)` 的语义沿周长铺短线段
// （相位跨角点连续，起点左上角，顺时针——与原版 preview_canvas.create_rectangle 一致）
void addDashedRect(ImDrawList* dl, const ImVec2& a, const ImVec2& b, ImU32 col, float thickness,
                   float dash = 4.0f, float gap = 2.0f) {
    const ImVec2 pts[5] = {a, ImVec2(b.x, a.y), b, ImVec2(a.x, b.y), a};
    const float period = dash + gap;
    float phase = 0.0f;
    for (int edge = 0; edge < 4; edge++) {
        const ImVec2 p0 = pts[edge];
        const ImVec2 p1 = pts[edge + 1];
        const float dx = p1.x - p0.x;
        const float dy = p1.y - p0.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len <= 0.0f) continue;
        const float ux = dx / len;
        const float uy = dy / len;
        float t = 0.0f;
        while (t < len) {
            const float p = std::fmod(phase + t, period);
            const float remain = (p < dash) ? (dash - p) : (period - p);
            const float segEnd = std::min(len, t + remain);
            if (p < dash) {
                dl->AddLine(ImVec2(p0.x + ux * t, p0.y + uy * t),
                            ImVec2(p0.x + ux * segEnd, p0.y + uy * segEnd), col, thickness);
            }
            t = segEnd;
        }
        phase = std::fmod(phase + len, period);
    }
}

bool measurementTargetSelected(AppState& st, MeasureTarget& out) {
    if (st.selDyn >= 0) {
        for (const DynGeom& g : st.dynGeom) {
            if (g.rowIndex != st.selDyn || g.r <= g.l || g.b <= g.t) continue;
            out.control = {g.l, g.t, g.r, g.b};
            out.dynamic = true;
            out.id = g.rowIndex;
            if (g.rowIndex < static_cast<int>(st.dynRows.size())) out.name = st.dynRows[g.rowIndex].name;
            return true;
        }
        return false;
    }
    if (st.selHit < 0 || st.selHit >= static_cast<int>(st.hits.size())) return false;
    const AppState::HitNode& h = st.hits[st.selHit];
    out.control = {h.l, h.t, h.r, h.b};
    out.id = h.itemIndex;
    out.name = h.name;
    if (const MeasureBounds* vb = lookupVisualBounds(st, h.itemIndex)) {
        out.visual = *vb;
        out.hasVisual = true;
    }
    return measureBoundsValid(out.control);
}

bool measurementTargetHovered(AppState& st, MeasureTarget& out) {
    if (!st.dynHoverCands.empty()) {
        const int gi = st.dynHoverCands[st.dynHoverIdx % static_cast<int>(st.dynHoverCands.size())];
        if (gi >= 0 && gi < static_cast<int>(st.dynGeom.size())) {
            const DynGeom& g = st.dynGeom[gi];
            if (g.r > g.l && g.b > g.t) {
                out.control = {g.l, g.t, g.r, g.b};
                out.dynamic = true;
                out.id = g.rowIndex;
                if (g.rowIndex < static_cast<int>(st.dynRows.size())) out.name = st.dynRows[g.rowIndex].name;
                return true;
            }
        }
        return false;
    }
    if (st.hoverCands.empty()) return false;
    const int hi = st.hoverCands[st.hoverIdx % static_cast<int>(st.hoverCands.size())];
    if (hi < 0 || hi >= static_cast<int>(st.hits.size())) return false;
    const AppState::HitNode& h = st.hits[hi];
    out.control = {h.l, h.t, h.r, h.b};
    out.id = h.itemIndex;
    out.name = h.name;
    if (const MeasureBounds* vb = lookupVisualBounds(st, h.itemIndex)) {
        out.visual = *vb;
        out.hasVisual = true;
    }
    return measureBoundsValid(out.control);
}

bool measurementSameTarget(const MeasureTarget& a, const MeasureTarget& b) {
    return a.dynamic == b.dynamic && a.id >= 0 && a.id == b.id;
}

// 由节点树路径构造测距目标：控件 bounds 取骨架 bounds，视觉 bounds 取渲染时记录的非透明像素边界。
// 节点树能选到画布命中列表覆盖不到的行（隐藏节点、被父级裁剪等），故测距不能只依赖 hits。
bool measurementTargetFromPath(AppState& st, const std::vector<int>& path, MeasureTarget& out) {
    if (path.empty()) return false;
    const ordered_json& entry = *nodeEntryByPath(st, path);
    const ordered_json& bounds = pr::member(entry, "bounds");
    if (!pr::member(bounds, "left").is_number() || !pr::member(bounds, "top").is_number() ||
        !pr::member(bounds, "width").is_number() || !pr::member(bounds, "height").is_number()) {
        return false;
    }
    const float l = static_cast<float>(pr::numOr(pr::member(bounds, "left"), 0.0));
    const float t = static_cast<float>(pr::numOr(pr::member(bounds, "top"), 0.0));
    out.control = {l, t, l + static_cast<float>(pr::numOr(pr::member(bounds, "width"), 0.0)),
                   t + static_cast<float>(pr::numOr(pr::member(bounds, "height"), 0.0))};
    if (!measureBoundsValid(out.control)) return false;
    out.id = pr::intOr(pr::member(entry, "itemIndex"), -1);
    out.name = pr::strOr(pr::member(entry, "name"), "");
    out.dynamic = false;
    if (const MeasureBounds* vb = lookupVisualBounds(st, out.id)) {
        out.visual = *vb;
        out.hasVisual = true;
    }
    return true;
}

// 测距数据源：画布悬停（鼠标在预览图上）或节点树悬停（鼠标在节点树上）。
enum class MeasureSource { None, Canvas, Tree };

// 解析本帧要显示的测距：选中项优先取画布命中（含动态控件），退回节点树选中路径；
// 悬停项节点树优先——鼠标在树上时画布悬停已清空，两者不会同时成立。
// 非 const：视觉边界在这里按需探测（见 lookupVisualBounds）。
MeasureSource resolveMeasurement(AppState& st, MeasureTarget& selected, MeasureTarget& hovered) {
    if (!measurementTargetSelected(st, selected)
        && !measurementTargetFromPath(st, st.selPath, selected)) {
        return MeasureSource::None;
    }
    if (!st.treeHoverPath.empty() && measurementTargetFromPath(st, st.treeHoverPath, hovered)) {
        return MeasureSource::Tree;
    }
    if (measurementTargetHovered(st, hovered)) return MeasureSource::Canvas;
    return MeasureSource::None;
}

void addMeasureSegment(std::vector<MeasureSegment>& out, float x0, float y0,
                       float x1, float y1, bool includeZero = false) {
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) return;
    const float value = std::sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));
    if (value <= 0.0001f && !includeZero) return;
    out.push_back({ImVec2(x0, y0), ImVec2(x1, y1), value});
}

void addInsetSegments(const MeasureBounds& outer, const MeasureBounds& inner,
                      std::vector<MeasureSegment>& out, bool includeZero) {
    const float midX = (inner.l + inner.r) * 0.5f;
    const float midY = (inner.t + inner.b) * 0.5f;
    if (inner.l - outer.l >= 0.0f) addMeasureSegment(out, outer.l, midY, inner.l, midY, includeZero);
    if (outer.r - inner.r >= 0.0f) addMeasureSegment(out, inner.r, midY, outer.r, midY, includeZero);
    if (inner.t - outer.t >= 0.0f) addMeasureSegment(out, midX, outer.t, midX, inner.t, includeZero);
    if (outer.b - inner.b >= 0.0f) addMeasureSegment(out, midX, inner.b, midX, outer.b, includeZero);
}

void buildMeasureSegments(const MeasureBounds& a, const MeasureBounds& b,
                          std::vector<MeasureSegment>& out) {
    if (!measureBoundsValid(a) || !measureBoundsValid(b)) return;
    const float overlapW = std::min(a.r, b.r) - std::max(a.l, b.l);
    const float overlapH = std::min(a.b, b.b) - std::max(a.t, b.t);
    constexpr float eps = 0.0001f;
    if (overlapW <= eps || overlapH <= eps) {
        if (overlapW <= eps) {
            const bool aFirst = a.r <= b.l;
            const float x0 = aFirst ? a.r : b.r;
            const float x1 = aFirst ? b.l : a.l;
            const float y = (a.t + a.b + b.t + b.b) * 0.25f;
            addMeasureSegment(out, x0, y, x1, y);
        }
        if (overlapH <= eps) {
            const bool aFirst = a.b <= b.t;
            const float y0 = aFirst ? a.b : b.b;
            const float y1 = aFirst ? b.t : a.t;
            const float x = (a.l + a.r + b.l + b.r) * 0.25f;
            addMeasureSegment(out, x, y0, x, y1);
        }
        return;
    }
    const bool aContains = a.l <= b.l + eps && a.r + eps >= b.r
        && a.t <= b.t + eps && a.b + eps >= b.b;
    const bool bContains = b.l <= a.l + eps && b.r + eps >= a.r
        && b.t <= a.t + eps && b.b + eps >= a.b;
    if (aContains || bContains) {
        if (!(aContains && bContains)) {
            addInsetSegments(aContains ? a : b, aContains ? b : a, out, true);
        }
        return;
    }
    const MeasureBounds intersection{
        std::max(a.l, b.l), std::max(a.t, b.t), std::min(a.r, b.r), std::min(a.b, b.b)};
    addInsetSegments(a, intersection, out, false);
    addInsetSegments(b, intersection, out, false);
}

bool measureBoundsSame(const MeasureBounds& a, const MeasureBounds& b) {
    constexpr float eps = 0.1f;
    return std::fabs(a.l - b.l) <= eps && std::fabs(a.t - b.t) <= eps
        && std::fabs(a.r - b.r) <= eps && std::fabs(a.b - b.b) <= eps;
}

// 画一条测距线（两端短刻度 + 中部数值标签）。
// `lateral`：把整条线沿其法线平移的屏幕像素数。控件测距与视觉测距往往落在同一位置，
// 两组线重叠后就都看不清；调用方让它们分别取 -lateral / +lateral 拉开，数值标签再放到
// 各自「偏离方向」的外侧，这样两组线和数值互不遮挡。
void drawMeasureSegments(ImDrawList* dl, const std::vector<MeasureSegment>& segments,
                         const ImVec2& org, float zoom, ImU32 color, float lateral = 0.0f) {
    for (const MeasureSegment& s : segments) {
        const ImVec2 a0(org.x + s.a.x * zoom, org.y + s.a.y * zoom);
        const ImVec2 b0(org.x + s.b.x * zoom, org.y + s.b.y * zoom);
        const float dx = b0.x - a0.x, dy = b0.y - a0.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        const float nx = len > 0.001f ? -dy / len : 0.0f;
        const float ny = len > 0.001f ? dx / len : -1.0f;
        const ImVec2 a(a0.x + nx * lateral, a0.y + ny * lateral);
        const ImVec2 b(b0.x + nx * lateral, b0.y + ny * lateral);
        dl->AddLine(a, b, color, 1.5f);
        dl->AddLine(ImVec2(a.x - nx * 3.0f, a.y - ny * 3.0f),
                    ImVec2(a.x + nx * 3.0f, a.y + ny * 3.0f), color, 1.5f);
        dl->AddLine(ImVec2(b.x - nx * 3.0f, b.y - ny * 3.0f),
                    ImVec2(b.x + nx * 3.0f, b.y + ny * 3.0f), color, 1.5f);
        char text[64];
        std::snprintf(text, sizeof(text), "%.1f px", static_cast<double>(s.value));
        const ImVec2 ts = ImGui::CalcTextSize(text);
        const ImVec2 mid((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        // 标签沿法线放到线外侧：平移方向为正就放 +n 侧，为负就放 -n 侧（平移为 0 时统一放 +n 侧）。
        const float side = lateral < 0.0f ? -1.0f : 1.0f;
        const float ext = std::fabs(nx) * ts.x * 0.5f + std::fabs(ny) * ts.y * 0.5f;
        const float gap = 4.0f * g_uiScale + ext;
        const ImVec2 anchor(mid.x + nx * side * gap, mid.y + ny * side * gap);
        const ImVec2 pos(anchor.x - ts.x * 0.5f, anchor.y - ts.y * 0.5f);
        dl->AddRectFilled(ImVec2(pos.x - 2.0f, pos.y - 1.0f),
                          ImVec2(pos.x + ts.x + 2.0f, pos.y + ts.y + 1.0f),
                          IM_COL32(0x11, 0x18, 0x20, 0xe8));
        dl->AddText(pos, color, text);
    }
}

// 在已解析出的两个测距目标之间绘制控件（蓝）与视觉（橙）两组测距；
// 两组同时存在时沿法线反向拉开，避免线与数值重叠。
void drawMeasurementPair(ImDrawList* dl, const ImVec2& org, float zoom,
                         const MeasureTarget& selected, const MeasureTarget& hovered) {
    if (!measureBoundsValid(selected.control) || !measureBoundsValid(hovered.control)) return;
    if (measurementSameTarget(selected, hovered)) return;
    const ImU32 controlColor = IM_COL32(0x00, 0x99, 0xff, 0xff);
    const ImU32 visualColor = IM_COL32(0xff, 0x9f, 0x43, 0xff);
    const MeasureBounds selectedVisual = selected.hasVisual ? selected.visual : selected.control;
    const MeasureBounds hoveredVisual = hovered.hasVisual ? hovered.visual : hovered.control;
    const bool showVisual = !measureBoundsSame(selectedVisual, selected.control)
        || !measureBoundsSame(hoveredVisual, hovered.control);
    const float lateral = showVisual ? 8.0f * g_uiScale : 0.0f;
    std::vector<MeasureSegment> control;
    buildMeasureSegments(selected.control, hovered.control, control);
    drawMeasureSegments(dl, control, org, zoom, controlColor, -lateral);
    if (showVisual) {
        std::vector<MeasureSegment> visual;
        buildMeasureSegments(selectedVisual, hoveredVisual, visual);
        drawMeasureSegments(dl, visual, org, zoom, visualColor, +lateral);
    }
}

void drawMeasurementOverlay(AppState& st, ImDrawList* dl, const ImVec2& org, float zoom) {
    if (!st.showSpacing) return;
    MeasureTarget selected, hovered;
    if (!measurementTargetSelected(st, selected) || !measurementTargetHovered(st, hovered)
        || measurementSameTarget(selected, hovered)) return;
    drawMeasurementPair(dl, org, zoom, selected, hovered);
}

ordered_json measurementBoundsJson(const MeasureBounds& b) {
    return ordered_json{{"left", b.l}, {"top", b.t}, {"right", b.r}, {"bottom", b.b},
                        {"width", b.r - b.l}, {"height", b.b - b.t}};
}

ordered_json measurementSegmentsJson(const std::vector<MeasureSegment>& segments) {
    ordered_json out = ordered_json::array();
    for (const MeasureSegment& s : segments) {
        out.push_back(ordered_json{{"a", {s.a.x, s.a.y}}, {"b", {s.b.x, s.b.y}},
                                   {"px", s.value}});
    }
    return out;
}

ordered_json buildMeasurementReport(AppState& st) {
    MeasureTarget selected, hovered;
    ordered_json out = ordered_json::object();
    const MeasureSource source = resolveMeasurement(st, selected, hovered);
    if (source == MeasureSource::None || measurementSameTarget(selected, hovered)) {
        out["active"] = false;
        return out;
    }
    out["active"] = true;
    out["enabled"] = st.showSpacing;
    out["source"] = source == MeasureSource::Tree ? "tree" : "canvas";
    out["selected"] = ordered_json{{"name", selected.name}, {"id", selected.id},
                                    {"dynamic", selected.dynamic}};
    out["hovered"] = ordered_json{{"name", hovered.name}, {"id", hovered.id},
                                   {"dynamic", hovered.dynamic}};
    out["selectedControl"] = measurementBoundsJson(selected.control);
    out["hoveredControl"] = measurementBoundsJson(hovered.control);
    const MeasureBounds selectedVisual = selected.hasVisual ? selected.visual : selected.control;
    const MeasureBounds hoveredVisual = hovered.hasVisual ? hovered.visual : hovered.control;
    std::vector<MeasureSegment> control, visual;
    buildMeasureSegments(selected.control, hovered.control, control);
    buildMeasureSegments(selectedVisual, hoveredVisual, visual);
    out["control"] = measurementSegmentsJson(control);
    out["visual"] = measurementSegmentsJson(visual);
    out["visualDifferent"] = !measureBoundsSame(selectedVisual, selected.control)
        || !measureBoundsSame(hoveredVisual, hovered.control);
    out["selectedVisual"] = measurementBoundsJson(selectedVisual);
    out["hoveredVisual"] = measurementBoundsJson(hoveredVisual);
    return out;
}

// ---------------- 主界面 ----------------
void updateWindowTitle(const AppState& st) {
    std::error_code ec;
    std::filesystem::path root = std::filesystem::absolute(u8path(st.prefabRoot), ec);
    if (ec) root = u8path(st.prefabRoot);
    root = root.lexically_normal();
    root.make_preferred();
    const std::wstring title = L"Prefab预览 - " + root.wstring();
    SetWindowTextW(g_hwnd, title.c_str());
}

// 「打开目录」：弹系统文件夹选择框，选中目录后载入其 prefab 到目录列表并重建索引。
// 取消（返回空串）时什么都不做。
void openDirPicked(AppState& st) {
    const std::string dir = pickFolderDialog(g_hwnd, st.prefabRoot);
    if (dir.empty()) return;
    st.prefabRoot = dir;
    ++st.directoryGeneration;
    if (!st.indexExplicit) st.indexPath.clear();
    configureWorkspaceIndex(st);
    st.searchBuf[0] = '\0'; st.selStructure.clear(); st.selFunction.clear();
    st.expandedDirectories.clear();
    st.directoryExpansionInitialized = false;
    updateWindowTitle(st);
    // 换了根目录：旧索引的描述表按 rel_path 建立，对新根不再可信，先丢弃
    st.descByRelBuilt = false;
    st.descByRel.clear();
    refreshList(st);          // 扫描新目录 → 目录列表
    invalidateResourcePreviews(st);
    startRebuildIndex(st);    // 后台重建索引（完成后 pollRebuild 自动重载）
    saveGuiState(st);
}

// ---------------- 左列布局基准尺寸（96 DPI 下的物理像素；实际用时乘 g_uiScale）----------------
// 这几个值原先是不随界面缩放的裸字面量：预留高度固定、而行高/字高随缩放一起变大，
// 于是同一块预留区在高缩放档（4K 常见）能装的行数更少——实测日志区 uiScale 1 显示 4 行、
// 1.5 与 2 只显示 3 行。统一乘 g_uiScale 后，各屏幕与各缩放档下的行数、占比都一致。
constexpr float kDynPanelBaseH = 160.0f;    // 动态 Widget 面板展开时的预留高度
constexpr float kResultsMinBaseH = 60.0f;   // 结果列表最小高度

// 目录列表的悬停提示：仍然是提示框，但锚点**固定在列表右上角**——框以该点为左上角向右展开，
// 即提示内容显示在**列表右侧**，顶边与列表顶对齐。位置与鼠标、与悬停的是哪一行都无关：
// 跟随行/跟随鼠标的提示框会在列表里跳来跳去，还会压在列表文字上。
// 用工具提示窗口绘制：ImGui 对 Tooltip 窗口尊重显式给的 SetNextWindowPos（不会再挪到鼠标处），
// 且它不吃输入、始终最上层、不受列表子窗口裁剪。
void drawRowTip(const ImVec2& listTopRight, const std::string& text) {
    if (text.empty()) return;
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float margin = 8.0f * g_uiScale;
    // 单行最长宽度：整体上限 420，且不超过右侧剩余空间——超了会被工作区顶回左侧、盖住列表
    const float rightSpace = vp->WorkPos.x + vp->WorkSize.x - margin - listTopRight.x;
    const float wrapW = std::max(160.0f * g_uiScale,
                                 std::min(420.0f * g_uiScale,
                                          rightSpace - style.WindowPadding.x * 2.0f));
    const ImVec2 textSize = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrapW);
    const ImVec2 winSize(textSize.x + style.WindowPadding.x * 2.0f,
                         textSize.y + style.WindowPadding.y * 2.0f);
    // 左上角落在列表右上角：向右展开、顶边与列表顶平齐
    ImVec2 pos(listTopRight.x, listTopRight.y);
    // 夹进工作区（提示不可交互，压住画布无妨，但别跑到屏幕外）
    pos.x = std::min(pos.x, vp->WorkPos.x + vp->WorkSize.x - winSize.x - margin);
    pos.y = std::min(pos.y, vp->WorkPos.y + vp->WorkSize.y - winSize.y - margin);
    pos.x = std::max(pos.x, vp->WorkPos.x + margin);
    pos.y = std::max(pos.y, vp->WorkPos.y + margin);
    ImGui::SetNextWindowPos(pos);
    if (ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrapW);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

bool saveEditedPrefab(AppState& st) {
    if (aiDocumentBusy(st)) { st.status = "AI 正在编辑，请先停止任务再保存"; return false; }
    finishMoveDrag(st);
    if (!st.editDocument->hasDocument()) return false;
    if (!st.inspectorUi.commitAll(*st.editDocument)) {
        logLine(st, "保存失败：" + st.inspectorUi.error); return false;
    }
    const bool firstSave = st.editDocument->isUntitled();
    std::string error;
    if (firstSave) {
        const auto choice = pickPrefabSaveDialog(g_hwnd, st);
        error = choice.error;
        if (error.empty() && choice.path.empty()) return false;
        if (error.empty()) {
            auto path = u8path(choice.path);
            if (path.extension().empty()) path += L".prefab";
            auto extension = path.extension().u8string();
            for (auto& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (extension != ".prefab") error = "请选择 .prefab 文件";
            const auto key = workspacePathKey(path.u8string());
            if (g_session) for (const auto& view : g_session->workspaces) {
                const auto existing = view->currentAbs.empty() ? view->pendingRestore : view->currentAbs;
                if (!existing.empty() && workspacePathKey(existing) == key) {
                    error = "目标 prefab 已在工具中打开，请选择其他文件名"; break;
                }
            }
            if (error.empty()) error = st.editDocument->saveAs(path, choice.overwrite);
        }
    } else error = st.editDocument->save();
    if (!error.empty()) { st.inspectorUi.error = error; logLine(st, "保存失败：" + error); return false; }
    st.inspectorUi.error.clear();
    if (firstSave) {
        st.currentAbs = st.editDocument->doc.path.u8string();
        if (g_session) g_session->prefabGuides[workspacePathKey(st.currentAbs)] = st.guides;
        st.currentName = st.editDocument->doc.path.stem().u8string();
        std::error_code ec;
        const auto relative = fs::relative(st.editDocument->doc.path, u8path(st.prefabRoot), ec);
        st.currentRel = ec ? std::string() : relative.u8string();
        if (g_session) g_session->documents[workspacePathKey(st.currentAbs)] = st.editDocument;
        st.inspectorUi.invalidateAssets(); st.previewInvalidated = true;
        recordRecentlyModified(*st.editDocument);
        if (g_session) for (const auto& workspace : g_session->workspaces) {
            if (!underRoot(st.editDocument->doc.path, workspace->prefabRoot)) continue;
            if (workspace->workspaceReady && workspace->resultMode == "directory") {
                refreshList(*workspace); workspace->selResult = currentPrefabResult(*workspace);
            }
            if (workspace->autoIndex) {
                const auto& rebuild = rebuildState();
                if (rebuild.running.load() || rebuild.done.load()) {
                    // 正在运行的扫描可能早于新文件创建；完成后再扫描一次，避免遗漏。
                    const auto queued = std::find_if(g_indexRequests.begin(), g_indexRequests.end(), [&](const auto& request) {
                        return request.root == workspace->prefabRoot && request.output == workspace->indexPath;
                    });
                    if (queued == g_indexRequests.end()) g_indexRequests.push_back(
                        {workspace->workspaceId, workspace->directoryGeneration, workspace->prefabRoot, workspace->indexPath});
                } else startRebuildIndex(*workspace);
            }
        }
        saveGuiState(st);
    }
    st.status = "已保存 prefab：" + st.currentAbs;
    logLine(st, st.status);
    return true;
}

void saveAndGenerateCcreator(AppState& st) {
    if (ccreatorExportBusy() || !saveEditedPrefab(st)) return;
    auto& job = ccreatorExportState();
    job.ownerId = st.workspaceId; job.prefab = st.currentAbs; job.lastResult = ordered_json(); ++job.starts;
    const auto prefab = job.prefab, sourceHash = pr::sha256Hex(st.editDocument->sourceBytes);
    st.status = "预制已保存，正在生成 ccreator：" + prefab;
    logLine(st, st.status);
    job.pending = std::async(std::launch::async, [prefab, sourceHash] { return ccreator::generate(prefab, sourceHash); });
}

void recordUiControl(AppState& st, const std::string& name) {
    const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    st.testControls[name] = ImVec4(a.x, a.y, b.x, b.y);
}

// 搜索筛选弹窗的交互状态是即时提交的：结构与功能选项共享一个全局单选组。
// CLI / selftest 仍可同时传入两个关键词；这里只约束交互式 UI 的点击路径。
void applySearchKeywordSelection(AppState& st, bool structure, const std::string& value) {
    if (structure) {
        st.selStructure = value;
        st.selFunction.clear();
    } else {
        st.selFunction = value;
        st.selStructure.clear();
    }

    if (composeSearchQuery(st).empty()) {
        logLine(st, "结构/功能关键词已清空，回到全部预制");
        refreshList(st);
    } else {
        runSearch(st);
    }
}

void drawSearchOptionGrid(AppState& st, const char* tableId, const char* title,
                          const KeywordOption* options, size_t count, bool structure) {
    ImGui::TextColored(ImColor(palette::kTextDim), "%s", title);
    float cellWidth = 0.0f;
    for (size_t i = 0; i < count; ++i)
        cellWidth = std::max(cellWidth, ImGui::CalcTextSize(options[i].value).x);
    cellWidth += ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
                 ImGui::GetStyle().CellPadding.x * 2.0f;
    const int columns = std::max(1, std::min(4, static_cast<int>(ImGui::GetContentRegionAvail().x / cellWidth)));
    if (!ImGui::BeginTable(tableId, columns, ImGuiTableFlags_SizingStretchSame)) return;
    const size_t total = count + (structure ? 1 : 0);
    for (size_t i = 0; i < total; ++i) {
        if (i % columns == 0) ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(static_cast<int>(i % columns));
        const bool none = structure && i == 0;
        const KeywordOption* option = none ? nullptr : &options[i - (structure ? 1 : 0)];
        const bool selected = none ? st.selStructure.empty() && st.selFunction.empty() :
            (structure ? st.selStructure == option->value : st.selFunction == option->value);
        if (ImGui::RadioButton(none ? "不限" : option->value, selected)) {
            applySearchKeywordSelection(st, structure, none ? "" : option->value);
            ImGui::CloseCurrentPopup();
        }
        recordUiControl(st, none ? "search-options-none" :
            std::string(structure ? "search-options-structure:" : "search-options-function:") + option->value);
        if (option && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", option->label);
    }
    ImGui::EndTable();
}

void drawSearchOptionsPopup(AppState& st) {
    if (!ImGui::BeginPopup("##search-options-popup", ImGuiWindowFlags_NoSavedSettings)) return;

    ImGui::TextColored(ImColor(palette::kTextStrong), "搜索筛选与相似");
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetFrameHeight() -
                    ImGui::GetStyle().WindowPadding.x);
    if (ImGui::SmallButton("×")) ImGui::CloseCurrentPopup();
    recordUiControl(st, "search-options-close");
    ImGui::Separator();
    drawSearchOptionGrid(st, "##search-options-structure-table", "结构",
                         kStructureKeywordOptions,
                         sizeof(kStructureKeywordOptions) / sizeof(kStructureKeywordOptions[0]), true);
    ImGui::Spacing();
    drawSearchOptionGrid(st, "##search-options-function-table", "功能",
                         kFunctionKeywordOptions,
                         sizeof(kFunctionKeywordOptions) / sizeof(kFunctionKeywordOptions[0]), false);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(ImColor(palette::kTextDim), "当前预制");
    ImGui::SameLine();
    if (st.currentName.empty()) {
        ImGui::TextDisabled("请先加载一个 prefab");
    } else {
        ImGui::TextUnformatted(st.currentName.c_str());
    }
    const bool similarEnabled = !st.currentAbs.empty();
    const float similarWidth = ImGui::CalcTextSize("找当前相似").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::BeginDisabled(!similarEnabled);
    if (ImGui::Button("找当前相似", ImVec2(similarWidth, 0))) {
        runFindSimilar(st);
        ImGui::CloseCurrentPopup();
    }
    recordUiControl(st, "search-options-similar");
    ImGui::EndDisabled();
    if (!similarEnabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("请先加载一个 prefab");
    }
    ImGui::EndPopup();
}

bool drawSearchOptionsButton(AppState& st, const ImVec2& size, ImVec2& minOut, ImVec2& maxOut) {
    const bool active = !st.selStructure.empty() || !st.selFunction.empty();
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, palette::kAccent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette::kAccentHover);
    }
    const bool clicked = ImGui::Button("##search-options-button", size);
    if (active) ImGui::PopStyleColor(2);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    minOut = min;
    maxOut = max;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 icon = hovered ? palette::kTextStrong : palette::kText;
    const float x0 = min.x + size.x * 0.25f;
    const float x1 = max.x - size.x * 0.25f;
    const float y0 = min.y + size.y * 0.28f;
    const float y1 = min.y + size.y * 0.50f;
    const float cx = (min.x + max.x) * 0.5f;
    const ImVec2 funnel[6] = {
        ImVec2(x0, y0), ImVec2(x1, y0), ImVec2(cx + size.x * 0.08f, y1),
        ImVec2(cx + size.x * 0.08f, max.y - size.y * 0.24f),
        ImVec2(cx - size.x * 0.08f, max.y - size.y * 0.24f), ImVec2(cx - size.x * 0.08f, y1),
    };
    dl->AddPolyline(funnel, 6, icon, ImDrawFlags_Closed, 1.5f * g_uiScale);
    if (active) dl->AddCircleFilled(ImVec2(max.x - size.x * 0.18f, min.y + size.y * 0.18f),
                                    size.x * 0.075f, palette::kTextStrong);
    recordUiControl(st, "search-options-button");
    if (hovered && !ImGui::IsPopupOpen("##search-options-popup")) ImGui::SetTooltip("搜索筛选与相似");
    return clicked;
}

// 两处搜索框共用内置清空按钮，保持尺寸、命中区域和悬停样式一致。
bool drawSearchClearButton(AppState& st, const char* id, const char* control,
                           ImVec2 qMin, ImVec2 qMax, const char* tooltip) {
    const float clearInset = 4.0f * g_uiScale;
    const float clearSize = std::max(16.0f * g_uiScale, ImGui::GetFrameHeight() - clearInset * 2.0f);
    const ImVec2 btnMin(qMax.x - clearSize - clearInset, qMin.y + clearInset);
    const ImVec2 btnMax(btnMin.x + clearSize, btnMin.y + clearSize);
    const ImVec2 cursorAfterRow = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(btnMin);
    const bool clearClicked = ImGui::InvisibleButton(id, ImVec2(clearSize, clearSize));
    recordUiControl(st, control);
    const bool clearHovered = ImGui::IsItemHovered();
    ImDrawList* clearDl = ImGui::GetWindowDrawList();
    if (clearHovered) clearDl->AddRectFilled(btnMin, btnMax, palette::kButtonHover, 3.0f);
    const ImVec2 crossSize = ImGui::CalcTextSize("×");
    clearDl->AddText(ImVec2((btnMin.x + btnMax.x - crossSize.x) * 0.5f,
                            (btnMin.y + btnMax.y - crossSize.y) * 0.5f),
                     clearHovered ? palette::kTextStrong : palette::kTextFaint, "×");
    if (clearHovered) ImGui::SetTooltip(tooltip);
    ImGui::SetCursorScreenPos(cursorAfterRow);
    return clearClicked;
}

void drawSearchBar(AppState& st) {
    // 列表顶部固定一行：输入框吃满剩余宽度，漏斗和搜索按钮保持紧凑。
    const float rowRightX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const float fieldX = ImGui::GetCursorPosX();
    const float optionsBtnW = ImGui::GetFrameHeight();
    const float searchBtnW = ImGui::CalcTextSize("搜索").x + ImGui::GetStyle().FramePadding.x * 2;
    const float rightBlockW = optionsBtnW + searchBtnW + ImGui::GetStyle().ItemSpacing.x * 2.0f;
    ImGui::SetNextItemWidth(std::max(1.0f, rowRightX - fieldX - rightBlockW));
    // 允许行末的「×」清除按钮叠在输入框右端取点击
    ImGui::SetNextItemAllowOverlap();
    if (ImGui::InputTextWithHint("##q", "搜文件名、所含文字或图片资源", st.searchBuf, sizeof(st.searchBuf),
                                 ImGuiInputTextFlags_EnterReturnsTrue)) {
        runSearch(st);
    }
    st.searchInputId = ImGui::GetItemID();
    if (ImGui::IsItemActive()) st.listFocusTarget = 0;
    recordUiControl(st, "search-query");
    const ImVec2 qMin = ImGui::GetItemRectMin();   // 输入框矩形：行末据此画「×」
    const ImVec2 qMax = ImGui::GetItemRectMax();

    ImGui::SameLine();
    ImVec2 optionsMin, optionsMax;
    if (drawSearchOptionsButton(st, ImVec2(optionsBtnW, ImGui::GetFrameHeight()), optionsMin,
                                optionsMax)) {
        ImGui::OpenPopup("##search-options-popup");
    }
    if (ImGui::IsPopupOpen("##search-options-popup")) {
        const ImGuiViewport* popupVp = ImGui::GetMainViewport();
        const float margin = 8.0f * g_uiScale;
        const float popupW = std::min(560.0f * g_uiScale, popupVp->WorkSize.x - margin * 2);
        const float popupH = popupVp->WorkSize.y - margin * 2;
        ImVec2 popupPos(optionsMin.x, optionsMax.y + ImGui::GetStyle().ItemSpacing.y);
        popupPos.x = std::min(popupPos.x, popupVp->WorkPos.x + popupVp->WorkSize.x - popupW - margin);
        popupPos.x = std::max(popupPos.x, popupVp->WorkPos.x + margin);
        ImGui::SetNextWindowPos(popupPos, ImGuiCond_Appearing);
        ImGui::SetNextWindowSizeConstraints(ImVec2(popupW, 0.0f), ImVec2(popupW, popupH));
    }
    drawSearchOptionsPopup(st);

    ImGui::SameLine();
    // 「搜索」是这一行的主要动作，用强调色（同表头选中色）与右侧灰色按钮区分开
    // 注意直接传 ImU32：ImColor 同时可转 ImU32/ImVec4，会让 PushStyleColor 的两个重载歧义
    ImGui::PushStyleColor(ImGuiCol_Button, palette::kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette::kAccentHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccentHover);
    const bool searchClicked = ImGui::Button("搜索", ImVec2(searchBtnW, 0));
    recordUiControl(st, "search-button");
    ImGui::PopStyleColor(3);
    if (searchClicked) runSearch(st);

    // 输入框内右端的「×」：清除搜索状态（关键词 + 结构/功能选择）并回到全部预制列表。
    // 叠在输入框上画，所以先用 InvisibleButton 占位再自己画底与字——用 Button("×") 会因内边距
    // 把字撑出小方框。画之前先存光标、画完还原，否则这一行之后的结果表位置会被带偏。
    const bool hasSearchState = st.searchBuf[0] != '\0' || !st.selStructure.empty() ||
                               !st.selFunction.empty() || st.resultMode != "directory";
    if (hasSearchState) {
        const bool clearClicked = drawSearchClearButton(st, "##clearsearch", "search-clear",
            qMin, qMax, "清除搜索，回到全部预制");
        if (clearClicked) {
            st.searchBuf[0] = '\0';
            st.selStructure.clear();
            st.selFunction.clear();
            logLine(st, "已清除搜索，回到全部预制");
            refreshList(st);   // 回到目录列表（该根下全部 prefab）
        }
    }
}

void processDocumentAction(AppState& st, bool& running) {
    if (aiDocumentBusy(st) && (st.pendingAction || g_closeRequested) &&
        (st.pendingClose || !hasOtherDocumentViews(st))) cancelAiTask();
    if (aiDocumentBusy(st) && st.pendingAction && (st.pendingClose || !hasOtherDocumentViews(st))) return;
    if (st.moveDrag && (st.pendingAction || g_closeRequested || ImGui::GetIO().AppFocusLost ||
        st.moveDrag->document != st.editDocument || st.moveDrag->plan.nodeId != st.selectedNodeId)) finishMoveDrag(st);
    if (g_closeRequested) {
        st.pendingAction = true; st.pendingClose = true; st.actionApproved = false;
        g_closeRequested = false;
    }
    if (st.pendingAction && !st.unsavedPopup) {
        const bool valid = st.inspectorUi.commitAll(*st.editDocument);
        const bool detach = !st.pendingClose && hasOtherDocumentViews(st);
        if (!st.actionApproved && (!valid || (!detach && st.editDocument->dirty()) || st.inspectorUi.hasDrafts())) st.unsavedPopup = true;
        else {
            const bool close = st.pendingClose;
            const auto path = st.pendingOpenPath;
            st.pendingAction = st.actionApproved = false;
            if (st.pendingTabClose && g_session) {
                st.pendingTabClose = false; g_session->approvedCloseId = st.workspaceId;
            }
            else if (close) {
                if (!g_session || !g_session->exitRequested) running = false;
                st.pendingClose = false;
            }
            else if (!path.empty()) {
                for (int i = 0; i < int(st.results.size()); ++i) if (st.results[i].path == path) {
                    const bool defer = st.deferOpen; st.deferOpen = false;
                    selectResult(st, i); st.deferOpen = defer;
                    return;
                }
                renderPrefab(st, path);
            }
        }
    }
    // 选中节点变化 → SFX 预览的「选中特效节点」判定变化，需重渲染以显示/隐藏该特效
    if (running && st.editDocument->hasDocument() && st.selectedNodeId != st.sfxLastSelected) {
        st.sfxLastSelected = st.selectedNodeId;
        st.previewInvalidated = true;
    }
    if (running && st.editDocument->hasDocument() && st.selectedNodeId != st.animationNode) {
        st.animationPlaying = false;
        st.animationRef.clear();
        st.animationEnabled = false;
        st.previewInvalidated = true;
    }
    // 属性编辑触发的重绘允许走增量（脏矩形局部重绘）；其余入口（打开文件、切选项、
    // 可见性切换等）仍走全量，避免选项/可见集变化时误用增量基准。
    if (running && st.editDocument->hasDocument() && (st.editDocument->revision != st.renderedRevision || st.previewInvalidated))
        renderPrefab(st, st.currentAbs, true);
}

void unsavedDocumentPopup(AppState& st) {
    if (st.unsavedPopup && !ImGui::IsPopupOpen("未保存修改")) ImGui::OpenPopup("未保存修改");
    ImGui::SetNextWindowSize(ImVec2(450 * g_uiScale, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("未保存修改", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ImGui::TextWrapped("%s", (st.currentAbs.empty() ? st.currentName : st.currentAbs).c_str());
    if (!st.inspectorUi.error.empty()) ImGui::TextWrapped("%s", st.inspectorUi.error.c_str());
    ImGui::Separator();
    const ui::DialogButton buttons[] = {
        {"保存", "confirm-save", ui::kPrimaryButton},
        {"放弃", "confirm-discard"},
        {"取消", "confirm-cancel"},
    };
    const int clicked = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons);
    if (clicked == 0 && saveEditedPrefab(st)) {
        st.unsavedPopup = false; st.actionApproved = true; ImGui::CloseCurrentPopup();
    }
    if (clicked == 1) {
        discardWorkspaceChanges(st);
        st.unsavedPopup = false; st.actionApproved = true; ImGui::CloseCurrentPopup();
    }
    if (clicked == 2) {
        st.ensureResultVisibleFrames = 0;
        st.pendingTabClose = false;
        if (g_session) g_session->exitRequested = false;
        st.pendingAction = st.unsavedPopup = st.actionApproved = false; ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void setListPanelVisible(AppState& st, bool visible) {
    if (visible == !st.listPanelCollapsed) return;
    st.listPanelCollapsed = !visible;
    if (visible) {
        st.restoreResultsScroll = st.restoreDynamicScroll = true;
    } else {
        st.focusPanel = 2;
        st.focusCanvasPending = true;
    }
    saveGuiState(st);
}

void setNodePanelVisible(AppState& st, bool visible) {
    if (visible == !st.nodePanelCollapsed) return;
    if (visible) {
        st.restoreTreeScroll = st.restoreInspectorScroll = true;
    } else {
        st.inspectorUi.commitAll(*st.editDocument);
        st.focusPanel = 2;
        st.focusCanvasPending = true;
    }
    st.nodePanelCollapsed = !visible;
    saveGuiState(st);
}

void setLogVisible(AppState& st, bool visible) {
    if (visible == st.logVisible) return;
    st.logVisible = visible;
    if (visible) {
        st.logScrollToEnd = 2;
    } else {
        st.focusPanel = 2;
        st.focusCanvasPending = true;
    }
    saveGuiState(st);
}

void setInspectorVisible(AppState& st, bool visible) {
    if (visible == st.showInspector) return;
    if (!visible) st.inspectorUi.commitAll(*st.editDocument);
    else st.restoreInspectorScroll = true;
    st.showInspector = visible;
    if (!visible) st.restoreTreeScroll = true;
    saveGuiState(st);
}

void setInspectorDocked(AppState& st, bool docked) {
    if (st.inspectorDocked == docked) return;
    st.inspectorDocked = docked;
    setInspectorVisible(st, docked);
}

void returnToNodeTree(AppState& st) {
    if (st.inspectorDocked) st.inspectorUi.commitAll(*st.editDocument);
    else setInspectorVisible(st, false);
    setNodePanelVisible(st, true);
    st.inspectorOpenRequested = false;
    st.focusInspectorPending = false;
    st.focusCanvasPending = false;
    // 草稿提交后释放输入控件；树在下一帧接管键盘焦点。
    ImGui::ClearActiveID();
    st.focusTreePending = true;
    std::vector<int> path{0};
    if (st.selectedNodeId != -1 && findPathByItemIndex(st.skeleton, path, st.selectedNodeId)) {
        st.expandTreePath = path;
        st.expandTreePending = true;
        st.ensureTreeSelectionVisibleFrames = 2;
    }
}

void drawNodeTreeContents(AppState& st, TreeHover& treeHover) {
    if (st.restoreTreeScroll) {
        ImGui::SetNextWindowScroll(ImVec2(st.treeScrollX, st.treeScrollY));
        st.restoreTreeScroll = false;
    }
    ImGui::BeginChild("##tree", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    if (st.focusTreePending) {
        ImGui::SetWindowFocus();
        st.focusTreePending = false;
    }
    st.treeFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    st.treeKeyOwner = ImGui::GetCurrentWindow()->ID;
    const auto& context = *ImGui::GetCurrentContext();
    // 在绘制重命名输入框之前记录，避免回车提交后同一帧又打开属性页。
    st.treeKeyboardBlocked = st.renameNodeId >= 0 || ImGui::GetIO().WantTextInput ||
        (context.ActiveId != 0 && context.InputTextState.ID == context.ActiveId);
    if (st.treeFocused) {
        st.focusPanel = 3;
    }
    if (st.treeFocused && !st.treeKeyboardBlocked &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && !ImGui::GetDragDropPayload()) {
        ImGui::SetKeyOwner(ImGuiKey_UpArrow, st.treeKeyOwner, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_DownArrow, st.treeKeyOwner, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_Enter, st.treeKeyOwner, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, st.treeKeyOwner, ImGuiInputFlags_LockThisFrame);
    }
    if (st.treeStateDocument.lock() != st.editDocument) {
        st.treeStateDocument = st.editDocument; st.treeNodeOpen.clear();
    }
    st.nodeDragHoverSeen = false;
    st.treeScrollX = ImGui::GetScrollX(); st.treeScrollY = ImGui::GetScrollY();
    st.treeScrollMaxX = ImGui::GetScrollMaxX();
    const auto& viewport = ImGui::GetCurrentWindow()->InnerRect;
    st.testControls["node-tree-viewport"] = ImVec4(viewport.Min.x, viewport.Min.y, viewport.Max.x, viewport.Max.y);
    if (st.skeleton.is_object()) {
        std::vector<int> rootPath{0}, toggleRequest;
        if (st.nodeSearchBuf[0]) drawNodeSearchResults(st, st.skeleton, rootPath, true, toggleRequest, treeHover);
        else drawNode(st, st.skeleton, rootPath, true, toggleRequest, treeHover);
        if (st.nodeSearchBuf[0] && st.nodeSearchVisible.empty())
            ImGui::TextColored(ImColor(palette::kTextFaint), "未找到匹配节点");
        if (st.nodeSearchBuf[0] && !st.nodeSearchVisible.count(st.selectedNodeId)) {
            st.ensureTreeSelectionVisibleFrames = 0;
            st.scrollTreeSelection = false;
        }
        // 隐藏面板时不消费待处理的祖先展开请求，展开后再处理最新选择。
        st.expandTreePending = false;
        st.expandTreePath.clear();
        if (!toggleRequest.empty()) {
            toggleNodeVisibility(st, toggleRequest);
            st.previewInvalidated = true;
        }
    } else ImGui::TextColored(ImColor(palette::kTextFaint), "（渲染后显示）");
    nodeContextMenu(st);
    if (!st.nodeDragHoverSeen) st.nodeDragHoverToken = 0;
    const auto* drag = ImGui::GetDragDropPayload();
    if (drag && drag->IsDataType(kNodeDragType) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
        const auto& bounds = ImGui::GetCurrentWindow()->InnerRect;
        const float margin = 24 * g_uiScale, mouseY = ImGui::GetIO().MousePos.y;
        float direction = mouseY < bounds.Min.y + margin ? -1.0f : mouseY > bounds.Max.y - margin ? 1.0f : 0.0f;
        if (direction) ImGui::SetScrollY(ImGui::GetScrollY() + direction * 300 * g_uiScale * ImGui::GetIO().DeltaTime);
    }
    st.treeScrollY = ImGui::GetScrollY();
    ImGui::EndChild();
    recordUiControl(st, "node-tree");
}

void drawInspectorContents(AppState& st) {
    syncInspectorPreview(st);
    if (st.restoreInspectorScroll) {
        ImGui::SetNextWindowScroll(ImVec2(0, st.inspectorScrollY));
        st.restoreInspectorScroll = false;
    }
    ImGui::BeginChild("##inspector", ImVec2(0, 0));
    if (st.inspectorScrollRequest >= 0) {
        ImGui::SetScrollY(st.inspectorScrollRequest); st.inspectorScrollRequest = -1;
    }
    if (TempReferenceNode* temp = tempReference(st, st.selectedNodeId)) {
        const int id = temp->id;
        const std::string documentPath = st.tempReferencePath;
        const auto* document = st.editDocument.get();
        const ordered_json values = {{"x", temp->x}, {"y", temp->y},
            {"width", temp->width}, {"height", temp->height},
            {"opacity", temp->opacity * 100.0f}};
        ImGui::BeginDisabled(bool(st.moveDrag) || aiDocumentBusy(st));
        st.inspectorUi.drawReferenceProperties(documentPath + ":" + std::to_string(id), values, g_uiScale,
            [&st, id, documentPath, document](const std::string& field, double value) -> std::string {
                auto* node = tempReference(st, id);
                if (!node || st.tempReferencePath != documentPath || st.editDocument.get() != document)
                    return "临时参考图已失效";
                if (field == "x") node->x = float(value);
                else if (field == "y") node->y = float(value);
                else if (field == "width") node->width = float(value);
                else if (field == "height") node->height = float(value);
                else if (field == "opacity") node->opacity = float(value / 100.0);
                else return "未知参考图属性";
                st.previewInvalidated = true;
                return {};
            });
        ImGui::TextWrapped("%s", temp->path.c_str());
        recordUiControl(st, "reference:path");
        if (ImGui::Button("删除临时参考图")) removeTempReference(st, id);
        recordUiControl(st, "reference:delete");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("此节点是临时节点，用来显示参考图，不会保存到prefab中");
        ImGui::EndDisabled();
        st.inspectorScrollY = ImGui::GetScrollY();
        ImGui::EndChild();
        recordUiControl(st, "inspector-content");
        return;
    }
    // SFX 预览面板状态注入：仅在选中带 cc.SFX 的节点时提供播放/时间控件
    inspector::SfxPanelState sfxState;
    sfxState.clientRoot = st.sfxRoot.empty() ? resolveSfxRoot(st) : normalizeSfxRoot(st.sfxRoot);
    sfxState.workspace = st.workspaceId;
    if(g_session->sfxBackgroundStarted) sfxState.service = sessionSfxEngine(sfxState.clientRoot);
    sfxState.pickerOpened = [&st] {
        st.sfxPlaying = false; st.sfxPreparePending = false;
        if(st.sfxService) st.sfxService->cancel(st.workspaceId,++st.sfxGeneration);
    };
    sfxState.pickerApplied = [&st] {
        invalidateSfxPreview(st);st.sfxPlaying=st.sfxRequested=st.sfxWasRequested=false;
        st.sfxNodeTimes[st.sfxSelectedId]=0;st.sfxIdentityKey.clear();st.sfxReferenceBounds.clear();
        st.previewInvalidated=true;
    };
    sfxState.selectedIsSfx = st.sfxSelectedId >= 0;
    sfxState.nodeId = st.sfxSelectedId;
    sfxState.rootReady = !st.sfxRoot.empty();
    sfxState.duration = std::max(0.1f, st.sfxDuration);
    sfxState.warnings = &st.sfxWarnings;
    sfxState.requested = &st.sfxRequested;
    sfxState.retry = &st.sfxRetry;
    sfxState.status = !st.sfxService ? "未启动" :
        (st.sfxService->state() == pr::SfxPreviewState::starting ? "引擎准备中" :
         st.sfxService->state() == pr::SfxPreviewState::preparing ? "素材准备中" :
         st.sfxService->state() == pr::SfxPreviewState::rendering ? "渲染中" :
         st.sfxService->state() == pr::SfxPreviewState::failed ? "特效后端不可用" : st.sfxPrepared ? "素材就绪" : "引擎就绪");
    if (sfxState.selectedIsSfx) {
        sfxState.playing = &st.sfxPlaying;
        sfxState.time = &st.sfxNodeTimes[st.sfxSelectedId];
        sfxState.invalidated = &st.previewInvalidated;
    }
    st.inspectorUi.setSfxState(sfxState);
    std::vector<inspector::AnimationClipRow> animationRows;
    animationRows.reserve(st.animationClips.size());
    for (const auto& entry : st.animationClips) {
        animationRows.push_back({entry.ref, entry.name, entry.error, entry.available});
    }
    inspector::AnimationPanelState animationState;
    animationState.nodeId = st.animationNode;
    animationState.selectedIsAnimation = st.animationNode == st.selectedNodeId;
    animationState.clips = &animationRows;
    animationState.activeRef = st.animationRef;
    animationState.playing = st.animationPlaying;
    animationState.playClip = [&st](const std::string& ref) { playAnimationClip(st, ref); };
    animationState.stopClip = [&st](const std::string& ref) { stopAnimationClip(st, ref); };
    st.inspectorUi.setAnimationState(animationState);
    st.inspectorUi.assetApplied = [&st] {
        invalidateResourcePreviews(st, true);
    };
    st.inspectorUi.nodeDragValid = [&st](const NodeDragPayload& source) {
        return !isTempReference(st, source.node) && !aiDocumentBusy(st) && !st.moveDrag && validNodeDrag(st, source);
    };
    ImGui::BeginDisabled(bool(st.moveDrag) || aiDocumentBusy(st));
    st.inspectorUi.draw(*st.editDocument, st.selectedNodeId, documentContextPath(st), g_uiScale, g_session->componentClipboard);
    ImGui::EndDisabled();
    st.inspectorScrollY = ImGui::GetScrollY();
    ImGui::EndChild();
    recordUiControl(st, "inspector-content");
}

void drawInspectorHeader(AppState& st) {
    const auto& style = ImGui::GetStyle();
    const float gap = style.ItemSpacing.x;
    const bool hasEdits = st.editDocument->dirty() || st.inspectorUi.hasDrafts();
    const float actionsWidth = ImGui::CalcTextSize("中").x + ImGui::CalcTextSize("英").x +
        style.FramePadding.x * 4 + gap + (hasEdits ? ImGui::CalcTextSize("保存").x + style.FramePadding.x * 2 + gap : 0);
    const float available = ImGui::GetContentRegionAvail().x;
    const float startX = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImColor(palette::kTextDim), "节点属性");
    recordUiControl(st, "inspector-title");
    if (available >= ImGui::CalcTextSize("节点属性").x + gap + actionsWidth)
        ImGui::SameLine(startX + available - actionsWidth);
    if (hasEdits) {
        if (ImGui::Button("保存")) st.saveRequested = true;
        recordUiControl(st, "save");
        ImGui::SameLine();
    }
    auto languageButton = [&](const char* caption, const char* key, inspector::InspectorLanguage language) {
        const bool selected = g_session->inspectorLanguage == language;
        if (selected) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.36f, 0.69f, 1));
        ImGui::PushID(key);
        const bool clicked = ImGui::Button(caption);
        ImGui::PopID();
        recordUiControl(st, key);
        if (selected) ImGui::PopStyleColor();
        if (clicked && !selected) {
            g_session->inspectorLanguage = language;
            saveGuiState(st);
        }
    };
    languageButton("中", "inspector-language-zh", inspector::InspectorLanguage::Chinese);
    ImGui::SameLine();
    languageButton("英", "inspector-language-en", inspector::InspectorLanguage::English);
    st.inspectorUi.setLanguage(g_session->inspectorLanguage);
    ImGui::Separator();
}

void drawLegacyInspectorPanel(AppState& st, float height) {
    // 收起态不再单独画窄条：展开按钮移进预览工具条行（钉在窗口最右），左列由此可以一直铺到窗口右缘。
    if (st.nodePanelCollapsed) {
        st.inspectorUi.flush(*st.editDocument);
        return;
    }

    float width = st.nodeLayoutW;
    splitterBar("##splitR", &width, std::min(width, 200.0f * g_uiScale),
                std::min(900.0f * g_uiScale, st.rightPanelBudget), height, -1.0f);
    if (width != st.nodeLayoutW) st.rightW = width;
    if (ImGui::IsItemDeactivated()) saveGuiState(st);
    recordUiControl(st, "node-panel-splitter");
    ImGui::BeginChild("##nodepanel", ImVec2(st.nodeLayoutW, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (st.focusInspectorPending) {
        ImGui::SetWindowFocus();
        st.focusInspectorPending = false;
    }
    st.inspectorFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    if (st.inspectorFocused) st.focusPanel = 3;
    bool returnToTree = st.showInspector &&
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_NoPopupHierarchy |
                               ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    if (returnToTree && st.inspectorConflictClick) returnToTree = false;
    const bool hasEdits = st.editDocument->dirty() || st.inspectorUi.hasDrafts();
    const auto& style = ImGui::GetStyle();
    const ImVec2 headerOrigin = ImGui::GetCursorPos();
    const float headerWidth = ImGui::GetContentRegionAvail().x;
    const float frame = ImGui::GetFrameHeight(), gap = style.ItemSpacing.x;
    const float toggleX = headerOrigin.x + headerWidth - frame;
    auto buttonWidth = [&](const char* caption) { return ImGui::CalcTextSize(caption).x + style.FramePadding.x * 2; };
    const float saveWidth = buttonWidth("保存"), backWidth = buttonWidth("返回");
    const float zhWidth = buttonWidth("中"), enWidth = buttonWidth("英");
    const float languageWidth = st.showInspector ? zhWidth + enWidth + 2 * gap : 0;
    const float actionsWidth = frame + languageWidth + (hasEdits ? saveWidth + gap : 0);
    const bool wrapActions = st.showInspector && headerWidth < backWidth + gap + actionsWidth;
    auto drawBack = [&] {
        if (ImGui::Button("返回")) returnToTree = true;
        recordUiControl(st, "back");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("返回节点树（Backspace，或在节点属性面板内单击鼠标右键；输入框编辑时优先删除文字）");
    };
    auto drawSave = [&] {
        if (ImGui::Button("保存")) st.saveRequested = true;
        recordUiControl(st, "save");
    };
    if (st.showInspector && !wrapActions) {
        drawBack();
        if (headerWidth >= backWidth + ImGui::CalcTextSize("节点属性").x + 2 * gap + actionsWidth) {
            ImGui::SameLine(); ImGui::TextColored(ImColor(palette::kTextDim), "节点属性");
            recordUiControl(st, "panel-title");
        }
    } else if (!st.showInspector) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImColor(palette::kTextDim), "节点树");
        recordUiControl(st, "panel-title");
    }
    if (hasEdits && !wrapActions) {
        ImGui::SetCursorPos(ImVec2(toggleX - languageWidth - gap - saveWidth, headerOrigin.y));
        drawSave();
    }
    if (st.showInspector) {
        auto languageButton = [&](const char* caption, const char* key, inspector::InspectorLanguage language, float x) {
            ImGui::SetCursorPos(ImVec2(x, headerOrigin.y));
            const bool selected = g_session->inspectorLanguage == language;
            if (selected) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.36f, 0.69f, 1));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.46f, 0.82f, 1));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.11f, 0.27f, 0.55f, 1));
            }
            ImGui::PushID(key);
            const bool clicked = ImGui::Button(caption);
            ImGui::PopID();
            recordUiControl(st, key);
            if (selected) ImGui::PopStyleColor(3);
            if (clicked && !selected) {
                g_session->inspectorLanguage = language;
                saveGuiState(st);
            }
        };
        languageButton("中", "inspector-language-zh", inspector::InspectorLanguage::Chinese, toggleX - languageWidth);
        languageButton("英", "inspector-language-en", inspector::InspectorLanguage::English, toggleX - enWidth - gap);
        st.inspectorUi.setLanguage(g_session->inspectorLanguage);
    }
    ImGui::SetCursorPos(ImVec2(toggleX, headerOrigin.y));
    const bool collapse = ImGui::ArrowButton("##toggle-nodepanel", ImGuiDir_Right);
    recordUiControl(st, "node-panel-toggle");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("收起节点面板");
    if (wrapActions) {
        const float rowY = headerOrigin.y + frame + style.ItemSpacing.y;
        ImGui::SetCursorPos(ImVec2(headerOrigin.x, rowY));
        drawBack();
        if (hasEdits) {
            ImGui::SetCursorPos(ImVec2(headerOrigin.x + headerWidth - saveWidth, rowY));
            drawSave();
        }
    }
    ImGui::Separator();
    drawInspectorContents(st);
    st.inspectorUi.flush(*st.editDocument);
    if (st.inspectorUi.takePickerSearchHistoryDirty()) saveGuiState(st);
    if (returnToTree) returnToNodeTree(st);
    if (collapse) setNodePanelVisible(st, false);
    ImGui::EndChild();
    recordUiControl(st, "node-panel");
}

void drawNodeSearch(AppState& st, float width) {
    const auto& style = ImGui::GetStyle();
    const float inset = 4.0f * g_uiScale;
    const float clearSize = std::max(16.0f * g_uiScale, ImGui::GetFrameHeight() - 2 * inset);
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + width, min.y + ImGui::GetFrameHeight());
    // 绘制完整边框，文字输入区域预留右侧 × 的空间，长文字及光标不会进入按钮区域。
    ImGui::RenderFrame(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), true, style.FrameRounding);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::SetNextItemWidth(std::max(1.0f, width - clearSize - 2 * inset));
    // 文档切换使用新输入 ID，避免 ImGui 把旧输入框失焦时的文字回写到已清空的缓冲区。
    ImGui::PushID(st.editDocument.get());
    bool changed = ImGui::InputTextWithHint("##node-search", "搜索节点", st.nodeSearchBuf, sizeof(st.nodeSearchBuf));
    st.nodeSearchInputId = ImGui::GetItemID();
    ImGui::PopID();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    st.testControls["node-search"] = ImVec4(min.x, min.y, max.x, max.y);
    // 保留整个输入框占宽，按钮覆盖其内部右端。
    ImGui::SameLine(0, 0);
    ImGui::Dummy(ImVec2(clearSize + 2 * inset, ImGui::GetFrameHeight()));
    if (st.nodeSearchBuf[0] && drawSearchClearButton(st, "##node-search-clear", "node-search-clear",
            min, max, "清除搜索，显示全部节点")) {
        st.nodeSearchBuf[0] = '\0';
        changed = true;
    }
    if (changed) {
        st.treeVisiblePaths.clear();
        st.expandTreePending = st.scrollTreeSelection = false;
        st.expandTreePath.clear(); st.ensureTreeSelectionVisibleFrames = 0;
        std::vector<int> path{0};
        if (!st.nodeSearchBuf[0] && st.selectedNodeId >= 0 &&
            findPathByItemIndex(st.skeleton, path, st.selectedNodeId)) {
            // 清空筛选后展开当前选择的祖先；保留两帧定位，等待完整树的滚动范围更新。
            st.expandTreePath = std::move(path);
            st.expandTreePending = true;
            st.ensureTreeSelectionVisibleFrames = 2;
        } else {
            st.treeScrollY = 0; st.restoreTreeScroll = true;
        }
    }
    refreshNodeSearch(st);
}

void drawNodePanel(AppState& st, float height, TreeHover& treeHover) {
    if (!st.inspectorDocked && st.showInspector) {
        drawLegacyInspectorPanel(st, height);
        return;
    }
    if (st.nodePanelCollapsed) {
        st.inspectorUi.flush(*st.editDocument);
        return;
    }
    // 固定本帧布局，标题按钮和双击在完成绘制后再切换，避免点击穿透。
    const bool inspectorVisible = st.inspectorDocked;
    const auto& style = ImGui::GetStyle();
    const float treeMax = std::max(st.nodeLayoutW, st.rightPanelBudget - st.inspectorLayoutW);
    float treeWidth = st.nodeLayoutW;
    splitterBar("##splitR", &treeWidth, std::min(treeWidth, 200.0f * g_uiScale),
                std::min(900.0f * g_uiScale, treeMax), height, -1.0f);
    if (treeWidth != st.nodeLayoutW) st.rightW = treeWidth;
    if (ImGui::IsItemDeactivated()) saveGuiState(st);
    recordUiControl(st, "node-panel-splitter");
    ImGui::BeginChild("##nodepanel", ImVec2(st.nodeLayoutW, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) st.focusPanel = 3;
    const ImVec2 origin = ImGui::GetCursorPos();
    const float headerWidth = ImGui::GetContentRegionAvail().x;
    const float frame = ImGui::GetFrameHeight(), gap = style.ItemSpacing.x;
    const float propertyWidth = frame;
    ImGui::AlignTextToFramePadding();
    const std::string treeTitle = st.selectedNodes.size() > 1 ?
        "节点树 (" + std::to_string(st.selectedNodes.size()) + ")" : "节点树";
    ImGui::TextColored(ImColor(palette::kTextDim), "%s", treeTitle.c_str());
    recordUiControl(st, "panel-title");
    const float titleWidth = ImGui::CalcTextSize(treeTitle.c_str()).x;
    const float actionsWidth = propertyWidth + frame + gap;
    const bool wrapActions = headerWidth < titleWidth + 100.0f * g_uiScale + actionsWidth + 2 * gap;
    ImGui::SameLine();
    drawNodeSearch(st, std::max(1.0f, headerWidth - titleWidth - gap - (wrapActions ? 0 : actionsWidth + gap)));
    if (wrapActions)
        ImGui::SetCursorPos(ImVec2(origin.x + headerWidth - actionsWidth, origin.y + frame + style.ItemSpacing.y));
    else ImGui::SameLine(origin.x + headerWidth - actionsWidth);
    if (inspectorVisible) {
        ImGui::PushStyleColor(ImGuiCol_Button, ui::kPrimaryButton[0]);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::kPrimaryButton[1]);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ui::kPrimaryButton[2]);
    }
    const bool toggleInspector = ImGui::Button("##inspector-toggle", ImVec2(frame, frame));
    if (inspectorVisible) ImGui::PopStyleColor(3);
    recordUiControl(st, "inspector-toggle");
    // 分栏图标：右侧实心区域代表属性栏，直接绘制以适配各档 DPI。
    const ImVec2 buttonMin = ImGui::GetItemRectMin();
    const ImVec2 iconMin(buttonMin.x + frame * 0.21f, buttonMin.y + frame * 0.25f);
    const ImVec2 iconMax(buttonMin.x + frame * 0.79f, buttonMin.y + frame * 0.75f);
    const float divider = iconMin.x + (iconMax.x - iconMin.x) * 0.58f;
    auto* iconDrawList = ImGui::GetWindowDrawList();
    const ImU32 iconColor = ImGui::GetColorU32(ImGuiCol_Text);
    iconDrawList->AddRect(iconMin, iconMax, iconColor, g_uiScale, 0, g_uiScale);
    iconDrawList->AddRectFilled(ImVec2(divider, iconMin.y), iconMax, iconColor);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(inspectorVisible ? "关闭并排属性栏" : "并排显示节点属性");
    ImGui::SameLine();
    const bool collapse = ImGui::ArrowButton("##toggle-nodepanel", ImGuiDir_Right);
    recordUiControl(st, "node-panel-toggle");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("收起节点面板");
    if (!inspectorVisible && (st.editDocument->dirty() || st.inspectorUi.hasDrafts())) {
        if (ImGui::Button("保存")) st.saveRequested = true;
        recordUiControl(st, "save");
    }
    ImGui::Separator();
    drawNodeTreeContents(st, treeHover);
    ImGui::EndChild();
    recordUiControl(st, "node-panel");

    if (inspectorVisible) {
        // 属性栏独立占宽，拖动仅改变其偏好宽度，节点树保持原宽度。
        const float maxWidth = std::max(st.inspectorLayoutW,
            st.rightPanelBudget - st.nodeLayoutW);
        float width = st.inspectorLayoutW;
        splitterBar("##splitInspector", &width, std::min(width, 240.0f * g_uiScale),
                    maxWidth, height, -1.0f);
        if (width != st.inspectorLayoutW) st.inspectorWidthBase = std::max(240.0f, width / g_uiScale);
        if (ImGui::IsItemDeactivated()) saveGuiState(st);
        recordUiControl(st, "inspector-splitter");
        ImGui::BeginChild("##inspector-panel", ImVec2(st.inspectorLayoutW, height), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        st.inspectorFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
        if (st.inspectorFocused) st.focusPanel = 3;
        drawInspectorHeader(st);
        drawInspectorContents(st);
        ImGui::EndChild();
        recordUiControl(st, "inspector-panel");
    }
    st.inspectorUi.flush(*st.editDocument);
    if (st.inspectorUi.takePickerSearchHistoryDirty()) saveGuiState(st);
    if (toggleInspector) setInspectorDocked(st, !inspectorVisible);
    if (collapse) setNodePanelVisible(st, false);
}

struct DirectoryResultNode {
    std::string name;
    std::string path;
    std::map<std::string, DirectoryResultNode> directories;
    std::vector<int> files;
};

DirectoryResultNode buildDirectoryResultTree(const AppState& st) {
    DirectoryResultNode root;
    for (int i = 0; i < static_cast<int>(st.results.size()); i++) {
        const ResultRow& row = st.results[i];
        const std::string rel = resultRelativePath(row);
        DirectoryResultNode* node = &root;
        size_t begin = 0;
        for (;;) {
            const size_t slash = rel.find('/', begin);
            if (slash == std::string::npos) {
                node->files.push_back(i);
                break;
            }
            const std::string part = rel.substr(begin, slash - begin);
            if (part.empty()) { begin = slash + 1; continue; }
            auto& child = node->directories[part];
            if (child.name.empty()) {
                child.name = part;
                child.path = node->path.empty() ? part : node->path + "/" + part;
            }
            node = &child;
            begin = slash + 1;
        }
    }
    return root;
}

struct ListTypingTarget {
    std::string name;
    std::string directoryPath;
    int resultIndex = -1;
};

const char* listTypingTargetName(void* userData, int index) {
    const auto* targets = static_cast<const std::vector<ListTypingTarget>*>(userData);
    return (*targets)[index].name.c_str();
}

// 输入名称只匹配展开项目；方向键沿同一树顺序遍历，包含折叠目录的文件。
void appendDirectoryTargets(const AppState& st, const DirectoryResultNode& node,
                            std::vector<ListTypingTarget>& targets, bool includeCollapsed) {
    for (const auto& entry : node.directories) {
        const DirectoryResultNode& child = entry.second;
        targets.push_back({child.name, child.path, -1});
        if (includeCollapsed || st.expandedDirectories.count(child.path) != 0)
            appendDirectoryTargets(st, child, targets, includeCollapsed);
    }
    for (const int index : node.files) {
        targets.push_back({st.results[index].fileName, "", index});
    }
}

int nextDirectoryResult(const AppState& st, int currentResult, int step) {
    std::vector<ListTypingTarget> targets;
    appendDirectoryTargets(st, buildDirectoryResultTree(st), targets, true);
    const int count = static_cast<int>(targets.size());
    const int direction = step >= 0 ? 1 : -1;
    int current = direction > 0 ? -1 : count;
    for (int i = 0; i < count; ++i) {
        const auto& target = targets[i];
        const bool selected = st.selDirectory.empty()
            ? target.resultIndex >= 0 && target.resultIndex == currentResult
            : target.resultIndex < 0 && target.directoryPath == st.selDirectory;
        if (selected) { current = i; break; }
    }
    for (int i = current + direction; i >= 0 && i < count; i += direction)
        if (targets[i].resultIndex >= 0) return targets[i].resultIndex;
    return -1;
}

void focusListTypingTarget(AppState& st, const ListTypingTarget& target) {
    st.ensureResultVisibleFrames = 0;
    st.scrollResultsToTop = false;
    st.directoryRevealFrames = 0;
    if (target.resultIndex >= 0 && target.resultIndex < static_cast<int>(st.results.size())) {
        st.selResult = target.resultIndex;
        st.keyboardSelectionAnchor = target.resultIndex;
        st.selDirectory.clear();
        st.scrollDirectoryTarget.clear();
        st.scrollResults = true;
        return;
    }
    if (target.directoryPath.empty()) return;
    st.selResult = -1;
    st.keyboardSelectionAnchor = -1;
    st.selDirectory = target.directoryPath;
    st.scrollDirectoryTarget = target.directoryPath;
    st.scrollResults = false;
}

void handleListTyping(AppState& st) {
    ImGuiIO& io = ImGui::GetIO();
    const bool listFocusLost = !st.resultListFocused || st.listFocusTarget != 1 ||
                               st.focusPanel != 1 || st.listPanelCollapsed;
    const bool arrowPressed = ImGui::IsKeyPressed(ImGuiKey_UpArrow, false) ||
                              ImGui::IsKeyPressed(ImGuiKey_DownArrow, false);
    if (listFocusLost) st.keyboardSelectionAnchor = -1;
    if (listFocusLost || io.WantTextInput ||
        ImGui::IsAnyItemActive() || io.KeyCtrl || io.KeyAlt || io.KeySuper ||
        ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
        arrowPressed ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        ImGui::GetCurrentContext()->TypingSelectState.Clear();
        return;
    }

    ImGuiTypingSelectRequest* request =
        ImGui::GetTypingSelectRequest(ImGuiTypingSelectFlags_AllowSingleCharMode);
    if (request == nullptr || !request->SelectRequest) return;

    std::vector<ListTypingTarget> targets;
    if (st.directoryView) {
        const DirectoryResultNode root = buildDirectoryResultTree(st);
        appendDirectoryTargets(st, root, targets, false);
    } else {
        for (int i = 0; i < static_cast<int>(st.results.size()); i++)
            targets.push_back({st.results[i].fileName, "", i});
    }

    int current = -1;
    if (!st.selDirectory.empty()) {
        for (int i = 0; i < static_cast<int>(targets.size()); i++) {
            if (targets[i].resultIndex < 0 && targets[i].directoryPath == st.selDirectory) {
                current = i;
                break;
            }
        }
    } else if (st.selResult >= 0) {
        for (int i = 0; i < static_cast<int>(targets.size()); i++) {
            if (targets[i].resultIndex == st.selResult) {
                current = i;
                break;
            }
        }
    }
    const int match = ImGui::TypingSelectFindMatch(
        request, static_cast<int>(targets.size()), listTypingTargetName,
        &targets, current);
    // ImGui 也返回最长的部分匹配；列表定位只接受完整前缀，无匹配时保持原选择。
    const int prefixBytes = request->SingleCharMode ? request->SingleCharSize : request->SearchBufferLen;
    if (match >= 0 &&
        pr::asciiLower(targets[match].name).compare(0, prefixBytes,
            pr::asciiLower(std::string(request->SearchBuffer, prefixBytes))) == 0)
        focusListTypingTarget(st, targets[match]);
}

bool drawListViewButton(AppState& st, const char* id, const char* controlName,
                        bool active, bool directoryIcon, const char* tooltip) {
    const float size = ImGui::GetFrameHeight();
    ImGui::PushStyleColor(ImGuiCol_Button, active ? palette::kAccent : palette::kButton);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? palette::kAccentHover : palette::kButtonHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccentHover);
    const bool clicked = ImGui::Button(id, ImVec2(size, size));
    ImGui::PopStyleColor(3);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const ImU32 icon = hovered || active ? palette::kTextStrong : palette::kText;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (directoryIcon) {
        const float x = min.x + size * 0.27f;
        const float y0 = min.y + size * 0.25f;
        const float row = size * 0.24f;
        dl->AddLine(ImVec2(x + size * 0.05f, y0), ImVec2(x + size * 0.05f, y0 + row * 2.0f), icon,
                    std::max(1.0f, g_uiScale));
        for (int i = 0; i < 3; i++) {
            const float y = y0 + row * i;
            dl->AddCircleFilled(ImVec2(x, y), size * 0.055f, icon);
            dl->AddLine(ImVec2(x + size * 0.16f, y), ImVec2(max.x - size * 0.22f, y), icon,
                        std::max(1.0f, g_uiScale));
        }
    } else {
        const float cell = size * 0.18f;
        const float gap = size * 0.12f;
        const float x = min.x + size * 0.26f;
        const float y = min.y + size * 0.26f;
        for (int row = 0; row < 2; row++) for (int col = 0; col < 2; col++) {
            const ImVec2 p(x + col * (cell + gap), y + row * (cell + gap));
            dl->AddRectFilled(p, ImVec2(p.x + cell, p.y + cell), icon, size * 0.025f);
        }
    }
    recordUiControl(st, controlName);
    if (hovered) ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

struct DirectoryRevealTarget {
    std::string folder;
    bool folderSeen = false, fileSeen = false;
    float folderY = 0, fileTop = 0, fileBottom = 0;
};

void ensureResultRowVisible(AppState& st, int index) {
    if (index != st.selResult || index != st.ensureResultVisibleIndex || st.ensureResultVisibleFrames <= 0) return;
    auto* window = ImGui::GetCurrentWindow();
    // ScrollToRect 自动扣除表格固定表头；X 使用可视区中心，避免横向或父窗口滚动。
    const float x = window->InnerRect.GetCenter().x;
    const ImRect row(ImVec2(x, ImGui::GetItemRectMin().y), ImVec2(x, ImGui::GetItemRectMax().y));
    ImGui::ScrollToRect(window, row, ImGuiScrollFlags_KeepVisibleEdgeY | ImGuiScrollFlags_NoScrollParent);
    --st.ensureResultVisibleFrames;
}

void drawDirectoryResultLeaf(AppState& st, int index, std::string& rowTip, bool& showRowTip,
                             DirectoryRevealTarget& reveal) {
    const ResultRow& r = st.results[index];
    ImGui::PushID(index);
    const bool sel = index == st.selResult;
    ImVec2 textPos = ImGui::GetCursorScreenPos();
    // 与同层目录名称对齐，为目录展开箭头保留同样的文字前距。
    textPos.x += ImGui::GetTreeNodeToLabelSpacing();
    const float rowHeight = ImGui::GetTextLineHeight();
    if (ImGui::Selectable("##tree-row", sel,
                          ImGuiSelectableFlags_SpanAllColumns, ImVec2(0, rowHeight))) {
        st.listFocusTarget = 1;
        if (ImGui::GetIO().KeyCtrl) requestWorkspace("new", st.workspaceId, r.path);
        else { st.fitPending = true; selectResult(st, index); }
    }
    recordUiControl(st, "result:" + r.fileName);
    ensureResultRowVisible(st, index);
    if (index == st.selResult) {
        reveal.fileSeen = true;
        reveal.fileTop = ImGui::GetItemRectMin().y;
        reveal.fileBottom = ImGui::GetItemRectMax().y;
    }
    // Selectable 已占据这一行；只在其上绘制文字，避免 TextUnformatted 再占一行。
    // 文字不提交新控件，右键、悬停与中键始终命中同一个文件行。
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 rowMax = ImGui::GetItemRectMax();
    const float right = std::min(rowMax.x, dl->GetClipRectMax().x);
    const ImVec2 nameSize = ImGui::CalcTextSize(r.fileName.c_str());
    dl->PushClipRect(textPos, ImVec2(right, textPos.y + rowHeight), true);
    dl->AddText(textPos, ImGui::GetColorU32(ImGuiCol_Text), r.fileName.c_str());
    st.testControls["result-text:" + r.fileName] =
        ImVec4(textPos.x, textPos.y, std::min(right, textPos.x + nameSize.x), textPos.y + rowHeight);
    if (!r.desc.empty()) {
        const ImVec2 descPos(textPos.x + nameSize.x + ImGui::GetStyle().ItemSpacing.x, textPos.y);
        dl->AddText(descPos, palette::kTextDim, r.desc.c_str());
        if (descPos.x < right)
            st.testControls["result-desc:" + r.fileName] = ImVec4(descPos.x, descPos.y,
                std::min(right, descPos.x + ImGui::CalcTextSize(r.desc.c_str()).x), descPos.y + rowHeight);
    }
    dl->PopClipRect();
    if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Middle))
        requestWorkspace("new", st.workspaceId, r.path);
    if (ImGui::BeginPopupContextItem("##tree-row-ctx")) {
        if (ImGui::MenuItem("在新分页打开")) requestWorkspace("new", st.workspaceId, r.path);
        recordUiControl(st, "result-menu-open-new-tab");
        if (ImGui::MenuItem("复制文件名")) {
            ImGui::SetClipboardText(r.fileName.c_str());
            st.status = "已复制文件名";
            logLine(st, st.status + ": " + r.fileName);
        }
        recordUiControl(st, "result-menu-copy-name");
        if (ImGui::MenuItem("复制绝对路径")) {
            ImGui::SetClipboardText(r.path.c_str());
            st.status = "已复制绝对路径";
            logLine(st, st.status + ": " + r.path);
        }
        recordUiControl(st, "result-menu-copy-path");
        if (ImGui::MenuItem("打开预制所在目录")) openPrefabDirectory(st, u8path(r.path));
        recordUiControl(st, "result-menu-open-directory");
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered()) {
        std::string tip = r.relShow;
        if (!r.desc.empty()) {
            if (!tip.empty()) tip += "\n";
            tip += r.desc;
        }
        if (!tip.empty()) { rowTip = std::move(tip); showRowTip = true; }
    }
    if (st.directoryRevealFrames == 0) {
        if (st.scrollResultsToTop && index == 0) ImGui::SetScrollY(0.0f);
        if (st.scrollResults && index == st.selResult) ImGui::SetScrollHereY(0.5f);
    }
    ImGui::PopID();
}

void drawDirectoryResultNode(AppState& st, const DirectoryResultNode& node,
                             std::string& rowTip, bool& showRowTip, DirectoryRevealTarget& reveal) {
    for (const auto& entry : node.directories) {
        const DirectoryResultNode& child = entry.second;
        const bool expanded = st.expandedDirectories.count(child.path) != 0;
        const bool selected = child.path == st.selDirectory;
        ImGui::PushID(child.path.c_str());
        ImGui::SetNextItemOpen(expanded, ImGuiCond_Always);
        const ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth |
                                         ImGuiTreeNodeFlags_OpenOnArrow |
                                         ImGuiTreeNodeFlags_OpenOnDoubleClick |
                                         (selected ? ImGuiTreeNodeFlags_Selected : 0);
        const bool open = ImGui::TreeNodeEx("##directory", flags,
                                            "%s", child.name.c_str());
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            st.ensureResultVisibleFrames = 0;
            if (expanded) st.expandedDirectories.erase(child.path);
            else st.expandedDirectories.insert(child.path);
            st.selDirectory.clear();
            st.scrollDirectoryTarget.clear();
            st.keyboardSelectionAnchor = -1;
            st.listFocusTarget = 1;
        }
        recordUiControl(st, "result-dir:" + child.path);
        const ImVec2 dirMin = ImGui::GetItemRectMin();
        const ImVec2 dirMax = ImGui::GetItemRectMax();
        if (st.scrollDirectoryTarget == child.path) {
            ImGui::SetScrollHereY(0.5f);
            st.scrollDirectoryTarget.clear();
        }
        if (child.path == reveal.folder) {
            reveal.folderSeen = true;
            reveal.folderY = dirMin.y;
        }
        const float labelX = dirMin.x + ImGui::GetTreeNodeToLabelSpacing();
        st.testControls["result-dir-text:" + child.path] = ImVec4(labelX, dirMin.y,
            std::min(dirMax.x, labelX + ImGui::CalcTextSize(child.name.c_str()).x), dirMax.y);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", child.path.c_str());
        if (open) {
            drawDirectoryResultNode(st, child, rowTip, showRowTip, reveal);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    for (int index : node.files) drawDirectoryResultLeaf(st, index, rowTip, showRowTip, reveal);
}

void drawDirectoryResults(AppState& st, float resultsH, std::string& rowTip, bool& showRowTip) {
    initializeDirectoryExpansion(st);
    if (st.directoryRevealFrames > 0 && st.selResult < 0)
        ImGui::SetNextWindowScroll(ImVec2(0, 0));
    else if (st.directoryRevealFrames == 0 && (st.restoreResultsScroll || st.scrollResultsToTop))
        ImGui::SetNextWindowScroll(ImVec2(0, st.scrollResultsToTop ? 0.0f : st.resultsScrollY));
    if (!ImGui::BeginChild("##results-tree", ImVec2(0, resultsH), ImGuiChildFlags_None)) {
        ImGui::EndChild();
        recordUiControl(st, "results-tree");
        return;
    }
    if (ImGui::IsWindowFocused()) { st.resultListFocused = true; st.listFocusTarget = 1; st.focusPanel = 1; }
    DirectoryRevealTarget reveal;
    if (st.selResult >= 0 && st.selResult < static_cast<int>(st.results.size())) {
        const std::string rel = resultRelativePath(st.results[st.selResult]);
        const size_t slash = rel.rfind('/');
        if (slash != std::string::npos) reveal.folder = rel.substr(0, slash);
    }
    const DirectoryResultNode root = buildDirectoryResultTree(st);
    drawDirectoryResultNode(st, root, rowTip, showRowTip, reveal);
    if (st.directoryRevealFrames > 0) {
        if (reveal.fileSeen) {
            const ImGuiWindow* window = ImGui::GetCurrentWindow();
            const float visibleHeight = window->InnerRect.GetHeight() - window->WindowPadding.y * 2;
            if (reveal.folderSeen && reveal.fileBottom - reveal.folderY <= visibleHeight)
                ImGui::SetScrollFromPosY(reveal.folderY - window->Pos.y - window->WindowPadding.y, 0.0f);
            else
                ImGui::SetScrollFromPosY((reveal.fileTop + reveal.fileBottom) * 0.5f - window->Pos.y, 0.5f);
        } else ImGui::SetScrollY(0);
        --st.directoryRevealFrames;
    }
    st.resultsScrollY = ImGui::GetScrollY();
    st.restoreResultsScroll = false;
    st.scrollResults = st.scrollResultsToTop = false;
    ImGui::EndChild();
    recordUiControl(st, "results-tree");
}

void setDirectoryView(AppState& st, bool directory) {
    if (st.directoryView == directory) return;
    st.ensureResultVisibleFrames = 0;
    ImGui::GetCurrentContext()->TypingSelectState.Clear();
    st.selDirectory.clear();
    st.scrollDirectoryTarget.clear();
    st.keyboardSelectionAnchor = -1;
    st.directoryView = directory;
    if (directory) {
        st.directoryExpansionInitialized = false;
        initializeDirectoryExpansion(st);
    } else {
        st.directoryRevealFrames = 0;
    }
    st.restoreResultsScroll = true;
}

// 保证两种视图按钮、搜索输入和行末操作在最窄左栏中也能完整并排。
float minListPanelWidth() {
    const auto& style = ImGui::GetStyle();
    const float searchButton = ImGui::CalcTextSize("搜索").x + style.FramePadding.x * 2;
    return style.WindowPadding.x * 2 + ImGui::GetFrameHeight() * 3 +
        searchButton + style.ItemSpacing.x * 4 + 80.0f * g_uiScale;
}

#include "ai_ui.inl"

// 左侧分页使用自绘分段控件：保留 InvisibleButton 的键鼠语义和控件矩形，
// 由绘制层负责圆角、选中态与悬停态，避免全局 Button 样式影响其他面板。
bool drawLeftPanelTab(AppState& st, const char* controlName, const char* label,
                      bool selected, float width, bool roundLeft, bool roundRight) {
    const float height = ImGui::GetFrameHeight();
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(controlName, ImVec2(width, height));
    const ImVec2 max = ImGui::GetItemRectMax();
    const bool hovered = ImGui::IsItemHovered();
    const float rounding = std::max(3.0f * g_uiScale, std::min(7.0f * g_uiScale, height * 0.32f));
    ImDrawFlags roundingFlags = ImDrawFlags_RoundCornersNone;
    if (roundLeft) roundingFlags |= ImDrawFlags_RoundCornersLeft;
    if (roundRight) roundingFlags |= ImDrawFlags_RoundCornersRight;
    const ImU32 fill = selected ? palette::kAccent :
        (hovered ? palette::kButtonHover : palette::kPanelBg);
    const ImU32 text = selected || hovered ? palette::kTextStrong : palette::kTextDim;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, max, fill, rounding, roundingFlags);
    const ImVec2 textSize = ImGui::CalcTextSize(label);
    draw->AddText(ImVec2(min.x + (width - textSize.x) * 0.5f,
                         min.y + (height - textSize.y) * 0.5f), text, label);
    recordUiControl(st, controlName);
    return clicked;
}

void drawListPanel(AppState& st, float height) {
    st.resultListFocused = false;
    st.searchInputId = 0;
    // 收起态不再单独画窄条：展开按钮移进预览工具条行（钉在窗口最左），左列由此可以贴到窗口左缘。
    if (st.listPanelCollapsed) return;

    // 左：结果列表（目录浏览 / 关键词 / 精灵名 / 相似度 共用；列头 预制/描述）
    // 各面板都不画外框（用户要求）：区域靠底色与 6px 分隔条区分，表/树内部线条保留
    // 目录列表的悬停提示：仍是提示框，但位置**固定在列表右上角、顶边与列表顶对齐**（见 drawRowTip），
    // 不跟随鼠标、也不跟随悬停行——不会被列表滚动/列宽变化牵动，也不会在列表里跳来跳去。
    std::string rowTip;
    bool showRowTip = false;
    const float listAvailable = ImGui::GetContentRegionAvail().x;
    const float listWidth = std::min(st.leftW, std::max(minListPanelWidth(), listAvailable -
        std::min(260.0f * g_uiScale, listAvailable * 0.5f) - 6.0f - ImGui::GetStyle().ItemSpacing.x * 2));
    ImGui::BeginChild("##list", ImVec2(listWidth, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const float frame = ImGui::GetFrameHeight();
    const float toggleX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - frame;
    const bool aiWasSelected = st.aiPanelSelected;
    const float tabPadding = 7.0f * g_uiScale;
    const float tabGap = std::max(1.0f, g_uiScale);
    const float prefabTabWidth = ImGui::CalcTextSize("预制列表").x + tabPadding * 2.0f;
    const float aiTabWidth = ImGui::CalcTextSize("AI编辑").x + tabPadding * 2.0f;
    const ImVec2 tabGroupMin = ImGui::GetCursorScreenPos();
    const float tabGroupWidth = prefabTabWidth + tabGap + aiTabWidth;
    ImGui::GetWindowDrawList()->AddRectFilled(
        tabGroupMin,
        ImVec2(tabGroupMin.x + tabGroupWidth, tabGroupMin.y + frame),
        palette::kFieldBg,
        std::max(3.0f * g_uiScale, std::min(7.0f * g_uiScale, frame * 0.32f)));
    if (drawLeftPanelTab(st, "left-tab-prefabs", "预制列表", !st.aiPanelSelected,
                         prefabTabWidth, true, false)) st.aiPanelSelected = false;
    ImGui::SameLine(0.0f, tabGap);
    if (drawLeftPanelTab(st, "left-tab-ai", "AI编辑", st.aiPanelSelected,
                         aiTabWidth, false, true)) st.aiPanelSelected = true;
    ImGui::SameLine(toggleX);
    const bool collapse = ImGui::ArrowButton("##toggle-listpanel", ImGuiDir_Left);
    recordUiControl(st, "list-panel-toggle");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("收起左侧面板");
    if (aiWasSelected != st.aiPanelSelected) { st.restoreResultsScroll = st.restoreDynamicScroll = true; saveGuiState(st); }
    ImGui::Separator();
    if (st.aiPanelSelected) {
        drawAiPanel(st);
        ImGui::EndChild(); recordUiControl(st, "list-panel");
        splitterBar("##splitL", &st.leftW, minListPanelWidth(), 700.0f * g_uiScale, height, +1.0f);
        recordUiControl(st, "list-splitter");
        if (collapse) setListPanelVisible(st, false);
        return;
    }
    const bool listFocused = ImGui::IsWindowFocused();
    if (listFocused) { st.resultListFocused = true; st.focusPanel = 1; }
    if (listFocused && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) st.listFocusTarget = 1;
    if (drawListViewButton(st, "##list-view-flat", "list-view-flat", !st.directoryView, false,
                           "平铺显示全部预制")) {
        st.listFocusTarget = 1;
        setDirectoryView(st, false);
    }
    ImGui::SameLine();
    if (drawListViewButton(st, "##list-view-directory", "list-view-directory", st.directoryView, true,
                           "按目录结构显示预制")) {
        st.listFocusTarget = 1;
        setDirectoryView(st, true);
    }
    ImGui::SameLine();
    drawSearchBar(st);   // 结果表单独滚动，搜索栏留在列表顶部；其高度已从剩余空间中扣除。
    // 动态 Widget 面板只在有控件时显示（同原版 pack/pack_forget），预留其高度给结果表
    const float dynPanelH = st.dynRows.empty() ? 0.0f : kDynPanelBaseH * g_uiScale;
    const float resultsH =
        std::max(kResultsMinBaseH * g_uiScale, ImGui::GetContentRegionAvail().y - dynPanelH);
    if (st.directoryView) {
        drawDirectoryResults(st, resultsH, rowTip, showRowTip);
    } else {
        // 只画内部线（BordersInner）：保留表头下划线与行/列分隔线，不画表格自带的那圈外框
        // 表格的滚动子窗口在隐藏后重新出现时显式恢复；搜索回顶部优先于旧位置。
        if (st.restoreResultsScroll || st.scrollResultsToTop)
            ImGui::SetNextWindowScroll(ImVec2(0, st.scrollResultsToTop ? 0.0f : st.resultsScrollY));
        if (ImGui::BeginTable("##results", 2,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInner |
                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                          ImVec2(0, resultsH))) {
        if (ImGui::IsWindowFocused()) { st.resultListFocused = true; st.listFocusTarget = 1; st.focusPanel = 1; }
        st.restoreResultsScroll = false;
        ImGui::TableSetupScrollFreeze(0, 1);
        // 两列都按比例伸缩：固定宽会在左栏偏窄时把「描述」挤到 0 宽而完全看不到文本
        ImGui::TableSetupColumn("预制", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("描述", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        recordUiControl(st, "results-header");
        for (int i = 0; i < static_cast<int>(st.results.size()); i++) {
            const ResultRow& r = st.results[i];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(i);
            const bool sel = (i == st.selResult);
            // 透明行选择器（跨列）：整行可点选；文本另在各自列内绘制，避免长路径串到描述列
            if (ImGui::Selectable("##row", sel,
                                  ImGuiSelectableFlags_SpanAllColumns |
                                      ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0, 0))) {
                st.listFocusTarget = 1;
                if (ImGui::GetIO().KeyCtrl) requestWorkspace("new", st.workspaceId, r.path);
                else { st.fitPending = true; selectResult(st, i); }
            }
            recordUiControl(st, "result:" + r.fileName);
            ensureResultRowVisible(st, i);
            if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Middle))
                requestWorkspace("new", st.workspaceId, r.path);
            // 右键菜单始终使用点击行的预制路径。
            if (ImGui::BeginPopupContextItem("##row_ctx")) {
                if (ImGui::MenuItem("在新分页打开")) requestWorkspace("new", st.workspaceId, r.path);
                if (ImGui::MenuItem("复制文件名")) {
                    ImGui::SetClipboardText(r.fileName.c_str());
                    st.status = "已复制文件名";
                    logLine(st, st.status + ": " + r.fileName);
                }
                if (ImGui::MenuItem("复制绝对路径")) {
                    ImGui::SetClipboardText(r.path.c_str());
                    st.status = "已复制绝对路径";
                    logLine(st, st.status + ": " + r.path);
                }
                if (ImGui::MenuItem("打开预制所在目录")) openPrefabDirectory(st, u8path(r.path));
                recordUiControl(st, "result-menu-open-directory");
                ImGui::EndPopup();
            }
            // 悬停提示：完整相对路径（含 reasons）+ 换行 + 描述（列表里只显示文件名，目录名靠这里看）。
            // 这里只收集文本，提示框的落点固定在列表右上角（见 drawRowTip），与是哪一行无关。
            if (ImGui::IsItemHovered()) {
                std::string tip = r.relShow;
                if (!r.desc.empty()) {
                    if (!tip.empty()) tip += "\n";
                    tip += r.desc;
                }
                if (!tip.empty()) {
                    rowTip = std::move(tip);
                    showRowTip = true;
                }
            }
            // 搜索/相似搜索刚填完列表时先回到顶部（选中第一条时 SetScrollHereY 也会贴顶，
            // 这里显式兜住「结果为空」与列表停在旧滚动位置两种情况）
            if (st.scrollResultsToTop && i == 0) ImGui::SetScrollY(0.0f);
            if (st.scrollResults && i == st.selResult) ImGui::SetScrollHereY(0.5f);
            // 文本在各自列内绘制（受列宽裁剪），避免长路径串到描述列。
            // 先切到列 1、再切回列 0：TableSetColumnIndex 仅在列号变化时才把光标重设回行首
            // （imgui_tables.cpp 的 CurrentColumn != column_n 分支），否则路径会掉到下一行。
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(r.desc.c_str());
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(r.fileName.c_str());
            ImGui::PopID();
        }
        st.resultsScrollY = ImGui::GetScrollY();
        st.scrollResults = st.scrollResultsToTop = false;
        ImGui::EndTable();
        recordUiControl(st, "results-table");
        }
    }

    // 动态 Widget 列表（对应 gui.py 左栏结果列表下方的 _dynamic_widget_tree）
    if (!st.dynRows.empty()) {
        ImGui::Separator();
        ImGui::TextColored(ImColor(palette::kTextDim), "%s", st.dynTitle.c_str());
        if (st.restoreDynamicScroll)
            ImGui::SetNextWindowScroll(ImVec2(0, st.dynamicScrollY));
        if (ImGui::BeginTable("##dyn", 2,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInner |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                              ImVec2(0, 0))) {
            st.restoreDynamicScroll = false;
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("动态 Widget", ImGuiTableColumnFlags_WidthFixed, 190.0f);
            ImGui::TableSetupColumn("宿主", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            for (int i = 0; i < static_cast<int>(st.dynRows.size()); i++) {
                const DynamicRow& r = st.dynRows[i];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(i);
                const bool sel = (i == st.selDyn);
                if (ImGui::Selectable(r.text.c_str(), sel,
                                      ImGuiSelectableFlags_SpanAllColumns |
                                          ImGuiSelectableFlags_AllowOverlap,
                                      ImVec2(0, 0))) {
                    st.listFocusTarget = 2;
                    selectDynamicRow(st, i);
                }
                recordUiControl(st, "dynamic:" + std::to_string(i));
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    st.listFocusTarget = 2;
                    st.dynCtxRequest = i;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", r.id.c_str());
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(r.host.c_str());
                ImGui::PopID();
            }
            st.dynamicScrollY = ImGui::GetScrollY();
            ImGui::EndTable();
            recordUiControl(st, "dynamic-table");
        }
        dynamicContextMenu(st);   // 动态 Widget 右键菜单
    }
    ImGui::EndChild();
    recordUiControl(st, "list-panel");
    const ImVec2 listMin = ImGui::GetItemRectMin();
    // 列表列｜画布列之间的分隔条：它的左缘就是列表的视觉右边界。子窗口自身的 item 矩形不含
    // 右侧滚动条，右缘会少算一截（实测少 13px，提示框会缩在列表里），所以用分隔条来定位。
    splitterBar("##splitL", &st.leftW, minListPanelWidth(), 700.0f * g_uiScale, height, +1.0f);
    recordUiControl(st, "list-splitter");
    const float listRightX = ImGui::GetItemRectMin().x;
    // 提示框在列表外绘制：工具提示窗口不受子窗口裁剪，位置也不会被表/子窗口改写。
    // 起点取列表右上角（内容向列表右侧展开、顶边与列表顶对齐），与鼠标/悬停行无关。
    if (showRowTip) drawRowTip(ImVec2(listRightX, listMin.y), rowTip);

    // 完成本帧列表和分隔条绘制，下帧再切换布局，避免点击穿透。
    if (collapse) setListPanelVisible(st, false);
}

#include "move_gizmo_ui.inl"

// The native handler collects paths only. Decoding and scene changes happen on the next GUI frame.
void receiveReferenceDrop(HWND window, HDROP drop) {
    struct FinishDrop { HDROP handle; ~FinishDrop() { DragFinish(handle); } } cleanup{drop};
    if (!g_session || !g_session->startup || !ImGui::GetCurrentContext() ||
        !IsWindowEnabled(window) || IsIconic(window)) return;
    POINT position{};
    if (!DragQueryPoint(drop, &position)) return;
    // DragQueryPoint 返回的是本窗口的客户区坐标（DROPFILES 的 fNC 为 FALSE 时的约定，见 SDK 文档），
    // 与 ImGui 坐标系一致，这里**不能**再 ClientToScreen，否则会和画布矩形相差一个客户区原点。
    auto& st = activeWorkspace(*g_session->startup);
    PendingReferenceDrop request;
    request.workspace = st.workspaceId; request.document = st.editDocument;
    request.clientPoint = position; request.receivedMs = GetTickCount64();
    if (st.editDocument->hasDocument()) {
        request.root = rootId(st.editDocument->doc.arr);
        request.rootToken = st.editDocument->objectToken(request.root);
    }
    const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
    for (UINT i=0;i<count;++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        std::vector<wchar_t> path(size_t(length)+1);
        if (DragQueryFileW(drop, i, path.data(), UINT(path.size())))
            request.paths.push_back(fs::path(path.data()).u8string());
    }
    if (!request.paths.empty()) g_referenceDrops.push_back(std::move(request));
}

// 拖入被拒时给出可见原因：这些分支以前都是静默 continue，用户只看到「拖进去什么都没发生」。
void rejectReferenceDrop(AppState& st, const char* reason) {
    st.status = std::string("拖入未生效：") + reason;
    logLine(st, st.status);
}

void processReferenceDrops(AppState& st) {
    while (!g_referenceDrops.empty()) {
        auto request = std::move(g_referenceDrops.front()); g_referenceDrops.pop_front();
        if (!st.editDocument->hasDocument()) {
            st.status = "请先打开或新建 prefab，再拖入参考图"; logLine(st, st.status); continue;
        }
        // WM_DROPFILES may arrive before the first frame has painted the canvas. Keep the
        // request for the next frame instead of treating the missing surface as an outside drop.
        if (g_referenceDropSurface.bounds.z <= g_referenceDropSurface.bounds.x ||
            g_referenceDropSurface.bounds.w <= g_referenceDropSurface.bounds.y) {
            if (GetTickCount64() - request.receivedMs >= kReferenceDropSurfaceWaitMs) {
                rejectReferenceDrop(st, "画布尚未就绪，请重试"); continue;
            }
            g_referenceDrops.push_front(std::move(request)); break;
        }
        // 落点和画布矩形都是客户区坐标（DragQueryPoint 的约定 + ImGui 的坐标系），可直接比较。
        if (request.clientPoint.x < g_referenceDropSurface.bounds.x ||
            request.clientPoint.x >= g_referenceDropSurface.bounds.z ||
            request.clientPoint.y < g_referenceDropSurface.bounds.y ||
            request.clientPoint.y >= g_referenceDropSurface.bounds.w) {
            rejectReferenceDrop(st, "落点不在预览画布内，请拖到画布上"); continue;
        }
        if (request.workspace != st.workspaceId || request.document.lock() != st.editDocument ||
            g_referenceDropSurface.workspace != st.workspaceId ||
            g_referenceDropSurface.document.lock() != st.editDocument ||
            st.pendingAction || g_closeRequested || GImGui->OpenPopupStack.Size ||
            (g_session && !g_session->requests.empty())) {
            rejectReferenceDrop(st, "请先关闭弹出菜单或结束当前操作，再拖入参考图"); continue;
        }
        if (!request.rootToken || st.editDocument->objectToken(request.root) != request.rootToken) {
            rejectReferenceDrop(st, "文档已变化，请重新拖入参考图"); continue;
        }
        if (aiDocumentBusy(st)) { rejectReferenceDrop(st, "AI 正在编辑，请稍后再拖入参考图"); continue; }
        if (st.moveDrag) { rejectReferenceDrop(st, "请先结束节点拖拽，再拖入参考图"); continue; }
        if (!st.inspectorUi.commitAll(*st.editDocument)) {
            st.status = "创建参考图失败：请先修正无效属性"; logLine(st, st.status); continue;
        }
        if (st.previewInvalidated || st.renderedRevision != st.editDocument->revision)
            if (!renderPrefab(st, st.currentAbs, true)) {
                rejectReferenceDrop(st, "预览画布重建失败，请重试"); continue;
            }
        size_t created = 0, failed = 0;
        for (const auto& path : request.paths) {
            if (createTempReferenceFromFile(st, request.root, path)) ++created; else ++failed;
        }
        if (failed) {
            st.status = "参考图：成功 " + std::to_string(created) + " 张，失败 " + std::to_string(failed) + " 张；详情见日志";
            logLine(st, st.status);
        }
    }
}

void drawUi(AppState& st, bool& wantQuit) {
    TreeHover treeHover;
    ImDrawList* previewDrawList = nullptr;
    ImVec2 previewOrigin{}, previewClipMin{}, previewClipMax{};
    float previewZoom = 1.0f;
    std::vector<int> previewSelectionPath;
    processDocumentAction(st, wantQuit);
    processReferenceDrops(st);
    if (st.renameNodeId >= 0 && !nodeRenameTargetValid(st)) cancelNodeRename(st);
    st.treeFocused = false;
    st.canvasFocused = st.inspectorFocused = false;
    // 输入控件绘制前记录，避免本帧提交/失焦后同一个按键又触发导航。
    const auto& inputContext = *ImGui::GetCurrentContext();
    st.navigationTextInputBlocked = ImGui::GetIO().WantTextInput ||
        (inputContext.ActiveId != 0 && inputContext.InputTextState.ID == inputContext.ActiveId);
    st.treeVisiblePaths.clear();
    cancelInvalidNodeDrag(st);
    st.deferOpen = true;
    st.testControls.clear();
    st.treeHoverPath.clear();   // 每帧重建；节点树稍后悬停时再填
    st.inspectorConflictClick = st.inspectorUi.conflictAt(ImGui::GetIO().MousePos);
    st.inspectorUi.controlRects.clear();
    // DPI 变化（拖到另一块屏）时，面板宽度按比例跟随，保持视觉比例不突变
    if (st.appliedUiScale <= 0.0f) {
        st.appliedUiScale = g_uiScale;
    } else if (g_uiScale != st.appliedUiScale) {
        const float k = g_uiScale / st.appliedUiScale;
        st.leftW = std::max(160.0f * g_uiScale, st.leftW * k);
        st.rightW = std::max(160.0f * g_uiScale, st.rightW * k);
        st.appliedUiScale = g_uiScale;
    }
    st.leftW = std::max(st.leftW, minListPanelWidth());
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("##main", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_MenuBar);

    bool openDirectoryRequested = false;
    if (ImGui::BeginMenuBar()) {
        const bool fileMenuOpen = ImGui::BeginMenu("文件");
        recordUiControl(st, "menu-file");
        if (fileMenuOpen) {
            openDirectoryRequested = ImGui::MenuItem("打开目录");
            recordUiControl(st, "menu-open-directory");
            ImGui::Separator();
            if (ImGui::MenuItem("新建预制文件", "Ctrl+N")) requestWorkspace("new-prefab", st.workspaceId);
            recordUiControl(st, "menu-new-prefab");
            if (ImGui::MenuItem("保存", "Ctrl+S", false, st.editDocument->hasDocument() && !aiDocumentBusy(st))) st.saveRequested = true;
            recordUiControl(st, "menu-save-prefab");
            if (ImGui::MenuItem("保存并生成ccreator", "Ctrl+Alt+S", false, st.editDocument->hasDocument() && !ccreatorExportBusy())) st.ccreatorRequested = true;
            recordUiControl(st, "menu-save-ccreator");
            ImGui::Separator();
            drawRecentModifiedMenu(st);
            ImGui::EndMenu();
        }
        const bool operationMenuOpen = ImGui::BeginMenu("操作");
        recordUiControl(st, "menu-operation");
        if (operationMenuOpen) {
            const bool canUndo = !aiDocumentBusy(st) && st.editDocument->hasDocument() && (st.editDocument->canUndo() || st.inspectorUi.hasDrafts());
            if (ImGui::MenuItem("撤销", "Ctrl+Z", false, canUndo)) st.historyRequested = -1;
            recordUiControl(st, "menu-undo");
            if (ImGui::MenuItem("重做", "Ctrl+Y", false, !aiDocumentBusy(st) && st.editDocument->canRedo())) st.historyRequested = 1;
            recordUiControl(st, "menu-redo");
            ImGui::EndMenu();
        }
        const bool viewMenuOpen = ImGui::BeginMenu("查看");
        recordUiControl(st, "menu-view");
        if (viewMenuOpen) {
            if (ImGui::MenuItem("移动变换工具", nullptr, &st.moveToolEnabled)) {
                finishMoveDrag(st);
                st.movePlacementReady = false;
                st.moveVisible = false;
                if (st.editDocument->hasDocument()) renderPrefab(st, st.currentAbs);
                saveGuiState(st);
            }
            recordUiControl(st, "menu-move-tool");
            if (ImGui::MenuItem("标尺", nullptr, &st.showRuler)) saveGuiState(st);
            recordUiControl(st, "menu-show-ruler");
            if (ImGui::MenuItem("辅助线", "Ctrl+H", &st.guides->visible)) saveGuiState(st);
            recordUiControl(st, "menu-show-guides");
            if (ImGui::MenuItem("间距", "Alt+H", &st.showSpacing)) saveGuiState(st);
            recordUiControl(st, "menu-show-spacing");
            ImGui::Separator();
            recordUiControl(st, "menu-panel-separator");
            if (ImGui::MenuItem("日志", nullptr, st.logVisible)) setLogVisible(st, !st.logVisible);
            recordUiControl(st, "menu-log");
            ImGui::EndMenu();
        }
        const bool exportMenuOpen = ImGui::BeginMenu("导出");
        recordUiControl(st, "menu-export");
        if (exportMenuOpen) {
            if (ImGui::MenuItem("导出整图 PNG", nullptr, false, st.hasImage)) savePng(st);
            recordUiControl(st, "menu-export-png");
            const auto& exportState = sliceExportState();
            const bool canExportSlices = st.editDocument->hasDocument() &&
                !exportState.running.load() && !exportState.done.load();
            if (ImGui::MenuItem("导出切图 PNG", nullptr, false, canExportSlices)) startSliceExport(st);
            recordUiControl(st, "menu-export-slices");
            ImGui::Separator();
            if (ImGui::MenuItem("打开输出目录")) openOutputDir();
            recordUiControl(st, "menu-output-directory");
            ImGui::EndMenu();
        }
        atlas::menu([&](const char* name) { recordUiControl(st, name); }, atlasProjectRoot(st));
        ImGui::EndMenuBar();
    }
    if (openDirectoryRequested) openDirPicked(st);
    drawWorkspaceTabs(st);
    ImGui::PushID(static_cast<int>(st.workspaceId));

    // 菜单栏下左右分屏：左列 =「搜索/索引 + 目录列表 + 预览图 + 日志」一个整体块，
    // 右列展开时为节点树和可选的并排属性栏；收起的一侧不再留窄条（展开按钮移进预览工具条行），
    // 左列于是在该侧一直铺到窗口边缘。
    const ImVec2 full = ImGui::GetContentRegionAvail();
    const float colH = full.y;
    const auto& style = ImGui::GetStyle();
    const bool leftCollapsed = st.listPanelCollapsed;
    const bool rightCollapsed = st.nodePanelCollapsed;
    const float padX = style.WindowPadding.x;
    // 窗口局部坐标下左列的水平范围：左收起时从窗口最左起（SetCursorPosX(0)），
    // 右收起时一直铺到窗口右边；否则按旧口径给右侧面板留位。
    const float colLeft = leftCollapsed ? 0.0f : padX;
    const float splitSpace = 6.0f + style.ItemSpacing.x * 2.0f;
    const float leftMinimum = (leftCollapsed ? 0.0f : st.leftW + splitSpace + 2 * padX) + 260.0f * g_uiScale;
    const float rightBudget = std::max(2.0f, full.x - std::min(leftMinimum, full.x * 0.55f) -
        splitSpace * (st.inspectorDocked ? 2 : 1));
    st.rightPanelBudget = rightBudget;
    st.nodeLayoutW = rightCollapsed ? 0.0f : std::min(st.rightW, rightBudget);
    st.inspectorLayoutW = 0.0f;
    if (!rightCollapsed && st.inspectorDocked) {
        const float inspectorMin = std::min(240.0f * g_uiScale, rightBudget * 0.55f);
        st.nodeLayoutW = std::min(st.rightW, rightBudget - inspectorMin);
        st.inspectorLayoutW = std::min(st.inspectorWidthBase * g_uiScale, rightBudget - st.nodeLayoutW);
    }
    const float colRight = rightCollapsed
        ? full.x + padX * 2.0f
        : padX + full.x - st.nodeLayoutW - splitSpace -
            (st.inspectorDocked ? st.inspectorLayoutW + splitSpace : 0.0f);
    const float leftColW = std::max(1.0f, colRight - colLeft);
    // 任一侧收起时，容器左右内边距清零，工具条与预览区才能真正贴到窗口边缘（纵向内边距保持不变）。
    const bool flushX = leftCollapsed || rightCollapsed;
    if (leftCollapsed) ImGui::SetCursorPosX(colLeft);
    if (leftCollapsed) ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, style.WindowPadding.y));
    ImGui::BeginChild("##leftcol", ImVec2(leftColW, colH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    pollRebuild(st);
    {
        // 后台字体名预热完成情况（线程只累加计数，日志由界面线程写）
        const int warmedFonts = g_fontWarmQueried.exchange(0);
        if (warmedFonts > 0) {
            logLine(st, "后台预热字体显示名：" + std::to_string(warmedFonts) + " 个（后续打开不再等待查询）");
        }
    }
    pollSliceExport(st);

    const bool sliceExportRunning = sliceExportState().running.load();
    const float logSplitterH = 6.0f * g_uiScale;
    const float requestedMinFooterH = logSplitterH + style.ItemSpacing.y * 2.0f +
        style.WindowPadding.y * 2.0f + ImGui::GetTextLineHeight() +
        (sliceExportRunning ? ImGui::GetTextLineHeightWithSpacing() : 0.0f);
    // 上方至少容纳工具条与可滚动内容；动态列表展开时保留它原有的预留空间。
    const float canvasMinH = ImGui::GetFrameHeight() * 2.0f + style.ItemSpacing.y * 3.0f +
        style.WindowPadding.y * 2.0f + kResultsMinBaseH * g_uiScale;
    const float listMinH = style.WindowPadding.y * 2.0f + ImGui::GetFrameHeight() * 2.0f +
        style.ItemSpacing.y * 4.0f + style.SeparatorSize + kResultsMinBaseH * g_uiScale +
        (st.dynRows.empty() ? 0.0f : kDynPanelBaseH * g_uiScale);
    const float mainMinH = leftCollapsed ? canvasMinH : std::max(canvasMinH, listMinH);
    const float contentH = std::max(2.0f, ImGui::GetContentRegionAvail().y);
    // 极小窗口时两部分都留正高度，避免 BeginChild 把负尺寸解释为贴边偏移。
    const float maxFooterH = std::max(1.0f, contentH - std::min(mainMinH, contentH * 0.5f));
    const float minFooterH = std::min(requestedMinFooterH, maxFooterH);
    float footerH = st.logVisible ? std::clamp(st.logHeightBase * g_uiScale, minFooterH, maxFooterH) : 0.0f;
    st.logLayoutH = footerH;
    const float availH = contentH - footerH;

    if (std::getenv("LAYOUT_PROBE") != nullptr) {
        std::fprintf(stderr,
                     "[layout] 窗口内容宽=%.0f 左列=%.0f 左缘=%.0f 右缘=%.0f 节点树=%.0f  (uiScale=%.2f)\n",
                     full.x, leftColW, colLeft, colRight,
                     rightCollapsed ? 0.0f : st.rightW, g_uiScale);
    }

    drawListPanel(st, availH);

    // 中：画布 + 工具条（宽度 0 = 吃满左列剩余宽度；节点树及属性栏已在左列宽度里扣除）
    // 同左列：本列是固定高度的容器，内容（工具条 + 吃满的画布）不需要滚动。不给这两个标志时，
    // 工具条那几行比列宽时内容会溢出，Shift+滚轮就变成横向滚动本列——预览图会跟着跳一下。
    // 有任一侧收起时：本列横向内边距清零，工具条行与预览区才能贴到窗口边缘。
    // 宽度仍传 0（吃满父内容区）——左列/本列的内边距已在收起侧清零，右缘正好落在窗口右边。
    if (flushX) ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, style.WindowPadding.y));
    ImGui::BeginChild("##canvascol", ImVec2(0.0f, availH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    // 预览选项（对应原版 chk_*；任一改变即重渲染，与原版勾选框即时生效一致）
    // 全部收进「显示选项」下拉；缩放控件与它组成右对齐的一行，导出操作集中在菜单栏。
    auto drawCheckbox = [&](const char* label, bool* value) {
        ImGui::PushStyleColor(ImGuiCol_FrameBg, palette::kCheckboxBg);
        const bool changed = ui::checkbox(label, value, g_uiScale);
        ImGui::PopStyleColor();
        return changed;
    };
    auto optCheckbox = [&](const char* label, bool* value) {
        if (drawCheckbox(label, value) && st.editDocument->hasDocument()) renderPrefab(st, st.currentAbs);
    };
    // 预览文字固定为「显示选项」；宽度按字号算（文字 + 箭头 + 内边距），否则会退回 ImGui 默认的整宽
    const float displayOptsWidth = ImGui::CalcTextSize("显示选项").x + ImGui::GetFrameHeight() * 1.6f;
    const float itemSpacing = ImGui::GetStyle().ItemSpacing.x;
    const float toolbarLeft = ImGui::GetCursorPosX();
    const float toolbarAvailableWidth = ImGui::GetContentRegionAvail().x;
    const float toolbarRight = toolbarLeft + toolbarAvailableWidth;
    // 收起态的展开按钮就落在本行：左侧的钉在窗口最左，右侧的放在缩放控件右边、钉在窗口最右。
    const bool leftExpand = st.listPanelCollapsed;
    const bool rightExpand = st.nodePanelCollapsed;
    const float expandBtnW = ImGui::GetFrameHeight();
    const float leftReserve = leftExpand ? expandBtnW + itemSpacing : 0.0f;
    const float rightReserve = rightExpand ? expandBtnW + itemSpacing : 0.0f;
    // 右对齐组（显示选项 + 缩放）可用宽度要在扣掉左右两个展开按钮之后
    const float toolbarGroupAvail = std::max(1.0f, toolbarAvailableWidth - leftReserve - rightReserve);
    const float resetZoomWidth = ImGui::GetFrameHeight();
    const float zoomSliderMaxWidth = 130.0f * g_uiScale;
    const float zoomFixedWidth = resetZoomWidth + itemSpacing;
    const float minZoomSliderWidth = 70.0f * g_uiScale;
    const bool wrapZoomControls = toolbarGroupAvail <
        displayOptsWidth + itemSpacing + zoomFixedWidth + minZoomSliderWidth;
    const float zoomControlsWidth = std::min(zoomSliderMaxWidth + zoomFixedWidth,
        toolbarGroupAvail - (wrapZoomControls ? 0.0f : displayOptsWidth + itemSpacing));
    const float toolbarGroupWidth = wrapZoomControls ? displayOptsWidth :
        displayOptsWidth + itemSpacing + zoomControlsWidth;
    // 左收起：展开按钮钉在工具条行最左（收起态下也用它代表整个列表面板，供测试读取）
    if (leftExpand) {
        if (ImGui::ArrowButton("##toggle-listpanel", ImGuiDir_Right)) {
            setListPanelVisible(st, true);
        }
        recordUiControl(st, "list-panel-toggle");
        recordUiControl(st, "list-panel");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("展开左侧面板");
        ImGui::SameLine();
    }
    // 缩放请求等画布尺寸更新后再应用，避免工具条换行时被尺寸适配再次乘上比例。
    float requestedZoom = 0.0f;
    auto drawZoomControls = [&](float width) {
        ImGui::BeginDisabled(!st.hasImage);
        ImGui::SetNextItemWidth(std::max(1.0f, std::min(zoomSliderMaxWidth, width - zoomFixedWidth)));
        float percent = st.zoom * 100.0f;
        if (ImGui::SliderFloat("##previewzoom", &percent, kMinZoom * 100.0f, kMaxZoom * 100.0f,
                               "%.0f%%", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp |
                                   ImGuiSliderFlags_NoRoundToFormat)) {
            requestedZoom = std::clamp(percent / 100.0f, kMinZoom, kMaxZoom);
        }
        recordUiControl(st, "preview-zoom");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("缩放预览图片（5%%–800%%）；Ctrl+单击可输入百分比。\n"
                              "在预览图上按住鼠标右键可以拖动图片");
        ImGui::SameLine();
        const bool resetClicked = ImGui::InvisibleButton("##preview-zoom-reset-icon",
                                                         ImVec2(resetZoomWidth, ImGui::GetFrameHeight()));
        const ImVec2 resetMin = ImGui::GetItemRectMin();
        const ImVec2 resetMax = ImGui::GetItemRectMax();
        const bool resetHovered = ImGui::IsItemHovered();
        ImDrawList* resetDrawList = ImGui::GetWindowDrawList();
        resetDrawList->AddRectFilled(resetMin, resetMax,
                                     ImGui::GetColorU32(resetHovered ? ImGuiCol_ButtonHovered
                                                                     : ImGuiCol_Button),
                                     ImGui::GetStyle().FrameRounding);
        const ImVec2 resetCenter((resetMin.x + resetMax.x) * 0.5f,
                                 (resetMin.y + resetMax.y) * 0.5f);
        const float resetRadius = std::max(4.0f * g_uiScale, resetZoomWidth * 0.25f);
        const float arrowStart = 0.35f;
        const float arrowEnd = 5.35f;
        ImVec2 resetArc[20];
        for (int i = 0; i < 20; ++i) {
            const float angle = arrowStart + (arrowEnd - arrowStart) *
                static_cast<float>(i) / 19.0f;
            resetArc[i] = ImVec2(resetCenter.x + std::cos(angle) * resetRadius,
                                 resetCenter.y + std::sin(angle) * resetRadius);
        }
        const ImU32 resetIconColor = ImGui::GetColorU32(ImGuiCol_Text);
        resetDrawList->AddPolyline(resetArc, 20, resetIconColor, 0, 1.6f * g_uiScale);
        const ImVec2 arrowEndPoint = resetArc[19];
        const float arrowAngle = arrowEnd + 1.5707963f;
        const ImVec2 arrowDir(std::cos(arrowAngle), std::sin(arrowAngle));
        const ImVec2 arrowNormal(-arrowDir.y, arrowDir.x);
        const ImVec2 arrowTip(arrowEndPoint.x + arrowDir.x * 3.0f * g_uiScale,
                              arrowEndPoint.y + arrowDir.y * 3.0f * g_uiScale);
        const ImVec2 arrowBase(arrowEndPoint.x - arrowDir.x * 2.5f * g_uiScale,
                               arrowEndPoint.y - arrowDir.y * 2.5f * g_uiScale);
        resetDrawList->AddTriangleFilled(
            arrowTip,
            ImVec2(arrowBase.x + arrowNormal.x * 3.0f * g_uiScale,
                   arrowBase.y + arrowNormal.y * 3.0f * g_uiScale),
            ImVec2(arrowBase.x - arrowNormal.x * 3.0f * g_uiScale,
                   arrowBase.y - arrowNormal.y * 3.0f * g_uiScale),
            resetIconColor);
        recordUiControl(st, "preview-zoom-reset");
        if (resetClicked) st.fitPending = true;
        if (resetHovered) ImGui::SetTooltip("默认缩放：适配当前预览区域并居中，清除平移");
        ImGui::EndDisabled();
    };
    ImGui::SetCursorPosX(std::max(toolbarLeft + leftReserve, toolbarRight - rightReserve - toolbarGroupWidth));
    ImGui::SetNextItemWidth(displayOptsWidth);
    if (ImGui::BeginCombo("##displayopts", "显示选项")) {
        // 「Lua 动态Widget」一个开关同时管两件事：注入动态子控件 + 画它们的填充/边框
        // （原独立的「动态控件填充/边框」已并入此开关，用户要求）
        if (drawCheckbox("Lua 动态Widget", &st.injectLua)) {
            st.dynamicOverlay = st.injectLua;
            if (st.editDocument->hasDocument()) renderPrefab(st, st.currentAbs);
        }
        recordUiControl(st, "preview-lua-widgets");
        // 线框/名称是画布叠加（不重渲染，勾选即时生效）
        drawCheckbox("显示线框", &st.showWireframe);
        drawCheckbox("显示节点名", &st.showNames);
        const bool pickModeChanged = drawCheckbox("优先选可见渲染节点", &st.preferVisibleRenderable);
        recordUiControl(st, "preview-prefer-visible-renderable");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("勾选：沿用渲染组件优先、绘制顺序优先的选取规则。\n"
                              "不勾选：优先选包围盒更小、层级更深的节点，包括空白容器。\n"
                              "只改变画布选取，不改变图片渲染。");
        if (pickModeChanged) {
            st.hoverCands.clear(); st.hoverIdx = 0; st.lastHoverName.clear();
            saveGuiState(st);
        }
        bool showText = !st.noText;
        if (drawCheckbox("显示文字", &showText)) {
            st.noText = !showText;
            if (st.editDocument->hasDocument()) renderPrefab(st, st.currentAbs);
        }
        optCheckbox("显示背景图", &st.showBackground);
        optCheckbox("渲染精灵", &st.sprites);
        if (st.moveToolEnabled) {
            bool effectiveRootPosition = true;
            ImGui::BeginDisabled();
            drawCheckbox("根节点坐标生效", &effectiveRootPosition);
            ImGui::EndDisabled();
        } else optCheckbox("根节点坐标生效", &st.cocosCanvas);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("勾选：采用 prefab 里根节点自身的 x/y（Cocos / CLI render 口径）。\n"
                              "不勾选：根节点坐标视为 (0,0)，内容摆到画布正中。\n"
                              "要与 Cocos 里的位置完全一致，还需取消下方的「内容包围盒居中」。\n"
                              "移动变换工具开启期间，根节点坐标自动生效。");
        ImGui::BeginDisabled(st.moveToolEnabled);
        optCheckbox("内容包围盒居中", &st.centerContentByBounds);   // 预览专用，见 PipelineOptions::centerContentByBounds
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("把整棵树的内容包围盒摆到画布正中（预览专用）。\n"
                              "关掉则回到 Cocos / CLI 的「锚点居中」口径，位置与 Cocos 完全一致。\n"
                              "开启时会覆盖根节点 cc.Widget 的贴边摆放。\n"
                              "移动变换工具开启期间，保持当前布局平移，避免拖动时重新居中。");
        ImGui::EndCombo();
    }
    recordUiControl(st, "preview-display-options");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("预览显示开关：Lua 动态Widget / 显示线框 / 显示节点名 / 优先选可见渲染节点 /\n"
                          "显示文字 / 显示背景图 / 渲染精灵 / 根节点坐标生效 / 内容包围盒居中");
    if (wrapZoomControls) ImGui::SetCursorPosX(std::max(toolbarLeft + leftReserve, toolbarRight - rightReserve - zoomControlsWidth));
    else ImGui::SameLine();
    drawZoomControls(zoomControlsWidth);
    // 右收起：展开按钮放在缩放控件右侧、钉在工具条行最右（收起态下也用它代表整个节点面板，供测试读取）
    if (rightExpand) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(toolbarRight - expandBtnW);
        if (ImGui::ArrowButton("##toggle-nodepanel", ImGuiDir_Left)) {
            setNodePanelVisible(st, true);
        }
        recordUiControl(st, "node-panel-toggle");
        recordUiControl(st, "node-panel");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("展开节点面板");
    }

    if (flushX) ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, style.WindowPadding.y));
    ImGui::BeginChild("##canvas", ImVec2(0, 0), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (st.focusCanvasPending) { ImGui::SetWindowFocus(); st.focusCanvasPending = false; }
    st.canvasFocused = ImGui::IsWindowFocused();
    if (st.canvasFocused) st.focusPanel = 2;
    st.canvasKeyOwner = ImGui::GetCurrentWindow()->ID;
    if (st.canvasFocused && !st.navigationTextInputBlocked && st.renameNodeId < 0 &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && !ImGui::GetDragDropPayload()) {
        ImGui::SetKeyOwner(ImGuiKey_UpArrow, st.canvasKeyOwner, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_DownArrow, st.canvasKeyOwner, ImGuiInputFlags_LockThisFrame);
    }
    const ImVec2 canvasPos = ImGui::GetCursorScreenPos();
    const ImVec2 canvasSize = ImGui::GetContentRegionAvail();
    if (canvasSize.x > 1.0f && canvasSize.y > 1.0f) {
        const float rulerSize = st.showRuler ? kRulerThickness * g_uiScale : 0.0f;
        const ImVec2 viewPos(canvasPos.x + rulerSize, canvasPos.y + rulerSize);
        const ImVec2 viewSize(std::max(1.0f, canvasSize.x - rulerSize),
                              std::max(1.0f, canvasSize.y - rulerSize));
        const ImVec2 viewMax(viewPos.x + viewSize.x, viewPos.y + viewSize.y);
        // 图像变换以「标尺内侧的视图区」为基准，而不是整块画布：标尺只占它自己那条带，
        // 图像在剩余区域里居中/适配，因此不会被标尺压住。
        const ImVec2 viewCenter(viewPos.x + viewSize.x * 0.5f, viewPos.y + viewSize.y * 0.5f);
        ImGui::InvisibleButton("##canvasbtn", canvasSize,
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle |
                                   ImGuiButtonFlags_MouseButtonRight);
        recordUiControl(st, "preview-canvas");
        // 图像变换以标尺内侧的视图区为基准（见上），这里另记一份该视图区矩形：
        // preview-canvas 覆盖含标尺的整块画布，用它换算图像坐标会差 rulerSize/2。
        st.testControls["preview-view"] = ImVec4(viewPos.x, viewPos.y, viewMax.x, viewMax.y);
        g_referenceDropSurface = {ImVec4(viewPos.x, viewPos.y, viewMax.x, viewMax.y), st.workspaceId, st.editDocument};
        if (st.showRuler) {
            st.testControls["guide-top-ruler"] = ImVec4(viewPos.x, canvasPos.y, viewMax.x, viewPos.y);
            st.testControls["guide-left-ruler"] = ImVec4(canvasPos.x, viewPos.y, viewPos.x, viewMax.y);
            st.testControls["guide-corner"] = ImVec4(canvasPos.x, canvasPos.y, viewPos.x, viewPos.y);
        }
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const bool inTopRuler = st.showRuler && mouse.x >= viewPos.x && mouse.x <= viewMax.x &&
                                mouse.y >= canvasPos.y && mouse.y < viewPos.y;
        const bool inLeftRuler = st.showRuler && mouse.x >= canvasPos.x && mouse.x < viewPos.x &&
                                 mouse.y >= viewPos.y && mouse.y <= viewMax.y;
        const bool inRulerCorner = st.showRuler && mouse.x >= canvasPos.x && mouse.x < viewPos.x &&
                                   mouse.y >= canvasPos.y && mouse.y < viewPos.y;
        if (!hovered || inTopRuler || inLeftRuler || inRulerCorner) {
            // 鼠标不在预览图上：清掉悬停态，否则标签/虚线框会留在上一帧的候选上「常驻」
            // （对应原版 _on_preview_canvas_leave → _clear_preview_hover）
            st.hoverCands.clear();
            st.dynHoverCands.clear();
            st.hoverIdx = 0;
            st.dynHoverIdx = 0;
            st.lastHoverName.clear();
        }
        // 画布尺寸变了（缩放窗口、拖动分隔条、DPI 变化）时让预览跟着等比缩放，
        // 否则图会保持原来的像素大小、在放大后的窗口里显得越来越小（或反过来溢出）。
        // 系数取「适配比例」的新旧之比：处于适配状态的图依旧正好适配；手动缩放过的也保持
        // 同样的相对大小。不是每帧重算适配，所以不会把用户的缩放/平移覆盖掉。
        // 退化尺寸（窗口最小化）不参与：不缩放、也不更新基准，这样恢复后仍按最小化前的
        // 尺寸算比例（最小化前后窗口一样大时比例≈1，预览保持原样）。
        const bool zoomableCanvas =
            viewSize.x > kMinCanvasSideForZoom && viewSize.y > kMinCanvasSideForZoom;
        if (st.hasImage && zoomableCanvas && st.lastCanvasSize.x > kMinCanvasSideForZoom &&
            st.lastCanvasSize.y > kMinCanvasSideForZoom &&
            (st.lastCanvasSize.x != viewSize.x || st.lastCanvasSize.y != viewSize.y)) {
            const float fitOld = std::min(st.lastCanvasSize.x / static_cast<float>(st.imgW),
                                         st.lastCanvasSize.y / static_cast<float>(st.imgH));
            const float fitNew = std::min(viewSize.x / static_cast<float>(st.imgW),
                                         viewSize.y / static_cast<float>(st.imgH));
            const float k = fitOld > 1e-4f ? fitNew / fitOld : 0.0f;
            if (k > 0.1f && k < 10.0f) {
                st.zoom = std::max(kMinZoom, std::min(kMaxZoom, st.zoom * k));
                st.pan.x *= k;   // 平移同步等比，内容才不会偏离原来的相对位置
                st.pan.y *= k;
            } else {
                st.fitPending = true;   // 尺寸剧变（跨屏/DPI 等）→ 按新尺寸重新适配
            }
        }
        if (zoomableCanvas) st.lastCanvasSize = viewSize;
        if (requestedZoom > 0.0f && st.hasImage) {
            // 画布中心下的图像源坐标保持不变：平移随缩放倍率同步变化。
            const float k = requestedZoom / st.zoom;
            st.pan.x *= k;
            st.pan.y *= k;
            st.zoom = requestedZoom;
            st.fitPending = false;
        }
        if (st.fitPending && st.hasImage && zoomableCanvas) {
            // 适配视图区：min(视图区/图)×0.98，四周留 2% 余量。配合 kPreviewCanvasW/H=1600/0.98 与
            // 900/0.98，视图区比渲染画布大 2%，两者相乘正好 1.00——预览按原始像素显示且不贴边。
            // 注：开启标尺后视图区比 kPreviewCanvas* 小一个标尺厚度，适配缩放会略小于 1.00。
            const float s = std::min(viewSize.x / static_cast<float>(st.imgW),
                                     viewSize.y / static_cast<float>(st.imgH));
            st.zoom = std::max(0.05f, std::min(4.0f, s * 0.98f));
            st.pan = ImVec2(0, 0);
            st.fitPending = false;
        }
        if (std::getenv("LAYOUT_PROBE") != nullptr) {
            std::fprintf(stderr,
                         "[layout] 画布区=%.0fx%.0f 画布原点=(%.0f,%.0f) 目标=%.0fx%.0f 窗口客户区=%.0fx%.0f zoom=%.4f\n",
                         canvasSize.x, canvasSize.y, canvasPos.x, canvasPos.y,
                         kPreviewCanvasW, kPreviewCanvasH,
                         ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y, st.zoom);
        }
        ImVec2 imgOrg(viewCenter.x + st.pan.x - st.imgW * st.zoom * 0.5f,
                      viewCenter.y + st.pan.y - st.imgH * st.zoom * 0.5f);
        const bool moveInteraction = updateMoveGizmo(st, imgOrg, viewPos, viewMax, hovered);
        bool guideInteraction = moveInteraction;
        if (st.showRuler && !moveInteraction) {
            // 辅助线命中检测：基准为图像原点 imgOrg（与标尺刻度、图像绘制一致）。
            // 以 imgOrg 而非视图角 viewPos 为原点，缩放/平移后辅助线才始终贴在预览图的同一位置。
            auto hitTestGuide = [&](const ImVec2& m, int& axis, int& index) {
                axis = 0;
                index = -1;
                const float tolerance = std::max(5.0f * g_uiScale, 5.0f);
                float bestDistance = tolerance;
                for (int i = 0; i < static_cast<int>(st.guides->horizontal.size()); i++) {
                    const float distance = std::fabs(imgOrg.y + st.guides->horizontal[i] * st.zoom - m.y);
                    if (distance < bestDistance) { bestDistance = distance; axis = 1; index = i; }
                }
                for (int i = 0; i < static_cast<int>(st.guides->vertical.size()); i++) {
                    const float distance = std::fabs(imgOrg.x + st.guides->vertical[i] * st.zoom - m.x);
                    if (distance < bestDistance) { bestDistance = distance; axis = 2; index = i; }
                }
            };
            const bool inView = hovered && mouse.x >= viewPos.x && mouse.x <= viewMax.x &&
                                mouse.y >= viewPos.y && mouse.y <= viewMax.y;
            // 悬停态仅用于线条高亮与光标形状，不显示任何文字提示；拖动中的线自身已高亮，不再计入悬停。
            st.guideHoverAxis = 0;
            st.guideHoverIndex = -1;
            if (st.guideDragAxis == 0 && st.guides->visible && st.hasImage && inView)
                hitTestGuide(mouse, st.guideHoverAxis, st.guideHoverIndex);
            if (inRulerCorner && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                (!st.guides->horizontal.empty() || !st.guides->vertical.empty())) {
                st.guides->visible = !st.guides->visible;
                saveGuiState(st);
                guideInteraction = true;
            }
            if (st.guideDragAxis == 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && st.hasImage) {
                if (inTopRuler || inLeftRuler) {
                    // 从标尺拖出一条新辅助线。隐藏状态下顺手恢复显示：新线是这轮操作的主角，
                    // 藏着不画的话既看不见、也拿不住，等于白拖一次。
                    std::vector<float>& guides = inTopRuler ? st.guides->horizontal : st.guides->vertical;
                    guides.push_back(0.0f);
                    st.guideDragAxis = inTopRuler ? 1 : 2;
                    st.guideDragIndex = static_cast<int>(guides.size()) - 1;
                    st.guideDragPosition = 0.0f;
                    if (!st.guides->visible) {
                        st.guides->visible = true;
                        saveGuiState(st);
                    }
                    guideInteraction = true;
                } else if (st.guides->visible && inView) {
                    int bestAxis = 0, bestIndex = -1;
                    hitTestGuide(mouse, bestAxis, bestIndex);
                    if (bestAxis != 0) {
                        st.guideDragAxis = bestAxis;
                        st.guideDragIndex = bestIndex;
                        st.guideDragPosition = bestAxis == 1 ? st.guides->horizontal[bestIndex]
                                                             : st.guides->vertical[bestIndex];
                        guideInteraction = true;
                    }
                }
            }
            if (st.guideDragAxis != 0) {
                guideInteraction = true;
                if (ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                    ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                    st.guideDragPosition = st.guideDragAxis == 1
                        ? (mouse.y - imgOrg.y) / std::max(st.zoom, 1e-4f)
                        : (mouse.x - imgOrg.x) / std::max(st.zoom, 1e-4f);
                    if (st.guideDragAxis == 1) st.guides->horizontal[st.guideDragIndex] = st.guideDragPosition;
                    else st.guides->vertical[st.guideDragIndex] = st.guideDragPosition;
                }
                if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                    const bool deleteGuide = st.guideDragAxis == 1 ? inTopRuler : inLeftRuler;
                    auto& guides = st.guideDragAxis == 1 ? st.guides->horizontal : st.guides->vertical;
                    if (deleteGuide && st.guideDragIndex >= 0 && st.guideDragIndex < static_cast<int>(guides.size()))
                        guides.erase(guides.begin() + st.guideDragIndex);
                    st.guideDragAxis = 0;
                    st.guideDragIndex = -1;
                    st.guideDragPosition = 0.0f;
                    saveGuiState(st);
                }
            } else if (st.guideHoverAxis == 1) {
                // 光标提示该线可拖动（按住即可移动）
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
            } else if (st.guideHoverAxis == 2) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            }
            if ((inTopRuler || inLeftRuler) && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                ImGui::OpenPopup("##ruler_ctx");
                guideInteraction = true;
            }
        }
        if (hovered && st.hasImage && !guideInteraction && !inTopRuler && !inLeftRuler && !inRulerCorner) {
            const float wheel = ImGui::GetIO().MouseWheel;
            const bool ctrl = ImGui::GetIO().KeyCtrl;
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            if (wheel != 0.0f && ctrl) {
                // Ctrl+滚轮：以光标为锚缩放（与原版一致）
                const ImVec2 center(viewCenter.x + st.pan.x, viewCenter.y + st.pan.y);
                const float oldZoom = st.zoom;
                st.zoom = std::max(kMinZoom, std::min(kMaxZoom, st.zoom * std::pow(1.15f, wheel)));
                const float k = st.zoom / oldZoom;
                // 保持鼠标下的图像源坐标不变：C++ 用图像中心 + pan 表示视图，
                // 与 Python 的「由鼠标点反推新左上角」等价的更新是 (1 - k)。
                st.pan.x += (mouse.x - center.x) * (1.0f - k);
                st.pan.y += (mouse.y - center.y) * (1.0f - k);
                imgOrg = ImVec2(viewCenter.x + st.pan.x - st.imgW * st.zoom * 0.5f,
                                viewCenter.y + st.pan.y - st.imgH * st.zoom * 0.5f);
            }
            // 缩放可能刚刚改变了 zoom/pan；后续命中测试和叠加绘制必须使用新的图像原点。
            // 命中测试（文档坐标）。动态控件优先于节点（对应原版 _on_preview_canvas_motion：
            // 命中动态控件时清空节点悬停候选）
            const float dx = (mouse.x - imgOrg.x) / st.zoom;
            const float dy = (mouse.y - imgOrg.y) / st.zoom;
            st.dynHoverCands.clear();
            for (int i = static_cast<int>(st.dynGeom.size()) - 1; i >= 0; i--) {
                const DynGeom& g = st.dynGeom[i];
                if (g.r <= g.l || g.b <= g.t) continue;
                if (dx < g.l || dx > g.r || dy < g.t || dy > g.b) continue;
                bool dup = false;
                for (int c : st.dynHoverCands) {
                    if (st.dynGeom[c].id == g.id) { dup = true; break; }
                }
                if (!dup) st.dynHoverCands.push_back(i);   // 晚者优先 + 按 id 去重
            }
            if (st.dynHoverIdx >= static_cast<int>(st.dynHoverCands.size())) st.dynHoverIdx = 0;
            const bool dynHovered = !st.dynHoverCands.empty();
            st.lastHoverName = dynHovered
                ? st.dynRows[st.dynGeom[st.dynHoverCands[st.dynHoverIdx]].rowIndex].name
                : std::string();
            st.lastHoverDocX = dx;
            st.lastHoverDocY = dy;
            if (!dynHovered) {
                std::vector<int> cands;
                int preferred = -1;
                collectHitsAt(st, dx, dy, cands, preferred);
                // 候选列表变化才把悬停索引重置到「默认项」（原版语义）
                bool changed = (cands.size() != st.hoverCands.size());
                for (size_t k = 0; !changed && k < cands.size(); k++) {
                    if (cands[k] != st.hoverCands[k]) changed = true;
                }
                (void)preferred;
                const int newIdx = pickHoverIndex(st, cands, changed);
                st.hoverCands.swap(cands);
                st.hoverIdx = (newIdx < 0) ? 0 : newIdx;
                if (!st.hoverCands.empty()) {
                    st.lastHoverName = st.hits[st.hoverCands[st.hoverIdx]].name;
                }
            } else {
                st.hoverCands.clear();
            }
            // 「只命中根节点且它没有可渲染内容」按空白处理：不画悬停框，左键也不选中（见 isBlankCanvasHit）
            if (!dynHovered && isBlankCanvasHit(st)) {
                st.hoverCands.clear();
                st.lastHoverName.clear();
            }
            if (wheel != 0.0f && !ctrl) {
                if (dynHovered && st.dynHoverCands.size() > 1) {
                    const int n = static_cast<int>(st.dynHoverCands.size());
                    st.dynHoverIdx = ((st.dynHoverIdx + (wheel > 0.0f ? 1 : -1)) % n + n) % n;
                } else if (!dynHovered && st.hoverCands.size() > 1) {
                    // 滚轮：在重叠候选间轮换（与原版一致）
                    const int n = static_cast<int>(st.hoverCands.size());
                    st.hoverIdx = ((st.hoverIdx + (wheel > 0.0f ? 1 : -1)) % n + n) % n;
                }
            }
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f) ||
                ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f)) {
                st.pan.x += ImGui::GetIO().MouseDelta.x;
                st.pan.y += ImGui::GetIO().MouseDelta.y;
            }
            const int dynRow = dynHovered ? st.dynGeom[st.dynHoverCands[st.dynHoverIdx]].rowIndex : -1;
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                if (dynHovered) selectDynamicRow(st, dynRow);
                // 节点树收起时不从预览图选节点，也不清空已有选中：保留选中状态，展开后再重新高亮。
                else if (!st.nodePanelCollapsed) {
                    if (!st.hoverCands.empty()) {
                        selectHit(st, st.hoverCands[st.hoverIdx]);
                        st.ensureTreeSelectionVisibleFrames = 2;
                    }
                    else clearSelection(st);   // 空白区域：取消选中
                }
            }
            // 右键「点击」（拖动距离很小）：命中动态控件→动态控件菜单，否则→节点菜单；拖动仍是平移
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
                ImGui::GetIO().MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] < 25.0f) {
                if (dynHovered) {
                    selectDynamicRow(st, dynRow);
                    st.dynCtxRequest = dynRow;
                } else if (!st.nodePanelCollapsed && !st.hoverCands.empty()) {
                    selectHit(st, st.hoverCands[st.hoverIdx]);
                    st.ensureTreeSelectionVisibleFrames = 2;
                    st.ctxRequest = st.hits[st.hoverCands[st.hoverIdx]].path;
                }
            }
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y), true);
        // 棋盘底，示意透明区域
        dl->AddRectFilled(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y),
                          IM_COL32(0x14, 0x14, 0x18, 0xff));
        if (st.hasImage && st.srv != nullptr) {
            dl->PushClipRect(viewPos, viewMax, true);
            const float w = st.imgW * st.zoom;
            const float h = st.imgH * st.zoom;
            const ImVec2 p0(viewCenter.x + st.pan.x - w * 0.5f,
                            viewCenter.y + st.pan.y - h * 0.5f);
            if (st.gpuFrame) dl->AddCallback(previewPremultipliedBlend,st.gpuPreview.get());
            dl->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(st.srv)), p0,
                         ImVec2(p0.x + w, p0.y + h));
            if (st.gpuFrame) dl->AddCallback(ImDrawCallback_ResetRenderState,nullptr);
            // 树在画布之后处理输入，留住实际图像变换和裁剪区，供当帧补画悬停框。
            previewDrawList = dl;
            previewOrigin = p0;
            previewZoom = st.zoom;
            previewClipMin = dl->GetClipRectMin();
            previewClipMax = dl->GetClipRectMax();
            // 测试用：--hover-batch 给一批屏幕点，按当前视图换算成文档坐标后
            // 用与界面完全相同的规则算出默认悬停项并打印（供与 Python 复算比对）
            if (!st.hoverBatch.empty() && !st.hoverBatchDone) {
                st.hoverBatchDone = true;
                size_t pos = 0;
                while (pos <= st.hoverBatch.size()) {
                    const size_t sep = st.hoverBatch.find(';', pos);
                    const std::string item = st.hoverBatch.substr(
                        pos, sep == std::string::npos ? std::string::npos : sep - pos);
                    pos = (sep == std::string::npos) ? st.hoverBatch.size() + 1 : sep + 1;
                    const size_t comma = item.find(',');
                    if (comma == std::string::npos) continue;
                    const float sxp = static_cast<float>(std::atof(item.substr(0, comma).c_str()));
                    const float syp = static_cast<float>(std::atof(item.substr(comma + 1).c_str()));
                    const float ddx = (sxp - imgOrg.x) / st.zoom;
                    const float ddy = (syp - imgOrg.y) / st.zoom;
                    std::vector<int> bc;
                    int bpref = -1;
                    collectHitsAt(st, ddx, ddy, bc, bpref);
                    std::printf("hover-batch screen=%.0f,%.0f doc=%.1f,%.1f cands=%d preferred=%s\n",
                                static_cast<double>(sxp), static_cast<double>(syp),
                                static_cast<double>(ddx), static_cast<double>(ddy),
                                static_cast<int>(bc.size()),
                                bpref < 0 ? "(none)" : st.hits[bpref].name.c_str());
                }
                std::fflush(stdout);
            }
            // 线框/名称叠加（近似；不影响渲染图与导出），画在高亮框之下

            if (st.showWireframe || st.showNames || st.injectLua) {
                OverlayStats overlayStats;
                drawOverlayNode(st.skeleton, 0, st, dl, imgOrg, st.zoom, overlayStats);
                drawDynamicLabels(st, dl, imgOrg, st.zoom, overlayStats.names);
            }
            // 悬停/选中高亮（文档坐标 → 屏幕）。配色/线型同原版：
            //   悬停 = HOVER_OUTLINE_COLOR "#ffffff"、width=2、dash=(4,2)，且**悬停项就是选中项时不画**
            //   选中 = SELECTION_OUTLINE_COLOR "#0099ff"、width=2（实线）
            const ImU32 kHoverColor = IM_COL32(0xff, 0xff, 0xff, 0xff);
            const ImU32 kSelectColor = IM_COL32(0x00, 0x99, 0xff, 0xff);
            auto toScreenRect = [&](float l, float t, float r, float b) {
                return std::pair<ImVec2, ImVec2>(ImVec2(imgOrg.x + l * st.zoom, imgOrg.y + t * st.zoom),
                                                 ImVec2(imgOrg.x + r * st.zoom, imgOrg.y + b * st.zoom));
            };
            // 悬停标签：贴鼠标 (mouse+12)，深底 + 白边（对应 _draw_hover_label）
            auto hoverLabel = [&](const std::string& text) {
                const ImVec2 mouse = ImGui::GetIO().MousePos;
                const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
                float lx = std::min(std::max(viewPos.x + 4.0f, mouse.x + 12.0f),
                                    viewMax.x - ts.x - 14.0f);
                float ly = std::min(std::max(viewPos.y + 4.0f, mouse.y + 12.0f),
                                    viewMax.y - ts.y - 10.0f);
                const ImVec2 p(lx, ly);
                dl->AddRectFilled(p, ImVec2(p.x + ts.x + 8.0f, p.y + ts.y + 4.0f),
                                  IM_COL32(0x11, 0x18, 0x20, 0xff));
                dl->AddRect(p, ImVec2(p.x + ts.x + 8.0f, p.y + ts.y + 4.0f), kHoverColor);
                dl->AddText(ImVec2(p.x + 4.0f, p.y + 2.0f), kHoverColor, text.c_str());
            };
            // 正在悬停或拖动辅助线时，光标旁的位置读数由辅助线占用（两者都贴光标，
            // 同时画会完全叠住）；节点/动态控件的悬停框照旧，只是不再写字。
            const bool guideLabelActive =
                st.showRuler && (st.guideHoverAxis != 0 || st.guideDragAxis != 0);
            if (!st.dynHoverCands.empty()) {
                // 动态控件悬停/选中（对应 _draw_dynamic_widget_hover_overlay / _draw_selected_dynamic_widget）
                const DynGeom& hg = st.dynGeom[st.dynHoverCands[st.dynHoverIdx]];
                const auto rect = toScreenRect(hg.l, hg.t, hg.r, hg.b);
                if (hg.rowIndex != st.selDyn) addDashedRect(dl, rect.first, rect.second, kHoverColor, 2.0f);
                const int n = static_cast<int>(st.dynHoverCands.size());
                std::string label = st.dynRows[hg.rowIndex].name;
                if (n > 1) label += " " + std::to_string(st.dynHoverIdx + 1) + "/" + std::to_string(n);
                if (!guideLabelActive) hoverLabel(label);
            } else if (!st.nodePanelCollapsed && !st.hoverCands.empty()) {
                const AppState::HitNode& hn = st.hits[st.hoverCands[st.hoverIdx]];
                const bool hoverIsSelected =
                    (!st.selPath.empty() && st.selPath == hn.path)
                    || (st.selHit >= 0 && st.selHit < static_cast<int>(st.hits.size())
                        && st.hits[st.selHit].path == hn.path);
                if (!hoverIsSelected) {
                    const auto rect = toScreenRect(hn.l, hn.t, hn.r, hn.b);
                    std::printf("  hoverrect doc=%.1f,%.1f,%.1f,%.1f scr=%.1f,%.1f,%.1f,%.1f clip=%.0f,%.0f,%.0f,%.0f\n", static_cast<double>(hn.l), static_cast<double>(hn.t), static_cast<double>(hn.r), static_cast<double>(hn.b), static_cast<double>(rect.first.x), static_cast<double>(rect.first.y), static_cast<double>(rect.second.x), static_cast<double>(rect.second.y), static_cast<double>(canvasPos.x), static_cast<double>(canvasPos.y), static_cast<double>(canvasPos.x + canvasSize.x), static_cast<double>(canvasPos.y + canvasSize.y));
                    addDashedRect(dl, rect.first, rect.second, kHoverColor, 2.0f);
                }
                const int n = static_cast<int>(st.hoverCands.size());
                std::string label = hn.name;
                if (n > 1) label += " " + std::to_string(st.hoverIdx + 1) + "/" + std::to_string(n);
                if (!guideLabelActive) hoverLabel(label);
            }
            // 已选中的动态控件框（蓝 #0099ff）
            for (const DynGeom& g : st.dynGeom) {
                if (g.rowIndex != st.selDyn) continue;
                const auto rect = toScreenRect(g.l, g.t, g.r, g.b);
                dl->AddRect(rect.first, rect.second, kSelectColor, 0.0f, 0, 2.0f);
                break;
            }
            // 节点树收起时不画选中框（选中状态保留，展开后重新显示）
            ImVec4 sfxRect;
            if (!st.nodePanelCollapsed && selectedSfxReferenceRect(st, sfxRect)) {
                previewSelectionPath = st.selPath;
                const auto rect = toScreenRect(sfxRect.x, sfxRect.y, sfxRect.z, sfxRect.w);
                dl->AddRect(rect.first, rect.second, kSelectColor, 0.0f, 0, 2.0f);
                char label[96];
                std::snprintf(label, sizeof(label), "特效参考范围 %.0f × %.0f", sfxRect.z-sfxRect.x, sfxRect.w-sfxRect.y);
                const ImVec2 size = ImGui::CalcTextSize(label);
                const ImVec2 textPos(std::clamp(rect.first.x, viewPos.x+4, std::max(viewPos.x+4,viewMax.x-size.x-4)),
                    std::clamp(rect.first.y-size.y-4, viewPos.y+4, std::max(viewPos.y+4,viewMax.y-size.y-4)));
                dl->AddRectFilled(textPos, ImVec2(textPos.x+size.x,textPos.y+size.y), IM_COL32(25,25,30,220));
                dl->AddText(textPos, kSelectColor, label);
            } else if (!st.nodePanelCollapsed && !(st.sfxPlaying && st.sfxSelectedId == st.selectedNodeId)
                       && st.selHit >= 0 && st.selHit < static_cast<int>(st.hits.size())) {
                const AppState::HitNode& n = st.hits[st.selHit];
                previewSelectionPath = n.path;
                const auto rect = toScreenRect(n.l, n.t, n.r, n.b);
                dl->AddRect(rect.first, rect.second, kSelectColor, 0.0f, 0, 2.0f);
            }
            // 选中节点与当前悬停节点之间的控件/视觉测距，叠加在高亮框之上。
            if (!moveInteraction) drawMeasurementOverlay(st, dl, imgOrg, st.zoom);
            if (st.guides->visible) {
                const ImU32 guideColor = IM_COL32(0x38, 0xb8, 0xff, 0xff);
                const ImU32 guideHoverColor = IM_COL32(0x7f, 0xe0, 0xff, 0xff);
                const ImU32 guideDragColor = IM_COL32(0xff, 0xd0, 0x58, 0xff);
                // 位置以图像原点 imgOrg 为基准：缩放/平移后辅助线跟随图像，保持在预览图同一位置。
                // 悬停的线用更亮的颜色与更粗的线宽，表示此时按住可以拖动。
                for (int i = 0; i < static_cast<int>(st.guides->horizontal.size()); i++) {
                    const float sy = imgOrg.y + st.guides->horizontal[i] * st.zoom;
                    const bool hot = st.guideHoverAxis == 1 && st.guideHoverIndex == i;
                    dl->AddLine(ImVec2(viewPos.x, sy), ImVec2(viewMax.x, sy),
                                hot ? guideHoverColor : guideColor, std::max(hot ? 2.0f : 1.0f, g_uiScale));
                }
                for (int i = 0; i < static_cast<int>(st.guides->vertical.size()); i++) {
                    const float sx = imgOrg.x + st.guides->vertical[i] * st.zoom;
                    const bool hot = st.guideHoverAxis == 2 && st.guideHoverIndex == i;
                    dl->AddLine(ImVec2(sx, viewPos.y), ImVec2(sx, viewMax.y),
                                hot ? guideHoverColor : guideColor, std::max(hot ? 2.0f : 1.0f, g_uiScale));
                }
                if (st.guideDragAxis == 1) {
                    const float sy = imgOrg.y + st.guideDragPosition * st.zoom;
                    dl->AddLine(ImVec2(viewPos.x, sy), ImVec2(viewMax.x, sy), guideDragColor,
                                std::max(2.0f, g_uiScale));
                } else if (st.guideDragAxis == 2) {
                    const float sx = imgOrg.x + st.guideDragPosition * st.zoom;
                    dl->AddLine(ImVec2(sx, viewPos.y), ImVec2(sx, viewMax.y), guideDragColor,
                                std::max(2.0f, g_uiScale));
                }
                // 悬停或拖动时，在光标旁显示这条线所在的图像像素坐标（拖动中用实时位置，
                // 悬停用该线已保存的位置）。坐标口径与标尺刻度一致：图像左上角为原点。
                int guideBadgeAxis = 0;
                float guideBadgeValue = 0.0f;
                if (st.guideDragAxis != 0) {
                    guideBadgeAxis = st.guideDragAxis;
                    guideBadgeValue = st.guideDragPosition;
                } else if (st.guideHoverAxis == 1 &&
                           st.guideHoverIndex >= 0 &&
                           st.guideHoverIndex < static_cast<int>(st.guides->horizontal.size())) {
                    guideBadgeAxis = 1;
                    guideBadgeValue = st.guides->horizontal[st.guideHoverIndex];
                } else if (st.guideHoverAxis == 2 &&
                           st.guideHoverIndex >= 0 &&
                           st.guideHoverIndex < static_cast<int>(st.guides->vertical.size())) {
                    guideBadgeAxis = 2;
                    guideBadgeValue = st.guides->vertical[st.guideHoverIndex];
                }
                if (guideBadgeAxis != 0) {
                    char badge[32];
                    std::snprintf(badge, sizeof(badge), "%c %.0f", guideBadgeAxis == 1 ? 'Y' : 'X',
                                  std::round(guideBadgeValue));
                    hoverLabel(badge);
                }
            }
            drawMoveGizmo(st, dl, imgOrg);
            dl->PopClipRect();
        }
        if (st.showRuler) {
            const ImU32 rulerBg = IM_COL32(0x2a, 0x2a, 0x34, 0xff);
            const ImU32 rulerBorder = IM_COL32(0x56, 0x5c, 0x68, 0xff);
            const ImU32 rulerText = IM_COL32(0xb8, 0xc2, 0xd0, 0xff);
            dl->AddRectFilled(ImVec2(canvasPos.x, canvasPos.y), ImVec2(viewMax.x, viewPos.y), rulerBg);
            dl->AddRectFilled(ImVec2(canvasPos.x, viewPos.y), ImVec2(viewPos.x, viewMax.y), rulerBg);
            dl->AddLine(ImVec2(viewPos.x, viewPos.y), ImVec2(viewMax.x, viewPos.y), rulerBorder);
            dl->AddLine(ImVec2(viewPos.x, viewPos.y), ImVec2(viewPos.x, viewMax.y), rulerBorder);
            // 刻度数字步长：取 1/2/5×10ⁿ 中使 step×zoom ≥ kRulerLabelSpacingPx 的最小者，
            // 数字间距因此稳定在 80–200px（典型 ~100px）。小刻度取数字步长的 1/5，保留长短刻度交替。
            auto rulerStep = [](float pixelsPerUnit, float targetPx) {
                const float desired = targetPx / std::max(pixelsPerUnit, 1e-4f);
                const float power = std::pow(10.0f, std::floor(std::log10(std::max(desired, 1e-4f))));
                const float normalized = desired / power;
                return (normalized <= 1.0f ? 1.0f : normalized <= 2.0f ? 2.0f : normalized <= 5.0f ? 5.0f : 10.0f) * power;
            };
            auto rulerLabel = [](float value) {
                char text[32];
                std::snprintf(text, sizeof(text), "%.0f", std::round(value));
                return std::string(text);
            };
            // 数字用固定小字号绘制（不受界面其他字体影响），薄标尺带也放得下。
            ImFont* rulerFont = ImGui::GetFont();
            const float labelFontPx = kRulerLabelPx * g_uiScale;
            const float xStep = rulerStep(st.zoom, kRulerLabelSpacingPx) / 5.0f;
            const float yStep = rulerStep(st.zoom, kRulerLabelSpacingPx) / 5.0f;
            const float xMin = (0.0f - imgOrg.x) / std::max(st.zoom, 1e-4f);
            const float xMax = (viewMax.x - imgOrg.x) / std::max(st.zoom, 1e-4f);
            const float yMin = (0.0f - imgOrg.y) / std::max(st.zoom, 1e-4f);
            const float yMax = (viewMax.y - imgOrg.y) / std::max(st.zoom, 1e-4f);
            const float topLabelY = canvasPos.y + std::max(0.0f, (rulerSize - labelFontPx) * 0.5f);
            dl->PushClipRect(ImVec2(viewPos.x, canvasPos.y), ImVec2(viewMax.x, viewPos.y), true);
            int xIndex = static_cast<int>(std::floor(xMin / xStep));
            for (float value = xIndex * xStep; value <= xMax + xStep * 0.5f; value += xStep, ++xIndex) {
                const float x = imgOrg.x + value * st.zoom;
                const bool major = xIndex % 5 == 0;
                const float tick = major ? rulerSize * 0.55f : rulerSize * 0.30f;
                dl->AddLine(ImVec2(x, viewPos.y), ImVec2(x, viewPos.y - tick), rulerText);
                if (major) dl->AddText(rulerFont, labelFontPx, ImVec2(x + 2.0f, topLabelY), rulerText,
                                       rulerLabel(value).c_str());
            }
            dl->PopClipRect();
            dl->PushClipRect(ImVec2(canvasPos.x, viewPos.y), ImVec2(viewPos.x, viewMax.y), true);
            int yIndex = static_cast<int>(std::floor(yMin / yStep));
            for (float value = yIndex * yStep; value <= yMax + yStep * 0.5f; value += yStep, ++yIndex) {
                const float y = imgOrg.y + value * st.zoom;
                const bool major = yIndex % 5 == 0;
                const float tick = major ? rulerSize * 0.55f : rulerSize * 0.30f;
                dl->AddLine(ImVec2(viewPos.x, y), ImVec2(viewPos.x - tick, y), rulerText);
                if (major) dl->AddText(rulerFont, labelFontPx, ImVec2(canvasPos.x + 2.0f, y - labelFontPx * 0.5f),
                                       rulerText, rulerLabel(value).c_str());
            }
            dl->PopClipRect();
            if (!st.guides->horizontal.empty() || !st.guides->vertical.empty()) {
                const ImVec2 cornerMax(viewPos.x, viewPos.y);
                dl->AddRectFilled(canvasPos, cornerMax, rulerBg);
                dl->AddRect(canvasPos, cornerMax, rulerBorder);
                const ImVec2 checkMin(canvasPos.x + rulerSize * 0.27f, canvasPos.y + rulerSize * 0.27f);
                const ImVec2 checkMax(canvasPos.x + rulerSize * 0.73f, canvasPos.y + rulerSize * 0.73f);
                dl->AddRect(checkMin, checkMax, rulerText, 2.0f, 0, std::max(1.0f, g_uiScale));
                if (st.guides->visible) {
                    dl->AddLine(ImVec2(checkMin.x + rulerSize * 0.08f, checkMin.y + rulerSize * 0.23f),
                                ImVec2(checkMin.x + rulerSize * 0.22f, checkMin.y + rulerSize * 0.38f), rulerText,
                                std::max(1.0f, g_uiScale));
                    dl->AddLine(ImVec2(checkMin.x + rulerSize * 0.22f, checkMin.y + rulerSize * 0.38f),
                                ImVec2(checkMin.x + rulerSize * 0.40f, checkMin.y + rulerSize * 0.13f), rulerText,
                                std::max(1.0f, g_uiScale));
                }
                st.testControls["guide-toggle"] = ImVec4(canvasPos.x, canvasPos.y, viewPos.x, viewPos.y);
                if (inRulerCorner) ImGui::SetTooltip("显示或隐藏辅助线（Ctrl+H）");
            }
        }
        dl->PopClipRect();
    }
    if (ImGui::BeginPopup("##ruler_ctx")) {
        const bool hasGuides = !st.guides->horizontal.empty() || !st.guides->vertical.empty();
        if (ImGui::MenuItem("清除所有辅助线", nullptr, false, hasGuides)) {
            st.guides->horizontal.clear();
            st.guides->vertical.clear();
            finishGuideDrag(st, false);
            saveGuiState(st);
        }
        recordUiControl(st, "guide-clear");
        ImGui::EndPopup();
    }
    nodeContextMenu(st);      // 画布右键菜单（与节点树同一份）
    dynamicContextMenu(st);   // 画布右键命中动态控件时的菜单
    ImGui::EndChild();   // ##canvas
    if (flushX) ImGui::PopStyleVar();
    ImGui::EndChild();   // ##canvascol
    if (flushX) ImGui::PopStyleVar();

    if (st.logVisible) {
        // 底部：日志（自身滚动）
        // 复制名称/导出节点PNG 走节点右键菜单，整图/切图导出及打开输出目录走顶部「导出」菜单。
        // 拖动条留在父窗口，不随日志滚动；向上拖增高底部，下一帧统一更新上方布局。
        if (horizontalSplitterBar("##splitLog", &footerH, minFooterH, maxFooterH,
                                  ImGui::GetContentRegionAvail().x, logSplitterH)) {
            st.logHeightBase = footerH / g_uiScale;
        }
        recordUiControl(st, "log-splitter");
        if (ImGui::IsItemDeactivated()) saveGuiState(st);
        // 全窗口共用切图任务；提示使用底部区域中的一行。
        if (sliceExportRunning) {
            ImGui::TextColored(ImColor(0xe0, 0xb0, 0x60, 0xff), "导出中…");
            recordUiControl(st, "slice-export-status");
        }
        // 日志：整块交给**只读多行输入框**渲染——文字可鼠标拖选/双击选词、Ctrl+A 全选、Ctrl+C 复制
        // （原来是每行一个 TextWrapped，只能看不能选）。随之而来的两点差异：
        //   * 滚动归输入框自己的内层子窗口管，所以「滚到最新行」是用 SetNextWindowScroll 设在那一层上
        //     （目标值允许超出，应用时会被夹到 ScrollMax；< 0 的轴不动），而且要连请求两帧（见下）。
        //   * 输入框激活时占住键盘，此时全局快捷键（handleShortcuts 的 Ctrl+C / 上下键 / 界面缩放）让位给
        //     输入框，于是 Ctrl+C 走输入框自己的「复制选中」——正是要的效果；点一下别处即恢复。
        //     注意让位不能只看 io.WantTextInput：只读输入框不置该标志（ImGui 1.92 的 ime_data 赋值带
        //     `!is_readonly`），handleShortcuts 因此额外按 InputTextState 判定「InputText 正持有键盘」。
        //     只读输入框没有右键菜单，下面补了一个「复制全部日志」。
        ImGui::BeginChild("##log", ImVec2(0, 0), ImGuiChildFlags_None);
        if (st.logTextDirty) buildLogText(st);
        // 来了新日志就贴底：平时不动滚动位置，往上翻看历史不会被一直拽回来。
        // 连请求两帧再停：SetNextWindowScroll 设的是**下一帧** Begin 用的滚动目标，且那一刻可用的
        // ScrollMax 还是**上一帧**量出来的内容高度——第一帧（或日志控件刚出现那帧）它还是 0，目标会被
        // 夹成 0；第二帧 ScrollMax 已经含新内容，这才真贴到底。（原来 SetScrollHereY 也是延后一帧，
        // 但它设在行尾、以行高登记的内容高度为准，所以一帧就够。）目标值用 1e9 而非 FLT_MAX：后者是
        // 「无目标」的哨兵值，且 ImGui 取滚动值时会把 float 转成 int64，超大值会溢出。
        if (st.logScrollToEnd > 0) {
            ImGui::SetNextWindowScroll(ImVec2(-1.0f, 1e9f));
            st.logScrollToEnd--;
        }
        // 内边距清零：文字落在 ##log 的内容原点（与逐行 TextWrapped 时的位置一致）；输入框自己铺的
        // FrameBg 底色也透明掉，保持各面板「不画外框」的统一外观（内层子窗口的边框取 FrameBorderSize=0）
        // 尺寸**必须显式给满宽高**：`ImVec2(0, ...)` 不是「铺满」，而是「用 CalcItemWidth()」，而 ImGui 给
        // **子窗口**的默认项宽是「窗口宽度 × 0.65」（`DC.ItemWidthDefault = ImTrunc(window->Size.x * 0.65f)`），
        // 于是日志只在日志区里占右边 65% 就折行（本地实测 1956×0.65 = 1271，与出图一致）。
        const ImVec2 logAvail = ImGui::GetContentRegionAvail();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::InputTextMultiline("##logtext", st.logText.data(), st.logText.size(),
                                  ImVec2(logAvail.x, logAvail.y),
                                  ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap,
                                  logTextResizeCb, &st.logText);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        // 登记日志框矩形：脚本化测试要点进日志框才能复现「选中文字 Ctrl+C」（见 tests/gui_log_copy.py）。
        recordUiControl(st, "log-text");
        // 只读输入框自带 Ctrl+A/Ctrl+C，但没有右键菜单：在日志区上右键补一个「复制全部日志」。
        // 不能用 BeginPopupContextItem：鼠标悬停的是输入框的**内层子窗口**，外层 ##log 里的那个 item
        // 不算 hovered，菜单永远弹不出来；IsWindowHovered(ChildWindows) 才把内层子窗口算进来。
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
            ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
            ImGui::OpenPopup("##logcopy");
        }
        if (ImGui::BeginPopup("##logcopy")) {
            if (ImGui::MenuItem("复制全部日志")) ImGui::SetClipboardText(st.logText.c_str());
            ImGui::EndPopup();
        }
        ImGui::EndChild();   // ##log
        recordUiControl(st, "log-panel");
    }

    ImGui::EndChild();   // ##leftcol（左列整体块到此结束）
    if (leftCollapsed) ImGui::PopStyleVar();

    drawNodePanel(st, colH, treeHover);
    st.treeHoverPath = treeHover.path;   // 供测距叠加（含测试报告）读取本帧树悬停节点

    // 向画布自身的绘制列表追加，既立即响应树悬停，也保持弹窗的正常遮挡顺序。
    const ImVec4& bounds = treeHover.bounds;
    if (previewDrawList && !treeHover.path.empty() && !st.nodePanelCollapsed && (!st.showInspector || st.inspectorDocked) &&
        std::isfinite(bounds.x) && std::isfinite(bounds.y) &&
        std::isfinite(bounds.z) && std::isfinite(bounds.w) && bounds.z > bounds.x && bounds.w > bounds.y) {
        const bool selected = treeHover.path == st.selPath;
        previewDrawList->PushClipRect(previewClipMin, previewClipMax, false);
        // 已经画过的蓝框不重复叠加；隐藏的选中节点则用骨架区域补画蓝框。
        if (!selected || treeHover.path != previewSelectionPath) {
            const ImVec2 a(previewOrigin.x + bounds.x * previewZoom, previewOrigin.y + bounds.y * previewZoom);
            const ImVec2 b(previewOrigin.x + bounds.z * previewZoom, previewOrigin.y + bounds.w * previewZoom);
            if (selected) previewDrawList->AddRect(a, b, IM_COL32(0x00, 0x99, 0xff, 0xff), 0.0f, 0, 2.0f);
            else addDashedRect(previewDrawList, a, b, IM_COL32(0xff, 0xff, 0xff, 0xff), 2.0f);
        }
        // 树悬停节点与选中节点之间的控件/视觉测距（画布悬停时画在那条路径上，这里补树悬停的）。
        if (st.showSpacing) {
            MeasureTarget selTarget, hoverTarget;
            if (resolveMeasurement(st, selTarget, hoverTarget) == MeasureSource::Tree) {
                drawMeasurementPair(previewDrawList, previewOrigin, previewZoom, selTarget, hoverTarget);
            }
        }
        previewDrawList->PopClipRect();
    }

    unsavedDocumentPopup(st);
    drawNodePastePopup(st);
    handleListTyping(st);
    handleShortcuts(st);   // 焦点面板与当前帧编辑已更新，菜单和快捷键共用历史入口。
    if (st.inspectorOpenRequested) {
        st.inspectorOpenRequested = false;
        // 替换树窗口时把它的键盘焦点交给属性页；从画布打开则保留画布焦点。
        if (!st.inspectorDocked && st.treeFocused) st.focusInspectorPending = true;
        setNodePanelVisible(st, true);
        setInspectorVisible(st, true);
    }
    if (st.saveRequested) { st.saveRequested = false; saveEditedPrefab(st); }
    if (st.ccreatorRequested) { st.ccreatorRequested = false; saveAndGenerateCcreator(st); }
    if (st.nodeMoveRequest.source.token) performNodeMove(st);
    if (st.historyRequested) {
        const bool redo = st.historyRequested > 0; st.historyRequested = 0;
        performHistoryAction(st, redo);
    }
    ImGui::PopID();
    atlas::draw(g_hwnd, g_uiScale, [&](const char* name) { recordUiControl(st, name); },
        [&](const std::string& line) { logLine(st, line); }, [&] { saveGuiState(st); },
        [&] { invalidateResourcePreviews(st); });
    ImGui::End();
    (void)wantQuit;
}

ordered_json nodeTreeTestState(const AppState& st) {
    ordered_json previewVisible = ordered_json::object();
    std::function<void(const ordered_json&, bool)> visit = [&](const ordered_json& entry, bool parentVisible) {
        if (!entry.is_object()) return;
        const int id = pr::intOr(pr::member(entry, "itemIndex"), -1);
        const bool visible = parentVisible && nodeVisibleWith(st.hiddenNodes, st.forcedVisibleNodes, id,
            pr::truthy(pr::member(entry, "active")));
        previewVisible[std::to_string(id)] = visible;
        const auto& children = pr::member(entry, "children");
        if (children.is_array()) for (const auto& child : children) visit(child, visible);
    };
    visit(st.skeleton, true);
    ordered_json open = ordered_json::object();
    if (st.treeStateDocument.lock() == st.editDocument) {
        for (int id = 0; id < int(st.editDocument->doc.arr.size()); ++id) {
            const auto found = st.treeNodeOpen.find(st.editDocument->objectToken(id));
            if (found != st.treeNodeOpen.end()) open[std::to_string(id)] = found->second;
        }
    }
    const auto* payload = ImGui::GetDragDropPayload();
    ordered_json selectedNodes = ordered_json::array();
    for (const auto& node : st.selectedNodes) selectedNodes.push_back(node.first);
    ordered_json visibleNodes = ordered_json::array();
    for (const auto& path : st.treeVisiblePaths) {
        const ordered_json* entry = &st.skeleton;
        for (size_t i = 1; i < path.size(); ++i) {
            const auto& children = pr::member(*entry, "children");
            if (!children.is_array() || path[i] < 0 || path[i] >= int(children.size())) {
                entry = nullptr; break;
            }
            entry = &children[path[i]];
        }
        if (entry && entry->is_object()) visibleNodes.push_back(entry->value("itemIndex", -1));
    }
    return {{"previewVisible", previewVisible}, {"hiddenPreviewNodes", st.hiddenNodes}, {"forcedVisiblePreviewNodes", st.forcedVisibleNodes},
        {"query", st.nodeSearchBuf}, {"visibleNodes", visibleNodes}, {"open", open}, {"selected", st.selectedNodeId}, {"selectedNodes", selectedNodes}, {"anchor", st.selectionAnchor}, {"scroll", {st.treeScrollX, st.treeScrollY}},
        {"focused", st.treeFocused}, {"ensureVisibleFrames", st.ensureTreeSelectionVisibleFrames}, {"dragActive", payload && payload->IsDataType(kNodeDragType)},
        {"dragCursor", g_nodeDragCursor.mode()}, {"dragCursorSize", g_nodeDragCursor.size()},
        {"grabCursorLoaded", g_nodeDragCursor.grabLoaded()}, {"dragCursorApplied", g_nodeDragCursor.nativeApplied()}};
}

LRESULT WINAPI wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
void applyInspectorTestAction(AppState& fallback, const ordered_json& action) {
    AppState& st = activeWorkspace(fallback);
    const auto op = action.value("op", "");
    std::string error;
    ordered_json details = ordered_json::object();
    if (aiTestAction(st, action, details, error)) {}
    else if (atlas::testAction(action, error, atlasProjectRoot(st))) {}
    else if (op == "save-dialog")
        g_testPrefabSaveChoices.push_back({action.value("path", ""), action.value("error", ""), action.value("overwrite", false)});
    else if (op == "new-prefab") requestWorkspace("new-prefab", st.workspaceId);
    else if (op == "new-tab" || op == "activate-tab" || op == "close-tab")
        requestWorkspace(op == "new-tab" ? "new" : op == "activate-tab" ? "activate" : "close",
            action.value("tab", st.workspaceId), action.value("path", ""));
    else if (op == "reorder-tabs" && g_session) {
        g_session->pendingOrder = action.at("tabs").get<std::vector<uint64_t>>(); g_session->forceTabOrder = true;
    }
    else if (op == "rebuild-index") startRebuildIndex(st);
    else if (op == "export-slices") startSliceExport(st);
    else if (op == "open-dynamic") {
        const int index = action.value("index", 0);
        if (index < 0 || index >= int(st.dynRows.size())) error = "test dynamic widget not found";
        else requestWorkspace("new", st.workspaceId, st.dynRows[index].path);
    }
    else if (op == "save-session") saveGuiState(st);
    else if (op == "external-write")
        writeFileBin(u8path(action.value("path", st.currentAbs)), action.at("document").dump(2), error);
    else if (op == "external-copy") {
        std::error_code ec;
        fs::copy_file(u8path(action.at("source").get<std::string>()), u8path(action.at("path").get<std::string>()),
                      fs::copy_options::overwrite_existing, ec);
        if (ec) error = ec.message();
    }
    else if (op == "directory") {
        st.prefabRoot = action.value("path", st.prefabRoot); ++st.directoryGeneration;
        if (!st.indexExplicit) st.indexPath.clear();
        configureWorkspaceIndex(st); st.indexLoaded = st.descByRelBuilt = false; st.descByRel.clear();
        st.expandedDirectories.clear(); st.directoryExpansionInitialized = false;
        st.searchBuf[0] = '\0'; st.selStructure.clear(); st.selFunction.clear(); refreshList(st);
        if (st.autoIndex) startRebuildIndex(st);
    }
    else if (op == "undo" || op == "redo") st.historyRequested = op == "undo" ? -1 : 1;
    else if (op == "set") error = st.editDocument->set(action.value("id", -1), action.value("path", ""), action.at("value"));
    else if (op == "add" || op == "remove")
        error = st.editDocument->resizeArray(action.value("id", -1), action.value("path", ""),
            op == "remove" ? action.value("index", 0) : -1, action.value("type", ""));
    else if (op == "drop-files") {
        const std::string target = action.value("target", "preview-view");
        auto found = st.testControls.find(target);
        if (found == st.testControls.end()) error = "drop target not found: " + target;
        else {
            const auto& rect = found->second;
            // DROPFILES.pt 按客户区坐标填写（真机拖放时 DragQueryPoint 也返回客户区坐标），
            // 控件矩形本身就是客户区坐标，直接放进去即可。这里**不要** ScreenToClient：
            // 那会替生产代码把坐标错误「抵消」掉，测试就再也测不出落点坐标系的问题。
            POINT point{LONG(rect.x+(rect.z-rect.x)*action.value("x",.5f)),
                        LONG(rect.y+(rect.w-rect.y)*action.value("y",.5f))};
            std::wstring paths;
            for (const auto& value : action.at("paths")) { paths += u8path(value.get<std::string>()).wstring(); paths.push_back(L'\0'); }
            paths.push_back(L'\0');
            auto block = GlobalAlloc(GHND, sizeof(DROPFILES)+paths.size()*sizeof(wchar_t));
            auto* data = static_cast<DROPFILES*>(GlobalLock(block));
            if (!data) { if (block) GlobalFree(block); error = "allocate drop failed"; }
            else {
                data->pFiles = sizeof(DROPFILES); data->pt = point; data->fWide = TRUE;
                std::memcpy(reinterpret_cast<char*>(data)+sizeof(DROPFILES), paths.data(), paths.size()*sizeof(wchar_t));
                GlobalUnlock(block);
                SendMessageW(g_hwnd, WM_DROPFILES, reinterpret_cast<WPARAM>(block), 0);
                details["queued"] = g_referenceDrops.size();
            }
        }
    }
    else if (op == "reference-file-choice") st.referenceFileChoices.push_back(action.value("path", ""));
    else if (op == "inspect") {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.skeleton, path, action.value("id", -1))) { selectByPath(st, path); st.showInspector = true; }
        else error = "test node not found";
    } else if (op == "open") {
        st.pendingOpenPath = action.value("path", ""); st.pendingAction = true;
        st.pendingClose = st.actionApproved = false;
    } else if (op == "close") g_closeRequested = true;
    else if (op == "panel") st.rightW = action.value("width", st.rightW);
    else if (op == "inspector-panel") st.inspectorWidthBase = action.value("width", st.inspectorWidthBase * g_uiScale) / g_uiScale;
    else if (op == "list-panel") st.leftW = action.value("width", st.leftW);
    else if (op == "list-scroll") {
        st.resultsScrollY = action.value("results", st.resultsScrollY);
        st.dynamicScrollY = action.value("dynamic", st.dynamicScrollY);
        st.restoreResultsScroll = st.restoreDynamicScroll = true;
    }
    else if (op == "viewport-size") {
        RECT windowRect{}, clientRect{};
        GetWindowRect(g_hwnd, &windowRect); GetClientRect(g_hwnd, &clientRect);
        const int width = std::max(320, action.value("width", 1280));
        const int height = std::max(240, action.value("height", 720));
        SetWindowPos(g_hwnd, nullptr, 0, 0,
            width + windowRect.right - windowRect.left - clientRect.right,
            height + windowRect.bottom - windowRect.top - clientRect.bottom,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    else if (op == "window-size") ImGui::SetWindowSize(action.value("name", "").c_str(),
        ImVec2(action.value("width", 0.0f), action.value("height", 0.0f)));
    else if (op == "wait") Sleep(std::min(action.value("ms", 0u), 5000u));
    else if (op == "tree-checkpoint") {
        ensurePreviewPixels(st);
        details["tree"] = nodeTreeTestState(st);
        details["document"] = st.editDocument->doc.arr;
        details["dirty"] = st.editDocument->dirty();
        details["revision"] = st.editDocument->revision;
        details["renderedRevision"] = st.renderedRevision;
        details["textInputActive"] = ImGui::GetActiveID() != 0 && ImGui::GetActiveID() == GImGui->InputTextState.ID;
        details["imageHash"] = pr::sha256Hex(std::string(reinterpret_cast<const char*>(st.lastImage.pixels.data()), st.lastImage.pixels.size()));
    }
    else if (op == "preview-save") {
        if (!ensurePreviewPixels(st)) error="preview readback failed";
        else pr::writePngRgba(action.value("path",""),st.lastImage,error);
    }
    else if (op == "preview-checkpoint") {
        ensurePreviewPixels(st);
        details["renderer"]=st.gpuFrame?"gpu":"cpu";
        details["gpuFallback"]=st.gpuFallbackReason;
        details["gpuCacheBytes"]=st.gpuPreview?st.gpuPreview->cacheBytes():0;
        details["imageHash"] = pr::sha256Hex(std::string(
            reinterpret_cast<const char*>(st.lastImage.pixels.data()),st.lastImage.pixels.size()));
        details["time"] = st.sfxNodeTimes[st.sfxSelectedId];
        details["animationTime"] = st.animationNode >= 0 ? st.animationNodeTimes[st.animationNode] : 0.0f;
        details["animationPlaying"] = st.animationPlaying;
        details["animationRef"] = st.animationRef;
        details["animationClipCount"] = st.animationClips.size();
        details["animationRows"] = ordered_json::array();
        for (const auto& clip : st.animationClips)
            details["animationRows"].push_back({{"ref", clip.ref}, {"name", clip.name},
                {"available", clip.available}, {"error", clip.error}});
        details["hasFrame"] = !st.sfxFrame.empty();
    }
    else if (op == "scroll") st.inspectorScrollRequest = action.value("y", 0.0f);
    else if (op == "tree-scroll") {
        st.treeScrollX = action.value("x", 0.0f); st.treeScrollY = action.value("y", 0.0f);
        st.restoreTreeScroll = true;
    }
    else if (op == "view") {
        st.zoom = action.value("zoom", st.zoom);
        st.pan.x = action.value("x", st.pan.x); st.pan.y = action.value("y", st.pan.y);
    } else if (op == "save") { if (!saveEditedPrefab(st)) error = st.inspectorUi.error; }
    else if (op == "save-ccreator") saveAndGenerateCcreator(st);
    else if (op == "wait-ccreator") {
        auto& job = ccreatorExportState();
        if (job.pending.valid() && job.pending.wait_for(std::chrono::seconds(10)) != std::future_status::ready) error = "ccreator test wait timed out";
        else pollWorkspaceTasks();
    }
    else if (op == "export") {
        pr::SliceExportOptions options;
        options.prefabPath = documentContextPath(st); options.document = st.editDocument->snapshot();
        options.outputDir = action.value("path", ""); options.textRasterBackend = "freetype";
        details["result"] = pr::exportPrefabSlices(options);
        if (!details["result"].value("ok", false)) error = details["result"].value("error", "export failed");
    }
    else if (op == "search") {
        std::snprintf(st.searchBuf, sizeof(st.searchBuf), "%s", action.value("query", "").c_str()); runSearch(st);
    } else if (op == "text") ImGui::GetIO().AddInputCharactersUTF8(action.value("value", "").c_str());
    else if (op == "key") {
        const auto key = action.value("key", "enter"); const bool down = action.value("down", true);
        if (key == "ctrl+a") { ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, down); ImGui::GetIO().AddKeyEvent(ImGuiKey_A, down); }
        else if (key == "ctrl") ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, down);
        else if (key == "alt") ImGui::GetIO().AddKeyEvent(ImGuiMod_Alt, down);
        else if (key == "c") ImGui::GetIO().AddKeyEvent(ImGuiKey_C, down);
        else if (key == "v") ImGui::GetIO().AddKeyEvent(ImGuiKey_V, down);
        else if (key == "ctrl+n" || key == "ctrl+s" || key == "ctrl+alt+s" || key == "ctrl+c" || key == "ctrl+x" || key == "ctrl+v" || key == "ctrl+d" || key == "ctrl+z" || key == "ctrl+y" || key == "ctrl+up" || key == "ctrl+down") injectShotKey(key, down);
        else {
            static const std::map<std::string, ImGuiKey> keys = {{"escape", ImGuiKey_Escape}, {"enter", ImGuiKey_Enter},
                {"keypad-enter", ImGuiKey_KeypadEnter},
                {"up", ImGuiKey_UpArrow}, {"down", ImGuiKey_DownArrow}, {"left", ImGuiKey_LeftArrow}, {"right", ImGuiKey_RightArrow},
                {"backspace", ImGuiKey_Backspace}, {"tab", ImGuiKey_Tab}, {"t", ImGuiKey_T}, {"w", ImGuiKey_W},
                {"h", ImGuiKey_H}, {"z", ImGuiKey_Z}, {"y", ImGuiKey_Y}, {"f2", ImGuiKey_F2},
                {"del", ImGuiKey_Delete}, {"shift", ImGuiMod_Shift}};
            const auto it = keys.find(key);
            if (it == keys.end()) error = "unknown test key: " + key;
            else ImGui::GetIO().AddKeyEvent(it->second, down);
        }
    } else if (op == "wheel") {
        ImGui::GetIO().AddMouseWheelEvent(action.value("horizontal", 0.0f), action.value("ticks", 0.0f));
    } else if (op == "input-trickle") {
        ImGui::GetIO().ConfigInputTrickleEventQueue = action.value("enabled", true);
    } else if (op == "pointer") {
        ImGui::GetIO().AddMousePosEvent(action.at("x").get<float>(), action.at("y").get<float>());
        if (action.contains("down")) ImGui::GetIO().AddMouseButtonEvent(action.value("button", 0), action.at("down").get<bool>());
    } else if (op == "focus-event") {
        ImGui::GetIO().AddFocusEvent(action.at("focused").get<bool>());
    } else if (op == "move-checkpoint") {
        details["document"] = st.editDocument->doc.arr;
        details["dirty"] = st.editDocument->dirty();
        details["active"] = bool(st.moveDrag);
        details["anchor"] = {st.moveAnchor.x, st.moveAnchor.y};
    } else if (op == "click" || op == "release" || op == "hover") {
        const auto target = action.value("target", "");
        ImVec4 rect{}; bool found = false;
        const auto a = st.testControls.find(target), b = st.inspectorUi.controlRects.find(target);
        if (a != st.testControls.end()) { rect = a->second; found = true; }
        else if (b != st.inspectorUi.controlRects.end()) { rect = b->second; found = true; }
        if (found) {
            ImGui::GetIO().AddMousePosEvent(rect.x + (rect.z - rect.x) * action.value("x", 0.5f),
                                          rect.y + (rect.w - rect.y) * action.value("y", 0.5f));
            if (op != "hover") ImGui::GetIO().AddMouseButtonEvent(action.value("button", 0), op == "click");
        } else error = "test control not found: " + target;
    } else error = "unknown test operation";
    details["op"] = op; details["error"] = error;
    st.testEvents.push_back(std::move(details));
    if (g_session) g_session->events.push_back(st.testEvents.back());
}

void writeInspectorTestReport(const AppState& fallback, const std::string& path, bool running) {
    // 非 const：测距报告会按需探测视觉边界（见 lookupVisualBounds）。
    AppState& st = activeWorkspace(const_cast<AppState&>(fallback));
    if (path.empty()) return;
    ordered_json controls = ordered_json::object();
    auto add = [&](const std::map<std::string, ImVec4>& rects) {
        for (const auto& kv : rects) controls[kv.first] = {kv.second.x, kv.second.y, kv.second.z, kv.second.w};
    };
    add(st.testControls); if (st.showInspector && !st.nodePanelCollapsed) add(st.inspectorUi.controlRects);
    ensurePreviewPixels(st);
    const auto hash = pr::sha256Hex(std::string(reinterpret_cast<const char*>(st.lastImage.pixels.data()), st.lastImage.pixels.size()));
    ordered_json report = {{"document", st.editDocument->doc.arr}, {"dirty", st.editDocument->dirty()},
        {"canUndo", st.editDocument->canUndo()}, {"canRedo", st.editDocument->canRedo()}, {"drafts", st.inspectorUi.hasDrafts()},
        {"inspector", st.showInspector}, {"inspectorDocked", st.inspectorDocked}, {"selected", st.selectedNodeId}, {"current", st.currentAbs},
        {"error", st.inspectorUi.error}, {"events", st.testEvents}, {"controls", controls}, {"running", running},
        {"ccreator", {{"busy", ccreatorExportBusy()}, {"starts", ccreatorExportState().starts}, {"result", ccreatorExportState().lastResult}}},
        {"atlas", atlas::testState()},
        {"status", st.status}, {"log", st.log}, {"unsavedPopup", st.unsavedPopup}, {"zoom", st.zoom}, {"pan", {st.pan.x, st.pan.y}},
        {"renderer",st.gpuFrame?"gpu":"cpu"},{"gpuFallback",st.gpuFallbackReason},
        {"gpuCacheBytes",st.gpuPreview?st.gpuPreview->cacheBytes():0},
        {"imageHash", hash}, {"imageSize", {st.imgW, st.imgH}},
        {"previewHoverDoc", {st.lastHoverDocX, st.lastHoverDocY}},
        {"previewHoverName", st.lastHoverName}, {"previewState", buildPreviewStateJson(st)},
        {"measurement", buildMeasurementReport(st)},
        {"treeScroll", {st.treeScrollX, st.treeScrollY}}, {"skeleton", st.skeleton},
        {"nodePanelCollapsed", st.nodePanelCollapsed}, {"nodePanelWidth", st.rightW},
        {"inspectorPanelWidth", st.inspectorLayoutW}, {"inspectorWidth", st.inspectorWidthBase * g_uiScale},
        {"listPanelCollapsed", st.listPanelCollapsed}, {"listPanelWidth", st.leftW},
        {"logVisible", st.logVisible}, {"logPanelHeight", st.logLayoutH},
        {"listView", st.directoryView ? "directory" : "flat"},
        {"expandedDirectories", st.expandedDirectories},
        {"directoryRevealPending", st.directoryRevealFrames > 0},
        {"directorySelection", st.selDirectory},
        {"listScroll", {st.resultsScrollY, st.dynamicScrollY}}, {"listSelection", st.selResult},
        {"dynamicSelection", st.selDyn},
        {"listScrollPending", st.scrollResults}, {"listTopPending", st.scrollResultsToTop},
        {"listEnsureVisiblePending", st.ensureResultVisibleFrames},
        {"canvasSize", {st.lastCanvasSize.x, st.lastCanvasSize.y}}, {"inspectorScroll", st.inspectorScrollY},
        {"drafts", st.inspectorUi.hasDrafts()}, {"focusPanel", st.focusPanel},
        {"showRuler", st.showRuler}, {"guidesVisible", st.guides->visible},
        {"showSpacing", st.showSpacing},
        {"moveGizmo", {{"enabled", st.moveToolEnabled}, {"visible", st.moveVisible},
            {"active", bool(st.moveDrag)}, {"hover", st.moveHover}, {"error", st.moveError},
            {"anchor", {st.moveAnchor.x, st.moveAnchor.y}},
            {"placement", {st.movePlacement.x, st.movePlacement.y}}}},
        {"horizontalGuides", st.guides->horizontal}, {"verticalGuides", st.guides->vertical},
        {"guideDragAxis", st.guideDragAxis}, {"guideDragPosition", st.guideDragPosition},
        {"guideHoverAxis", st.guideHoverAxis}, {"guideHoverIndex", st.guideHoverIndex},
        {"treeRevealPending", st.expandTreePending}, {"treeScrollPending", false}};
    report["inspectorLanguage"] = inspector::inspectorLanguageCode(g_session->inspectorLanguage);
    report["nodeTree"] = nodeTreeTestState(st);
    ordered_json temporaryReferences = ordered_json::array();
    for (const auto& kv : st.references.nodes) {
        const auto& node = kv.second;
        temporaryReferences.push_back({{"id", node.id}, {"parent", node.parentId}, {"path", node.path},
            {"x", node.x}, {"y", node.y}, {"width", node.width}, {"height", node.height},
            {"opacity", node.opacity}, {"visible", node.visible}, {"parentToken", node.parentToken}});
    }
    report["temporaryReferences"] = std::move(temporaryReferences);
    report["ai"] = aiTestReport();
    report["propertyLabels"] = st.showInspector && !st.nodePanelCollapsed
        ? ordered_json(st.inspectorUi.propertyLabels) : ordered_json::object();
    const auto preview = st.inspectorUi.previewInfo();
    report["pickerPreview"] = {{"active", preview.active}, {"loading", preview.loading},
        {"label", preview.label}, {"error", preview.error}, {"width", preview.width},
        {"height", preview.height}, {"serial", preview.serial}, {"fontPreview", preview.fontPreview},
        {"font", {{"type", preview.font.type}, {"family", preview.font.family}, {"text", preview.font.text},
            {"missing", preview.font.missing}, {"nativeSize", preview.font.nativeSize},
            {"glyphCount", preview.font.glyphCount}, {"hasGlyphs", preview.font.hasGlyphs}}}};
    report["referenceLog"] = st.inspectorUi.referenceLog();
    // SFX 预览状态（供自动化断言：选中/播放/时间/时长）
    {
        float sfxT = 0.0f;
        const auto it = st.sfxNodeTimes.find(st.sfxSelectedId);
        if (it != st.sfxNodeTimes.end()) sfxT = it->second;
        report["sfx"] = {{"selectedId", st.sfxSelectedId}, {"playing", st.sfxPlaying},
                         {"time", sfxT}, {"duration", st.sfxDuration}, {"loop", st.sfxLoop},
                         {"enabled", st.sfxEnabled}, {"root", st.sfxRoot},
                         {"requested", st.sfxRequested}, {"backend", "client"},
                         {"engineReady", st.sfxService && st.sfxService->engineReady()}, {"prepared", st.sfxPrepared},
                         {"generation", st.sfxGeneration}, {"requestMs", st.sfxLastRequestMs},
                         {"state", st.sfxService ? pr::sfxPreviewStateName(st.sfxService->state()) : "idle"},
                         {"launches", st.sfxService ? st.sfxService->launches() : 0},
                         {"error", st.sfxBackendError}, {"hasFrame", !st.sfxFrame.empty()}};
    }
    report["picker"] = st.inspectorUi.pickerState();
    report["componentClipboard"] = st.inspectorUi.componentClipboardState();
    if (g_session) {
        const auto error = g_session->nodeClipboard.refresh();
        auto entries = ordered_json::array();
        for (const auto& entry : g_session->nodeClipboard.entries()) entries.push_back({{"id", entry.entryId},
            {"name", entry.nodeName}, {"source", entry.sourcePath}, {"node", entry.sourceNode},
            {"path", entry.sourceNodePath}, {"time", entry.copiedAt}, {"selected", st.nodePasteSelection.count(entry.entryId) != 0}});
        ordered_json batchNames = ordered_json::array();
        for (const auto& node : g_session->nodeClipboard.latestBatch()) batchNames.push_back(node.nodeName);
        report["nodeClipboard"] = {{"latestBatch", batchNames}, {"entries", entries}, {"error", error}, {"message", st.nodePasteError},
            {"latest", g_session->nodeClipboard.latest() ? g_session->nodeClipboard.latest()->nodeName : ""},
            {"parent", st.nodePasteParent}};
    }
    const char* clipboardText = ImGui::GetClipboardText();
    report["clipboard"] = clipboardText == nullptr ? "" : clipboardText;
    if (g_session) {
        report["sfxTimings"] = g_session->sfxTimings;
        report["firstFrameMs"] = g_session->firstFrameMs;
        report["sfxEngines"] = ordered_json::array();
        for (const auto& pair : g_session->sfxEngines)
            report["sfxEngines"].push_back({{"root",pair.first},{"launches",pair.second.service->launches()},
                {"ready",pair.second.service->engineReady()}, {"state",pr::sfxPreviewStateName(pair.second.service->state())}});
    }
    ImVec4 referenceRect;
    report["sfxReferenceRect"] = selectedSfxReferenceRect(st, referenceRect)
        ? ordered_json::array({referenceRect.x, referenceRect.y, referenceRect.z, referenceRect.w}) : ordered_json();
    report["pssPicker"] = ordered_json::parse(st.inspectorUi.pssPicker().state().dump());
    report["workspaces"] = workspaceTestReport();
    report["recentModified"] = recentModifiedJson();
    if (g_session) { report["activeWorkspace"] = g_session->activeId; report["events"] = g_session->events; }
    std::string err;
    if (!writeFileBin(u8path(path), report.dump(2), err)) std::fprintf(stderr, "report: %s\n", err.c_str());
}

#include "workspace_session.inl"

// ---------------- Win32 窗口过程 ----------------
LRESULT WINAPI wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_DROPFILES) {
        receiveReferenceDrop(hwnd, reinterpret_cast<HDROP>(wParam));
        return 0;
    }
    aiHandleImeMessage(msg, wParam);
    if (g_nodeDragCursor.handleMessage(msg, lParam)) return TRUE;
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
        case WM_DPICHANGED: {
            // 窗口被拖到不同 DPI 的显示器：按系统建议矩形调整窗口，并重算界面缩放
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested != nullptr) {
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left, suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            if (ImGui::GetCurrentContext() != nullptr) {
                setUiScaleBase(queryDpiScale(hwnd));   // 换屏改的是基准，用户的微调倍数保留
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        case WM_CLOSE:
            g_closeRequested = true;
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

// Windows 下 main(int,char**) 的 argv 由 CRT 按 ANSI 代码页（CP936）转换而来，
// 含中文的参数会乱码（Python 工具没这个问题，因为 Python3 用的是宽命令行）。
// 这里直接用 GetCommandLineW + CommandLineToArgvW 取 UTF-16 再转 UTF-8，
// 使 --open/--prefab-root/--search 等都能安全携带中文（含空格/引号的转义也由系统处理）。
std::vector<std::string> wideArgsUtf8() {
    std::vector<std::string> args;
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv == nullptr) return args;
    for (int i = 0; i < wargc; i++) {
        const int len =
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s(len > 1 ? static_cast<size_t>(len - 1) : 0, '\0');
        if (len > 1) {
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), len, nullptr, nullptr);
        }
        args.push_back(std::move(s));
    }
    LocalFree(wargv);
    return args;
}

// 共享库中的发布目录只用于存放和分发工具，不允许直接从那里启动 GUI。
// 使用宽路径读取当前模块，避免中文路径经过本地代码页后匹配失败。
bool rejectSharedLibraryLaunch() {
    std::vector<wchar_t> buffer(512);
    std::wstring modulePath;
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                                 static_cast<DWORD>(buffer.size()));
        if (length == 0) return false;
        // Windows 在缓冲区不足时返回截断长度；扩大缓冲区后重试。
        if (length < buffer.size() - 1 || buffer.size() >= 32768) {
            modulePath.assign(buffer.data(), length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }

    for (wchar_t& ch : modulePath) {
        if (ch == L'/') ch = L'\\';
    }
    const std::wstring marker = L"剑网3ui共享库\\共享软件\\";
    const size_t markerLength = marker.size();
    if (modulePath.size() < markerLength) return false;
    for (size_t offset = 0; offset + markerLength <= modulePath.size(); ++offset) {
        if (CompareStringOrdinal(modulePath.data() + offset,
                                 static_cast<int>(markerLength), marker.data(),
                                 static_cast<int>(markerLength), TRUE) == CSTR_EQUAL) {
            MessageBoxW(nullptr, L"请勿在共享库中直接运行", L"提示",
                        MB_OK | MB_ICONWARNING);
            return true;
        }
    }
    return false;
}

// SFX 播放时钟：对当前选中特效按约 12fps 推进；loop=true 时回绕到 0。
// fixedStep=true 用于 --shot 的定步长脚本帧。
void tickSfxPlayback(AppState& startup, bool fixedStep) {
    AppState& st = activeWorkspace(startup);
    static std::chrono::steady_clock::time_point g_sfxLastTick = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    // Dispatch once per GUI tick; shared engines are not owned by a selected node or tab.
    if (g_session && g_session->sfxBackgroundStarted) {
        for (auto& pair : g_session->sfxEngines) {
            auto& entry = pair.second;
            if (entry.service->engineReady()) g_session->lastSfxRoot = pair.first;
            pr::SfxFrameResult result;
            if (!entry.service->poll(result)) continue;
            auto timing = ordered_json::parse(result.timings.dump());
            timing["operation"] = result.request.operation; timing["elapsedMs"] = result.elapsedMs;
            timing["workspace"] = result.request.workspace; timing["generation"] = result.request.generation; timing["target"] = result.request.target;
            g_session->sfxTimings.push_back(timing);
            if (g_session->sfxTimings.size() > 128) g_session->sfxTimings.erase(g_session->sfxTimings.begin());
            if (result.request.operation == "warmup") {
                entry.error = result.error; entry.warmupMs = result.elapsedMs;
            }
            for (auto& owner : g_session->workspaces) {
                auto& target = *owner;
                if(result.request.target != 0) {
                    target.inspectorUi.pssPicker().receive(result,entry.service);
                    continue;
                }
                if (result.request.workspace != target.workspaceId || result.request.generation != target.sfxGeneration ||
                    result.request.node != target.sfxSelectedId || target.sfxService != entry.service) continue;
                if (result.request.operation == "cancel") continue;
                target.sfxLastRequestMs = result.elapsedMs;
                target.sfxBackendError = result.error;
                target.sfxBackendWarnings = std::move(result.warnings);
                target.sfxReferenceBounds = result.referenceBounds;
                target.sfxBoundsNode = result.request.node;
                target.sfxBoundsDocument = target.currentAbs;
                target.sfxBoundsRoot = result.request.clientRoot;
                target.sfxBoundsPath = result.request.pssPath;
                target.sfxPrepared = result.error.empty();
                if (result.request.operation == "render" && target.sfxRequested) target.sfxFrame = std::move(result.image);
                if (std::isfinite(result.duration) && result.duration > 0.0) target.sfxDuration = float(result.duration);
                if (!result.error.empty()) target.sfxPlaying = false;
                target.previewInvalidated = true;
            }
        }
        // Only the active tab may enqueue speculative preparation.
        auto& selected = activeWorkspace(st);
        if (selected.sfxPreparePending && !selected.sfxRequested && selected.sfxService && GetTickCount64() >= selected.sfxPrepareAt) {
            selected.sfxPreparePending = false;
            if (selected.sfxService->state() != pr::SfxPreviewState::failed) {
                auto request = selected.sfxCandidate; request.operation = "prepare";
                selected.sfxService->request(request);
            }
        }
    }
    st.inspectorUi.pssPicker().tick();
    const bool playing = !st.inspectorUi.pssPicker().isOpen() && st.sfxPlaying && st.sfxSelectedId >= 0 && st.editDocument->hasDocument()
        && st.sfxEnabled && !st.sfxRoot.empty();
    const bool awaitingFirstFrame = st.sfxService && st.sfxFrame.empty() && st.sfxBackendError.empty();
    if (playing && !awaitingFirstFrame) {
        constexpr float kSfxFrame = 1.0f / 12.0f;
        bool advance = false;
        if (fixedStep) {
            advance = true;
        } else {
            st.sfxPlayAccum += std::chrono::duration<float>(now - g_sfxLastTick).count();
            if (st.sfxPlayAccum >= kSfxFrame) {
                st.sfxPlayAccum = 0.0f;
                advance = true;
            }
        }
        if (advance) {
            float& t = st.sfxNodeTimes[st.sfxSelectedId];
            t += kSfxFrame;
            if (t >= st.sfxDuration) {
                if (st.sfxLoop && st.sfxDuration > 0.0f) {
                    t = std::fmod(t, st.sfxDuration);
                } else {
                    t = st.sfxDuration;
                    st.sfxPlaying = false;   // 播完停住
                }
            }
            st.previewInvalidated = true;
        }
    }
    g_sfxLastTick = now;
}

// AnimationClip 播放时钟：时间推进后只让当前工作区重新采样并重绘，源 Prefab
// 文档保持不变。固定步长用于 --shot，真实时间用于交互式 GUI。
void tickAnimationPlayback(AppState& startup, bool fixedStep) {
    AppState& st = activeWorkspace(startup);
    auto& lastTick = st.animationLastTick;
    const auto now = std::chrono::steady_clock::now();
    // Keep the clock anchored while stopped. Otherwise a later replay would
    // consume the whole idle interval as one giant frame and finish at once.
    if (!st.animationPlaying || !st.animationEnabled || st.animationNode < 0 ||
        st.animationInfo.duration <= 0.0) {
        lastTick = now;
        return;
    }
    const float step = fixedStep ? static_cast<float>(1.0 / std::max(1.0, st.animationInfo.sample))
                                 : std::chrono::duration<float>(now - lastTick).count();
    if (step <= 0.0f) { lastTick = now; return; }
    float& time = st.animationNodeTimes[st.animationNode];
    time += step;
    const float duration = static_cast<float>(st.animationInfo.duration);
    const float playbackDuration = duration / static_cast<float>(std::max(0.0001, st.animationInfo.speed));
    if (playbackDuration > 0.0f && time >= playbackDuration) {
        time = playbackDuration;
        st.animationPlaying = false;
    }
    st.previewInvalidated = true;
    lastTick = now;
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    if (rejectSharedLibraryLaunch()) return 0;
    const std::vector<std::string> args = wideArgsUtf8();
    if (args.size() >= 2 && args[1] == "--ai-mcp-stdio") {
        std::string pipe, token;
        for (size_t i = 2; i + 1 < args.size(); ++i) {
            if (args[i] == "--ai-pipe") pipe = args[++i];
            else if (args[i] == "--ai-token") token = args[++i];
        }
        return prefab_ai::runMcpStdio(pipe, token);
    }
    if (args.size() == 3 && args[1] == "--sfx-worker") return pr::runSfxPreviewWorker(args[2]);
    const ULONGLONG guiStartedAt = GetTickCount64();
    const int argCount = static_cast<int>(args.size());
    std::string selftestPrefab;
    std::string selftestOut;
    std::string rootOverride;
    std::string autoOpen;
    std::string shotPath;
    std::string shotSearch;
    std::string indexOverride;
    std::vector<int> preHidden;
    bool findSimilar = false;
    bool devExportSlices = false;
    bool devLua = false;
    bool devBackground = false;
    bool devNoSprites = false;
    bool devNoText = false;
    bool devSfx = false;
    bool devSfxAutoPlay = false;    // --sfx-play：选中特效节点后自动起播（自动化验证用）
    std::string animationBenchmark;
    bool devAnimationAutoPlay = false; // --animation-play：选中节点后自动播放第一个有效 Clip
    std::string devSfxRoot;
    double devSfxTime = 0.0;
    bool devNoDynamicOverlay = false;
    bool devWireframe = false;
    bool devNames = false;
    bool devNoAutoIndex = false;   // --no-auto-index：关闭启动时的后台索引重建
    std::string devPreviewState;
    std::string spawnProbePath;
    std::string probeDumpPath;
    std::string devMouseKind;       // --hover / --click / --rclick 的动作种类
    std::string devMouse;           // 屏幕点列表，形如 "1000,700;2100,700"（';' 串多个点）
    int devWheelTicks = 0;          // --shift-wheel：先按住 Shift 滚这么多帧（横向滚动）再点击
    int devCtrlWheelTicks = 0;      // --ctrl-wheel：先按住 Ctrl 滚这么多帧（画布缩放）再悬停/点击
    std::string hoverBatch;         // --hover-batch：一批屏幕点，逐点核对默认悬停项
    std::string devMouseMove;       // --hover-move：最后一帧把鼠标移开（核对悬停态被清掉）
    int devLaunchDyn = -1;
    float uiScaleOverride = 0.0f;   // >0 时强制界面缩放（0 = 按显示器 DPI 自动）
    std::string devDumpRgba;
    std::string devKey;
    int devInspectNode = -1;
    std::string devEditScript, devEditReport;
    int devFocus = -1;
    std::string statePathOverride;
    std::string nodeClipboardPathOverride;
    bool devNoState = false;
    bool devPrintState = false;
    bool devSaveStateNow = false;
    bool devStressThreads = false;
    std::string devStructKw;
    std::string devFuncKw;
    int devExportNodeIdx = -1;
    int devCopyNodeIdx = -1;
    int shotFrames = 3;
    for (int i = 1; i < argCount; i++) {
        const std::string a = args[i];
        if (a == "--selftest" && i + 1 < argc) selftestPrefab = args[++i];
        else if (a == "--selftest-out" && i + 1 < argc) selftestOut = args[++i];
        else if (a == "--print-state") devPrintState = true;
        else if (a == "--inspect-node" && i + 1 < argCount) devInspectNode = std::atoi(args[++i].c_str());
        else if (a == "--edit-script" && i + 1 < argCount) devEditScript = args[++i];
        else if (a == "--edit-report" && i + 1 < argCount) devEditReport = args[++i];
        else if (a == "--node-clipboard-file" && i + 1 < argCount) nodeClipboardPathOverride = args[++i];
        else if (a == "--save-state-now") devSaveStateNow = true;
        else if (a == "--stress-threads") devStressThreads = true;
        else if (a == "--prefab-root" && i + 1 < argc) rootOverride = args[++i];
        else if (a == "--index" && i + 1 < argc) indexOverride = args[++i];
        else if (a == "--search" && i + 1 < argc) shotSearch = args[++i];
        else if (a == "--find-similar") findSimilar = true;
        else if (a == "--export-slices") devExportSlices = true;
        else if (a == "--lua") devLua = true;
        else if (a == "--background") devBackground = true;
        else if (a == "--no-sprites") devNoSprites = true;
        else if (a == "--no-text") devNoText = true;
        else if (a == "--sfx") devSfx = true;
        else if (a == "--sfx-root" && i + 1 < argc) devSfxRoot = args[++i];
        else if (a == "--sfx-time" && i + 1 < argc) devSfxTime = std::atof(args[++i].c_str());
        else if (a == "--sfx-play") devSfxAutoPlay = true;
        else if (a == "--preview-renderer") {
            if (i+1>=argCount || (args[i+1]!="gpu" && args[i+1]!="cpu")) {
                std::fprintf(stderr,"--preview-renderer requires gpu or cpu\n");return 2;
            }
            g_gpuPreviewEnabled=args[++i]=="gpu";
        }
        else if (a == "--animation-play") devAnimationAutoPlay = true;
        else if (a == "--animation-benchmark" && i+1<argCount) { animationBenchmark=args[++i];devAnimationAutoPlay=true; }
        else if (a == "--sfx-backend") {
            if (i + 1 >= argCount || args[++i] != "client") {
                std::fprintf(stderr, "Only the client engine SFX backend is supported.\n");
                return 2;
            }
        }
        else if (a == "--no-dynamic-overlay") devNoDynamicOverlay = true;
        else if (a == "--wireframe") devWireframe = true;
        else if (a == "--names") devNames = true;
        else if (a == "--preview-state" && i + 1 < argCount) devPreviewState = args[++i];
        else if (a == "--spawn-probe" && i + 1 < argCount) spawnProbePath = args[++i];
        else if (a == "--probe-dump" && i + 1 < argCount) probeDumpPath = args[++i];
        else if (a == "--launch-dyn" && i + 1 < argCount) devLaunchDyn = std::atoi(args[++i].c_str());
        else if (a == "--ui-scale" && i + 1 < argCount) uiScaleOverride = static_cast<float>(std::atof(args[++i].c_str()));
        else if (a == "--hover" && i + 1 < argCount) { devMouseKind = "hover"; devMouse = args[++i]; }
        else if (a == "--click" && i + 1 < argCount) { devMouseKind = "click"; devMouse = args[++i]; }
        else if (a == "--rclick" && i + 1 < argCount) { devMouseKind = "rclick"; devMouse = args[++i]; }
        else if (a == "--hover-batch" && i + 1 < argCount) hoverBatch = args[++i];
        else if (a == "--hover-move" && i + 1 < argCount) devMouseMove = args[++i];
        else if (a == "--shift-wheel" && i + 1 < argCount) devWheelTicks = std::atoi(args[++i].c_str());
        else if (a == "--ctrl-wheel" && i + 1 < argCount) devCtrlWheelTicks = std::atoi(args[++i].c_str());

        else if (a == "--dump-rgba" && i + 1 < argc) devDumpRgba = args[++i];
        else if (a == "--key" && i + 1 < argc) devKey = args[++i];
        else if (a == "--focus" && i + 1 < argc) devFocus = std::atoi(args[++i].c_str());
        else if (a == "--state-file" && i + 1 < argc) statePathOverride = args[++i];
        else if (a == "--no-state") devNoState = true;
        else if (a == "--no-auto-index") devNoAutoIndex = true;
        else if (a == "--struct-kw" && i + 1 < argc) devStructKw = args[++i];
        else if (a == "--func-kw" && i + 1 < argc) devFuncKw = args[++i];
        else if (a == "--export-node" && i + 1 < argc) devExportNodeIdx = std::atoi(args[++i].c_str());
        else if (a == "--copy-node" && i + 1 < argc) devCopyNodeIdx = std::atoi(args[++i].c_str());
        else if (a == "--open" && i + 1 < argc) autoOpen = args[++i];
        else if (a == "--shot" && i + 1 < argc) shotPath = args[++i];
        else if (a == "--shot-frames" && i + 1 < argc) shotFrames = std::atoi(args[++i].c_str());
        else if (a == "--hide" && i + 1 < argc) preHidden.push_back(std::atoi(args[++i].c_str()));
    }

    // 含中文的取值支持 "@文件" 形式从 UTF-8 文件读入——Windows 下 argv 会按 ANSI 代码页
    // 解释，中文命令行参数会变成乱码（真实界面走 ImGui 组合框/输入框，不受影响）。
    auto fromAtFile = [](const std::string& raw) -> std::string {
        if (raw.empty() || raw[0] != '@') return raw;
        std::string text;
        std::string err;
        if (!readFileBin(u8path(raw.substr(1)), text, err)) {
            std::fprintf(stderr, "读取参数文件失败: %s\n", err.c_str());
            return std::string();
        }
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
            text.pop_back();
        }
        return text;
    };
    shotSearch = fromAtFile(shotSearch);
    devStructKw = fromAtFile(devStructKw);
    devFuncKw = fromAtFile(devFuncKw);

    // 自更新只属于交互式 GUI 启动；协议、worker、selftest 和截图模式在前面直接返回，
    // 这里再排除剩余的无界面测试入口，避免自动化运行被共享目录版本打断。
    if (!animationBenchmark.empty() && (shotPath.empty() || devInspectNode < 0)) {
        std::fprintf(stderr,"--animation-benchmark requires --shot and --inspect-node\n");
        return 2;
    }
    if (selftestPrefab.empty() && shotPath.empty() && restartForAvailableUpdate()) return 0;

    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW wc{sizeof(wc)};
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
    windowSizeForScale(1.0f, createW, createH);
    int createX = 0, createY = 0;
    centeredWindowPos(createW, createH, createX, createY);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Prefab预览",
                                WS_OVERLAPPEDWINDOW, createX, createY, createW, createH, nullptr,
                                nullptr, wc.hInstance, nullptr);
    if (hwnd == nullptr) return 1;
    // 按显示器 DPI 确定窗口尺寸（物理像素），否则 4K 屏上字会显得很小
    const float uiScale = (uiScaleOverride > 0.0f) ? uiScaleOverride : queryDpiScale(hwnd);
    g_hwnd = hwnd;
    DragAcceptFiles(hwnd, TRUE);
    int winW = 0, winH = 0;
    windowSizeForScale(uiScale, winW, winH);
    int winX = 0, winY = 0;
    centeredWindowPos(winW, winH, winX, winY);
    if (winW != createW || winH != createH || winX != createX || winY != createY) {
        SetWindowPos(hwnd, nullptr, winX, winY, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (!initD3D(hwnd)) return 1;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    applyUiScale(uiScale);   // 含 applyStyle()：基准尺寸 + DPI 缩放 + FontScaleMain
    g_uiScaleBase = uiScale;   // 记下基准，供 Ctrl+`+`/`-` 在其上做用户微调
    loadCjkFont();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    SessionState session;
    session.nodeClipboard.setPath(nodeClipboardPathOverride);
    g_session = &session;
    session.workspaces.push_back(std::make_unique<AppState>());
    AppState& st = *session.workspaces.front();
    session.startup = &st;
    // 面板宽度按缩放给出（与字体/控件同一视觉比例）
    st.leftW = 300.0f * g_uiScale;
    st.rightW = 300.0f * g_uiScale;
    bool runningDummy = true;
    if (!rootOverride.empty()) st.prefabRoot = rootOverride;
    st.indexPath = resolveIndexPath(indexOverride);
    const char* indexEnvironment = std::getenv("PREFAB_SEARCH_INDEX");
    st.indexExplicit = !indexOverride.empty() || (indexEnvironment && *indexEnvironment);
    if (st.indexExplicit) session.cliIndexPath = st.indexPath;
    st.autoIndex = !devNoAutoIndex && selftestPrefab.empty() && shotPath.empty();
    st.statePath = statePathOverride;
    // 预览状态（跨实例传递）作为基准，显式开关再覆盖
    if (!devPreviewState.empty()) {
        try {
            applyPreviewState(st, ordered_json::parse(devPreviewState));
        } catch (const std::exception& e) {
            std::fprintf(stderr, "解析 --preview-state 失败: %s\n", e.what());
        }
    }
    if (devLua) st.injectLua = true;
    if (devBackground) st.showBackground = true;
    if (devNoSprites) st.sprites = false;
    if (devNoText) st.noText = true;
    if (!devSfxRoot.empty()) {
        st.sfxRoot = fromAtFile(devSfxRoot);
        st.sfxRootOverride = true; session.explicitSfxRoot = st.sfxRoot;
    }
    if (devSfx) {
        st.sfxDevForceAll = true;             // 截图/脚本：渲染全部 SFX 节点
        st.sfxDevTime = static_cast<float>(devSfxTime);
    }
    if (devNoDynamicOverlay) st.dynamicOverlay = false;
    if (devWireframe) st.showWireframe = true;
    if (devNames) st.showNames = true;
    st.spawnProbe = spawnProbePath;
    st.hoverBatch = hoverBatch;
    st.disableState = devNoState;
    st.selStructure = devStructKw;
    st.selFunction = devFuncKw;
    for (int idx : preHidden) st.hiddenNodes.insert(idx);
    // 交互模式才恢复上次状态；显式给了 --state-file 时各模式都读（便于脚本化验证）
    const bool forceState = !statePathOverride.empty();
    if (!devNoState) {
        const bool restoreWorkspaceState = rootOverride.empty() &&
            (forceState || (selftestPrefab.empty() && shotPath.empty()));
        loadGuiState(st, !restoreWorkspaceState);
    }
    if (!autoOpen.empty() || !rootOverride.empty()) {
        session.restoreState = ordered_json(); st.restoreWorkspace = ordered_json(); st.pendingRestore.clear();
    }
    updateWindowTitle(st);

    // 测试用钩子：作为「被新开的子实例」时，把解析结果写文件后立即退出（不开界面）
    if (!probeDumpPath.empty()) {
        ordered_json probe = ordered_json::object();
        probe["auto_open"] = autoOpen;
        probe["prefab_root"] = st.prefabRoot;
        probe["disable_state"] = st.disableState;
        probe["state_path"] = st.statePath;
        probe["preview_state"] = buildPreviewStateJson(st);
        std::string werr;
        if (!writeFileBin(u8path(probeDumpPath), probe.dump(2), werr)) {
            std::fprintf(stderr, "写 probe-dump 失败: %s\n", werr.c_str());
            return 3;
        }
        std::printf("probe-dump ok auto_open=%s\n", autoOpen.c_str());
        std::fflush(stdout);
        for (auto& workspace : session.workspaces) releaseWorkspaceResources(*workspace);
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        cleanupRenderTarget();
        return 0;
    }

    if (!selftestPrefab.empty()) {
        // 无界面自检：进程内渲染 + 骨架树，打印结果后退出
        const std::string abs = selftestPrefab;
        // 状态持久化验证入口（默认不读状态，显式给 --state-file 时才读写）
        if (!statePathOverride.empty() && (devPrintState || devSaveStateNow)) loadGuiState(st);
        const bool ok = renderPrefab(st, abs);
        // collectSliceSkeleton 返回的就是根条目（对应 manifest 的 layers[0]）
        const int kids = static_cast<int>(pr::member(st.skeleton, "children").size());
        // 命中测试核对：文档中心 (800,450) 处的候选（无鼠标也能验证排序与包围盒）
        std::vector<int> cands;
        int preferred = -1;
        collectHitsAt(st, 800.0f, 450.0f, cands, preferred);
        std::printf("hits=%d centerCands=%d top=%s", static_cast<int>(st.hits.size()),
                    static_cast<int>(cands.size()),
                    preferred < 0 ? "(none)" : st.hits[preferred].name.c_str());
        // 字体实际像素高度（自检不跑帧，GetFontSize()/CalcTextSize 需要活动字体，只能从
        // 样式与图集推算：有效字号 = FontSizeBase × FontScaleMain）
        const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
        const float legacySize = (atlas != nullptr && !atlas->Fonts.empty()
                                  && atlas->Fonts[0] != nullptr)
                                     ? atlas->Fonts[0]->LegacySize : 0.0f;
        const ImGuiStyle& styleRef = ImGui::GetStyle();
        const float effFont = (styleRef.FontSizeBase > 0.0f ? styleRef.FontSizeBase : legacySize)
                              * styleRef.FontScaleMain;
        std::printf("selftest ok=%d inproc=%d render=%dx%d children=%d dynamic=%d"
                    " uiScale=%.2f fontBase=%.0f fontScaleMain=%.2f effFontPx=%.0f\n",
                    ok ? 1 : 0, st.hasImage ? 1 : 0, st.imgW, st.imgH, kids,
                    static_cast<int>(st.dynRows.size()), static_cast<double>(g_uiScale),
                    static_cast<double>(styleRef.FontSizeBase > 0.0f ? styleRef.FontSizeBase
                                                                     : legacySize),
                    static_cast<double>(styleRef.FontScaleMain), static_cast<double>(effFont));
        if (devWireframe || devNames || devLua) {
            // 叠加统计（不绘制）：与画布上真正画的是同一段判定逻辑
            OverlayStats overlayStats;
            drawOverlayNode(st.skeleton, 0, st, nullptr, ImVec2(0, 0), 1.0f, overlayStats);
            int dynLabels = 0;
            drawDynamicLabels(st, nullptr, ImVec2(0, 0), 1.0f, dynLabels);
            std::printf("overlay wire=%d names_flag=%d outline=%d names=%d fills=%d dynlabels=%d\n",
                        st.showWireframe ? 1 : 0, st.showNames ? 1 : 0, overlayStats.outline,
                        overlayStats.names, overlayStats.fills, dynLabels);
        }
        if (devPrintState) {
            std::printf("state prefab_root=%s last_prefab=%s index_path=%s\n",
                        st.prefabRoot.c_str(), st.pendingRestore.c_str(), st.indexPath.c_str());
        }
        if (devSaveStateNow) {
            saveGuiState(st);
            std::printf("state saved=%s last_prefab=%s\n", guiStatePath(st).c_str(),
                        st.currentAbs.c_str());
        }
        if (!st.dynGeom.empty()) {
            // 文档中心 (800,450) 处的动态控件命中（对应原版 _find_dynamic_widgets_at：晚者优先）
            std::vector<int> dc;
            for (int i = static_cast<int>(st.dynGeom.size()) - 1; i >= 0; i--) {
                const DynGeom& g = st.dynGeom[i];
                if (800.0f >= g.l && 800.0f <= g.r && 450.0f >= g.t && 450.0f <= g.b) dc.push_back(i);
            }
            std::printf("dynGeom=%d centerDyn=%s\n", static_cast<int>(st.dynGeom.size()),
                        dc.empty() ? "(none)"
                                   : st.dynRows[st.dynGeom[dc[0]].rowIndex].name.c_str());
            // 逐条输出换算后的矩形，供与 CLI `dynamic` 的 dynamic_widget_geometry 对拍
            for (const DynGeom& g : st.dynGeom) {
                std::printf("  dyn %s l=%.1f t=%.1f r=%.1f b=%.1f\n",
                            st.dynRows[g.rowIndex].name.c_str(), g.l, g.t, g.r, g.b);
            }
        }
        if (!devDumpRgba.empty() && st.hasImage) {
            ensurePreviewPixels(st);
            // 落原始 RGBA 供与 CLI `render --dump-rgba` 逐字节对拍
            const std::string raw(reinterpret_cast<const char*>(st.lastImage.pixels.data()),
                                  st.lastImage.pixels.size());
            std::string werr;
            if (writeFileBin(u8path(devDumpRgba), raw, werr)) {
                std::printf("dump-rgba wrote=%s bytes=%d\n", devDumpRgba.c_str(),
                            static_cast<int>(raw.size()));
            } else {
                std::printf("dump-rgba failed=%s\n", werr.c_str());
            }
        }
        if (!shotSearch.empty()) {
            // 进程内检索自检（与内核 CLI `search` 对拍用）
            std::snprintf(st.searchBuf, sizeof(st.searchBuf), "%s", shotSearch.c_str());
            runSearch(st);
            std::printf("search mode=%s count=%d query=%s rules=%s,%s\n", st.resultMode.c_str(),
                        static_cast<int>(st.results.size()), composeSearchQuery(st).c_str(),
                        st.selStructure.empty() ? "-" : st.selStructure.c_str(),
                        st.selFunction.empty() ? "-" : st.selFunction.c_str());
            for (int i = 0; i < static_cast<int>(st.results.size()) && i < 3; i++) {
                std::printf("  [%d] %s score=%s %s\n", i, st.results[i].name.c_str(),
                            st.results[i].scoreText.c_str(), st.results[i].relPath.c_str());
            }
        }
        if (findSimilar) {
            runFindSimilar(st);
            std::printf("similar count=%d mode=%s\n", static_cast<int>(st.results.size()),
                        st.resultMode.c_str());
            for (int i = 0; i < static_cast<int>(st.results.size()) && i < 3; i++) {
                std::printf("  [%d] %s score=%s %s\n", i, st.results[i].name.c_str(),
                            st.results[i].scoreText.c_str(), st.results[i].relPath.c_str());
            }
        }
        if (devExportNodeIdx >= 0) {
            std::vector<int> p{0};
            if (findPathByItemIndex(st.skeleton, p, devExportNodeIdx))
                exportNodePng(st, p, "raw");
            else
                logLine(st, "未找到 itemIndex=" + std::to_string(devExportNodeIdx));
        }
        if (devCopyNodeIdx >= 0) {
            std::vector<int> p{0};
            if (findPathByItemIndex(st.skeleton, p, devCopyNodeIdx))
                copyNodeToCocos(st, p);
            else
                logLine(st, "未找到 itemIndex=" + std::to_string(devCopyNodeIdx));
        }
        if (devExportSlices) {
            startSliceExport(st);
            for (int i = 0; i < 12000; i++) {   // 最多等约 120s
                pollSliceExport(st);
                if (!sliceExportState().running.load()) break;
                Sleep(10);
            }
        }
        if (devLaunchDyn >= 0) {
            // 测试用：走与右键菜单「打开」完全相同的代码路径（新开一个本工具实例）
            if (devLaunchDyn < static_cast<int>(st.dynRows.size())) {
                const DynamicRow row = st.dynRows[devLaunchDyn];
                try {
                    openDynamicWidgetNewInstance(st, row);
                    std::printf("launch-dyn ok name=%s target=%s\n", row.name.c_str(),
                                (row.path.empty() ? row.luaPath : row.path).c_str());
                } catch (const std::exception& e) {
                    std::printf("launch-dyn failed name=%s err=%s\n", row.name.c_str(), e.what());
                }
            } else {
                std::printf("launch-dyn failed: 无该下标 %d（共 %d 条）\n", devLaunchDyn,
                            static_cast<int>(st.dynRows.size()));
            }
            std::fflush(stdout);
        }
        if (devStressThreads) {
            // 并发冒烟：后台切图导出（会走 AssetIndex/字体等进程内缓存）与主线程连续渲染并行。
            // 加锁前该组合会在静态 map 上竞争；这里只做「跑得完且结果一致」的冒烟核对。
            startSliceExport(st);
            for (int i = 0; i < 3; i++) {
                renderPrefab(st, selftestPrefab);
                Sleep(5);
            }
            for (int i = 0; i < 12000; i++) {
                pollSliceExport(st);
                if (!sliceExportState().running.load()) break;
                Sleep(10);
            }
            renderPrefab(st, selftestPrefab);
            std::printf("stress ok=%d rendered=%dx%d slice_running=%d\n", st.hasImage ? 1 : 0,
                        st.imgW, st.imgH, sliceExportState().running.load() ? 1 : 0);
        }
        for (const std::string& l : st.log) std::printf("  %s\n", l.c_str());
        for (auto& workspace : session.workspaces) releaseWorkspaceResources(*workspace);
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        cleanupRenderTarget();
        return ok ? 0 : 1;
    }


    if (!shotPath.empty()) {
        // 自出帧：跑若干帧后把后备缓冲读回并写成 PNG（不依赖外部截屏）
        refreshList(st);
        // 探针：目录列表的前几行（含描述），供 headless 校验描述列是否取到
        if (shotSearch.empty() && st.resultMode == "directory") {
            std::printf("list mode=%s count=%d descKeyRoot=%s\n", st.resultMode.c_str(),
                        static_cast<int>(st.results.size()), st.descKeyRoot.c_str());
            for (int i = 0; i < static_cast<int>(st.results.size()) && i < 3; i++) {
                std::printf("  [%d] %s | %s\n", i, st.results[i].relPath.c_str(),
                            st.results[i].desc.c_str());
            }
        }
        if (!shotSearch.empty()) {
            std::snprintf(st.searchBuf, sizeof(st.searchBuf), "%s", shotSearch.c_str());
            runSearch(st);   // 收尾已含「回到顶部 + 选中第一条」
        } else if (!st.pendingRestore.empty()) {
            // 状态恢复：上次打开的 prefab（对应原版从 gui_state.json 读回路径并预览）
            renderPrefab(st, st.pendingRestore);
        } else if (!autoOpen.empty()) {
            renderPrefab(st, autoOpen);
            st.selResult = currentPrefabResult(st);
            // 出图用：自动选中文档中心的命中节点，便于展示高亮
            // （--hover/--click 注入鼠标时不预选，否则「悬停项==选中项」会按原版规则不画虚线框）
            std::vector<int> cands;
            int preferred = -1;
            collectHitsAt(st, 800.0f, 450.0f, cands, preferred);
            if (preferred >= 0 && devMouse.empty()) {
                selectHit(st, preferred);
            }
        }
        if (findSimilar && !st.currentAbs.empty()) {
            runFindSimilar(st);   // 收尾已含「回到顶部 + 选中第一条」
        }
        // 开发用：脚本化验证快捷键时，强制焦点面板并在最后几帧注入按键
        if (devFocus >= 0) st.focusPanel = devFocus;
        // 注入按键/鼠标时关掉输入的「滴漏」摊帧（`io.ConfigInputTrickleEventQueue`，默认开）：
        // 开启时同一帧队列里的第二个 MousePos 会被推迟到下一帧处理，于是后端每帧按真实光标
        // 补的那个位置（`ImGui_ImplWin32_UpdateMouseData`）会把注入点挤掉——
        // 出图与不注入时逐像素相同，`--hover/--click` 静默失效（且是否失效还取决于窗口有没有焦点）。
        if (!devMouse.empty() || !devMouseMove.empty() || !devKey.empty() ||
            devWheelTicks > 0 || devCtrlWheelTicks > 0) {
            ImGui::GetIO().ConfigInputTrickleEventQueue = false;
        }
        // --key 可用 ';' 串多个按键（如 "ctrl+plus;ctrl+plus;ctrl+0"）：排在最后几帧，
        // 每个按键占两帧（按下 / 抬起），因此能真实复现连按与复位；
        // 帧数不够时从第 0 帧起排，超出的按键会被丢掉（需要 --shot-frames ≥ 2×按键数）。
        std::vector<std::string> keySeq;
        for (size_t p = 0; p < devKey.size();) {
            const size_t sep = devKey.find(';', p);
            const std::string item =
                devKey.substr(p, sep == std::string::npos ? std::string::npos : sep - p);
            if (!item.empty()) keySeq.push_back(item);
            p = (sep == std::string::npos) ? devKey.size() + 1 : sep + 1;
        }
        const int keyActions = static_cast<int>(keySeq.size()) * 2;
        const int keyStart = std::max(0, shotFrames - keyActions);
        // --click/--rclick/--hover 同样支持 ';' 串多个点（如 "2077,759;1500,1100"）：每个点占两帧
        // （按下 / 抬起），依次排在最后几帧，用来复现「先选中、再点空白」这类多步鼠标操作。
        // 需要 --shot-frames ≥ 2×点数，否则从第 0 帧起排、超出的点会被丢掉（同 --key）。
        std::vector<std::string> mouseSeq;
        for (size_t p = 0; p < devMouse.size();) {
            const size_t sep = devMouse.find(';', p);
            const std::string item =
                devMouse.substr(p, sep == std::string::npos ? std::string::npos : sep - p);
            if (!item.empty()) mouseSeq.push_back(item);
            p = (sep == std::string::npos) ? devMouse.size() + 1 : sep + 1;
        }
        // 每个点补上动作种类：--click "a,b;c,d" 里只有第一个点带前缀，后续点沿用同一个 kind
        // （也允许逐点混用，如 "hover:a,b;click:c,d"）
        auto mouseSpec = [&](const std::string& point) {
            return point.find(':') == std::string::npos ? devMouseKind + ":" + point : point;
        };
        // --shift-wheel 的滚动帧数：留出最后两帧给点击，故上限是 shotFrames-3。
        // 未给 --hover/--click（没有鼠标目标点）时不做，滚轮不知道该落在哪个窗口上。
        const int wheelTicks =
            devMouse.empty() ? 0 : std::max(0, std::min(devWheelTicks, shotFrames - 3));
        // --ctrl-wheel 与 --shift-wheel 共用鼠标定位和收尾帧；两者不应同时使用。
        // 首帧先完成画布布局和自动适配，Ctrl 滚轮从下一帧开始生效，因此内部多留一帧。
        const int ctrlWheelTicks =
            devMouse.empty() ? 0 : std::max(0, std::min(devCtrlWheelTicks + 1, shotFrames - 3));
        ordered_json editActions = ordered_json::array();
        if (!devEditScript.empty()) {
            std::string bytes, err;
            if (!readFileBin(u8path(devEditScript), bytes, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 3; }
            editActions = ordered_json::parse(bytes, nullptr, false);
            if (!editActions.is_array()) { std::fprintf(stderr, "Invalid edit script\n"); return 3; }
            ImGui::GetIO().ConfigInputTrickleEventQueue = false;
        }
        if (devInspectNode >= 0) applyInspectorTestAction(st, ordered_json{{"op", "inspect"}, {"id", devInspectNode}});
        initializeWorkspaces(st);
        bool devSfxAutoPlayStarted = false;
        bool devAnimationAutoPlayStarted = false;
        ordered_json animationSamples=ordered_json::array();
        int animationBenchmarkPass=-1;
        auto benchmarkLastPresent=std::chrono::steady_clock::now();
        const double firstPreviewCpuMs=st.previewCpuMs;
        if (!animationBenchmark.empty()) {
            ShowWindow(hwnd,SW_SHOWNOACTIVATE);
            UpdateWindow(hwnd);
        }
    for (int frame = 0; frame < shotFrames; frame++) {
            if (!animationBenchmark.empty()) {
                MSG msg{};
                while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                    TranslateMessage(&msg); DispatchMessageW(&msg);
                    if (msg.message==WM_QUIT) runningDummy=false;
                }
                if (!runningDummy) break;
            }
            // SFX 预览：--sfx-play 在选中特效节点后的第一帧起播，随后按定步长推进（脚本可复现）
            if (devSfxAutoPlay && !devSfxAutoPlayStarted && st.sfxSelectedId >= 0) {
                st.sfxPlaying = true;
                st.sfxRequested = true;
                st.sfxNodeTimes[st.sfxSelectedId] = 0.0f;
                devSfxAutoPlayStarted = true;
            }
            tickSfxPlayback(st, /*fixedStep=*/true);
            if (!animationBenchmark.empty() && devAnimationAutoPlayStarted && !st.animationPlaying)
                devAnimationAutoPlayStarted=false;
            if (devAnimationAutoPlay && !devAnimationAutoPlayStarted && !st.animationClips.empty()) {
                for (const auto& clip : st.animationClips) {
                    if (clip.available) { playAnimationClip(st, clip.ref); break; }
                }
                devAnimationAutoPlayStarted = true;
                ++animationBenchmarkPass;
            }
            tickAnimationPlayback(st, /*fixedStep=*/animationBenchmark.empty());
            // 缩放快捷键改了窗口尺寸：在帧间处理（换后备缓冲不能在帧中途）
            if (g_pendingWindowFit) {
                g_pendingWindowFit = false;
                fitWindowToUiScale();
            }
            ImGui_ImplDX11_NewFrame();
            g_nodeDragCursor.newFrame();
            // 注入开发用输入（--key / --hover / --click）必须在 Win32 后端 NewFrame **之后**：
            // 该后端每帧会按真实光标补一个 MousePos 事件（`UpdateMouseData` 的 MouseTracked
            // 回落分支），先注入就会被它盖掉，脚本化验证会静默失效（图与不注入时逐像素相同）。
            const int k = frame - keyStart;
            if (k >= 0 && k < keyActions) injectShotKey(keySeq[k / 2], (k % 2) == 0);
            // --shift-wheel：前 wheelTicks 帧按住 Shift 每帧滚一格（横向滚动），
            // 下一帧松开 Shift，最后两帧再照常点一下——复现「按住 Shift 滚完、松手再点」的真实操作。
            // 滚轮要落在节点树上，故这些帧同时把位置（phase 0）也注入一遍。
            if (wheelTicks > 0) {
                if (frame < wheelTicks) {
                    injectShotShift(true);
                    injectShotMouse(mouseSpec(mouseSeq.front()), 0);   // 只给位置
                    injectShotWheel(-1.0f);         // 负 = 向右滚
                } else if (frame == wheelTicks) {
                    injectShotShift(false);
                    injectShotMouse(mouseSpec(mouseSeq.front()), 0);
                }
            }
            // --ctrl-wheel：前 ctrlWheelTicks 帧按住 Ctrl 每帧滚一格（画布缩放），
            // 下一帧松开 Ctrl，最后两帧再照常悬停/点击。
            if (ctrlWheelTicks > 0) {
                if (frame < ctrlWheelTicks) {
                    injectShotCtrl(true);
                    injectShotMouse(mouseSpec(mouseSeq.front()), 0);
                    injectShotWheel(1.0f);          // 正 = 向上滚，放大预览
                } else if (frame == ctrlWheelTicks) {
                    injectShotCtrl(false);
                    injectShotMouse(mouseSpec(mouseSeq.front()), 0);
                }
            }
            // --hover-move：倒数第二帧先悬停在画面内，最后一帧把鼠标移走，
            // 用来核对「鼠标离开预览图后悬停态被清掉」
            if (!devMouseMove.empty()) {
                if (frame == shotFrames - 2 && !mouseSeq.empty()) injectShotMouse(mouseSpec(mouseSeq.front()));
                if (frame == shotFrames - 1) injectShotMouse("hover:" + devMouseMove);
            } else if (!mouseSeq.empty()) {
                // 位置给对应两帧；左/右键的「按下」给前一帧、「抬起」给后一帧
                // （见 injectShotMouse 的说明：同帧按下+抬起，ImGui 会当成没按下过）
                const int mouseActions = static_cast<int>(mouseSeq.size()) * 2;
                const int mouseStart = std::max(0, shotFrames - mouseActions);
                const int mk = frame - mouseStart;
                if (mk >= 0 && mk < mouseActions) {
                    injectShotMouse(mouseSpec(mouseSeq[mk / 2]), (mk % 2) == 0 ? 1 : 2);
                }
            }
            for (const auto& action : editActions) if (action.value("frame", 0) == frame) applyInspectorTestAction(st, action);
            auto& wheelWorkspace = activeWorkspace(st);
            wheelWorkspace.inspectorUi.prepareWheel(wheelWorkspace.showInspector && !wheelWorkspace.nodePanelCollapsed && !aiDocumentBusy(wheelWorkspace));
            ImGui::NewFrame();
            drawSessionUi(st, runningDummy);
            ImGui::Render();
            const float clear[4] = {0x1e / 255.0f, 0x1e / 255.0f, 0x24 / 255.0f, 1.0f};
            g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
            g_ctx->ClearRenderTargetView(g_rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            g_swap->Present(animationBenchmark.empty()?0:1, 0);
            if (!animationBenchmark.empty()) {
                const auto now=std::chrono::steady_clock::now();
                animationSamples.push_back({{"pass",animationBenchmarkPass},
                    {"intervalMs",std::chrono::duration<double,std::milli>(now-benchmarkLastPresent).count()},
                    {"cpuMs",st.previewCpuMs},{"gpuMs",st.gpuPreview?st.gpuPreview->gpuMilliseconds():0},
                    {"cacheBytes",st.gpuPreview?st.gpuPreview->cacheBytes():0},
                    {"renderer",st.gpuFrame?"gpu":"cpu"},{"fallback",st.gpuFallbackReason},
                    {"time",st.animationNodeTimes[st.animationNode]}});
                benchmarkLastPresent=now;
            }
            if (!session.sfxBackgroundStarted) {
                session.firstFrameMs = GetTickCount64() - guiStartedAt;
                startBackgroundSfx(activeWorkspace(st));
            }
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
                    std::printf("shot wrote=%d %ux%u uiScale=%.2f windowBg=(%.3f,%.3f,%.3f,%.3f) mode=%s count=%d current=%s\n",
                                wrote ? 1 : 0, bd.Width, bd.Height, static_cast<double>(g_uiScale), wb.x, wb.y, wb.z, wb.w,
                                st.resultMode.empty() ? "-" : st.resultMode.c_str(),
                                static_cast<int>(st.results.size()),
                                st.currentName.empty() ? "-" : st.currentName.c_str());
                    std::fflush(stdout);
                }
                staging->Release();
            }
            back->Release();
        }
        if (!animationBenchmark.empty()) {
            ordered_json report={{"firstPreviewCpuMs",firstPreviewCpuMs},{"samples",animationSamples}};
            std::string error;
            if (!writeFileBin(u8path(animationBenchmark),report.dump(2),error)) std::fprintf(stderr,"%s\n",error.c_str());
        }
        writeInspectorTestReport(st, devEditReport, runningDummy);
        if (!devMouse.empty()) {
            const AppState::HitNode* selNode =
                (st.selHit >= 0 && st.selHit < static_cast<int>(st.hits.size()))
                    ? &st.hits[st.selHit] : nullptr;
            std::printf("mouse spec=%s move=%s pos=%.0f,%.0f hover=%s selHit=%s selPathLen=%d"
                        " treeSelected=%d treeScroll=%d treeScrollX=%.1f treeScrollMaxX=%.1f\n",
                        (devMouseKind + ":" + devMouse).c_str(), devMouseMove.empty() ? "-" : devMouseMove.c_str(),
                        static_cast<double>(ImGui::GetIO().MousePos.x),
                        static_cast<double>(ImGui::GetIO().MousePos.y),
                        st.lastHoverName.c_str(),
                        selNode != nullptr ? selNode->name.c_str() : "-",
                        static_cast<int>(st.selPath.size()),
                        st.treeSelectedRowSeen ? 1 : 0, 0,
                        static_cast<double>(st.treeScrollX), static_cast<double>(st.treeScrollMaxX));
            std::fflush(stdout);
        }
        if (!devKey.empty()) {
            // 快捷键验证出口：打印焦点面板/选中行/剪贴板内容（GetClipboardText 直接读系统剪贴板）
            const char* clip = ImGui::GetClipboardText();
            std::printf("shortcut key=%s focus=%d selResult=%d clipboard=%s"
                        " uiScale=%.2f fontScaleMain=%.2f status=%s\n",
                        devKey.c_str(), st.focusPanel, st.selResult,
                        clip == nullptr ? "" : clip, static_cast<double>(g_uiScale),
                        static_cast<double>(ImGui::GetStyle().FontScaleMain), st.status.c_str());
            std::fflush(stdout);
        }
        shutdownAi();
        atlas::shutdown();
        for (auto& workspace : session.workspaces) releaseWorkspaceResources(*workspace);
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        cleanupRenderTarget();
        return 0;
    }
    refreshList(st);
    // 启动即后台重建索引（增量：内容未变时不回写）。只走交互式路径——测试/出图用的
    // --selftest / --shot 在上面已 return，不会被牵连。目录为空或无效时跳过，
    // 免得首次无状态启动报一条无谓的重建失败。
    {
        std::error_code rootEc;
        if (!devNoAutoIndex && !st.prefabRoot.empty() &&
            std::filesystem::is_directory(u8path(st.prefabRoot), rootEc)) {
            startRebuildIndex(st);
        }
    }
    if (!autoOpen.empty()) {
        // 自动选中（若在列表内）并渲染，便于直接看效果
        renderPrefab(st, autoOpen);
        st.selResult = currentPrefabResult(st);
    } else if (!st.pendingRestore.empty()) {
        // 恢复上次打开的 prefab（对应原版从 gui_state.json 读回输入路径并预览）
        const std::filesystem::path restorePath(u8path(st.pendingRestore).wstring());
        std::error_code rec;
        if (!std::filesystem::is_regular_file(restorePath, rec)) {
            logLine(st, "上次打开的 prefab 已不存在，跳过恢复：" + st.pendingRestore);
        } else {
            renderPrefab(st, st.pendingRestore);
            st.selResult = currentPrefabResult(st);
        }
    }
    initializeWorkspaces(st);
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

        // 最小化时没有可画的内容，而 Present 也不再按刷新率节流——整帧循环会空转
        // （实测约 2 万帧/秒，白烧 CPU 并刷屏布局探针）。这里只轮询消息、不跑帧。
        if (IsIconic(hwnd)) {
            activeWorkspace(st).animationLastTick=std::chrono::steady_clock::now();
            pollAiTasks();
            Sleep(10);
            continue;
        }

        // 缩放快捷键改了窗口尺寸：在帧间处理（换后备缓冲不能在帧中途）
        if (g_pendingWindowFit) {
            g_pendingWindowFit = false;
            fitWindowToUiScale();
        }

        // SFX 播放时钟（见 tickSfxPlayback）
        tickSfxPlayback(st, /*fixedStep=*/false);
        tickAnimationPlayback(st, /*fixedStep=*/false);

        ImGui_ImplDX11_NewFrame();
        g_nodeDragCursor.newFrame();
        auto& wheelWorkspace = activeWorkspace(st);
        wheelWorkspace.inspectorUi.prepareWheel(wheelWorkspace.showInspector && !wheelWorkspace.nodePanelCollapsed && !aiDocumentBusy(wheelWorkspace));
        ImGui::NewFrame();
        drawSessionUi(st, running);
        ImGui::Render();

        const float clear[4] = {0x1e / 255.0f, 0x1e / 255.0f, 0x24 / 255.0f, 1.0f};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
        if (!session.sfxBackgroundStarted) {
            session.firstFrameMs = GetTickCount64() - guiStartedAt;
            startBackgroundSfx(activeWorkspace(st));
        }

    }

    shutdownAi();
    atlas::shutdown();
    saveGuiState(st);   // 退出时落盘（路径 + 上次打开的 prefab + 索引路径）
    for (auto& workspace : session.workspaces) releaseWorkspaceResources(*workspace);
    session.workspaces.clear();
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
