#pragma once
// progress_bar.h — cc.ProgressBar 的进度驱动几何（对应引擎 CCProgressBar._updateBarStatus）
#include "prefab_tree.h"

namespace pr {

// 把每个启用 cc.ProgressBar 节点的 _N$progress 应用到它的 _N$barSprite：
//   水平/垂直模式：改写 barSprite 所在节点的尺寸/锚点/位置；
//   填充模式：改写 barSprite 的 _fillRange。
// 只在内存树上生效（序列化文档与 Inspector 不变），且是幂等的，可在布局定稿后重复调用。
void applyProgressBarLayout(Node* root);

} // namespace pr