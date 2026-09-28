# prefab_preview C++ 原版复刻 —— 实施计划（决策落定版）

日期：2026-09-28
前置文档：`C++复刻可行性调研报告.md`

---

## 1. 已确认的决策

| 编号 | 决策项 | 结论 |
|---|---|---|
| D1 | 复刻范围 | **全功能 1:1**（渲染、检索、导出、Lua 动态分析、剪贴板桥、GUI 全部复刻） |
| D2 | 像素对齐目标 | **与引擎输出一致**（对齐 Cocos Creator 2.4.9 导出的参考 PNG，而非 Python 的 Pillow 回退路径） |
| D3 | OCR / GUI 框架 / 索引兼容 | 用户答复「都可以」，由本计划给出默认选型（见第 3 节） |

---

## 2. D2 带来的技术路线变化（重要）

这是三项决策中唯一会改动架构的一项，必须先说清楚。

**现状**：已复刻的 `prefab_render` 内核刻意对齐的是 Python 参考实现的 **Pillow 回退路径**
（`PREFAB_PREVIEW_DISABLE_SKIA=1`），并在该口径下做到全库 2655 个 prefab **逐字节一致**。

**D2 要求**：对齐的是 **引擎导出** 的 PNG。Cocos Creator 2.4.9 编辑器（Electron/Chromium）
的文本由 **Skia** 栅格化，Python 侧为此专门引入了 `skia-python` 的独立文本 worker。
因此，几何/布局/合成这些部分可以继续复用（它们已与参考一致），**唯一需要更换的是文本字形栅格模块**
（`glyph_raster` / `canvas_text` 对应的那条链）。

**Skia 获取可行性核查结论**：

- 本机 `skia-python 144.0.post2` 是**静态链接**进 `skia.cp314-win_amd64.pyd` 的，
  **没有可独立链接的 DLL/LIB**，不能直接给 C++ 使用。
- 磁盘上没有 Skia 源码或预编译产物；本机无 Qt。
- 可选路径（按推荐度）：

| 方案 | 说明 | 风险 |
|---|---|---|
| A. 源码构建 Skia（对齐 m144 里程碑） | 用 depot_tools + gn + ninja 构建与 skia-python 144 同里程碑的 Skia，作为 C++ 依赖。最接近引擎像素。 | 构建耗时长、产物体积大、工具链（需 MSVC）与现有 zig 构建并存 |
| B. 复用预编译 Skia 二进制 | 如 SkiaSharp 的 native 库或 Google 官方预编译产物，取最接近的里程碑。 | 里程碑不完全一致，文本抗锯齿可能有残差 |
| C. 保留 FreeType 路径，接受文本残差 | 不改栅格后端，仅几何/布局对齐引擎。 | **不满足 D2 的严格口径**，只能作为降级 |

**建议**：以方案 A 为主路径（先搭好可插拔的栅格后端接口，FreeType 后端保留作为回归基线），
方案 B 作为过渡，方案 C 仅作为临时降级。**是否严格逐字节达成，需以实际对拍结论为准，不做无根据承诺。**

---

## 3. D3 默认选型

### 3.1 GUI 框架：Qt 6（Widgets）

- 理由：`gui.py` 约 4598 行，是复杂桌面工具（多窗口、节点树、画布缩放/平移/命中测试、
  右键菜单、拖拽）。Qt Widgets 与 tkinter 概念几乎 1:1 对应
  （`QTreeView`↔`Treeview`、`QGraphicsView`↔缩放画布、`QMimeData`↔拖拽、`QMenu`↔右键菜单），
  能把可行性报告里 **R1（GUI 框架选型与保真）** 这一最大风险显著降低。
- 代价：引入 Qt 运行库（可静态构建），体积与 LGPL 合规需要处理。
- 备选：Win32 + Direct2D/DirectWrite，保持零外部依赖，但界面代码量大幅增加。

### 3.2 OCR：C++/WinRT 复用系统 OCR

- 理由：与 Python 版行为最接近，搜索结果打分分布无需重新标定。
- 约束：需要一个能编译 C++/WinRT 的 MSVC 工具链；把 OCR 收敛在 `platform/` 内，
  留出切换 Tesseract 的接口边界。

### 3.3 索引兼容：保持 schema v9 兼容

- 理由：C++ 可直接读写 Python 版生成的 `prefab_search_index.json`，
  既能复用现网索引，也能把「C++ 搜索结果 vs Python 搜索结果」做成对拍验收项。
- 约束：打分逻辑必须与 `search_index.py` 完全同构，否则结果会漂移。

---

## 4. 当前基线（本计划已落地部分）

已把 `prefab_render` 与 `prefab_tool` 中经过验证的内核源码纳入本仓库：

- `src/`（70 个文件）：prefab 解析、布局、文本、富文本、图集/精灵、光栅、渲染、
  状态快照/比较、query 子命令，以及从 `prefab_tool` 并入的 `util.cpp` / `prefab_model.cpp` / `prefab_cli.h`。
- `third_party/`：FreeType、stb、nlohmann/json、ft-config。
- `build.cmd`：`zig c++` 静态构建。

**冒烟验证（已通过）**：

```cmd
build.cmd
prefab_preview_c++.exe render <prefab> --out new.png
```

对 `Bag/PanelBag.prefab` 的结果与参考 `prefab_render.exe` **逐字节一致**
（两者 PNG 的 MD5 相同：`57efb965a55dd8bb3d34a37547d17065`）。说明纳入的内核未发生回归。

---

## 5. 分阶段实施计划

### 阶段 0：基线与验收框架（进行中）
- 建立构建脚本、把已验证内核纳入（**已完成**）。
- 建立 C++ ↔ Python ↔ 引擎 三方对拍框架：几何/状态用逐位比较，像素用逐字节比较，
  并复用 `prefab_render/tests` 已有的探针模式。
- 固化「引擎参考集」路径：`M:\png`（引擎 PNG）、`M:\cocos_state`（引擎状态）、
  `G:\HD\sword3-products\tools\CocosCreator\project\assets\Prefab`（prefab 根）。

### 阶段 1：栅格后端可插拔化（D2 关键路径）
- 在渲染内核中抽出文本栅格后端接口，现有 FreeType 实现作为 `freetype` 后端保留。
- 接入 Skia 后端（方案 A/B），先做单字形/单行文本的对拍，再扩到整图。
- 验收：对引擎参考集，文本抗锯齿差异收敛到 0（或明确记录残差分布与根因）。

### 阶段 2：无外部依赖的外围模块
- `search_index`（关键词搜索、相似度、索引构建）→ C++，保持 schema v9 兼容。
- `prefab_id_resolver`、`lua_analyzer`（Lua 动态控件）。
- `slice_exporter`（切图 + manifest，复用已复刻绘制内核）。
- `cocos_clipboard`（Win32 剪贴板 + Cocos 专有格式）。
- 每个模块配 Python ↔ C++ 对拍。

### 阶段 3：平台层
- `platform/`：Win32 剪贴板、OLE 拖拽、`CreateProcess` 子进程、C++/WinRT OCR。
- OCR 先接口后实现，保证可替换。

### 阶段 4：GUI（Qt 6 Widgets）
- 顺序：纯 UI 装配 → 命中测试/缩放平移算法 → 后端胶水。
- 复用 gui.py 已梳理的交互清单（见可行性报告与 `gui.py` 关键行号）。

### 阶段 5：打包与端到端验收
- 单文件发布（无 Python/PyInstaller 依赖）。
- 与 Python 版做端到端等价验收；对引擎参考集做像素验收。
- 补 `THIRD_PARTY` 许可声明（Skia、Qt 等）。

---

## 6. 风险与对策

| 编号 | 风险 | 影响 | 对策 |
|---|---|---|---|
| R1 | 引擎像素严格逐字节可能达不到（字型提示/亚像素/复杂脚本） | D2 验收 | 分阶段量化残差；先做到几何/合成全等，再逐类收敛文本；如实报告，不做无根据承诺 |
| R2 | Skia 源码构建成本高、体积大 | 工期/分发 | 先做可插拔后端；过渡期用预编译二进制；评估静态裁剪 |
| R3 | Qt 引入后体积与许可 | 分发 | 静态构建评估；保留 Win32 备选；补许可声明 |
| R4 | 索引 schema 漂移导致搜索结果不一致 | 阶段 2 | 以 Python 索引为基准做对拍，打分函数逐条对齐 |
| R5 | 工具链分裂（zig 负责内核、MSVC 负责 WinRT/Ocr/Qt） | 构建复杂度 | 用统一构建入口（CMake 或脚本）编排两套工具链 |
| R6 | 源码复用后与上游 `prefab_render` 分叉 | 维护 | 本仓库为复刻主体；上游修复按需手工回合，记录同步点 |

---

## 7. 建议的下一步（立即可执行）

1. 搭对拍框架并把阶段 0 的「引擎参考集」跑通一次全量基线（记录当前与引擎的差异分布）。
2. 确认 Skia 采用方案 A 还是 B，并准备构建环境（depot_tools / gn / ninja、MSVC）。
3. 抽出文本栅格后端接口（阶段 1 第一步），保持现有 FreeType 输出逐字节不变。

---

## 8. 复刻范围清单（D1 = 全功能 1:1）

| 功能面 | Python 来源 | C++ 状态 |
|---|---|---|
| 渲染内核（解析/布局/文本/富文本/图集/光栅） | `renderer.py` 等 | 已有（对齐 Pillow 路径） |
| 状态快照与比较 | `state_snapshot.py` / `state_compare_v2.py` / `state_diff.py` | 已有 |
| 整图 PNG 渲染 / 批量 | `core.py` / `prefab_preview_cli.py` | 已有 |
| 引擎像素对齐（Skia 文本） | `canvas_text.py` / `skia_worker.py` | **待做（阶段 1）** |
| 关键词搜索 / 相似度 / 索引 | `search_index.py` | 待做（阶段 2） |
| 截图搜图 + OCR | `screenshot_search.py` | 待做（阶段 2/3） |
| 切图 / Figma 导出 | `slice_exporter.py` | 待做（阶段 2） |
| Lua 动态控件分析 | `lua_analyzer.py` / `prefab_id_resolver.py` | 待做（阶段 2） |
| 动态控件注入渲染 | `core._inject_dynamic_widgets` | 待做（阶段 2） |
| Cocos 剪贴板桥 | `cocos_clipboard.py` | 待做（阶段 2） |
| GUI（主窗/层级/画布/搜索/导出/拖拽） | `gui.py` | 待做（阶段 4） |
| 验证工具（开发期，非产品） | `pixel_diff.py` / `render_validation.py` | 视需要（阶段 0/5） |
