# GPU 能力补齐与旧引擎像素验收

分支：`feat/gpu-render-completion`。保留 CPU 预览、回退和 CLI 软件渲染；
范围为现有渲染类别、文字基础模块和超大资源，不新增粒子或骨骼动画组件。
保持单 EXE 分发，不自动发布共享库。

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
默认文字后端为当前 GUI 的 FreeType；`--text-backend skia` 用于显式对照，不代表文字已对齐。
测试结果记录资源上下文、驱动、文字后端及参考文件哈希。

## 实施顺序与完成条件

1. 验证历史输入和参考图可复现，固定资源与运行环境。
2. 对齐精灵九宫格/平铺/填充、采样、混合、多边形遮罩与深层嵌套。
3. 对齐文字测量、排版、字形定位与栅格化，内嵌所需运行库保持单 EXE 分发。
4. 源纹理与输出画布分块；适配显示、加载、像素读取和流式 PNG 导出。
5. 全部参考图尺寸及 RGBA 零差异；超出引擎限制的新能力另用解析像素与分块一致性验证。
6. 回归编辑撤销、动画特效、分页、测量和 CPU/CLI；构建发布版，中文提交并推送。

已完成：GPU 遮罩按 `_segments` 绘制内接多边形；带边框平铺以最多九个区域绘制，
移除 16384 块限制。合成场景、实际画布显示及后台准备一致性测试通过。
深层遮罩已改为单通道存储与 256 MiB 预算管理，40 层嵌套保持 GPU；
同步/后台准备一致性与生命周期测试共 773 项通过，超预算在准备阶段明确拒绝。
这些局部测试不等于全库像素验收；文字、超大资源及全库零差异仍待完成。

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
