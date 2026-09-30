#pragma once
// layout_world.h — 世界变换与 Widget 对齐（对应参考实现的 layout_engine.py）
#include "prefab_tree.h"

namespace pr {

// 2x2 线性部分，列主序语义 (a, b, c, d) = (m00, m10, m01, m11)
struct Linear {
    double a = 1.0, b = 0.0, c = 0.0, d = 1.0;
};

// 轴对齐包围盒 (left, bottom, width, height)
struct Bounds {
    double left = 0.0, bottom = 0.0, width = 0.0, height = 0.0;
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

Node* widgetTargetNode(Node* node);
bool widgetTargetBounds(Node* node, Bounds& out);
void widgetTargetScale(Node* node, double& sx, double& sy);
// _resolve_widget_offset：绝对(px) 或百分比（乘目标跨度）
double resolveWidgetOffset(double rawValue, bool isAbs, double targetSpan);

// 单个节点的 Widget 对齐；无 cc.Widget 或无法对齐时返回 false
bool applyWidgetToNode(Node* node, const Bounds& target);
bool alignWidgetInParentSpace(Node* node, Node* target);

void layoutChildren(Node* parent, bool applyWidgets);
// centerRootByBounds=true 时把「根节点包围盒的中心」放到画布中心，而不是把「根节点锚点」
// 放到画布中心。用于 GUI 预览：根锚点不是 (0.5,0.5) 的 prefab（如列表 cell）按参考口径会
// 有一半伸出画布被裁掉。锚点已是 (0.5,0.5) 时两种摆放完全等价，故 CLI 与对拍路径保持 false。
void computeLayout(Node* root, double canvasW, double canvasH, bool cocosCanvas,
                   const std::function<void(Node*)>& textMeasure, bool centerRootByBounds = false);
void refreshWorldBounds(Node* root);

// 对应 layout_engine.layout_dynamic_root：把注入的动态子控件根挂到宿主节点下并布局
void layoutDynamicRoot(Node* root, Node* parent, const std::function<void(Node*)>& textMeasure);

} // namespace pr