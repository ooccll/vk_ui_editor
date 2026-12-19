#pragma once
#include "dx_localization.h"
#include "editor_common.h"
#include "editor_canvas_state.h"
#include "layout_sources.h"
#include "pixel_shape.h"

namespace editor {

// 节点在输出像素空间的包围盒（闭区间 [x0,x1]×[y0,y1]）
struct NodeScreenRect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool operator==(const NodeScreenRect& o) const {
        return x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1;
    }
    bool operator!=(const NodeScreenRect& o) const { return !(*this == o); }
};

struct PreviewFitBounds {
    uint64_t frameSerial = UINT64_MAX;
    NodeScreenRect bounds;
};

struct HoverFramePlayback {
    struct Control {
        int owner = -1, target = -1;
        int playCount = 1;
        double speed = 1;
        std::vector<std::string> frames;
        std::string hoverSprite;
        inspector::polygon::Outline hitPolygon;
    };
    std::vector<Control> controls;
    std::weak_ptr<inspector::EditDocument> document;
    std::weak_ptr<const pr::AssetIndex> index;
    uint64_t revision = 0;
    int hovered = -1;
    double started = 0;
};

struct ScrollPreview {
    struct Bar {
        int view, track, handle, decrement, increment;
        bool vertical, interactive, wheelAxis;
        double offset, limit, page, arrowStep, wheelStep;
    };
    bool enabled = false;
    int drag = -1;
    double grabOffset = 0;
    uint64_t revision = 0;
    std::weak_ptr<inspector::EditDocument> document;
    std::map<int, double> offsets;
    std::vector<Bar> bars;
};

struct PreviewState {
    ScrollPreview scroll;
    HoverFramePlayback hoverFrames;
    std::weak_ptr<inspector::EditDocument> togglePreviewDocument;
    uint64_t togglePreviewToken = 0;
    int togglePreviewComponent = -1;
    int togglePreviewOption = -1;
    // 仅明确打开操作重新请求摘要；普通重绘共享缺失告警基准。
    bool openSummaryPending = true;
    std::string loggedDocumentId;
    int loggedMissingSpriteFrames = 0;
    std::set<std::string> loggedMissingSpriteUuids;
    std::set<std::string> loggedMissingFonts;
    bool previewInvalidated = false;
    uint64_t renderedRevision = 0;
    // Changes for every published frame, including animations and preview options.
    uint64_t frameSerial = 0;
    prefab_ai::StaticLayoutSources layoutSources;
    // 增量重绘基准：上一次成功渲染时各节点的屏幕包围盒（Node::idx → 闭区间像素盒）。
    // 节点几何变化（含 Widget/同级联动位移）通过它与本次布局结果逐一比对得到脏区。
    std::map<int, NodeScreenRect> lastNodeRects;
    NodeScreenRect contentBounds; // 含参考图、文字外扩与 Lua 注入节点的文档像素范围
    mutable PreviewFitBounds fitBounds;

    // 当前渲染结果
    bool hasImage = false;
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    std::unique_ptr<GpuPreview> gpuPreview;
    bool gpuFrame = false;
    bool hasBackgroundBlur = false;
    GpuPreview::View cpuView; // 空表示纹理为整张设计画布，lastImage 始终保留整图
    bool previewPixelsStale = false;
    std::string gpuFallbackReason;
    std::string gpuViewError;
    double previewCpuMs = 0;
    int imgW = 0, imgH = 0;
    ID3D11Texture2D* inspectorPreviewTex = nullptr;
    ID3D11ShaderResourceView* inspectorPreviewSrv = nullptr;
    uint64_t inspectorPreviewSerial = 0;
    std::map<std::string, ID3D11ShaderResourceView*> inspectorThumbnails;
    uint64_t inspectorThumbnailGeneration = 0;

    // 节点树
    ordered_json skeleton = ordered_json();
    // 节点自身精灵/文字非透明像素边界（文档坐标）；没有记录时回退到控件 bounds。
    // **按需填充的缓存**：探测一个节点要跑一次全画布渲染（见 collectNodeVisualBounds），
    // 而每帧只消费选中/悬停这两个节点，故打开 prefab 时不再全量预计算，改由
    // lookupVisualBounds 在真正要用时探测并缓存（含探测失败的空结果，避免反复重试）。
    std::map<int, MeasureBounds> visualBounds;
    uint64_t factsFrame = UINT64_MAX;
    std::map<int, ordered_json> boundFacts, textFacts;
    prefab_ai::spatial::MaskCache pixelMasks;
    uint64_t visualProbeCount=0;
    // 惰性探测所需的常驻上下文：它们必须比单次 renderPrefab 活得久，否则缓存里的
    // 结果无法在后续帧复用。previewTree 是 move-only 的解析树（Node 在堆上，
    // 树移动后 Node* 地址不变），byIdx 直接给出 idx → Node*。
    std::unique_ptr<pr::PrefabTree> previewTree;
    std::shared_ptr<const pr::AssetIndex> visualProbeIndex;  // 保证 AtlasCache 的 index_ 引用有效
    std::unique_ptr<pr::AtlasCache> visualProbeAtlas;        // 常驻图集缓存：跨次渲染复用已解码贴图
    // 常驻文本栅格后端：跨次渲染复用 FreeType 库与字体句柄，省掉每次重开的开销。
    // 仅在 UI 线程的主预览渲染中使用；后台的检视器预览另建实例，不共享。
    std::unique_ptr<pr::ITextRaster> previewTextRaster;
    pr::RenderOptions previewRenderOptions;
    pr::Image lastImage;                // 最近一次渲染结果（保存 PNG 用）
    std::string dxLocale;
    int dxFontSizeOffset = 0;
    std::vector<pr::DxLocalizationDependency> dxLocalizationDependencies;
    ULONGLONG dxLocalizationCheckAfter = 0;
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
};
}
