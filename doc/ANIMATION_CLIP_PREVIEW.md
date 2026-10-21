# AnimationClip 预览

本分支增加了 Cocos Creator 2.4.x `cc.Animation` / `cc.AnimationClip` 的预览采样。
采样结果只写入当前预览使用的内存副本，不会修改或保存 Prefab 源文件。

## CLI

`render` 支持通过 `.anim` 路径或 AnimationClip UUID 指定动画，并在指定时间渲染：

```powershell
prefab_preview_c++.exe render UI/Test.prefab `
  --out out.png `
  --animation Animation/Move.anim `
  --animation-time 0.5
```

相对动画路径按 Prefab 所在工程的 `assets` 目录解析；传 UUID 时工具会扫描对应工程的
`assets` 下的 `.anim.meta`。Cocos Creator 2.4 的序列化曲线中 `frame` 字段按秒保存，
工具不会再乘以 `sample`；`sample` 用于自动化截图的固定步长，交互播放按真实时间采样。

## GUI

选中带 `cc.Animation` 或 `cc.SkeletonAnimation` 的节点后，Inspector 中的 `_clips` 列表默认展开。
每个片段行最右侧都有播放按钮。点击后从 0 秒开始播放一次，播放过程中按钮变为“停止”；点击其他片段
会切换到新片段，点击“停止”后回到 0 秒。播放按钮不显示额外悬停提示。
无法解析的片段仍保留在列表中，但播放按钮不可用。

自动化截图可以使用 `--animation-play`，它会按固定步长播放列表中的第一个有效 Clip。

## GPU 画布

GUI 默认使用 Direct3D 11 绘制整个预览画布，包括静态编辑、拖动和动画。
位置、缩放、旋转、颜色和透明度由 GPU 处理；CPU 继续计算 Widget/Layout、动画曲线、
命中几何以及文字局部纹理。普通播放不逐帧读回整张图片，也不逐帧刷渲染日志。

支持普通、九宫格、平铺和填充精灵、旋转图集帧、未裁剪尺寸、翻转、普通及加色混合，
以及矩形、椭圆、图片遮罩的嵌套与反向组合。Label/RichText、描边和阴影沿用原文字后端；
椭圆遮罩按定制引擎的 `_segments` 生成内接多边形（默认 64，范围 3–10000），
因此 4 段、6 段等遮罩不会再被画成光滑椭圆。平铺精灵保留图集的九宫格边框，
只重复中心区域；以最多九个区域绘制，不再因瓦片数量超过 16384 而回退 CPU。
内容、尺寸或样式变化时更新局部纹理，变换和透明度变化复用纹理。Lua 动态子树与客户端
异步 SFX 帧接入相同绘制顺序。

每个分页的精灵/文字纹理缓存以资源身份和内容为键，使用 256 MiB 的 LRU 上限；
遮罩使用单通道纹理，单独遵守 256 MiB 资源预算，不再固定限制为 32 层；
可支持的嵌套深度随画布尺寸变化。资源刷新清空缓存，关闭分页释放 GPU 资源。超出支持范围或初始化失败时
整帧回退 CPU，日志记录原因；修正不支持的内容后自动恢复 GPU。

启动参数 `--preview-renderer gpu|cpu` 可切换后端，默认 `gpu`。CLI 渲染和切图导出保持 CPU 路径。
GUI 整图 PNG 按需读取当前 GPU 画面并转换为直通 alpha；画布使用预乘混合展示，避免透明边缘
二次乘 alpha。GPU 滤波与原 CPU 缩放在边缘像素上可能有细微差异。

播放时钟属于各分页；重播、切页及最小化恢复重置时钟基准，保持片段速度和停止后的状态。

## 验证

`python tests/gui_gpu_preview.py` 验证混合、图集、九宫格、平铺、填充、遮罩、文字、
编辑/撤销以及 CPU 回退后恢复 GPU；`--achievement` 追加目标面板真实时间播放和五个时刻的画面对比。
结果位于 `tests/out/gui_gpu_preview/`，同时核验源 prefab 与 anim 未发生变化。

性能测试使用可见窗口、消息循环、真实时间采样和 `Present(1)`，不是固定步长截图推算帧率：

```powershell
gui_imgui/build/vk_ui_editor.exe --open <prefab> --inspect-node 2 --no-state --no-auto-index `
  --shot benchmark.png --shot-frames 780 --animation-benchmark benchmark.json
```

报告包含首张预览 CPU 耗时、每帧间隔、预览 CPU 耗时、异步 GPU 时间查询和纹理缓存字节数。
首轮为预热轮；之后反复播放第一个有效片段。GPU 查询不强制同步等待，不支持时间查询时报告 0。

2026-10-12 本机实测 `PanelAchievementMian.prefab` / AniAll / clips[0]：原 CPU 渲染约
370 ms/帧；GPU 路径预热后 650 帧平均 60.0 FPS，帧间隔 P95 16.77 ms，预览 CPU P95 9.04 ms。
首张预览约 216 ms，精灵/文字缓存约 20.6 MiB，重复播放保持稳定。五个采样时刻与 CPU 的
逐通道平均绝对差均小于 0.22/255；目标资源文件保持原字节不变。帧率受显示刷新率及系统负载影响。

随后持续播放 3,600 帧、约 60 秒、29 轮：平均 60.19 FPS，帧间隔 P95 17.34 ms，
精灵/文字缓存（含键与条目开销）固定 21,560,099 字节。进程私有内存在测试末段约 202 MiB，
最后十秒基本持平；基准测试本身会保留逐帧 JSON 测量记录。检查报告为 `soak_summary.json`。

## 当前曲线范围

已支持节点位置、旋转、缩放、透明度、颜色、显隐、锚点、尺寸、倾斜，以及组件属性和
SpriteFrame 引用。组件属性还覆盖常见的 Label/RichText 字符串和 Widget/Layout 字段。
未知属性、无效节点和缺失组件会输出 `[AnimationClip]` 诊断。

动画事件只保留为资源数据，不执行脚本、Lua、音频或其他运行时副作用；Spine、DragonBones、
物理和完整 Cocos Runtime 不在本功能范围内。
