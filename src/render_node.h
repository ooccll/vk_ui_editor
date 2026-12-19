#pragma once
// render_node.h — 节点遍历与主渲染流程（对应 renderer.render_preview + _render_node）
#include "asset_index.h"
#include "diagnostics.h"
#include "raster_image.h"
#include "text_raster.h"
#include "prefab_tree.h"
#include "sprite_frame.h"
#include "text_prepare.h"

#include <set>

namespace pr {

struct RenderOptions {
    int canvasWidth = 1600;
    int canvasHeight = 900;
    double scale = 1.0;
    bool showBackground = false;   // false → 透明底（对应参考实现的 show_background=False）
    bool showText = true;
    bool sprites = true;
    bool showReferenceImages = true; // GUI preview only; asset exports disable temporary images.
    struct SpriteFrameOverride {
        const Node* node = nullptr;
        std::string uuid;
    } previewSpriteFrame;
    // Lua 动态子控件（渲染前需先注入；对应参考实现的 no_lua=False 渲染路径）
    bool lua = false;
    // 动态/条件子控件的调试填充与边框（对应 _render_dynamic_widget 的 fill/border）。
    // 注：填充混合沿用本项目 float 口径；参考实现用 PIL Image.alpha_composite
    // （预乘 + LUT 整数），平局像素可能存在 ≤1/255 的差异（见 doc/archive/STAGE2_dynamic_widgets.md）。
    bool dynamicOverlay = true;
    // 按节点隐藏 / 强制显示（对应 renderer 的 hidden_node_ids / forced_visible_node_ids；
    // 键为 Node::idx）。两者为空时与既有渲染行为完全一致。
    //   hidden        ：该节点及其子树不绘制（优先于 forcedVisible）
    //   forcedVisible ：即使节点自身 active=false 也绘制（对应参考实现的“强制显示”）
    std::set<int> hiddenNodes;
    std::set<int> forcedVisibleNodes;

    // 文本栅格后端名（见 text_raster.h）。
    //   "skia"     对齐引擎的 Skia 栅格（默认；需要 libSkiaSharp.dll，已随仓入库）
    //   "freetype" 与 Pillow 同口径的历史实现（保留用于对照与回退）
    std::string textRasterBackend = "skia";
    // 精灵缩放采样口径（默认 "engine"，对齐引擎 M:\png）：
    //   "engine"          直通 alpha + round（实测最优）
    //   "engine-mip"      缩小先做 2x2 盒式 mip 预滤波
    //   "engine-trunc"    直通 alpha + 截断取整
    //   "engine-premul"   预乘 alpha 域采样（实测最差，仅留作对照）
    //   "engine-quad"     按非整数四边形几何逐像素采样（默认；仅 SIMPLE 且尺寸非整数时启用）
    //   "engine-fused"    同上但用取整几何（对照用）
    //   "pillow"          复刻 PIL.Image.resize（历史口径，用于与 Python 工具对拍）
    std::string spriteSampler = "engine-quad";
    // F07/F08 采集用：只画节点自身的某一层——不画子节点、不施加自身 Mask、不做视口裁剪。
    // 默认全 false，整图渲染行为不变。
    bool probeSelfImageOnly = false;       // 只图片层
    bool probeSelfTextOnly = false;        // 只文字层
    bool probeTransparentStroke = false;   // 文字层采集时描边像素透明（取"纯填充"边界）
    bool probeGlyphOnly = false;           // 保留排版，仅去掉文字装饰和内嵌图片
    bool probeUnclippedText = false;       // 保留断行/字号/落位，扩展采样画布
    bool probeSemantic = false;            // 新事实查询遵守继承透明度
    bool probeGpuText = false;             // 文字探测对齐当前 GPU 预览的局部纹理路径

    // 增量重绘：active 时只写入该输出像素矩形内的像素，矩形外保持 out 的原值。
    // active=false（默认）为整幅渲染，行为与历史完全一致。
    ClipRect clip;
    // 增量重绘：true 且 out 已是目标尺寸时保留 out 的既有内容，只重置 clip 覆盖的区域；
    // false（默认）时整幅重建帧缓冲。
    bool reuseTarget = false;

    // 可复用的文本栅格后端。为空时 renderPreview 每次按 textRasterBackend 新建（历史行为）；
    // 非空时直接复用（须与 textRasterBackend 同名后端），省掉每次渲染的 FT_Init_FreeType
    // 与字体句柄重开。调用方负责其生命周期与线程独占：同一实例不得被多个线程并发使用。
    ITextRaster* textRaster = nullptr;

    // ---------------- 客户端原生 SFX 预览（按需启用） ----------------
    // 关闭时完全不进入 SFX 分支，既有渲染行为与像素对拍不受影响。
    bool sfxEnabled = false;
    // 特效数据根：包含 data 目录的那一层（例 G:\HD\sword3-products\client）。
    // 为空时即使 sfxEnabled 也不会绘制。
    std::string sfxRoot;
    // 采样时间（秒）。单次播放从 0 起算。
    double sfxTime = 0.0;
    // 只渲染该 idx 节点的 cc.SFX（选中特效节点的预览口径）。sfxAllNodes 为真时忽略它、
    // 渲染全部 SFX 节点（仅供 GUI 的 --sfx 截图与既有脚本沿用旧行为）。
    int sfxNodeId = -1;
    bool sfxAllNodes = false;
    // GUI's isolated worker supplies a complete transparent frame. A missing frame skips SFX only.
    bool sfxExternalFrame = false;
    const Image* sfxFrame = nullptr;
    // 收集到的 SFX 提示（缺资源、不可还原模块等），由调用方展示。
    std::vector<std::string>* sfxWarnings = nullptr;
};

// 收集树中所有带启用 cc.SFX 的节点 idx。SFX 预览时常把这些节点并入
// RenderOptions::forcedVisibleNodes——特效节点在 prefab 里往往是 active=false、
// 运行时才由逻辑激活，静态预览看不到。
void collectSfxNodeIds(Node* root, std::set<int>& out);

// 在 img 上求 alpha 达阈值的像素边界；全部低于阈值返回 false（完全透明）。
// 返回的坐标是闭区间 [x0,x1]×[y0,y1]。
bool alphaBounds(const Image& img, int threshold, int& x0, int& y0, int& x1, int& y1);

// 节点在输出像素空间的**保守**包围盒，闭区间 [x0,x1]×[y0,y1]（可能是退化/负坐标）。
// 以节点自身的轴对齐包围盒（absLeft/absBottom/absWidth/absHeight，已含旋转）经视口换算为
// 基准，再把文本画布相对节点尺寸的溢出、描边与阴影外扩一并计入，恒为"真实绘制范围的上界"。
// 传入资源索引时，同时考虑位图字体 NONE 模式的实际字形溢出。不包含子节点。
void nodeScreenBounds(const Node& node, const Viewport& viewport, int& x0, int& y0, int& x1,
                      int& y1, const AssetIndex* index = nullptr);

struct RenderStats {
    int drawnNodes = 0;
    int missingSpriteFrames = 0;
    std::vector<Diagnostic> diagnostics;   // 结构化诊断（缺帧等），带节点对象事实
};

// renderer.render_preview 的像素结果。失败（字体缺失、遮罩图缺失、ucrtbase 不可用等）
// 返回 false 并把原因写进 err。
// outputView 指定已布局场景的输出尺寸与投影；默认输出整个设计画布。
bool renderPreview(Node* root, const AssetIndex& index, AtlasCache& atlas,
                   const RenderOptions& options, Image& out, RenderStats& stats,
                   std::string& err, const Viewport* outputView = nullptr);

// F07/F08：只把该节点自身的某一层（图片层或文字层）画到足够大的画布上（不含子节点、
// 不施加 Mask、不做视口裁剪），供像素边界与透明留白采集使用。层由 options 的 probe* 决定。
// 像素落位与整图渲染同一条路径（同一 viewport 口径）。
bool renderNodeLayer(Node& node, const AssetIndex& index, AtlasCache& atlas,
                     const RenderOptions& options, Image& out, std::string& err);

// 同一文档像素网格上的自身层：before 在裁剪前，after 含文字、Mask、画布裁剪。
// 不合成子节点或兄弟遮挡；输出左上角为 (-offsetX,-offsetY)。失败原因不应当作空边界。
struct NodeLayerProbe {
    Image before, after;
    double offsetX = 0, offsetY = 0;
    bool hidden = false, samplingLimited = false;
    std::string reason;
    std::vector<int> maskNodes;
};
bool probeNodeLayer(Node& node, const AssetIndex& index, AtlasCache& atlas,
                    const RenderOptions& options, NodeLayerProbe& out, std::string& err);

// Untransformed, tightly cropped text for GPU preview caching. left/top are in
// node-local coordinates measured from the top-left; pixels use straight alpha.
bool renderLocalText(Node& node, const AssetIndex& index, AtlasCache& atlas,
                     ITextRaster* raster, Image& out, double& left, double& top,
                     std::string& err, const RenderOptions* probeOptions = nullptr);

} // namespace pr
