#pragma once
// layout_world.h — 世界变换与 Widget 对齐（对应参考实现的 layout_engine.py）
#include "prefab_tree.h"
#include "diagnostics.h"

namespace pr {

// 2x2 线性部分，列主序语义 (a, b, c, d) = (m00, m10, m01, m11)
struct Linear {
    double a = 1.0, b = 0.0, c = 0.0, d = 1.0;
};

// 轴对齐包围盒 (left, bottom, width, height)
struct Bounds {
    double left = 0.0, bottom = 0.0, width = 0.0, height = 0.0;
};

// GUI 移动工具的视图摆放：沿用固定平移，避免编辑时自动居中。
// 不传此参数时保持 CLI、索引与原有预览的布局行为。
struct PreviewPlacement {
    bool rootPosition = true;
    double x = 0.0, y = 0.0;
};

void rotateVec(double x, double y, double degrees, double& outX, double& outY);

// 引擎 updateLocalMatrix2D 的 2D 线性部分：先旋转，缩放并入，最后 skew 剪切
Linear localLinear(double thetaDeg, double sx, double sy, double skewX, double skewY);
// 父线性 P 与局部 R*S 的真实乘积（镜像父 × 旋转子无法用角度相加表达）
Linear composeLinear(const Linear& parent, double thetaDeg, double sx, double sy,
                     double skewX, double skewY);

// 由节点的世界锚点/世界线性/世界缩放计算 abs_left/bottom/width/height
void updateWorldBounds(Node* node);
void anchorFromAxisAlignedBounds(Node* node);

Node* widgetTargetNode(Node* node, bool allowRootTarget = false);
bool widgetTargetBounds(Node* node, Bounds& out);
void widgetTargetScale(Node* node, double& sx, double& sy);
// Cross-target AABB in the source parent's local coordinates.
inline constexpr int dxDesignWidth = 1280, dxDesignHeight = 960;
bool usesDxFullscreen(Node* node);
bool dxWidgetFullscreenBounds(const Node& node, Bounds& out, double& unitsX, double& unitsY);
bool dxWidgetProjectedTargetBounds(const Node& node, const Node& target, const ordered_json& widget, Bounds& out);
// _resolve_widget_offset：绝对(px) 或百分比（乘目标跨度）
double resolveWidgetOffset(double rawValue, bool isAbs, double targetSpan);

// 单个节点的 Widget 对齐；无 cc.Widget 或无法对齐时返回 false
bool applyWidgetToNode(Node* node, const Bounds& target);

void layoutChildren(Node* parent, bool applyWidgets);

// 整棵子树的世界坐标联合包围盒：active=false 的节点连同其子树跳过（与渲染可见性口径一致），
// 只累计面积 > 0 的节点（零尺寸节点只贡献一个点，会把中心带偏）。无任何有效节点时返回
// false，且不修改 out。
bool treeBoundsUnion(Node* root, Bounds& out);
// 把整棵树在世界坐标里整体刚性平移 (dx, dy)，并刷新全部 abs 与子节点世界锚点。
// 不重跑 Widget / Layout，故 prefab 内部相对布局分毫不变。
void translateTree(Node* root, double dx, double dy);

// centerContentByBounds=true 时，在全部布局（根 Widget、子 Widget/Layout、文本重排）跑完之后，
// 把内容整体平移到画布可见范围。分两条（对应 renderer._build_viewport 的前两个非 cocos_canvas 分支）：
//   1) 根节点自身包围盒尺寸 ≈ 画布尺寸时，按 -abs_left/-abs_bottom 平移，把根节点包围盒对到画布原点
//      （_root_matches_canvas_size 分支）。根节点被自身 cc.Widget 推离画布时靠这条兜底，否则一个像素
//      都不落图（例：PanelActivityCalendar）。
//   2) 否则用整棵树的联合包围盒居中，且只在「内容比画布小」的轴上平移（参考实现的 _use_canvas_viewport
//      与自适应缩放分支在本版由这条近似；整屏面板的根节点本就等于画布大小（仅动画节点向外溢出），
//      此时画布本身就是取景框，平移只会把可见部分推出画布）。
// 不能在第 2 条改用「根节点自身包围盒」居中：根节点若带 cc.Widget 的 left/right/top/bottom，
// applyWidgetToNode 会把它贴到画布边上，把居中结果覆盖掉。
// （列为参考口径的 CLI / 对拍路径保持 false，仅 GUI 预览打开。）
Bounds computeLayout(Node* root, double canvasW, double canvasH, bool cocosCanvas,
                     const std::function<void(Node*)>& textMeasure, bool centerContentByBounds = false,
                     const PreviewPlacement* placement = nullptr, bool dxProject = false,
                     std::vector<Diagnostic>* diagnostics = nullptr,
                     const std::function<void()>& finishGeometry = {});
void refreshWorldBounds(Node* root);
bool refreshDxWidgetDependencies(Node* root, const Bounds& canvas, bool includeSizeAnchors);

enum class DynamicRootOrigin { ParentAnchor, ScrollContent, ListPreview };

void layoutDynamicRoot(Node* root, Node* parent, const std::function<void(Node*)>& textMeasure,
                       bool dxProject, DynamicRootOrigin origin, const std::function<void()>& finishGeometry);
void refreshDynamicHostLayouts(Node* root, const std::set<Node*>& scrollContents, bool dxProject);

} // namespace pr
