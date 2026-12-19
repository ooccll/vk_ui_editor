# prefab_preview 用 C++ 原版复刻 —— 可行性调研报告

> 历史记录。本文记录项目立项时的调研与候选技术，当前构建和使用方式见[前端 README](../../gui_imgui/README.md)。

日期：2026-09-28
后续实施计划（决策落定版）见 `IMPLEMENTATION_PLAN.md`。
调研对象：
- 原版：`tools/prefab_preview`（Python，交付形态为 PyInstaller 打包的 `PrefabPreview.exe` + `PrefabPreviewTextWorker.exe`）
- 参考复用：`AI_Tools/prefab读写SKILL/prefab_render`（已有 C++ 复刻，覆盖渲染与状态对拍核心）
- 目标工程：`tools/prefab_preview_c++`（当前为空目录）

---

## 0. 结论摘要（TL;DR）

**总体可行，且已经完成了一半以上的硬骨头。** 原版最难、最容易出错的部分——prefab 解析、布局引擎、文本度量与断行、富文本、图集/精灵、光栅合成、整图渲染、状态快照与逐字段比较——已经在 `prefab_render` 里用 C++ 复刻完成，并且验收强度很高（全库 2655 个 prefab 整图逐字节一致、状态链逐位一致）。这部分可直接复用，不需要重做。

**剩余缺口集中在「外围业务」和「GUI」两类**，都不是不可移植的：

1. 搜索与相似度（`search_index.py`，2231 行，纯标准库）——可移植，工作量中等。
2. 图片搜索 + OCR（`screenshot_search.py`，1100 行）——**唯一有真实外部依赖的模块**（Windows WinRT OCR），需要换 API 或换引擎。
3. 切图 / Figma 导出（`slice_exporter.py`，1697 行）——依赖已复刻的渲染内核，工作量中等。
4. Lua 动态控件分析（`lua_analyzer.py` + `prefab_id_resolver.py`，约 742 行）——纯正则解析，可移植。
5. Cocos 剪贴板桥（`cocos_clipboard.py`，482 行）——Win32 API，C++ 反而更自然。
6. GUI（`gui.py`，4598 行 tkinter）——**最大单块工作量**，且需要先选 C++ GUI 框架，是本次复刻的主要决策点。

**主要风险**只有三个：GUI 框架选型与交互保真、OCR 引擎替换、以及「像素对齐目标」的取舍（现有 C++ 对齐的是 Python 的 Pillow 回退路径，不是引擎用的 Skia 路径）。

---

## 1. 背景与目标

原版 `prefab_preview` 是一个「离线查看 / 检索 / 导出 Cocos Creator 2.4.9 prefab」的一体化工具：

- 输入 `.prefab` 及其引用资源（纹理、图集 `.plist`、字体）。
- 能力：单图预览渲染、节点层级与命中查看、文本关键词搜索、截图搜图（含 OCR）、相似 prefab 查找、切图导出（供 Figma）、动态 Lua 控件分析、把节点复制回 Cocos 编辑器。
- 关键约束：**不依赖 Cocos Creator、不依赖浏览器、发布时不依赖用户安装 Python**（用 PyInstaller 打成 onefile exe）。

C++ 复刻的目标是把这个工具用原生 C++ 重写，得到无 Python/PyInstaller 依赖、启动更快、便于分发的原生程序。

---

## 2. 原版技术栈与功能面全清单

### 2.1 运行依赖

| 类别 | 依赖 | 用途 |
|---|---|---|
| 图像 | Pillow (PIL) | 图像解码/裁剪/缩放/合成/滤波 |
| 数值 | numpy | 光栅运算、掩码、特征 |
| 字体 | fontTools | 裸字体表 advance / kern 度量 |
| 光栅 | skia-python == 144.0.post2 | 独立 worker 进程里的文本栅格化 |
| OCR | winrt（Windows.Media.Ocr 等 6 个包） | 截图搜图的文字识别 |
| GUI | tkinter + tkinterdnd2 | 界面与拖拽 |
| 其他 | ctypes（Win32 剪贴板）、subprocess、threading | 平台交互与后台任务 |

交付物：`dist/PrefabPreview.exe`（约 36 MB）+ `dist/PrefabPreviewTextWorker.exe`（约 28 MB，隔离 Skia 文本光栅）。

### 2.2 模块规模（Python 行数）

| 模块 | 行数 | 职责 | 是否已有 C++ |
|---|---|---|---|
| `gui.py` | 4598 | 主界面与全部交互 | 否 |
| `search_index.py` | 2231 | 建索引 / 关键词搜索 / 相似度 | 否 |
| `slice_exporter.py` | 1697 | 切图 + manifest 导出 | 否 |
| `renderer.py` | 1706 | 渲染主流程 | **是** |
| `screenshot_search.py` | 1100 | 截图搜图 + OCR + 视觉特征 | 否 |
| `lua_analyzer.py` | 675 | Lua 动态控件分析 | 否 |
| `core.py` | 656 | 管线编排 + 动态控件注入 | 部分 |
| `rich_text.py` | 542 | 富文本解析/排版/绘制 | **是** |
| `cocos_clipboard.py` | 482 | Cocos 剪贴板桥 | 否 |
| `state_diff.py` | 464 | 批量状态对比 | **是** |
| `layout_engine.py` | 414 | 布局与世界包围盒 | **是** |
| `prefab_preview_cli.py` | 402 | CLI 入口 | 部分 |
| `state_compare_v2.py` | 394 | v2 快照严格比较 | **是** |
| `state_snapshot.py` | 377 | 状态快照导出 | **是** |
| `component_layout.py` | 253 | cc.Layout 求值 | **是** |
| `prefab_parser.py` | 242 | prefab 解析 | **是** |
| `atlas_reader.py` | 223 | 图集帧合成 | **是** |
| `uuid_index.py` | 205 | UUID→资源索引 | **是** |
| `label_texture.py` | 188 | Label 度量与绘制 | **是** |
| `raster_ops.py` | 178 | 帧缓冲运算 | **是** |
| `font_metrics.py` | 116 | 字体表度量 | **是** |
| `label_wrap.py` | 62 | Label 断行 | **是**（并入 `text_label`） |
| `prefab_id_resolver.py` | 67 | PREFAB_ID 名→路径 | 否 |
| `pixel_diff.py` | 107 | 像素回归对比（验证用，非产品） | 否 |
| 其余测试文件 | — | pytest 用例 | 部分 |

其余辅助：`cocos_bridge/`（469+336 行 JS 编辑器插件）、`cocos_exporter/`（导出插件，约 2700 行 JS）、`screenshot_search.py` 的视觉特征路径。

### 2.3 功能面归类

- **A 渲染内核**：解析、布局、文本、富文本、图集精灵、光栅合成、整图渲染、状态快照/比较。→ 已 C++ 化。
- **B 检索**：文本搜索、相似搜索、截图搜图（OCR + 结构/视觉特征）。→ 未 C++ 化。
- **C 导出**：整图 PNG、节点 PNG、九宫格拉伸 PNG、切图 + manifest（Figma）。→ 渲染内核已 C++ 化，导出层未。
- **D 动态分析**：Lua 扫描动态子控件并注入渲染。→ 未 C++ 化。
- **E 编辑器互操作**：Windows 剪贴板 + Cocos 专有剪贴板格式、编辑器 bridge。→ 未 C++ 化。
- **F GUI**：主窗、结果树、层级窗、预览画布（缩放/平移/命中）、右键菜单、拖拽、后台任务。→ 未 C++ 化。
- **G 验证工具**：`pixel_diff` / `render_validation` 等，属开发期，不在产品范围内。

---

## 3. 已有 C++ 项目 `prefab_render` 的覆盖与验收强度

`prefab_render` 共 68 个源文件，用 `zig c++ -std=c++17` 静态构建，除自带 FreeType 静态库 + stb 头文件外**无运行时依赖**。已实现子命令：`state` / `compare` / `batch` / `render` / `query`。

验收结论（据其 README）：

- **整图**：全库 2655 个 prefab，与 Python 参考实现的 Pillow 回退路径**逐字节一致（2655 / 0 / 0）**。
- **状态链**：`--bit-exact` 全库 `bitDifferingFiles=0`、`totalBitDifferingFields=0`，与参考实现**逐位一致**。
- **逐模块对拍**：Label 绘制 78/78、RichText 94/94、BMFont 45/45、光栅原语 46/46、精灵 326/326，均逐字节一致。
- 为达成逐位一致，专门复刻了两条极隐蔽的 Python 行为：`PIL.Image.resize` 的「细高图」两步分支、CPython `sum()` 的 Neumaier 补偿求和（`pySum`），并强制 `-ffp-contract=off` 避免 FMA。

**明确的边界（不是遗漏，是刻意取舍）**：

- 只实现 `cocos_canvas=True` 的固定画布视口；GUI 的内容自适应缩放视口未实现。
- 未实现 wireframe、节点名标签、动态控件注入。
- 未走 Skia 栅格路径——**对齐目标是 Python 的 Pillow 回退路径**，不是引擎（Cocos/Skia）的像素输出。
- `query` 子命令是面向 AI 的结构化事实查询外壳（select/include/measure 等），这是原版没有的增强。

---

## 4. 可行性结论（分层）

### 4.1 高可行、可零成本复用（已完成）

渲染内核 A 全部、状态链、导出所用的绘制管线。`prefab_preview_c++` 可直接把 `prefab_render/src` 与 `prefab_tool/src` 作为库源码引入（或抽成静态库），无需重写。这是整个复刻里技术风险最高、工作量最大的一块，已经落地。

### 4.2 可行、工作量中等（纯计算，无外部依赖）

- **搜索 / 相似度**（`search_index.py`）：纯标准库（json/re/Counter）。核心算法是对 2623 条索引做全量线性打分、结构指纹四向 band 打分、token 相似度。C++ 直译即可。**注意**：索引 JSON 约 33 MB、`version=9`，若要与 Python 版共用索引文件，必须保持 schema 完全兼容；否则可自建等价索引。
- **切图 / Figma 导出**（`slice_exporter.py`）：主要是遍历全树、按节点导出精灵/九宫格切片、解析富文本 runs、写 `manifest.json` + warnings + 合成图。绘制部分复用已复刻的内核，新增的是文件组织与元数据组装。
- **Lua 动态控件**（`lua_analyzer.py` + `prefab_id_resolver.py`）：无 AST，靠正则 + 括号配平 + 前向传播。可直译，属于「繁琐但不难」。
- **Cocos 剪贴板桥**（`cocos_clipboard.py`）：本身就是 `ctypes` 直调 Win32（`OpenClipboard`/`RegisterClipboardFormat`），改 C++ 反而更自然，工作量偏小。

### 4.3 可行、但有真实外部依赖需要替换

- **OCR**（`screenshot_search.py`）：目前用 Windows WinRT `OcrEngine`（异步）。C++ 侧两条路：
  - 用 C++/WinRT 直接调同一套 `Windows.Media.Ocr`——行为最接近，但引入 WinRT 依赖；
  - 换 Tesseract 等开源引擎——去掉平台绑定，但识别结果与现有索引/阈值不同，需重调参。
- **拖拽 / 系统剪贴板图片 / 子进程**（`gui.py`）：tkinterdnd2、`ImageGrab.grabclipboard()`、`subprocess.Popen` 都要换成 Win32 / OLE Drag&Drop / `CreateProcess`。

### 4.4 工作量最大：GUI

`gui.py` 规模最大（4598 行），且**不是薄壳**：约 1/3 是纯 UI 装配，1/3 是可直译的算法（命中测试排序、缩放/平移数学、树同步），1/3 是平台 API 与后端胶水。它还在自己内部实现了搜索过滤/排序规则、精灵帧解析、源图路径拼接、9 宫判定、会话路径推断等业务逻辑。

真正需要提前决策的是**用哪个 C++ GUI 框架**，它决定后续全部界面代码的形态。

---

## 5. 复用策略建议

1. **内核直接复用**：把 `prefab_render/src`（布局/文本/光栅/渲染/状态）与 `prefab_tool/src`（参数解析、UTF-8 文件 IO、保真 JSON）作为源码依赖引入 `prefab_preview_c++`，不要重写。保持两条链的口径一致（尤其 `pySum`、`-ffp-contract=off` 这些逐位一致的约束）。
2. **构建沿用**：沿用 `zig c++ -std=c++17` 静态构建，保持「零运行时依赖」这一相对 PyInstaller 的核心优势。
3. **逐层对拍**：新写的每个模块都应配 Python↔C++ 的逐字节/逐位对拍脚本，沿用 `prefab_render/tests/` 已有的探针模式。这是让复刻「可信」的关键，也是既有项目质量高的原因。
4. **平台层隔离**：把 Win32 剪贴板、拖拽、OCR、子进程收敛到单独的 `platform/` 目录，便于将来替换或做非 Windows 版本。

---

## 6. 工作量与风险矩阵

| 模块 | 规模 | 难度 | 依赖风险 | 备注 |
|---|---|---|---|---|
| 渲染/布局/状态内核 | 约 68 文件 | 高（已完成） | 无 | 已验证逐字节一致，可直接复用 |
| 搜索 / 相似度 | 2231 行 | 中 | 索引 schema 兼容 | 纯计算 |
| 切图 / Figma 导出 | 1697 行 | 中 | 复用内核 | 文件与元数据组装为主 |
| Lua 动态控件 | 742 行 | 中 | 无 | 正则解析，繁琐 |
| Cocos 剪贴板桥 | 482 行 | 低 | Win32 | C++ 更自然 |
| 截图搜图 / OCR | 1100 行 | 中高 | **WinRT OCR** | 需换 API 或换引擎 |
| GUI | 4598 行 | 高 | **框架选型** | 最大单块工作量 |
| Skia 文本路径 | — | 高 | Skia 库 | 若要对齐引擎像素才需要 |

**风险清单**：

- **R1 GUI 框架选型与保真**：tkinter 的多窗口联动、画布层叠、`identify_row`、拖拽等细节需要目标框架的等价能力。
- **R2 OCR 替换**：换引擎会改变搜图打分分布，需要重标定。
- **R3 像素对齐目标**：现有 C++ 对齐的是 Python Pillow 回退路径；若产品要求与**引擎/Cocos** 输出一致，则需引入 Skia 栅格（现有项目刻意未做，且 Skia 体积与构建复杂度高）。
- **R4 索引兼容**：若要复用现网 33 MB 索引（schema v9），C++ 打分必须与 Python 完全同构，否则搜索结果会漂移。
- **R5 构建链**：依赖 `zig c++` 工具链；单文件静态 exe 体积较大（可接受）。

---

## 7. 建议实施阶段

1. **阶段一（脚手架 + 内核接入）**：在 `prefab_preview_c++` 建立构建脚本，把 `prefab_render`/`prefab_tool` 源码接入，跑通 `render`/`state` 等价命令并复用其全库对拍脚本，确认移植后的内核仍逐字节一致。
2. **阶段二（无依赖外围）**：移植 `search_index`、`prefab_id_resolver`、`lua_analyzer`、`slice_exporter`、`cocos_clipboard`，逐个配对拍。
3. **阶段三（平台层）**：Win32 剪贴板、拖拽、子进程、OCR（先做 C++/WinRT，保留换引擎的接口边界）。
4. **阶段四（GUI）**：先定框架，再按「纯 UI 装配 → 命中/缩放算法 → 后端胶水」的顺序迁移。
5. **阶段五（打包与验收）**：单文件发布，做与 Python 版的端到端等价验收 + 引擎侧合理性抽检。

---
## 8. 待确认的决策点

1. **复刻范围**：是「全功能 1:1」还是「先 CLI/渲染内核 + 搜索，GUI 暂缓」？这直接决定是否要立即选 GUI 框架。
2. **GUI 框架**：Win32 + Direct2D、Qt、Dear ImGui、还是内嵌 WebView。需按「交互保真度 / 体积 / 维护成本」权衡。
3. **像素对齐目标**：继续对齐 Python Pillow 回退路径（已有 C++ 完美支持），还是必须对齐引擎 Skia 输出（需新增 Skia 路径）。
4. **OCR**：C++/WinRT 复用系统 OCR，还是改用开源引擎（去平台绑定）。
5. **索引兼容**：是否与 Python 版共用同一份 `prefab_search_index.json`（schema v9）。

---

## 9. 附录：模块 → C++ 对照总表

| Python 模块 | C++ 对应 | 状态 |
|---|---|---|
| `prefab_parser.py` | `prefab_tree.{h,cpp}` | 已有 |
| `uuid_index.py` | `asset_index.{h,cpp}` | 已有 |
| `font_metrics.py` | `font_tables.{h,cpp}` | 已有 |
| `renderer._resolve_font_path` | `font_resolve.{h,cpp}` | 已有 |
| `label_wrap.py` + `label_texture.measure_label` | `text_label.{h,cpp}` | 已有 |
| `label_texture.py` 绘制 | `label_layout.{h,cpp}` / `label_paint.{h,cpp}` | 已有 |
| `rich_text.render/paint` | `rich_paint.{h,cpp}` / `text_rich.{h,cpp}` | 已有 |
| `html.parser`（RichText 用） | `html_parser.{h,cpp}` | 已有 |
| `atlas_reader.py` | `sprite_frame.{h,cpp}` | 已有 |
| `raster_ops.py` | `raster_image.{h,cpp}` / `raster_filter.{h,cpp}` | 已有 |
| Pillow `_imagingft` + `Draw.c` | `glyph_raster.{h,cpp}` / `draw_primitive.{h,cpp}` | 已有 |
| BMFont | `bmfont.{h,cpp}` | 已有 |
| `layout_engine.py` | `layout_world.{h,cpp}` | 已有 |
| `component_layout.py` | `layout_component.{h,cpp}` | 已有 |
| `core.prepare_prefab_layout` | `pipeline.{h,cpp}` | 已有 |
| `state_snapshot.py` | `state_snapshot.{h,cpp}` | 已有 |
| `state_compare_v2.py` / `state_diff.py` | `state_compare.{h,cpp}` | 已有 |
| `renderer.render_preview` | `render_node.{h,cpp}` | 已有 |
| `core.generate_preview` / CLI | `commands_render/state/compare/query.cpp` | 已有 |
| `search_index.py` | — | 缺 |
| `screenshot_search.py` | — | 缺（含 OCR） |
| `slice_exporter.py` | — | 缺 |
| `lua_analyzer.py` | — | 缺 |
| `prefab_id_resolver.py` | — | 缺 |
| `cocos_clipboard.py` | — | 缺 |
| `core` 动态控件注入 | — | 缺 |
| `canvas_text.py` / `skia_worker.py` | — | 缺（刻意取舍） |
| `pixel_diff.py` 等验证工具 | — | 缺（非产品） |
| `gui.py` | — | 缺（最大工作量） |
