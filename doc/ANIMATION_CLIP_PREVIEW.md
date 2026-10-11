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
工具不会再乘以 `sample`；`sample` 只用于播放时钟的采样频率。

## GUI

选中带 `cc.Animation` 或 `cc.SkeletonAnimation` 的节点后，Inspector 中的 `_clips` 列表默认展开。
每个片段行最右侧都有播放按钮。点击后从 0 秒开始播放一次，播放过程中按钮变为“停止”；点击其他片段
会切换到新片段，点击“停止”后回到 0 秒。播放按钮悬停提示为“功能未完工，目前动画效果与Cocos有差异”。
无法解析的片段仍保留在列表中，但播放按钮不可用。

自动化截图可以使用 `--animation-play`，它会按固定步长播放列表中的第一个有效 Clip。

## 当前曲线范围

已支持节点位置、旋转、缩放、透明度、颜色、显隐、锚点、尺寸、倾斜，以及组件属性和
SpriteFrame 引用。组件属性还覆盖常见的 Label/RichText 字符串和 Widget/Layout 字段。
未知属性、无效节点和缺失组件会输出 `[AnimationClip]` 诊断。

动画事件只保留为资源数据，不执行脚本、Lua、音频或其他运行时副作用；Spine、DragonBones、
物理和完整 Cocos Runtime 不在本功能范围内。
