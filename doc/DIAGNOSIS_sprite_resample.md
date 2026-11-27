# 非文本残差诊断：精灵重采样口径

日期：2026-09-28
依据：`M:/prefab_cpp_baseline/full/report.json`（2655 例全量基线）
相关：`archive/IMPLEMENTATION_PLAN.md` 第 9.4 节（文本/非文本分层证据）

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
- 本节只覆盖非文本残差；文本残差仍以 `archive/IMPLEMENTATION_PLAN.md` 第 9 节与阶段 1 为准。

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

## 9. 根因定位：非整数四边形几何（证据优先，2026-09-28）

第 8 节之后改为「先取证、再改代码」，对一个反例
（`Task/WidgetOldDialogueItemShell`，单节点 `ImgIcon`）做逐像素定位。

### 9.1 取证过程与关键修正

1. **先发现自己的度量口径有问题**：用整图 RGBA MAE 对比时，透明像素的 RGB 在我们
   输出里被乘 alpha 归零、而在纹理里非零，把指标灌水到 40+。改为「只在双方都可见的
   像素上比 RGB、在可见并集上比 alpha」后才有可比性。
2. 用 `query` 取到该节点的精确事实：内容尺寸 44×44、`scale=0.8`、世界包围盒
   35.2×35.2；精灵帧 44×44（`trimX/Y` 与 plist 的 `{{413,263},{44,44}}` 一致）。
3. 世界包围盒换算到屏幕：四边形为 `x∈[800.4,835.6)`、`y∈[414.4,449.6)`——
   **宽高是 35.2，不是 35**；而当前实现是 `round(35.2)=35` 的整数尺寸图像贴到整数位置。

### 9.2 判定性实验（同区域、同度量）

| 候选 | alpha MAE（可见区） |
|---|---|
| 现有做法：35×35 整数图像 + 整数落位 | 15.68 |
| 按 35.2 非整数四边形逐 fragment 采样 | **0.14** |
| 同上再加边缘覆盖率加权 | 0.92 |

（前者与我们自身输出一致到 15.675 vs 15.679，说明重建忠实。）

**结论：残差根因是把目标尺寸取整成整数图像再整数落位；引擎是按非整数四边形几何光栅化。**

### 9.3 实现与全量 A/B

新增 `raster_image.drawSpriteFused(image, frame, left, top, width, height, r, g, b, opacity)`：
按屏幕空间四边形把目标像素中心映射回纹理，双线性采样（clamp-to-edge）+ tint + 770/771
混合一次算完，单次量化。接入 `--sprite-sampler engine-quad`。

适用范围经实测收紧到：**`_type=0`(SIMPLE) 且节点世界尺寸非整数**、轴对齐、无旋转、
无裁剪、无负缩放。理由见 9.4。

反例单点效果：可见区 rgbMAE **16.31 → 0.083**、alphaMAE **15.67 → 0.030**。

全量 2655 例（相对 `engine`）：

| 方案 | MAE 总和 | 改善 / 回归 | 最大回归 |
|---|---|---|---|
| `engine`（朴素采样，基准） | 5530.12 | — | — |
| `engine-quad`（仅 SIMPLE） | 5137.46 | 813 / 346 | **+29.89** |
| `engine-quad`（SIMPLE + 尺寸非整数） | 5381.00 | 241 / 9 | **+0.043** |

三档的整图完全一致数均为 403（未破坏任何原本一致的用例）。

**默认值取第三档**（`--sprite-sampler engine-quad`，SIMPLE + 尺寸非整数），
因为它在保持净改善（−149）的同时把最大回归压到 0.043；第二档虽然总收益更大
（−393），但存在单例 +29.9 的异常。

### 9.4 未解决的子问题（有证据，未定论）

第二档的异常用例 `Chat/WidgetChatSettingAlpha`：节点 `ImgVolumeAdjustment`
盒子 400×5、锚点 (0,0.5)、世界包围盒 y=-48.5。按非整数四边形算出的行区间是
493..497，而引擎与旧路径（整数落位）都是 494..498——**差一整行**。
即：该例引擎的四边形落位看起来是「吸附到像素网格」的，而 9.1 的反例引擎却是
「保留非整数落位」。两者不能同时用「保留/取整」一个规则解释。

因此当前只对**尺寸非整数的 SIMPLE 精灵**启用（该类已由 9.2 判定性实验验证），
尺寸为整数时退回原有路径。**引擎四边形落位的确切取整规则仍未确定**，需要更多
取证（下一批反例应优先挑"尺寸整数但落位非整数"的精灵）。

### 9.5 结论

- 精灵缩放/CUSTOM 尺寸残差的主要根因已定位并修复：**非整数四边形几何**，
  而非采样核、mip、预乘或中间量化（这些已在第 8 节逐项排除）。
- 默认配置相对最初基线的变化：可见并集 RGB MAE 均值 2.121 → ~2.027，
  整图完全一致 403 例不变，241 例改善；文本残差仍待 Skia 后端处理（阶段 1 后续）。

## 10. 四边形落位规则：细条例外（2026-09-28）

第 9.4 节遗留的异常例 `Chat/WidgetChatSettingAlpha`（`ImgVolumeAdjustment`，
盒子 400×5，锚点 (0,0.5)）继续取证。

### 10.1 先排除「布局误差」这一解释

用 `compare --cocos-state M:/png/Chat/WidgetChatSettingAlpha.state.json` 与引擎态对比：
`mismatchCount=0`，但覆盖项里有 `trsPositionConvention`（9 个节点）——位置可能未被比较，
所以不能据此下结论。于是直接逐节点比对本工具 layout 与引擎 `state.json` 的本地坐标：
**9 个节点全部 `d=(0.0,0.0)`，包括该细条自身**。因此不是我们的布局偏差。

### 10.2 引擎在该例确实是像素对齐的

引擎渲染出来的高 alpha 行是 494..498（5 行，均匀），行 493 与 499 接近背景值——
**没有**边缘半覆盖的痕迹，说明引擎的四边形是 `[494,499)`（对齐到整数）。
而按世界几何算出的四边形是 `[493.5,498.5)`（非整数）。
这与 9.2 节的反例（`ImgIcon`，35.2 非整数尺寸，引擎保留非整数落位）**方向相反**。

### 10.3 判据：尺寸整数 + 细条 → 退回原路径

逐档量化「整数尺寸也走四边形」的影响（子集 1292 例）：

| 档位 | 受影响用例 | 改善 / 回归 | 净 MAE |
|---|---|---|---|
| 整数尺寸也走四边形 | 873 | 510 / 363 | **−195.6** |
| 其中回归幅度 < 0.1 的 | — | — | 358 / 363 |

即：整数尺寸的精灵**绝大多数**在四边形路径下变好（Mahjong 族 −7 ~ −8），
只有极少数细条类变差。结合 10.2 的观测，加入判据：

> 需要四边形路径的条件 = 尺寸非整数（已由 9.2 验证）
> **或** 尺寸为整数且两轴都 ≥ 8px；
> 细条（任一轴 < 8px）且尺寸为整数时退回原路径（引擎在该情形下吸附像素网格）。

### 10.4 全量结果（2655 例，相对 `engine` 基准）

| 方案 | MAE 总和 | 改善 / 回归 | 最大回归 |
|---|---|---|---|
| `engine`（基准） | 5530.12 | — | — |
| 四边形（仅 SIMPLE，无细条例外） | 5137.46 | 813 / 346 | +29.89 |
| 四边形（SIMPLE + 尺寸非整数） | 5381.00 | 241 / 9 | +0.043 |
| **四边形（SIMPLE + 尺寸非整数 或 粗尺寸）** | **5098.12** | **809 / 339** | **+0.289** |

当前默认即第三行方案。要点：

- 相对 `engine` 基准 **−432.0**（比"无细条例外"那档的 −392.7 还多）；
- **最大回归压到 +0.289**，唯一的 +29.89 异常消失，且该例本身反而从 6.84 改善到 6.44；
- 整图完全一致仍为 403，未破坏任何原本一致的用例；
- 可见并集 RGB MAE 均值 2.121（最初基线）→ **1.920**。

### 10.5 边界与未解点

- 「细条阈值 8px」是**由实测得出的经验判据**，不是从引擎源码推出的规则；
  它是可证伪的——若发现反例（<8px 但引擎保留非整数落位，或 ≥8px 但引擎吸附），
  应据实调整或替换为真正的规则。
- 引擎内部确切的四边形取整规则仍未确定；已知的两种观测（大尺寸保留非整数、
  细条吸附整数）目前用一个阈值分开，机制层面仍是开放问题。
- 九宫格/平铺/填充仍不走四边形路径（引擎按多个四边形绘制），属后续工作。

## 11. 九宫格多四边形：尝试后回退（负结果，2026-09-28）

### 11.1 做法

把融合绘制泛化为 `raster_image.drawSpriteFusedRect(base, frame, srcX, srcY, srcW, srcH,
dstX, dstY, dstW, dstH, ...)`（源矩形 → 目标四边形，采样时按整张帧 clamp-to-edge，
与 GPU 采样整张贴图一致），并让带边框的 `_type=1`(SLICED) 走 9 个 patch 四边形：
目标边按节点世界缩放取**非整数**，源边取帧内像素，边框超出盒子时按参考实现的收缩口径
等比缩小。`_type=0` 仍走单四边形。

`drawSpriteFusedRect` 保留在 `raster_image` 中（是通用原语）；但**渲染主流程未启用**。

### 11.2 结果：整体变差，故回退

全量 2655 例（相对当前默认 `quad_full3`）：

| 指标 | 值 |
|---|---|
| 改善 / 回归 / 不变 | 387 / 151 / 2117 |
| 可见并集 RGB MAE 总和 | 5098.12 → 5183.66（**+85.55**） |
| 整图 RGBA 完全一致 | 403 → **402（破坏 1 例）** |
| 最大回归 | **+16.79**（`Home/HomeMatch/WidgetRightPopRanking`） |

回归 top：+16.79 / +15.31 / +14.99 / +12.73 / +12.44 / +10.69——量级远超此前所有档位。
按第 4 节的验收门槛（整体下降、不得破坏原本一致的用例），**该实现不成立，已回退**。

回退后已核对：`Bag/PanelBag` 与 `Shopping/Exterior/WidgetSuitItem` 的输出与
回退前 `quad_full3` **逐字节一致**，确认回到已验证状态。

### 11.3 为什么可能错（未验证的猜测）

以下只是候选解释，**均未验证**，不应作为结论：

1. **采样 clamp 范围**：本实现按整张帧 clamp（模拟 GPU 采样整张贴图），patch 边缘会取到
   相邻内容（bleeding）；如果引擎实际把每个 patch 当独立贴图，就会系统性偏差。
2. **边框换算口径**：本实现用 `border × 节点世界缩放` 得到目标边；Cocos 2.4.9 的
   `leftWidth/rightWidth` 还有一层相对 `sizeMode`/原图尺寸的换算，可能不是这个口径。
3. **收缩口径**：边框超出盒子时的等比缩小方式（`min(1, dst/(bl+br))`）是照搬参考实现
   的整数版本，未必等于引擎行为。

### 11.4 结论与下一步

- 九宫格这条路**暂时关闭**，当前默认仍是第 10 节验证过的方案
  （`quad_full3`：MAE 总和 5098.12、最大回归 +0.289、完全一致 403）。
- 若要做，正确做法是先在**单个九宫格节点**上把 9 个 patch 的目标矩形与源矩形逐项取证
  （用 `query` 取边框、帧尺寸、节点框，再把引擎 PNG 的 patch 边界逐像素测出来），
  确认口径后再改代码，而不是照搬参考实现的整数版本。

## 12. 头部残差的结构诊断：两类残差（2026-09-28）

起因：`Chat/FriendTalk/WidgetTalkNoticeCommentCell` 的可见像素数我们 85,828 / 引擎 45,965
（多 87%）。用 `--no-text` / `--no-sprites` 消融后定位到**文本层**：

| 渲染 | 可见像素 |
|---|---|
| 引擎 | 45,965 |
| 我们（全量） | 85,828 |
| 我们 `--no-text` | **44,988**（≈ 引擎） |
| 我们 `--no-sprites` | 52,440 |

即精灵层与引擎几乎一致，多出的 ~40k 全部来自文本层。

### 12.1 状态比较：105 处不一致，全部源自一个节点

`compare --cocos-state`：`mismatchCount=105`
（`world:selfBoundingBox` 39、`world:matrixXY` 37、`activeInHierarchy` 22、`position` 3 …）。

逐节点比对后确认**唯一根因**是 `LayoutComment/WidgetTalkEdit` 的激活态：

| 来源 | WidgetTalkEdit | WidgetOther |
|---|---|---|
| prefab 序列化 `_active` | **true** | false |
| 引擎态 `active` | **false** | true |
| 本工具 | true | false |

两边的 `sourceId`→名字映射一致（49=TalkEdit、143=WidgetOther），**不是配对错位**。
该子树 ~21 个后代因此连带的 `activeInHierarchy` 不一致，根节点 Layout 高度随之被撑高
（引擎 248 / 我们 338），于是 37~39 个节点的世界矩阵与包围盒也跟着偏。

该 prefab 含 26 个 `cc.LuaVariable` 与 16 个 `cc.SpriteExt`，但这两个节点上**没有**绑定，
即 **prefab 本身没有表达这个激活规则**——引擎参考态包含了编辑器/运行时施加的状态。

### 12.2 对最差 10 个用例做状态比较

| 用例 | mismatch | 类别 |
|---|---|---|
| `WidgetCarTypeCell` | 18 | spriteFrame:uuid×6、active×2、name、contentSize、extra node… |
| `WidgetTalkNoticeCommentCell` | 105 | 见 12.1 |
| 其余 **8 个** | **0** | 状态完全一致 |

关键结论：**最差 10 个里有 8 个状态逐项一致**。也就是说这 8 个用例的像素残差
**不是布局/状态问题，而是绘制层问题**（文本栅格化等）——这才是 Skia 的适用面。

### 12.3 `WidgetCarTypeCell`（全库最差，MAE 81.86）另有性质

`compare` 的 examples 显示同一 `sourceId=40` 上：

- 引擎 `name = "LabelCarName"`，我们 `name = "Eff_CarBattle"`；
- 引擎 `position = (-14.908, -16.964)`、`contentSize = 18×20`，我们 `(1.106, 0)`、`0×0`；
- 另有 `cc.SpriteExt:sync`、`active` 差异。

同一对象标识上出现**不同的节点名与内容**，指向引擎参考态里这段内容已被替换
（该 prefab 走 Lua 动态控件/变量替换），而静态渲染只能画出 prefab 里的原始节点。

### 12.4 由此修正的路线判断

残差分两类，处理方式不同：

- **A 类：状态一致、纯绘制残差**（最差 10 个里占 8 个）→ 文本栅格化问题，
  是 Skia 后端的目标；量级上 Skia 在 RichText 用例能把 1.18 降到 0.47。
- **B 类：参考态包含 prefab 未表达的状态**（激活态、动态控件替换）→ 静态渲染
  无法复现，需要复刻编辑器/Lua 的应用语义。**这类不是 Skia 能解决的**，
  也不是"渲染 bug"；在动手前必须先确认这类用例在语料中的占比。

### 12.5 下一步

1. 先量化 B 类占比：对全量语料跑状态比较，统计 `active`/`name`/`contentSize`
   等类别的不一致率（这决定了"引擎像素对齐"这个目标到底有多少是可达的）；
2. 对 A 类再定 Skia：先用已验证的对照方法（Python+Skia vs Python+Pillow vs 我们）
   在 A 类样本上量出天花板，再决定是否引入 Skia 及采用哪个里程碑；
3. B 类若占比可观且业务上需要，应单独立项研究 `cc.LuaVariable`/`cc.SpriteExt`
   与动态控件的应用语义，而不是塞进渲染管线。

## 13. 全量状态普查：B 类只占 0.45%（2026-09-28）

新增 `tests/state_survey.py`：对全量语料逐个跑
`compare --cocos-state M:/png/<rel>.state.json <prefab>`，聚合不一致类别，
并与像素基线报告交叉分档。

### 13.1 结果

| 指标 | 值 |
|---|---|
| 用例数 | 2655（全部执行成功） |
| **状态与引擎完全一致** | **2643（99.55%）** |
| 状态不一致 | **12（0.45%）** |

按可见并集 RGB MAE 分档看「状态不一致」占比：

| MAE 档 | 用例数 | 状态不一致 | 占比 |
|---|---|---|---|
| ==0 | 404 | 1 | 0.25% |
| (0,0.1] | 192 | 0 | 0.00% |
| (0.1,0.5] | 565 | 1 | 0.18% |
| (0.5,1] | 373 | 2 | 0.54% |
| (1,2] | 438 | 3 | 0.68% |
| (2,5] | 409 | 2 | 0.49% |
| **>5** | 274 | 3 | **1.09%** |

**每一档里状态不一致都 ≤1.09%**：像素残差基本不由状态分歧解释。

### 13.2 那 12 个 B 类用例

| mismatch | MAE | 用例 |
|---|---|---|
| 18 | **82.337** | `PvP/PVPCAMP/CampUnify/WidgetCarTypeCell` |
| 105 | **33.093** | `Chat/FriendTalk/WidgetTalkNoticeCommentCell` |
| 1149 | 5.651 | `PvP/PVPCAMP/CampUnify/WidgetCampMap` |
| 6 | 3.358 | `Chat/Homepage/WidgetLayoutActionGroup` |
| 2 | 3.031 | `MainCity/Focus/WidgetTargetSpecialListCell` |
| 1 | 1.752 | `Public/WidgetItemTipContent1` |
| 1 | 1.452 | `PvP/PVPCAMP/CampUnify/WidgetGangFightRankCell` |
| 2 | 1.011 | `PvP/PvPJJC/PvPJJCReview/WidgetJJCReviewHP` |
| 1 | 0.750 | `HuaELou/WidgetChasingStar` |
| 367 | 0.648 | `MainCity/PanelSystemMenu` |
| 39 | 0.257 | `PvP/PvPJJC/PvPJJCReview/PanelPvPJJCReview` |
| 1 | 0.000 | `PvP/PVPCAMP/CampUnify/WidgetCampHeroRankCell`（状态不一致但像素完全一致） |

真正有像素影响的只有 3 个（82.3 / 33.1 / 5.7），其余 ≤3.4。

### 13.3 由此定论

- 第 12.4 节担心的「参考态不可复现」**不是普遍问题**：B 类只占 0.45%，
  其中影响显著的就 3 个用例。**「引擎像素对齐」这个目标总体是可达的**，
  不需要为此重新定义成功标准。
- 残差主体是**A 类：状态一致下的绘制残差**。这正是 Skia 后端的适用面。
- 一处自洽校验：最差文本用例 `WidgetTalkNoticeCommentCell`（MAE 33.09）
  **恰好是 B 类**——所以 Skia 在该例几乎没用（33.09 → 30.95）是合理的，
  它的残差主要由状态分歧（`WidgetTalkEdit` 激活态）造成，不是字型问题。

### 13.4 结论与下一步

1. B 类（12 例）**单独立项**：需要复刻编辑器/Lua 对 `cc.LuaVariable`/`cc.SpriteExt`
   的应用语义，或按业务确认这 3 例是否可接受为已知例外。**不塞进渲染管线。**
2. A 类是主战场，转入 Skia：先在**状态一致**的文本用例上量天花板
   （已有一个干净数据点：`Public/WidgetItemTipContent13` 状态一致，
   Python+Skia 1.18 → 0.47，约 −60%），再据实测决定里程碑与引入方式。

## 14. Skia 天花板实测：A 类文本残差约 −42%（2026-09-28）

新增 `tests/skia_ceiling.py`：在**状态与引擎一致**（A 类）的文本用例上做三方对照——
Python 预览工具（Skia 文本 worker）、同一工具加 `PREFAB_PREVIEW_DISABLE_SKIA=1`
（Pillow 回退）、以及本工具，分别对引擎参考 PNG 计分。

取 A 类中年可见并集 RGB MAE 最高的 12 个文本用例（`--min-mae 1.0`，已排除 13.2 节的
12 个 B 类用例）：

| 用例 | Pillow（=我们） | Skia | 改善 | Skia 残差 |
|---|---|---|---|---|
| `Loading/PanelDownload` | 17.204 | 2.623 | −84.8% | 2.62 |
| `Character/OutFitPreview/WidgetOutfitGroupBagCell` | 31.804 | 8.502 | −73.3% | 8.50 |
| `Bahuang/WidgetBahuangAward` | 21.417 | 5.898 | −72.5% | 5.90 |
| `Camera/WidgetRenownFriendAction` | 22.658 | 7.498 | −66.9% | 7.50 |
| `Mahjong/WidgetMyInfoTotal` | 17.214 | 6.277 | −63.5% | 6.28 |
| `Benefits/WidgetBPRewardDetailCell` | 20.083 | 8.523 | −57.6% | 8.52 |
| `Skill/SkillNew/WidgetSkillAttributeCell` | 23.760 | 14.855 | −37.5% | 14.86 |
| `MainCity/WidgetRichTextOtherDescribe` | 18.860 | 14.815 | −21.4% | 14.82 |
| `PvP/.../WidgetTogJJCPlayerTitleCell` | 23.251 | 18.602 | −20.0% | 18.60 |
| `Renown/WidgetRenownStoreDescribe` | 28.175 | 24.865 | −11.7% | 24.86 |
| `GameSettings/PanelMarginSetUp` | 26.933 | 24.070 | −10.6% | 24.07 |
| `QiYu/WidgetNotes` | 18.839 | 18.839 | **+0.0%** | 18.84 |
| **合计** | **270.198** | **155.368** | **−42.5%** | |

分布：均值 22.52 → 12.95（中位数 22.04 → 11.67）；**6/12 用例改善 ≥50%**，
**4/12 改善 <20%**（其中一个完全无变化）。

**前提校验**：12/12 用例上本工具与 Pillow 回退路径计分一致，说明我们的
`ITextRaster`/FreeType 后端确实忠实复现了 Pillow 口径，换后端是可控的替换。

### 14.1 结论

- **Skia 值得引入**：A 类文本残差整体可降约 42%，部分用例降 70~85%。
- **但不是万能**：Skia 后仍有 2.6~24.9 的残差；4/12 用例几乎不获益
  （`QiYu/WidgetNotes` 为 0%——需单独查该用例是否根本没走 Skia 路径，
  例如 RichText 短片段回退或位图字体）。
- 引入后应逐档复测，并把「Skia 改善 <20%」的这批单独建组，别默认 Skia 会解决它们。

### 14.2 引入方式建议（对应可行性报告第 2 节方案 A/B）

采用 **B（预编译二进制）**，理由：

1. 方案 A 需要 MSVC + depot_tools + gn/ninja；**本机三者皆无**
   （`cl` 不在 PATH、无 vswhere/VS、无 gn/ninja），要新建数 GB 工具链并维护第二套构建；
2. 接口已就位（`ITextRaster` + `createTextRaster` 工厂），换后端是隔离改动；
3. 里程碑可用本机已安装的 `skia-python`（免费）先量——本节的测量正是用它做的；
   若其输出与引擎的贴合度不足，再换最接近的里程碑。

**下一步**：确定具体二进制来源与版本，再实现 `skia` 后端并用本节脚本复测；
同时把「Skia 改善 <20%」的用例单独建组排查。

## 15. Skia 后端选型落地：SkiaSharp native（2026-09-28）

按第 14.2 节的建议采用**预编译二进制**，实测确认可用的方案与版本。

### 15.1 为什么不用现成的 Skia

- `skia-python 144.0.post2` 的 `skia.cp314-win_amd64.pyd`（14.5 MB）经字符串扫描确认
  **静态链接**：只依赖系统 DLL 与 `python314.dll`，**没有可再链接的 Skia DLL**，
  导出的只有 `PyInit_skia`。所以拿不到 m144 的库直接给 C++ 用。
- 方案 A（源码构建）本机不可行：无 MSVC（`cl` 不在 PATH、无 vswhere/VS）、
  无 depot_tools/gn/ninja。

### 15.2 选定：SkiaSharp.NativeAssets.Win32 4.152.1

- 包：`SkiaSharp.NativeAssets.Win32` 4.152.1（NuGet），
  `runtimes/win-x64/native/libSkiaSharp.dll` = 13,411,640 字节。
- C API 头文件取自 **`mono/skia` 分支 `skiasharp` 的 `include/c/*.h`**（权威声明）。
- 注意：这是 **Skia 152 线**，与 `skia-python` 的 144 线**不同里程碑**——
  必须用第 14 节的同一套对照脚本实测它是否同样贴合引擎；不够好再换。

### 15.3 C API 可用性核对（逐条确认导出）

| 环节 | 符号 | 状态 |
|---|---|---|
| 字体管理器 | `sk_fontmgr_create_default` | 导出 |
| 从字体文件取 typeface | `sk_fontmgr_create_from_file(mgr, path, index)` | 导出 |
| 创建 font | `sk_font_new_with_values(typeface, size, scaleX, skewX)` | 导出 |
| **对齐引擎所需开关** | `sk_font_set_hinting` / `_set_subpixel` / `_set_edging` / `_set_linear_metrics` / `_set_embedded_bitmaps` / `_set_force_auto_hinting` / `_set_baseline_snap` | 全部导出 |
| 度量 | `sk_font_measure_text` / `sk_font_get_widths_bounds` / `sk_font_get_pos` / `sk_font_get_xpos` | 导出 |
| 栅格目标 | `sk_surface_new_raster` / `sk_surface_new_raster_direct` + `sk_surface_get_canvas` | 导出 |
| 绘制 | `sk_textblob_builder_new` → `sk_textblob_builder_alloc_run_text` → `sk_textblob_builder_make` → `sk_canvas_draw_text_blob` | 导出 |
| 画笔 | `sk_paint_new` / `sk_paint_set_antialias` / `sk_paint_set_color` | 导出 |
| 读像素 | `sk_surface_read_pixels` / `sk_surface_peek_pixels` | 导出 |
| 类型查询 | `sk_typeface_unichar_to_glyph` / `sk_typeface_get_units_per_em` | 导出 |

映射到已有的 `ITextRaster::renderMask(fontPath, faceIndex, size, text, anchor, strokeWidth,
strokeFilled, startX, startY, out, err)` 是完整的：**字体文件→typeface→font→surface→canvas→
textblob→画到 surface→读回灰度**，所需符号一个不缺。

`sk_font_*` 上正好有 Pillow/FreeType 路径没有的**引擎级配置开关**
（hinting/subpixel/edging/linear metrics），这也是 Skia 更贴合引擎的机制来源。

### 15.4 已落地的工程准备

- `third_party/skia-capi/*.h`（13 个头文件，文本，**已入库**）。
- `tools/fetch_skia_native.py`：拉取头文件与 `libSkiaSharp.dll`（幂等、可 `--force`）。
- DLL 放在 `third_party/skia/libSkiaSharp.dll`。**当前被 `.gitignore` 的 `*.dll` 排除**
  （13.4 MB，未入库）。两种取向需要定：
  1. 运行时依赖：构建脚本把 DLL 复制到 exe 同目录，发布时随包分发；
  2. 或对 `third_party/skia/libSkiaSharp.dll` 加白名单入库，换取「clone 即可构建」。

- **加载方式：`LoadLibrary` + `GetProcAddress` 动态解析**。这样构建仍是纯 `zig c++`，
  不需要 import lib、不引入链接期依赖；Skia 缺失时可回退到现有 `freetype` 后端。

### 15.5 下一步

1. 实现 `SkiaRasterBackend : ITextRaster`（动态加载 DLL，按 15.3 的调用链生成掩码），
   注册为 `--text-backend skia`，默认仍为 `freetype`；
2. 用 `tests/skia_ceiling.py` 同一口径复测：对比 `freetype` / `skia` / 引擎，
   确认 Skia 152 线是否达到第 14 节用 144 线量出的 −42.5%；
3. 达标则切默认并回归全量；不达标再评估里程碑。

## 16. Skia 文本后端落地：A 类残差减半（2026-09-28）

### 16.1 实现

新增 `src/text_raster_skia.{h,cpp}`，实现 `ITextRaster` 并注册为 `--text-backend skia`：

- **动态加载**：`LoadLibraryW` + `GetProcAddress` 解析 26 个 `sk_*` 符号，
  查找顺序为 `PREFAB_PREVIEW_SKIA_DLL` → exe 同目录 → `skia/` → `third_party/skia/`
  → `../third_party/skia/`。构建仍是纯 `zig c++`，无 import lib、无链接期依赖。
- **口径复刻 `skia_worker.py`**：typeface←文件、`setSubpixel(true)` /
  `setEdging(AntiAlias)` / `setHinting(Normal)`；描边用 `Stroke` 样式、
  `StrokeWidth = stroke*2`、`Join=Round`，**先描边后填充**。
- **定位仍在组装层**（advance 由自有度量给出）——与本工具既有「逐簇绘制」结构一致，
  Skia 只负责「一个簇 → 灰度掩码」。
- 掩码由 `sk_font_get_widths_bounds` 定框（含 start 小数偏移与描边余量），
  与 Pillow `getmask2` 的 (mask, offset) 语义对齐。
- 失败（DLL 缺失/符号不全/字体打不开）**不静默降级**：请求 `skia` 时明确报错。

### 16.2 与 Python Skia 的四方对照（12 个 A 类文本用例）

| | 合计可见并集 RGB MAE |
|---|---|
| 我们的 freetype | 270.20 |
| **我们的 skia** | **158.53（−41.3%）** |
| Python+Skia（144 线，参照） | 155.37 |

我们与 Python Skia 只差 **+2.0%**，多数用例逐值吻合到 0.01 以内
（`Loading/PanelDownload` 2.623 完全一致、`Mahjong/WidgetMyInfoTotal` 6.277 一致、
`MainCity/WidgetRichTextOtherDescribe` 14.815 一致、`QiYu/WidgetNotes` 18.839 一致）。
👉 **说明里程碑差异（152 线 vs 144 线）在本语料上不构成问题。**

唯一明显偏离：`Character/OutFitPreview/WidgetOutfitGroupBagCell` 11.53 vs 参照 8.50（+3.0），
待查。

### 16.3 全量结果（2655 例，相对 freetype 默认）

| 指标 | freetype | **skia** |
|---|---|---|
| 可见并集 RGB MAE 总和 | 5098.12 | **2581.45（−49.4%）** |
| 均值 | 1.920 | **0.972** |
| 改善 / 回归 / 不变 | — | **2028 / 69 / 558** |
| 整图 RGBA 完全一致 | 403 | **403（未破坏）** |
| MAE ≤ 1.0 的用例数 | 1534 | **1976** |
| MAE ≤ 0.1 的用例数 | 596 | **731** |
| 耗时 | 362.7 s | **312.4 s（更快）** |

相对最初基线：**MAE 均值 2.121 → 0.972**。

### 16.4 回归分析（69 例）

- 仅 **2 例**是 B 类（状态不一致），其余是绘制层差异；
- 幅度：> +1.0 的 10 例、> +0.5 的 18 例、**≤ +0.1 的 33 例**；
- **「原本完全一致」的用例一个都没被破坏**；
- 值得单独建组的一簇：`Chat/WidgetPaste`、`Chat/WidgetCopy`、
  `Shopping/BulidFace/WidgetCopyColor`、`Life/Read/PanelBookcopy`
  ——名字都含 Copy/Paste，怀疑共用某种特殊文本用法（待查）。

### 16.5 现状与待决

- 默认仍是 **`freetype`**；`skia` 为显式选项。切换默认需要先定 DLL 的分发方式：
  1. **入库** `third_party/skia/libSkiaSharp.dll`（13.4 MB，目前被 `.gitignore` 的
     `*.dll` 排除），换取「clone 即可用」；
  2. 或保持运行时依赖：构建/发布脚本把 DLL 复制到 exe 同目录，缺失时报错。
- 待查清单：
  1. `WidgetOutfitGroupBagCell`（与 Python Skia 差 +3.0）；
  2. 10 个回归 > +1.0 的用例（尤其 Copy/Paste 簇）；
  3. B 类 12 例（另立项）。

## 17. Skia 设为默认文本后端（2026-09-28）

### 17.1 DLL 分发方式：随仓入库

按决策把 `third_party/skia/libSkiaSharp.dll`（13,411,640 字节）**入库**：

- `.gitignore` 增加白名单 `!third_party/skia/libSkiaSharp.dll`
  （其余 `*.dll` 仍作为构建产物忽略）；
- 新增 `third_party/skia/NOTICE.txt`：来源（SkiaSharp.NativeAssets.Win32 4.152.1）、
  许可（SkiaSharp MIT / Skia BSD-3）、获取脚本、打包注意（DLL 需与 exe 同目录或其
  `third_party/skia/`、`skia/` 子目录，或由 `PREFAB_PREVIEW_SKIA_DLL` 指定）；
- 好处：clone 即可构建即可用，且默认后端无需额外的获取步骤。

### 17.2 默认切换

`RenderOptions.textRasterBackend` 默认由 `freetype` 改为 **`skia`**；
`freetype` 保留为显式选项（对照与回退）。

**端到端验证**：全量 2655 例用默认参数重跑，与显式 `--text-backend skia` 的结果
**逐值一致**（可见并集 RGB MAE 均值同为 `0.972296207389705`，整图完全一致同为 403，
全部 2655 例成功）；`--text-backend freetype` 仍产出原有输出。

### 17.3 当前引擎对齐基线（默认配置）

| 指标 | 最初基线（freetype+旧采样） | 现在（默认） |
|---|---|---|
| 可见并集 RGB MAE 均值 | 2.121 | **0.972** |
| 可见并集 RGB MAE 总和 | 5632.5 | **2581.4** |
| 整图 RGBA 完全一致 | 403 | 403 |
| MAE ≤ 1.0 的用例数 | 1056 | **1976** |
| MAE ≤ 0.1 的用例数 | 526 | **731** |
| 全量耗时 | 317.6 s | 312.4 s |

### 17.4 仍未收敛的部分

1. **10 个回归 > +1.0 的用例**（相对 freetype），其中一簇名字含 Copy/Paste
   （`WidgetPaste`、`WidgetCopy`、`WidgetCopyColor`、`PanelBookcopy`）——待查；
2. `Character/OutFitPreview/WidgetOutfitGroupBagCell` 与 Python Skia 差 +3.0——待查；
3. **B 类 12 例**（参考态含 prefab 未表达状态）——需单独立项，非渲染问题；
4. 九宫格/平铺/填充的四边形绘制未覆盖（第 11 节负结果，需先取证再改）。

## 18. Skia 回归用例诊断（2026-09-28）

第 16.4 节的 69 例回归里，> +1.0 的有 10 例。取 `Chat/WidgetCopy`（+1.90）细查：

### 18.1 差异分两部分

| 部分 | 现象 | 与文本后端的关系 |
|---|---|---|
| 行 `y=448`、`x∈[720,869]`（160 px） | 我们 `(153,221,240,240)` vs 引擎 `(159,229,249,250)`，**整行均匀偏暗约 4%** | **无关**：`freetype` 与 `skia` 两侧**逐像素完全相同**（该行 sk 更差 0 处、更好 0 处） |
| 其余可见像素的 RGB | alpha 一致、RGB 不同 | 有关：见 18.2 |

该行落在 `ImgBg`（screen `[720.4,409.5]-[880.4,449.5]`，160×40，`cc.Sprite`+`cc.SpriteExt`）的底边附近，
属于**精灵侧**的差异（另一条独立的残差线索），两种文本后端都偏同一方向。

### 18.2 为什么 alpha 相同而 RGB 不同

该区域背景**不透明**（`dst.a = 255`）。合成公式下
`out.a = src.a + dst.a*(1-src.a)` 恒为 255，**任何覆盖率变化都不会体现在 alpha 上**，
只会通过 `out.rgb = src.rgb*src.a + dst.rgb*(1-src.a)` 体现在 RGB。
因此「alpha 相同、RGB 不同」正是**字形覆盖率差异**的表现。

结论：这 10 例的回归是**逐字形的栅格化差异**——在这些特定字形上，引擎恰好更接近
Pillow/FreeType 而不是 Skia，而不是本工具 Skia 接入的错误。

### 18.3 处理建议

- 不为逐个字形的巧合做特例补偿（与项目既有原则一致：不做 per-prefab/per-glyph 补偿）。
- 现状可接受：这些回归幅度为 +1.0 ~ +8.7，而本次改动整体收益是 **−2516.7**；
  且 69 例回归中 33 例 ≤ +0.1，无一破坏原本完全一致的用例。
- 若要进一步收敛，可试的**通用**旋钮（不针对单例）：
  `sk_font_set_hinting`（Normal/Slight/None）、`sk_font_set_edging`
  （AntiAlias/Subpixel）、`sk_font_set_baseline_snap`、`sk_font_set_subpixel` 的组合，
  用同一 A/B 工具全量复测选优。这是与 18.2 的机制直接对应的实验。

### 18.4 另一条独立线索（精灵侧）

18.1 中那 160 px 的「均匀偏暗 4%」与文本无关，属精灵/合成侧残差。
`WidgetContentCell_L`（+3.57）也是 alpha MAE 从 9.77 升到 21.4 且差异范围很大，
需要单独看。这类应并入「精灵侧未收敛项」统一排查，不与文本后端混在一起。

## 19. 当前残差构成（默认 skia，2026-09-28）

对默认配置的全量结果按「是否含文本组件」分层：

| 分层 | 用例数 | 完全一致 | MAE 总和 | 均值 | 中位数 | 最大 | MAE>1 的用例 |
|---|---|---|---|---|---|---|---|
| 不含文本组件 | 240 | 147 | **29.8（1.2%）** | 0.124 | 0.000 | 8.04 | 8 |
| 含文本组件 | 2415 | 257 | **2551.7（98.8%）** | 1.057 | 0.424 | 82.49 | 671 |

对照第 9.4 节（引入 Skia 前）：不含文本层的 MAE 均值 0.769 → **0.124**，
说明精灵侧本身已接近收敛；**99% 的残差集中在含文本的用例上**。

含文本用例里：MAE>1 的 671 个、>2 的 331 个、>5 的 94 个，中位数仅 0.424
——**主体是一条由逐字形微小差异构成的长尾**，头部少数大值来自：

1. **B 类 12 例**（最大 82.49 = `WidgetCarTypeCell`，参考态含 prefab 未表达状态）；
2. 第 16.4 节的 Copy/Paste 簇与 `WidgetContentCell_L` 等约 10 例；
3. 精灵侧少量「四边形末行采样」类差异（如第 18.1 节那 160 px，两后端都偏同一方向）。

### 19.1 结论与优先级建议

- 精灵侧已基本解决（残差总和 29.8，占 1.2%），继续投入性价比低。
- 剩余 98.8% 在文本层长尾：**这部分的"完全归零"需要复刻引擎自身的栅格化器**，
  在只有参考 PNG 的条件下属于不可验证收敛的长尾。
- 因此建议**先与你定义验收线**（例如：均值 MAE < 1.0、或 MAE ≤ 1.0 的用例占比 ≥ X%、
  或「头部 N 例逐一评审」），再决定是继续压长尾还是转入阶段 2 的功能移植。
- 可继续做、且仍有明确收益的：B 类 12 例（业务上确认或复刻 Lua 语义）、
  约 10 例大值文本用例的逐一取证。

### 19.2 当前总体指标（默认配置）

| 指标 | 最初基线 | 现在 |
|---|---|---|
| 可见并集 RGB MAE 均值 | 2.121 | **0.972** |
| MAE 总和 | 5632.5 | **2581.4** |
| MAE ≤ 1.0 的用例数 | 1056 | **1976** |
| MAE ≤ 0.1 的用例数 | 526 | **731** |
| 整图 RGBA 完全一致 | 403 | **403** |

## 20. 长尾逐一取证：撞上「引擎栅格化器」墙（2026-09-28）

按第 19 节的优先级，取当前最差且状态一致的用例
`Renown/WidgetRenownStoreDescribe`（MAE 24.87，非 B 类）做逐项取证。

### 20.1 事实：布局与 advance 完全一致，差别只在字形覆盖率

| 检查项 | 结果 |
|---|---|
| 引擎态字符串 vs 我们的 | 一致（含 `%s` 占位与尾部 18 个 `0`） |
| 片段宽度（引擎 `RICHTEXT_CHILD` 尺寸 vs 我们片段） | **130.000 / 26.510 / 384.520 三者完全相同** |
| 行数 / 线宽 | 1 行 / 541.03，一致 |
| 字体解析 | 一致（`assets/Fonts/HYJinKaiJ.ttf`） |
| 墨迹掩膜 IoU（阈值 128） | 0.764，**最佳位移 (0,0)** |
| 并集处 alpha 平均差 | **47.27 / 255（约 18%）** |

即：字形位置正确，**差异是覆盖率的量级差异**——不是错位、不是缺字、不是断行。

### 20.2 可调旋钮逐一实测（12 个文本用例合计 MAE）

| 旋钮 | 结果 |
|---|---|
| hinting = normal / slight / full | 三者**完全相同**（119.36）——无影响 |
| hinting = none | 126.03（更差，个别用例从 6.3 升到 11.6） |
| 掩码 gamma = 1.0 → 2.0 | 138.5 → 143.1 → 152.5 → 163.5 → 174.7 → 184.9（**单调变差**） |
| 采样核变体（第 7 节） | 预乘/mip/截断均无收益 |
| 中间量化（第 8 节） | 无影响 |

**全部为负结果。** 且 SkiaSharp 的 C API 里 `sk_surfaceprops_new` 只有
`flags` / `pixelGeometry`，**没有文本 gamma/contrast 旋钮**。

### 20.3 结论

- 该用例的残差**不是**采样核、量化、hinting、gamma 能解释的，而是引擎自身文本栅格化
  的覆盖率口径与本工具（FreeType / SkiaSharp 两条路）不同；
- 这也解释了为什么 Python 工具（skia-python 144 线）在该例同样只到 24.87：
  **换 Skia 实现并不能消除这层差异**；
- 因此**第 19 节的 C 选项（继续压长尾）在第一个用例上就撞墙**：在只有参考 PNG 的条件下，
  要归零需要复刻引擎自身的文本栅格化器（Chromium/Skia 具体配置），这在当前工具链下不可达。

### 20.4 本轮固化的诊断开关

`src/text_raster_skia.cpp` 新增两个**仅用于 A/B 的环境变量**（默认值等于既有行为，
不改变生产输出）：

- `PREFAB_PREVIEW_SKIA_HINTING` = `normal`（默认）/`none`/`slight`/`full`
- `PREFAB_PREVIEW_SKIA_GAMMA` = `1.0`（默认，不校正）

它们让后续任何人在不改代码的情况下复现本节的两组实验。

## 21. 头部评审包、颜色标签分歧与「语料漂移」事故（2026-09-28）

### 21.1 头部评审包（按 B 方案）

新增 `tests/head_review.py`：对最差 N 例生成可人工评审的材料——
每例一张并排裁剪图（**上=引擎参考**（蓝框）、**下=本工具**（橙框），按差异包围盒裁剪），
外加 `review.json` / `summary.md` 表格（含 MAE、差异像素、最大通道差、B/A 类别、
墨迹掩膜 IoU、最佳位移、墨迹量比、残差性质）。

产物：`M:/prefab_head_review_20260928/`（前 30 例）。

自动判定显示：**30 例中 24 例状态一致（A 类）**，且墨迹量比集中在 0.94~1.08
（无系统性粗细偏向）——即主体是逐字形的覆盖率长尾。有 3 例墨迹轮廓几乎完全重合
（IoU ≥ 0.997）但强度差很大，这类更值得看（见 21.2）。

### 21.2 确实找到并修好了一类真实缺陷（但没有留下）

`Character/Accessory/WidgetDecorationCell`：实心像素上引擎为节点色 `(215,246,255)`，
我们为 `(0,255,0)` 纯绿。原因是 RichText 字符串
`<color=#00ff00>称号示例文字` 的 color 标签**没有闭合**，引擎剥掉标签且**不应用颜色**，
而我们（以及 Python 参考实现）会应用。

按此实现后该例 **8.653 → 0.833**。但同一规则让其它用例变差，反证如下：

| 用例 | RichText 字符串（片段） | 节点色 | 引擎子节点颜色 | 结论 |
|---|---|---|---|---|
| `WidgetDecorationCell` | `<color=#00ff00>称号示例文字` | (215,246,255) | (215,246,255) | 未闭合 → **不应用** |
| `WidgetActivityDetail/RichTextTarget` | `<color=#aed9e0>任务目标1…<color=#aed9e0>` | **白** | (174,217,224) | 未闭合 → **应用了** |

两者规则相反，任何单一判据都会顾此失彼（试过"无闭合即不应用"与"LIFO 配对"两种，
前者让 3~4 例变差，后者让 17 例变差）。**故按证据回退，不硬套规则**；
该缺陷已记录为「引擎未闭合 color 标签的确切语义未定」。

预期收益也很有限：全库里这种「整串仅一个未闭合 color 标签」的写法是少数。

### 21.3 事故：语料库是「活的工作副本」

本轮 A/B 一度出现 17 例回归，其中 `PanelPvPJJCReview` 回归 +5.63。排查过程中发现
**同一份代码（提交 `1ab1c3b`）重建后也复现该差异**，最终定位为：

> `G:/HD/.../assets/Prefab` 下的 **10 个 JJC 相关 prefab 在 15:10~15:11 被改动过**，
> 而基线 PNG 是 14:45 渲染的——是**输入漂移**，与代码无关。

这意味着此前所有 A/B 的结果都可能被输入漂移污染（Python 参考实现的
`render_validation.py` 正是为此对 prefab 字节做了指纹校验）。

**对策（已落地）**：

- `tests/engine_baseline.py`：每个用例记录 `input = {bytes, mtimeNs, sha256}`；
- `tests/compare_baselines.py`：**指纹不同的用例直接排除**在胜负统计之外，
  并单独报告 `input changed: N (已排除，不可比)`。

今后任何 A/B 都应先看这一行，避免把资源漂移误判成代码改动的影响。

### 21.4 本轮净结果

- 未改动生产行为（颜色规则已回退，默认仍是 skia + 非整数四边形）；
- 新增两个可复用工具：头部评审包 `head_review.py`、输入漂移防护；
- 固化一条重要运维结论：**对齐验证必须在输入冻结的前提下进行**。
