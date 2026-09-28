# 环境：Qt 6 安装记录（阶段 4 前置）

日期：2026-09-29

## 1. 已安装内容

| 项 | 版本 | 路径 | 说明 |
|---|---|---|---|
| Qt（desktop） | 6.8.3 win64_mingw | `C:\Qt\6.8.3\mingw_64` | 归档：qtbase、qttools（含 windeployqt）、qtsvg、d3dcompiler_47、opengl32sw、MinGW 运行时 |
| MinGW 工具链 | GCC 13.1.0 (x86_64-posix-seh) | `C:\Qt\Tools\mingw1310_64` | 与 Qt 的 `win64_mingw` 变体匹配 |
| 合计占用 | — | `C:\Qt` 约 921 MB | Qt 装在仓库外，不进版本库 |

未安装：`qtdeclarative`（QML，用不到）、`qttranslations`（仅影响 `windeployqt` 的翻译告警）、
MSVC 版 Qt（本机无 MSVC）。

### 1.1 构建/运行环境变量

```cmd
set QTDIR=C:\Qt\6.8.3\mingw_64
set PATH=C:\Qt\6.8.3\mingw_64\bin;C:\Qt\Tools\mingw1310_64\bin;%PATH%
```

## 2. 安装方式（可复现）

`qmake/windeployqt` 等均来自 aqt 的官方仓库；本机解析不到 `download.qt.io`，改用国内镜像。

```cmd
python -m pip install aqtinstall
python -m aqt -c tools\aqt_settings.ini list-qt windows desktop --arch 6.8.3
:: → win64_llvm_mingw win64_mingw win64_msvc2022_64 win64_msvc2022_arm64_cross_compiled
```

`tools/aqt_settings.ini` 把 `[aqt] baseurl` 指向清华镜像并关闭哈希校验（镜像的哈希文件
取不到）。

**本机实测：aqt 的下载步骤不落盘**（`install-qt` 报
`FileNotFoundError: ...\qtbase-*.7z`，即元数据能取到、归档没能下载成功）。因此改用
「`--dry-run` 取精确 URL → curl 下载 → 7-Zip 解包」：

```cmd
python -m aqt -c tools\aqt_settings.ini install-qt windows desktop 6.8.3 win64_mingw ^
    -O C:/Qt --archives qtbase qttools qtsvg d3dcompiler_47 opengl32sw MinGW ^
    --dry-run --UNSAFE-ignore-hash
```

输出给出「仓库相对路径 → 目标目录」，例如：

```
online/qtsdkrepository/windows_x86/desktop/qt6_683/qt6_683/qt.qt6.683.win64_mingw/
  6.8.3-0-202503201308qtbase-Windows-Windows_10_22H2-Mingw-Windows-Windows_10_22H2-X86_64.7z
  -> 6.8.3/mingw_64
```

注意：**归档内部是根级布局**（`bin/ include/ lib/ ...`），必须解到 dry-run 给出的**目标
目录**（`6.8.3/mingw_64`、`6.8.3/mingw_64/bin`），而不是 `C:\Qt` 根——否则会出现
`C:\Qt\bin`、`C:\Qt\lib` 这种错位。MinGW 工具链的目标是 `C:\Qt`（其内部为
`Tools\mingw1310_64`）。

## 3. 验证记录（2026-09-29）

最小 Qt Widgets 程序（QApplication + QLabel + QPushButton + 无 `Q_OBJECT` 的连接）：

```cmd
g++ -std=c++17 -O1 smoke.cpp -o smoke.exe ^
  -I%QTDIR%\include -I%QTDIR%\include\QtWidgets -I%QTDIR%\include\QtGui -I%QTDIR%\include\QtCore ^
  -L%QTDIR%\lib -lQt6Widgets -lQt6Gui -lQt6Core -lQt6EntryPoint -mwindows
smoke.exe -platform offscreen     :: → qt-smoke ok rc=0 qt=6.8.3
```

`qmake -v` → `QMake version 3.1 / Using Qt version 6.8.3 in C:/Qt/6.8.3/mingw_64/lib`；
`windeployqt --version` → `6.8.3`（有「translations 不可用」告警，因未装 qttranslations）。

## 4. 工具链约束（阶段 4 GUI 必须注意）

现有内核 `prefab_preview_c++.exe` 是 **zig c++ 按 MSVC ABI** 编译的，全部像素/状态对拍都是
基于它的结论。Qt 的 Windows 包按编译器分发，**GUI 源码必须与 Qt 用同一工具链编译**，
否则 C++ ABI / STL 不兼容（zig 用 libc++，MinGW Qt 用 libstdc++，MSVC Qt 用 MSVC STL）。

因此 GUI 只有两条可行路线：

| 路线 | 做法 | 代价 |
|---|---|---|
| A. 子进程驱动（本次安装即可支撑） | 独立的 Qt(MinGW) 程序，通过子进程调用现有已验证 CLI（`render`/`export`/`manifest`/`clipboard`/`ocr`/`imsearch` 都已有 JSON 接口） | 内核不动、无需重新验收；但不是进程内 1:1 移植，渲染走 CLI 有进程启动开销 |
| B. 内核全量重建 | 用 MinGW GCC 13.1 重新编译内核与 GUI，进程内链接 | 浮点/渲染口径可能变化，现有 md5 哨兵与全部对拍需重新验收 |

（若走 MSVC：需另装 VS 2022 Build Tools 约 4–7 GB + Qt `win64_msvc2022_64`，同样要重新验收。）

**当前状态：Qt 已装好。已按路线 A 落地最小可运行前端 `gui/`（见 `gui/README.md`），
内核未改动、既有对拍不受影响；路线 B 仍待定（选择 B 需重新跑全部对拍验收）。**