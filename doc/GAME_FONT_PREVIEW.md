# 游戏界面字体切换

## 客户端依据

当前本地高清客户端 `G:/HD/sword3-products/client/mui/Lua/Framework/FontMgr.lua`：

- `FontID.Default=0` 表示界面字体，`FontID.BattleInfo=1` 表示独立战斗字体。
- `ChangeFont()` 更新 `Storage.Font.tbFontPath`，标记存档并提示重启；`ReloadFont()` 在初始化时
  调用 `SetFontPath(nFontID, szPath)`，不是逐个改写 prefab 的 `fontFamily`。
- 界面提供方正北魏楷书简体（`Base/HYJinKaiJ.ttf`）、方正黑体（`Base/fzht_GBK.ttf`）、
  小米 Sans（`Base/MiSans-Medium.ttf`）。北魏名称与文件名的对应沿用客户端配置。
- `InitFontOffsetY()` 调用 `cc.Label:setFontOffsetY`，小米 Sans 配置 1.5，其余为 0。
- `Game/Storage.lua` 的初始界面字体是小米 Sans，战斗字体是方正剪纸。
- `Tab/UIGameSettingConfigTab.lua` 的 `InterfaceFontStyle` 使用上述三个界面选项。

Creator 工程 `packages/creator-luacpp-support/core/parser/Label.js`、`RichText.js`
把 `cc.LabelExt.fontID` 写入导出数据，`CreatorReader.fbs` 中缺省值为 0；
`engine/cocos2d/core/components/CCLabelExt.js` 也以 0 为默认值。
现有 prefab 有少量 -1 和 1；工具让这些文字保留原字体，位图字体也单独保留。

本地未取得当前原生 `SetFontPath` / `setFontOffsetY` 的 C++ 实现。工具采用上述 Lua 配置和
导出字段复现预览行为；1.5 按 Cocos 向上的局部 Y 位移用于文字基线。
原生文字栅格化仍沿用 [原生候选后端](NATIVE_TEXT_BACKEND.md)，最终像素和补偿方向须与真实客户端人工对照。

## 工具使用

打开“查看 → 游戏界面字体”，选择所需样式即可。默认“按 Prefab 原字体”保留原有预览行为。
选择保存到用户设置的 `game_font`，重启及新分页继续使用；动态控件的新实例也继承选择。
字体文件优先来自当前工程 `assets/Fonts/Base`，其次是推导出的客户端 `mui/Fonts/Base`。
若工程结构不同，可用菜单选择包含这三个字体文件的目录。
字体缺失或损坏会明确报错；菜单切换失败时保留上次有效选择。

只在预览树上存放替换字体和偏移，不改文档、撤销记录、保存结果或 Ccreator 导出。
排版和字形绘制使用同一文件；CPU、GPU、后台分页、Lua 动态子控件和文字边界探测共用它。
切换使全部分页的像素和文字缓存失效，后台旧字体结果通过代次检查丢弃。
界面整图截图沿用预览字体；切图导出继续使用 prefab 原始字体。

自动化启动选项：

```powershell
gui_imgui/build/vk_ui_editor.exe --game-font misans
gui_imgui/build/vk_ui_editor.exe --game-font heiti --game-font-directory "G:/HD/sword3-products/client/mui/Fonts/Base"
```

`--game-font` 支持 `prefab`、`beiwei`、`heiti`、`misans`，显式参数优先于持久化设置。

## 验证

```powershell
python tests/gui_game_font.py
```

隔离工程使用客户端的三个真实字体，覆盖 CPU/GPU 像素变化、Label/RichText/系统文字、
默认和显式 ID 0、独立 ID -1、战斗 ID 1、BMFont、真实菜单切换及复原、多 DPI、
设置保存恢复、缺文件错误、自定义目录、Lua 动态控件、后台分页刷新，
以及 prefab 字节和未保存状态保持不变。

本次验证还通过了 `gui_native_text.py`、`gui_ai_text_facts_regressions.py --text-backend native --group overflow`，
并只读打开真实 `Test/CharInfo.prefab`：三种界面字体均通过 GPU 绘制，输出互不相同，源文件字节保持不变。
