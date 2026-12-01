#pragma once
// layout_component.h — Layout 组件排列与 Widget 写回（对应 component_layout.py）
#include "prefab_tree.h"

#include <set>

namespace pr {

// Python round(value, 2)：对二进制双精度值做正确的十进制舍入、平局取偶
// （与文本测量的 toFixed 半上舍入是两套不同规则，不可混用）
double pyRound2(double value);

// component_layout.apply_layout：Layout 组件排列该节点的活跃子节点
void applyLayoutComponent(Node* node, bool writebackWidgets = true);
// component_layout.refresh_layout_components：自底向上，让外层 Layout 看到内层容器尺寸
void refreshLayoutComponents(Node* root, const std::set<int>* scheduledLayouts = nullptr);

} // namespace pr
