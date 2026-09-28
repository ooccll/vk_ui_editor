# 非文本残差诊断：精灵重采样口径

日期：2026-09-28
依据：`M:/prefab_cpp_baseline/full/report.json`（2655 例全量基线）
相关：`IMPLEMENTATION_PLAN.md` 第 9.4 节（文本/非文本分层证据）

## 1. 问题

第 9.4 节显示：不含任何文本组件的 240 例中，仍有 93 例未完全一致，最大可见并集
RGB MAE 达 16.02。这说明残差不止于文本，需单独定位。

## 2. 方法

对「不含 `cc.Label`/`cc.RichText`」且 MAE > 3 的 20 例：

1. 用 `prefab_preview_c++.exe query` 取节点 `contentSize`、世界包围盒 `selfBoundingBox`
   与 Sprite 的 `sizeMode`/`_type`/帧 `meta`（`width`/`height`）。
2. 对差异区域做**平移搜索**（±3 px）判断是「位移误差」还是「采样误差」。

## 3. 结论：两类机制

### 3.1 主导机制 —— 自定义尺寸/缩放精灵的重采样（组 A）

代表例 `Task/WidgetOldDialogueItemShell.prefab`：

- 差异全部落在 `ImgIcon` 一个节点上，包围盒 36×36，alpha 也参与差异。
- 平移搜索最佳偏移为 **(0,0)**，即**没有位移误差**；差异是 alpha 斜坡不同
  （引擎可见 1060 px / alpha 值分布更高，候选 1049 px）——是**采样/滤波差异**。
- 该节点 `contentSize = 44×44`，世界包围盒 `35.2×35.2` → **scale 0.8，处于缩放路径**。

`Mahjong/WidgetLeftRightMod03.prefab` 等同族用例：

| 节点 | 节点框 | 精灵帧 |
|---|---|---|
| ImgGangMod04 | 56×46 | 94×76 |
| ImgGangMod03 | 41×61 | 68×102 |
| ImgGangShade | 35×54 / 50×39 | 50×50 |

这批 Sprite 全部是 `_type=0`(SIMPLE)、`sizeMode=0`(CUSTOM)、`trimmedMode=true`。
**sizeMode=CUSTOM 时节点框与帧尺寸无关**，因此即使节点 scale 为 1，帧仍被缩放
（94×76 → 56×46 是明显下采样），与组 A 是**同一机制**。

根因判断：引擎对精灵是**在目标分辨率上直接做 GPU 双线性采样**；而当前 C++ 实现
复刻的是 `PIL.Image.resize` 的 CPU 两遍算法（含「细高图」分支）。两者在缩小时
的滤波核/取整不同，于是边缘 alpha 与颜色出现小幅差异，且与 Pillow 越一致就越偏离引擎。

### 3.2 次要机制 —— 九宫格切片（组 B）

`Chat/WidgetTabExpression.prefab`：Sprite 为 `_type=1`(SLICED)、`sizeMode=0`，
差异集中在 26×24 小块。九宫格每个 patch 也会走重采样，属同一类问题的子集。

## 4. 建议

由于验收基准已是 `M:\png`（不再要求对齐 Python），**不应继续复刻 `PIL.Image.resize`**，
而应改为引擎口径的采样器：

1. 在精灵缩放/自定义尺寸路径上实现 GPU 风格双线性采样
   （半像素纹理中心、clamp-to-edge、不做预乘）。
2. 用 `tests/engine_baseline.py` 对「CUSTOM 尺寸与缩放精灵」相关用例做 A/B：
   替换前后 MAE 必须整体下降，且不得让原本一致的用例变差。
3. 该线与 Skia 文本后端相互独立，可先做、先收敛。

## 5. 边界说明

- 以上为**证据-supported 的机制判断**，尚未逐帧复现引擎采样结果，故不宣称「换成 GPU
  双线性即可归零」。是否收敛需以 A/B 实测为准。
- 本节只覆盖非文本残差；文本残差仍以 `IMPLEMENTATION_PLAN.md` 第 9 节与阶段 1 为准。
