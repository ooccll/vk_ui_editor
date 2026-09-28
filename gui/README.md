# gui/ — 切片预览 Qt 前端（阶段 4，路线 A）

独立 Qt Widgets 程序，**不链接内核**，而是通过子进程调用仓库根目录的
`prefab_preview_c++.exe`（`render` / `manifest` / `export` / `ocr` / `clipboard`）。
这样内核保持 zig/MSVC-ABI 的已验证产物不变，前端可用 MinGW 版 Qt 编译。

## 构建

需要 Qt 6.8.3 (win64_mingw) 与 MinGW 13.1（安装见 `doc/ENV_qt_install.md`）。

```cmd
cd gui
build.cmd
```

输出 `gui\build\prefab_gui.exe`。

## 运行

```cmd
set PATH=C:\Qt\6.8.3\mingw_64\bin;C:\Qt\Tools\mingw1310_64\bin;%PATH%
build\prefab_gui.exe
```

- 默认 prefab 根目录为语料库路径（`G:/HD/.../assets/Prefab`），可用 `--prefab-root <目录>` 覆盖；
- 默认在 `gui/build` 附近查找 `prefab_preview_c++.exe`，可用 `--exe <路径>` 指定；
- 左侧点选 prefab → 中间“渲染”（可勾选注入 Lua 动态子控件 / 不渲染文本）→ 右侧显示节点树
  （`manifest --skeleton-only`）；
- “导出切片”写入 `%TEMP%\prefab_gui_export_<名字>\`；“OCR”对当前渲染图识别文字；
  “写剪贴板桥”生成 Cocos 可粘贴的 payload（需先在 Cocos 里复制节点做样本）。

无界面自检（开发期验证 QProcess 接线）：

```cmd
build\prefab_gui.exe -platform offscreen --selftest Bag/PanelBag.prefab
:: → selftest render=ok tree_top_rows=1
```
