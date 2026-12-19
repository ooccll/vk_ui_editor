# 阶段 4/5：真「单 exe」可行性实验（路线 B 前置验证）

> 历史记录。本文记录早期 Qt 与 MinGW 实验，正式前端由 Zig 构建。当前构建方式见[前端 README](../../gui_imgui/README.md)。

日期：2026-09-29

## 1. 问题

「不自解压、单个 exe」能否做到？我先前列的 ② 静态 Qt 单独**做不到**——静态 Qt 只去掉 Qt 的
DLL，内核仍是另一个独立 exe。要真正单文件，必须同时做：

- **② 静态 Qt**（GUI 不再依赖 Qt DLL 与插件目录）；
- **③ 内核并入**：内核编成静态库、由 GUI 链接（同一进程、同一可执行文件）。

而 ③ 要求内核与 GUI **同一工具链**（Qt 是 MinGW/libstdc++），即内核必须改用 MinGW GCC 重新
编译。于是前置问题变成：**内核换 MinGW 编译后，已验证的像素/状态一致性还在不在？**

## 2. MinGW 重建内核实验

用已装的 MinGW GCC 13.1 编译内核（FreeType 用 gcc 编静态库 + 内核 67 个 .cpp 用 g++ 编译，
`-O2 -ffp-contract=off` 与 `build.cmd` 同口径；源文件列表**从 build.cmd 解析**，不手抄）。

### 2.1 结果：像素与状态逐位一致

| 项 | 规模 | 结果 |
|---|---|---|
| 渲染 PNG md5（对比 zig/MSVC 构建） | 25 个 prefab | **25/25 完全一致** |
| 回归哨兵 `render Bag/PanelBag.prefab` | 1 | md5 = `9adac4cb448ef971a429b9d4b21132f1`（与旧版相同） |
| `state` JSON（忽略 `generatedAt` 时间戳） | 8 个 prefab | **8/8 逐字节一致**（含 499,657 字节的大状态） |
| `slice_export_parity.py`（MinGW exe 对 Python 参考） | 3 prefab、24 个 PNG | **0 失败**；合成图残差 0 |

即：MinGW GCC 13.1 重建没有引入任何数值差异（gcc 与 zig-clang 在 `-ffp-contract=off` 下对同一
源码产出相同的 IEEE 结果；`math_match` 仍是运行时从 `ucrtbase.dll` 解析三角函数，未受影响）。

### 2.2 构建注意（踩过的坑）

- FreeType 的 C 源要用 `gcc -c` 编成 `.o` 再 `ar rcs`（zig 的 `build-lib` 没有对应物）。
- 源列表用 `while read` 读文件时**必须有尾换行**，否则最后一项（`truetype.c`）被静默跳过，
  链接期报 `undefined reference to 'tt_driver_class'`。
- 内核 exe 仍需 `libSkiaSharp.dll`（默认 skia 文本后端运行时 `LoadLibrary` 加载；搜索路径含
  `<exe目录>\..\third_party\skia\`）。

## 3. 要真单 exe，还差这些

| # | 工作 | 说明 |
|---|---|---|
| 1 | **Qt 静态构建** | 从源码构建 qtbase（`-static -static-runtime`，MinGW），代码中 `Q_IMPORT_PLUGIN(QWindowsIntegrationPlugin)` 静态引入平台插件；静态 Qt 不能用 windeployqt |
| 2 | **内核并入 GUI** | 把内核编成静态库，GUI 进程内调用；当前 GUI 是 `QProcess` + 抓 stdout，需改成「重定向 stdout 捕获」或把命令层改成返回字符串的 API |
| 3 | **Skia DLL 取舍** | 13 MB 的 `libSkiaSharp.dll` 与「单文件」冲突：要么 GUI 预览改走 `--text-backend freetype`（已编译进内核，无需 DLL，但文本栅格口径与引擎不同），要么把 DLL 内嵌为资源运行时释放（本质仍是某种自解压）。需明确取舍 |
| 4 | **LGPL 合规** | 静态链接 Qt 需向用户提供可重链接的目标文件（或商业授权） |
| 5 | **全量复验** | 本次只是抽样（25 渲染 + 8 状态 + 1 条对拍链），上线前应用现有全部对拍脚本把 MinGW 版跑一遍 |

## 4. 结论

**能做**，且抽样证据显示不会牺牲已验收的像素/状态一致性。代价是「静态 Qt 构建 + 内核/GUI
结构化改造 + Skia/LGPL 取舍 + 全量复验」，比路线 A 的自解压封装（①，零风险、与原版
PyInstaller onefile 等价）重得多。是否走取决于是否必须「无自解压、单进程、单文件」。
