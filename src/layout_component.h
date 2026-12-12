#pragma once
// layout_component.h — Layout 组件排列与 Widget 写回（对应 component_layout.py）
#include "prefab_tree.h"

#include <set>

namespace pr {

// Python round(value, 2)：对二进制双精度值做正确的十进制舍入、平局取偶
// （与文本测量的 toFixed 半上舍入是两套不同规则，不可混用）
double pyRound2(double value);

bool usesDxWrapLayout(Node& node);

// DX 列表有生效的外边距且 Widget 未挂靠该轴时，约束子节点的交叉轴位置。
bool layoutOwnsCellCrossPosition(const Node& parent, Node& child, bool horizontal);

// component_layout.apply_layout：Layout 组件排列该节点的活跃子节点
void applyLayoutComponent(Node* node, bool writebackWidgets, bool dxProject);
// 运行时排列静态子节点以及按添加顺序挂载的动态子节点，保留 Widget 边距。
void applyDynamicHostLayout(Node* node, bool dxProject);
// component_layout.refresh_layout_components：自底向上，让外层 Layout 看到内层容器尺寸
void refreshLayoutComponents(Node* root, const std::set<int>* scheduledLayouts, bool dxProject);

} // namespace pr
