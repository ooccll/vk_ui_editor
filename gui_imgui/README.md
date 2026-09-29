# gui_imgui/ — ImGui 前端探针（不用 Qt 的路线验证）

Win32 + Direct3D 11 + [Dear ImGui](../../third_party/imgui/README.vendor.md) 的前端**探针**，
用于验证「不用 Qt 也能做出深色工具界面，且与内核同工具链 → 单个 exe、零第三方 DLL」。

## 与内核的关系：进程内直连（不是子进程）

直接静态链接内核源码并调用其渲染管线，不走 `prefab_preview_c++.exe`、不落中间 PNG：

```
loadPrefabTree → preparePrefabLayout → AssetIndex::forPrefab → AtlasCache
→ renderPreview(…) → pr::Image(RGBA) → 上传 D3D11 纹理 → ImDrawList::AddImage
节点树 = collectSliceSkeleton（即 manifest 的骨架字段）
```

因为与内核同为 zig c++（MSVC ABI），所以能单进程链接；文本后端用内核内已编译的 **freetype**，
因此**不需要 libSkiaSharp.dll**。

## 构建

```cmd
cd gui_imgui
build.cmd          :: 实际执行 tools\build_gui_imgui.sh
```

产物 `gui_imgui/build/prefab_gui_imgui.exe`（实测约 4.8 MB，stripped；依赖仅系统 DLL：
`USER32/GDI32/SHELL32/d3d11/d3dcompiler_47/dwmapi` + 系统 UCRT）。

## 运行

```cmd
gui_imgui\build\prefab_gui_imgui.exe
gui_imgui\build\prefab_gui_imgui.exe --prefab-root <目录> --open <某.prefab>
```

- 左侧：prefab 列表（默认语料库根目录，可改路径 / 过滤）
- 中间：画布——滚轮缩放（以鼠标为锚点）、**中键拖动**平移、「适配窗口」按钮
- 右侧：节点树（内核的 manifest 骨架字段）
- 底部：日志；工具条有「渲染 / Lua 动态 / 不渲染文本」

命令行选项（开发用）：

| 选项 | 说明 |
|---|---|
| `--prefab-root <dir>` | prefab 根目录（默认 `G:/HD/.../assets/Prefab`） |
| `--open <prefab>` | 启动后自动选中并渲染该 prefab |
| `--selftest <prefab> [--selftest-out <file>]` | 无界面自检：进程内渲染 + 骨架树，打印结果后退出 |
| `--shot <png> [--shot-frames N]` | 跑 N 帧后把**后备缓冲读回写成 PNG**（不依赖外部截屏），用于出图核对 |

自检示例：

```cmd
build\prefab_gui_imgui.exe --selftest "G:/.../Bag/PanelBag.prefab"
:: → selftest ok=1 inproc=1 render=1600x900 children=1
```

## 状态

这是**探针**，只做了「选 prefab → 渲染 → 看节点树」的主链路；参考实现 `gui.py`（约 4598 行）
的其余交互（搜索面板、导出面板、右键菜单、拖拽、多窗口、命中测试选择等）尚未实现。
深色配色取自 `gui.py` 的 ttk clam 配置（`#1e1e24` 底 / `#1a1a22` 面板 / `#d4dce8` 字 /
`#2a6496` 强调，见 `main.cpp` 顶部 `palette`）。
