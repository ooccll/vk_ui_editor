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

选中带 `cc.Animation` 的节点后，在 Inspector 的“动画预览”面板中可以：

- 播放、停止和循环播放；
- 拖动时间轴定位；
- 查看当前 Clip 名称和解析提示。

如果组件的 `Default Clip` 为空，工具会先使用 `_clips` 列表中的第一个 Clip，避免这类
常见的 UI Prefab 没有可播放内容。

循环初始状态沿用 Clip 的 `wrapMode`：普通模式默认单次播放，Loop/PingPong 等循环模式默认
勾选循环；用户手动切换后只影响当前预览，不会写回 Prefab。

自动化截图可以使用 `--animation-play`，它会在找到默认 Clip 后按固定步长播放。

## 当前曲线范围

已支持节点位置、旋转、缩放、透明度、颜色、显隐、锚点、尺寸、倾斜，以及组件属性和
SpriteFrame 引用。组件属性还覆盖常见的 Label/RichText 字符串和 Widget/Layout 字段。
未知属性、无效节点和缺失组件会输出 `[AnimationClip]` 诊断。

动画事件只保留为资源数据，不执行脚本、Lua、音频或其他运行时副作用；Spine、DragonBones、
物理和完整 Cocos Runtime 不在本功能范围内。
