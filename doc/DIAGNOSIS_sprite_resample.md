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

## 7. 采样模型变体对比与默认值决策（2026-09-28）

在 `resizeBilinearEngine` 上实现 4 个引擎口径变体，用 1292 例子集
（1178 例「pillow/engine 有差异」的敏感用例 + 114 例抽样监测，见
`tests/subset_sampler.txt`）做同口径对比：

| 变体 | MAE 总和 | 完全一致 | 相对 pillow 改善/回归 | 破坏的完全一致用例 |
|---|---|---|---|---|
| pillow（历史口径） | 2658.92 | 36 | — | — |
| **engine（直通 alpha + round）** | **2556.51** | 36 | 968 / 210 | **0** |
| engine-mip（缩小加 2x2 盒式 mip 预滤波） | 2566.13 | 36 | 952 / 226 | 0 |
| engine-trunc（直通 alpha + 截断取整） | 2632.15 | 36 | 335 / 864 | 0 |
| engine-premul（预乘 alpha 域采样） | 2680.78 | 35 | 323 / 886 | **1** |

结论：

- **朴素 GPU 双线性（直通 alpha + round）是四者中最优**，也是唯一整体优于 pillow
  且不破坏任何完全一致用例的模型。
- **预乘 alpha 反而比 pillow 更差**（并破坏了 1 个原本完全一致用例），说明引擎确实是
  **非预乘纹理 + 直通 alpha 混合**；这排除了「引擎在预乘域采样」的猜测。
- **mip/三线性近似未带来收益**，说明 3.1 节反例（`WidgetOldDialogueItemShell` 等）
  不是靠加预滤波能解决的。
- 截断取整明显差于四舍五入。

### 默认值决策

将 `RenderOptions.spriteSampler` 默认值由 `pillow` 改为 **`engine`**：

- 依据：以 `M:\png` 为唯一验收基准（第 9 节），engine 模型整体更接近引擎，
  且在五个模型中 MAE 最低、未破坏任何完全一致用例；
- `pillow` 仍可通过 `--sprite-sampler pillow` 选择，用于与 Python 工具对拍（诊断用途）。

### 剩余回归的下一步假设（尚未验证）

210 例小幅回归（全部 < 0.5 MAE）与 3.1 节反例无法用采样核解释。下一步怀疑点在
**管线量化**：当前实现是「缩放 → 着色 → 合成」三步各自量化到 8 位，而引擎是在
着色器里把「采样 + tint + 混合」一次算完、只在写入帧缓冲时量化一次。
若要继续收敛，需要在简单精灵路径上实现**融合的浮点管线**（单一量化点）。
这是一个结构性改动，需先做小范围 A/B 验证再决定是否铺开。

## 8. 融合浮点管线验证：量化假设被否证（2026-09-28）

第 7 节提出的下一个假设是「三步各自量化到 8 位造成误差，引擎只在写入时量化一次」。
据此实现了 `raster_image.drawSpriteFused`：把「双线性采样 + tint + alpha 混合」
放进同一次浮点运算，只在写帧缓冲时量化一次，接入为 `--sprite-sampler engine-fused`
（仅用于轴对齐、无旋转、无裁剪、混合因子 770/771、无负缩放的简单精灵慢路径）。

同子集（1292 例）结果：

| 变体 | MAE 总和 |
|---|---|
| engine（默认，朴素 GPU 双线性） | 2556.51 |
| **engine-fused（融合浮点管线）** | **2560.35** |

差异检查：1292 例中有 **957 例输出确实发生了变化**（说明融合路径被广泛走到，
不是"没生效"），但变化幅度极小（单例 ±0.05 MAE 以内），整体与朴素模型打平、
略差。

**结论：量化假设不成立。** 「缩放 → 着色 → 合成」各自量化到 8 位**不是**残差的主要来源。
这一负结果排除了一个方向，价值在于不必再往浮点融合/精度方向投入。

### 至此已排除的机制

| 机制 | 结论 |
|---|---|
| 采样核：预乘 alpha | 明显更差，排除 |
| 采样核：mip/三线性近似 | 无收益，排除 |
| 采样核：截断 vs 四舍五入 | 四舍五入更优，截断排除 |
| 中间量化（三步 vs 一次） | 无影响，排除 |

### 仍未解释的残差

210 例小幅回归（< 0.5 MAE）与 `WidgetOldDialogueItemShell` 等反例仍未被解释。
继续靠"猜机制再改代码"的效率已经很低，下一步应改为**证据优先**：

1. 选定 1–2 个反例，用既有的消融开关（`--no-text` / `--no-sprites` 及
   `probeSelfImageOnly` / `probeSelfTextOnly` 采集模式）把差异收敛到单个节点/单层；
2. 对收敛出的那一层，直接比对「我们采样的源纹理像素」与「引擎参考区域像素」，
   逐像素定位差异是来自 UV 映射位置、tint 算术、还是混合算术；
3. 只有定位到具体算术环节后再改代码，并用同一 A/B 工具复测。
