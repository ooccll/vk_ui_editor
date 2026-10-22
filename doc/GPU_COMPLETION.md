# GPU 能力补齐与旧引擎像素验收

分支：`feat/gpu-render-completion`。保留 CPU 预览、回退和 CLI 软件渲染；
范围为现有渲染类别、文字基础模块和超大资源，不新增粒子或骨骼动画组件。
保持单 EXE 分发，不自动发布共享库。

最新文字方向已改为游戏客户端效果：GUI 默认 `native`（静态 FreeType + 系统 GDI），取消 Skia 内嵌。
真实游戏输出对拍按用户明确要求暂缓，后续由用户手动验证，详见[原生文字候选方案](NATIVE_TEXT_BACKEND.md)。
下面的 Creator 零差异记录保留为历史诊断，不再作为当前默认文字方案已经通过验收的证明。

当前 SpriteExt 选择：保留游戏侧翻转。旧参考中涉及这些字段的 14 个预制、17 个组件
按[语义差异清单](GPU_SPRITE_EXT_DIFFERENCES.md)单列；其余 2641 个用例的旧口径严格对照仍可用于诊断，
但不要求当前 `native` 文字方案与 Creator 旧图的文字像素一致。
不再以这些用例匹配旧 Creator 的“不翻转”画面为目标，也不宣称全库零差异。
以下先前轮次的零差异统计为当时诊断结果，不能作为本次恢复翻转后的成绩。
恢复翻转后，原生检查约 2.34 万项及普通 GPU GUI 回归通过，14 个语义例外用例均完成 GPU 出图，
原始 RGBA 结果与例外清单分别保存在 `tests/out/gpu_sprite_ext_game_comparison/`。
发布版已重新构建并通过 x64/SSE2 指令审计。

## 严格基准

采用 `M:/png` 的 2655 张旧引擎参考图及同名 `.state.json`。
当前预制中 184 个已与快照源哈希不同，不能直接用当前文件验收。
候选渲染输入必须来自 `sourcePrefab.objects`，节点最终状态与参考 PNG 仅作验证，
不允许用观察结果覆盖布局或拿参考像素构造候选画面。

原引擎必须先用恢复的历史输入重放并逐像素复现旧图。旧快照未提供贴图、字体等资源哈希，
因此当前工程资源不自动视为已验证的历史资源；有差异时需通过 SVN 历史恢复。
未能复现时明确记录阻塞，不能重写参考图、忽略 Alpha 或放宽像素门槛。

`tests/gpu_engine_baseline.py` 审计参考尺寸、策略、历史源与当前源哈希，
并通过独立测试程序直接调用生产 `GpuPreview`，不通过 CLI 软件渲染，GPU 失败不回退 CPU。
比较所有 RGBA 通道，包括透明像素中的 RGB；缺图、缺资源、尺寸不同、仅跑子集、
缺少原引擎重放或任意像素不同均不会得到 `strictPass=true`。
`semantic-differences.json` 单列 SpriteExt 用例及节点，主报告保留全部原始像素差异；
汇总另列 `casesOutsideSemanticDifferences` 和 `gpuExactOutsideSemanticDifferences`。
存在这些语义例外时仍保持 `strictPass=false`，不把例外用例内的其他问题一并视为通过。
原引擎重放 PNG 由 `--engine-replay-root` 指定，目录结构与旧参考集一致。
候选探针采用参考导出器直接编码 `readPixels` 的 Alpha 口径，不执行 GUI PNG 导出的直通 Alpha 转换。

```powershell
powershell -NoProfile -File tools/build_gpu_tests.ps1
python tests/gpu_engine_baseline_test.py
python tests/gpu_engine_baseline.py --audit-only --output-root tests/out/gpu_historical_audit
python tests/gpu_engine_baseline.py --only Chat/WidgetTabExpression --output-root tests/out/gpu_historical_sample
# 全库正式验收；重放目录必须由原引擎独立生成。
python tests/gpu_engine_baseline.py --engine-replay-root <原引擎重放目录> --output-root <新的结果目录>
```

审计模式成功只说明输入元数据有效，不代表像素验收完成。
默认硬件 D3D11；`--driver warp` 仅用于明确选择的软件 D3D 测试，不做静默设备切换。
对比工具默认文字后端保留 FreeType 作为旧基线；`--text-backend native` 对应当前 GUI 默认值，
`--text-backend skia` 用于显式对照，不代表文字已对齐。
测试结果记录资源上下文、驱动、文字后端及参考文件哈希。

文字工厂新增显式 `cocos` 后端：使用 Skia 的 LCD 字形覆盖率折算为灰度，
固定亚像素定位、基线吸附和正常 hinting，并让 GPU 直接使用 Label 原始局部画布。
`freetype`、`skia` 的历史行为保留；该阶段 GUI 曾默认使用 `cocos`，现已改为 `native`，并支持
`--preview-text-backend native|freetype|skia|cocos`。后台准备与文字事实查询跟随同一选择，
修复系统字体布局按所选字体、绘制/测量却回落到默认字体的问题。
新后端的位图字体、透明度/继承透明度、文字效果、富文本内嵌图片及溢出测量回归已通过。
该阶段曾内嵌 Skia 并验证独立 EXE 的提取/缓存行为；现已取消内嵌与提取，
旧测试由 `tests/gui_native_text.py` 的无 Skia 运行验证替代，仍只分发一个 EXE。
原 `skia` 后端增加 `PREFAB_PREVIEW_SKIA_SUBPIXEL`、`PREFAB_PREVIEW_SKIA_BASELINE_SNAP`、
`PREFAB_PREVIEW_SKIA_LCD` 三个 0/1 诊断变量，默认值保持历史行为；`cocos` 不受这些变量或
旧 hinting/gamma 诊断覆盖影响，避免验收依赖外部环境。

## 实施顺序与完成条件

1. 验证历史输入和参考图可复现，固定资源与运行环境。
2. 对齐精灵九宫格/平铺/填充、采样、混合、多边形遮罩与深层嵌套。
3. 完善原生文字候选后端的测量与绘制，保持单 EXE 分发；真实游戏效果对拍由用户后续验证。
4. 源纹理与输出画布分块；适配显示、加载、像素读取和流式 PNG 导出。
5. SpriteExt 翻转用例单列语义差异，图形能力继续严格回归；当前文字效果由用户后续游戏端验证。
   历史 Creator 对拍工具保留原始零差异判据作为诊断，超大资源另用解析像素与分块一致性验证。
6. 回归编辑撤销、动画特效、分页、测量和 CPU/CLI；构建发布版，中文提交并推送。

已完成：GPU 遮罩按 `_segments` 绘制内接多边形；带边框平铺以最多九个区域绘制，
移除 16384 块限制。合成场景、实际画布显示及后台准备一致性测试通过。
深层遮罩已改为单通道存储与 256 MiB 预算管理，40 层嵌套保持 GPU；
分段遮罩使用三角形光栅化，避免逐像素三角函数；文字事实查询使用相同的分段形状、
仿射变换、8 位子像素网格与上/左边界规则。同步/后台准备一致性与生命周期测试共
822 项通过，超预算在准备阶段明确拒绝。4/6/10/64 段与反向遮罩的测量结果已与实际 GPU 截图对照。
这些局部测试不等于全库像素验收；文字/精灵的全库残差、超大资源及最终验收仍待完成。

2026-10-22 首轮硬件 GPU / FreeType / 历史预制对象 / 当前资源对比：2655 张均出图，
443 张 RGBA 完全一致；2618 个用例未报告缺失精灵，37 个用例有缺失精灵，
原引擎重放尚未验证，因此严格验收失败。完整报告保存在本地
`tests/out/gpu_historical_freetype/report.json`，不把这一轮当作资源已冻结的最终基线。
探针的 `diagnostics` 保存缺失资源 UUID，便于恢复历史资源。

已验证的资源漂移示例：旧 `WidgetHomepageBadgeTog` 引用
`fb93190f-090f-4de8-a956-5bacb9c3de47`（`UIAtlas2_Chat_HomePage_imgd2`）。
当前 HomePage 图集元数据已没有该帧；SVN 在参考图生成时间的
`client/mui/UIAtlas2/Chat/HomePage.plist.meta` 仍包含该 UUID 及对应帧区域。
必须恢复该时点的图集图片和元数据，不能把缺帧当作 GPU 不支持。

## 历史资源恢复与原引擎独立重放

`restore_gpu_reference_assets.py` 从快照观测的纹理、字体 UUID 定位资源路径，
把生成时间固定成 SVN 数字版本，只读取该版本的真实图片、字体、plist 和元数据。
不会从快照的帧矩形伪造元数据；逐项校验历史帧 UUID，并记录文件哈希。
当前工具每次恢复一个参考用例到全新的隔离目录，未解决的资源会使恢复失败。

`creator_engine_replay.py` 校验恢复清单，在该隔离目录创建 Creator 工程，
复制本机原 PNG 导出插件，通过隐藏的测试控制插件调用原引擎渲染。
不打开当前工作工程、不覆盖旧参考集。重放必须同时满足原图 RGBA 零差异和
引擎函数指纹一致；结果在 `engine-replay/verification.json`。

```powershell
python tests/restore_gpu_reference_assets_test.py
python tests/restore_gpu_reference_assets.py --only Chat/Homepage/WidgetHomepageBadgeTog --output-root tests/out/gpu_historical_badge_verified
python tests/creator_engine_replay.py --restore-root tests/out/gpu_historical_badge_verified
```

该例已实际验证：SVN `1957016` 恢复 14 个文件，无缺失；原 Creator 重放 RGBA 完全一致，
全部引擎函数指纹一致。恢复后 GPU 已无缺失精灵，但 FreeType 仍有 2312 个差异像素，
现有 Skia 后端仍有 2192 个差异像素；文字工作不能以“接入 Skia”作为完成标准。
这仅证明一个用例的历史输入可复现，不代表全库已验证。

原引擎重放加 `--capture-text` 可在隔离的导出插件副本中读取 Label 画布；
完整 PNG 必须仍与旧图一致，确保观测没有改变输出。候选加 `--dump-text` 导出其局部画布。
`gpu_cocos_text.py` 对全部捕获的局部文字纹理做 RGBA 零差异断言；通过不代表整图通过。

```powershell
python tests/creator_engine_replay.py --restore-root <新的历史资源恢复目录> --capture-text
python tests/gpu_cocos_text.py --restore-root <已捕获文字的恢复目录> --output-root <新的文字验证结果目录>
```

该例的三个 Label 画布已全部 RGBA 一致。GPU 文字不再经过软件场景的定位/合成往返后，
整图剩两个精灵像素各差 1；普通/九宫格精灵改用原图集 UV 后剩一个精灵像素各差 1，
仍明确视为整图验收失败。图集采样复用 `AtlasCache` 的完整源图，使用相同的四边形三角划分；
旋转帧、未裁剪模式、填充和平铺暂保留原采样路径，后续继续统一。

首次 `cocos` 全库对比（图集采样改动前、历史预制对象加当前资源）：502/2655 张完全一致，
比 FreeType 增加 59 张，未破坏原先完全一致的图片；RGBA MAE 总和从 348.2401 降至 153.5000。
仍有 37 个用例缺失历史资源，且全库原引擎重放未完成，不能据此宣布任务完成。

以上 37 个用例现已在隔离目录定位并恢复历史文件。已删除的图集/独立图片通过 SVN
历史目录查找；若运行时纹理 UUID 与真实 SVN 元数据不同，仅在全部序列化帧 UUID、
矩形、原始尺寸、偏移、旋转和边框一致时接受真实元数据，并记录身份差异，不改造元数据。
`PanelSocialHomepage` 的该类恢复已通过原 Creator RGBA 零差异重放。
资源定位通过仍不等于全库重放通过。

性能复核（本机同一环境、240 帧）：任务起点 GPU 实现 13.59 FPS、帧间隔 P95 78.86 ms；
优化后的实现 13.47 FPS、P95 78.80 ms，预览 CPU P95 27.25 ms，全部帧保持 GPU，缓存约 47.7 MB。
当前环境下起点实现也达不到原 20 ms 门槛，因此不宣称性能验收已通过。
完整数据在 `tests/out/gpu_perf/`。原图集采样不重复缓存裁切帧，避免额外内存和 CPU 开销。

## 大画布、源图分块与流式导出

逻辑画布边长超过 4096 或面积超过 16 Mi 像素时切换区域预览：默认总览最大边约 2048，
放大和平移按当前可见区域重新绘制。文档尺寸、像素查询与导出不会使用总览尺寸代替。
区域绘制使用暂存目标，失败保留上一完整视图；后台准备继续在完整帧完成后发布。
10 万 × 10 万画布的总览测试通过，这不意味着允许把全部像素同时读入内存。

超过 D3D11 单纹理边长的源图按 2048 像素分块，带 1 像素过滤边界，
支持普通/九宫格/平铺/填充精灵、参考图和图片遮罩。原图加分块边界受 256 MiB 资源预算限制。
修正条形填充的右/下边界和非正方形径向填充角度，支持负方向填充。

PNG 使用 WIC 分带写入，行带内存不超过 16 MiB，单行超出该预算会明确拒绝；普通画布复用完整 GPU 结果以保留原采样精度，
大画布分区域生成。输出使用临时文件与原子替换，取消不破坏已有文件；界面提供进度与取消。
完整 CPU 像素读取限 256 MiB，超过预算仍可流式导出；8000 × 9000 的导出已测试。
辅助节点测量改用有界 ROI，防止大画布触发整画布软件分配；文字测量跟随当前文字后端。
CPU 回退支持边长最多 16384、总像素最多 64 Mi，超过时明确报告，避免内存失控。

验证入口：`tools/build_gpu_tests.ps1`、`gpu_prepared_test.exe`、`tests/gui_large_preview.py`。
包含区域与整图裁切逐像素对比、两万像素原图/平铺接缝、完整 PNG、取消保留旧文件、
后台准备一致性和大画布平移。这些能力测试独立于历史 PNG 验收，不能替代全库 RGBA 零差异。

本轮原生 GPU 检查约 2.18 万项通过（分帧调度次数随运行速度变化），包含绘制中途失败后的
上一帧保留与重试。GUI 大画布、普通 GPU 编辑/撤销、Cocos 文字事实四组及旧测距回归通过。
测距验证使用当前文字后端独立绘制的 GPU 像素，避免沿用旧 FreeType 固定值。
缩放测试的分页/会话恢复/DPI 后半段已独立通过；完整 `gui_preview_zoom.py` 仍在剪贴板读取处失败，
同样问题在本轮大画布改动前的可执行文件上复现，未删除或放宽原断言。
GUI release 与 CLI 均已构建，x64/SSE2 指令审计通过。未发布到共享库。

本轮全库诊断（历史预制对象 + 当前资源，`tests/out/gpu_historical_large_completed/report.json`）：
583/2655 张 RGBA 完全一致，相比首次 Cocos 对比新增 82 张、减少 1 张；
`MainCity/WidgetTeamMonitorCell` 出现 4 个像素各差 1，仍记录为回归，不能按容差放过。
RGBA MAE 总和 153.5000 → 152.5121，37 个用例仍需使用已隔离恢复的旧资源。
全库原引擎重放尚未完成，严格验收仍失败。当前资源可解析也不代表完整历史输入已冻结。

## 历史导出规则校正与图集采样补齐

进一步检查发现，`PanelImpasseMatching` 的大面积背景差异主要来自显隐规则：
当前工具与已部署导出插件新增 `ToggleObject` 处理，旧快照的 `static-builtins` 策略则隔离了它。
先前把该例差异归因于图片内容变化不准确。历史探针现在显式关闭自定义运行时显隐覆盖，
只使用序列化对象重新布局；GUI 与 CLI 的现有 ToggleObject 行为继续保留。
因此历史 GPU 对照验证的是静态内置组件渲染规则，不代表有运行时显隐覆盖的 GUI 默认画面与旧图相同。

回放工具按快照记录的 `static-snapshot.js` SHA-256 从父仓库 Git 历史提取完整导出插件包，
不再默认使用已变化的部署插件，也不会以观测节点状态修补结果。记录来源提交和哈希；
匹配失败明确终止。`PanelImpasseMatching` 已用 `d5e653e21b09fb14ce2fef525cf4f99589c5c07c`
中的原插件在隔离资源上重放，RGBA 和引擎指纹均完全一致。
此前单例的像素重放结果保留为诊断，但最终验收必须重新具备匹配版本的来源证明。
验收脚本现在同时核对重放证明中的用例、原 PNG/快照哈希、导出插件哈希、引擎指纹及 RGBA；
仅提供相同 PNG 已不足以通过。Creator 自带图片从实际安装包恢复并记录来源，不从快照生成元数据。

本轮曾按旧 Creator 不应用 SpriteExt 翻转，后续用户明确选择保留游戏侧含义，现已恢复 GPU 翻转，
并单列上述语义差异。节点负缩放的反射保留并与 SpriteExt 组合。旋转图集帧和未裁剪模式改用原图集 UV，未裁剪模式按原尺寸/偏移放置实际帧，
避免先补透明边再重采样。矩形旋转帧、九宫格和未裁剪偏移的逐像素解析用例通过。
本批原生检查约 2.21 万项、普通 GPU GUI 回归及 13 个历史输入/回放验收单测通过。
GUI release 与 CLI 已重新构建并通过 x64/SSE2 指令审计，继续保持单 EXE 分发。

## 继承透明度与历史空绑定

GPU 精灵和文字现在按原引擎的顶点颜色格式，把继承透明度截断到 8 位 Alpha；
传给子节点的比例仍保留小数，并沿用引擎的乘法顺序。图片参考层保留原有透明度口径。
GPU 文字测量同步此量化规则。原生检查约 2.21 万项、Cocos Alpha 专项和大画布 GUI 回归通过；
发布版、CLI 及 x64/SSE2 审计通过。
`WidgetTargetFocusList` 已以匹配版本的原导出插件精确重放，候选差异从 94608 个像素降到 1939，
仍未通过该例的零差异验收，不能仅按平均误差判断完成。

原引擎快照中有部分序列化 SpriteFrame UUID 实际解析为空。恢复的 39 个用例里，
32 个用例仍报告的 89 个未解析 UUID 均属于这种历史空绑定，没有发现新的未恢复 UUID。
对这些诊断做独立验收分类，不修改候选对象、资源表或绘制结果；只有原引擎独立重放的
输入/版本证明与 RGBA 全部通过，才允许其作为“历史本来为空”参与验收。
任何未知缺失、绘制失败、未验证重放或非零像素差异仍使严格验收失败。

当前资源在诊断期间有变化，不能把两轮使用当前资源的结果直接当作渲染回归：
`WidgetTeamMonitorCell` 的 4 个差异像素、`WidgetTogNominateConductor` 的 33 个差异像素，
在恢复对应历史资源后均达到候选 RGBA 零差异。后者也已通过匹配版本原引擎的独立重放。
旧报告保留原值，不覆盖历史 PNG 或重建基准图。

截至本轮，`tests/out/gpu_historical_restored_final/combined-report.json` 汇总了 2655 个用例，
其中 41 个使用经过哈希校验的隔离历史资源，5 个具备匹配版本的原引擎零差异重放证明，
585 个候选 PNG 的 RGBA 完全一致。其余资源仍使用当前工程，故该汇总是诊断结果，
不是全库历史资源已冻结的最终验收；`strictPass=false`，计划尚未全部完成。
`WidgetTeamMonitorCell` 与 `WidgetTogNominateConductor` 已同时满足候选/原引擎零差异；
`WidgetTaskGongFang` 的 10 个历史空绑定也已通过独立原引擎重放及候选零差异验证。
