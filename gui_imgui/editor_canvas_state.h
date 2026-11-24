#pragma once
#include "editor_common.h"

namespace editor {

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

struct PrefabGuides {
    bool visible = true;
    std::vector<float> horizontal, vertical;
};

// 预览渲染画布的默认尺寸与输入边界。尺寸属于当前进程内的临时预览设置，
// 不写入 gui_state.json；重新启动后恢复默认值。
constexpr int kDefaultPreviewCanvasWidth = 1600;
constexpr int kDefaultPreviewCanvasHeight = 900;
constexpr int kMinPreviewCanvasDimension = 1;
constexpr int kMaxPreviewCanvasDimension = 100000;

struct CanvasState {
    // 画布上的动态控件命中（对应 gui.py._find_dynamic_widgets_at；晚者优先、按 id 去重）
    std::vector<DynGeom> dynGeom;
    std::vector<int> dynHoverCands;
    int dynHoverIdx = 0;

    // 画布视图
    int previewCanvasWidth = kDefaultPreviewCanvasWidth;
    int previewCanvasHeight = kDefaultPreviewCanvasHeight;
    int previewCanvasWidthDraft = kDefaultPreviewCanvasWidth;
    int previewCanvasHeightDraft = kDefaultPreviewCanvasHeight;
    std::string previewCanvasSizeError;
    float zoom = 1.0f;
    ImVec2 pan{0.0f, 0.0f};
    bool fitPending = false;
    float contentFitAspect = 0.0f; // 手动适配的画面宽高比，供调整视区大小时保持取景；0 表示设计画布。
    bool preserveViewOnResize = false; // 引用定位自动并排时保持当前缩放和平移。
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
    struct KeyboardMove {
        int frame = -1;
        unsigned heldKeys = 0;
        uint64_t nodeToken = 0, historyGroup = 0;
    } keyboardMove;
    ImVec2 moveAnchor{};
    bool moveVisible = false;
    int moveHover = 0;
    std::string moveError;
    int guideDragAxis = 0;              // 1=水平线，2=垂直线
    int guideDragIndex = -1;
    float guideDragPosition = 0.0f;
    int guideHoverAxis = 0;             // 悬停中的线：1=水平线，2=垂直线，0=无
    int guideHoverIndex = -1;
    bool clipToCanvas = false;
    // 线框/名称：本版为**画布叠加**（近似），不进入渲染图、不影响保存/导出（见 README 差异段）
    bool showWireframe = false; // chk_wireframe
    bool showNames = false;     // chk_names
};

// ---------------- 命中测试 ----------------
constexpr float kMinZoom = 0.0001f;

constexpr float kMaxZoom = 20.0f;

// 画布区小于此边长时视为「退化尺寸」（窗口被最小化/挤到不可用），不参与预览的等比换算：
// 最小化时客户区为 0，而布局仍会把画布区算成「宽有效、高只剩几像素」（实测 390x4），
// 这种尺寸一旦记进基准，恢复窗口时 390x4 → 1594x1191 的比值约 224 倍，会把 zoom 顶到上限。
constexpr float kMinCanvasSideForZoom = 16.0f;

// 标尺厚度（逻辑像素，再乘 theme.scale）。刻度数字单独用更小字号绘制（见 kRulerLabelPx），
// 所以这里可以取得比数字行高更窄，把更多空间留给预览图。
constexpr float kRulerThickness = 18.0f;

constexpr float kRulerLabelPx = 12.0f;

// 刻度数字字号（再乘 theme.scale）；不受界面其他字体影响
constexpr float kRulerLabelSpacingPx = 80.0f;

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

// 测距数据源：画布悬停（鼠标在预览图上）或节点树悬停（鼠标在节点树上）。
enum class MeasureSource { None, Canvas, Tree };

}
