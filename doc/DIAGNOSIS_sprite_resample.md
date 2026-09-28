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

## 6. A/B 实测结果（2026-09-28）

实现了 `raster_image.resizeBilinearEngine`（GPU 双线性：半像素中心映射、clamp-to-edge、
非预乘、四 texel 加权、`std::round`），并通过
`RenderOptions.spriteSampler` / CLI `--sprite-sampler pillow|engine` 接入精灵缩放路径
（SIMPLE 缩放、CUSTOM 尺寸、SLICED 预缩放与九宫格 patch、TILED 瓦片）。
**默认仍为 `pillow`**，因此默认行为与既有逐字节基线完全一致。

全量 2655 例 A/B（`pillow` → `engine`，工具 `tests/compare_baselines.py`）：

| 指标 | 值 |
|---|---|
| 改善 / 回归 / 不变 | 968 / 210 / 1477 |
| 可见并集 RGB MAE 总和 | 5632.53 → 5530.12（**−102.41**） |
| 整图 RGBA 完全一致 | 403 → 403（不变） |
| 回归幅度 > 0.5 MAE 的用例 | **0** |
| 回归中「原本完全一致」的用例 | **0** |
| 改善 > 1.0 MAE 的用例 | 28（其中 5 例 > 3.0） |

典型改善：`Mahjong/WidgetDownPassMod` 6.72 → **0.04**、
`Mahjong/WidgetLeftRightMod02` 4.72 → 0.06、
`EYaSha/WidgetEYaShaMiddleMapPinCell` 3.06 → 0.02。
说明 3.1 节的判断（CUSTOM/缩放精灵的重采样口径）方向正确。

值得记录的**反例**：3.1 节的样板例 `Task/WidgetOldDialogueItemShell`
（`ImgIcon`，scale 0.8）反而从 16.02 升到 16.31，`PvP/.../WidgetCarTypeCell`
81.86 → 82.33。即**对部分缩放用例，Pillow 的 filtered resize 比朴素 GPU 双线性更接近引擎**——
推测引擎对缩小路径可能启用了 mipmap / 三线性，或对预乘 alpha 采样。这一点尚未验证，
不能据此下结论。

### 门槛判定

按第 4 节的验收要求（整体下降 + 不让原本一致的用例变差）：**通过**
（MAE 总和下降，且 403 个完全一致用例无一被破坏，全部回归幅度 < 0.5）。

但由于仍存在 210 例小幅回归、且反例指向采样模型尚不完备，**暂不切换默认值**。
下一步应在此接口上继续试验：预乘 alpha 域采样、缩小路径的三线性/mip 近似、
舍入方式（`round` / 截断 / `floor(v+0.5)`），再用同一 A/B 工具复测。
