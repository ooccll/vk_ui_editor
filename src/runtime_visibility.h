#pragma once
// runtime_visibility.h — 复现工程自定义组件 cc.ToggleObject 的显隐语义
#include "prefab_tree.h"

namespace pr {

struct DxTogglePreview;

// 对应 CCToggleObject.js：ToggleObject 在其 cc.Toggle 的 isChecked 变化时（以及
// start() 一次）设置 activateList / deactivateList 节点的 active：
//   activateList   → active =  isChecked
//   deactivateList → active = !isChecked
// 引擎按脚本运行时行为驱动，序列化的 _active 可能与最终状态不一致；本函数在
// preparePrefabLayout 入口、任何布局计算之前做等价覆盖（可重复调用，结果幂等）。
void applyRuntimeVisibilityOverrides(PrefabTree& tree, bool dxProject = false,
                                     const DxTogglePreview* preview = nullptr);

} // namespace pr
