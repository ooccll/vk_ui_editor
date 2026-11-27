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

---

## 9. 验收口径修正与引擎基线（2026-09-28 补充）

用户补充明确：**C++ 复刻的唯一像素验收基准是 `M:\png`（真实游戏内效果）。**
不要求与 Python 工具对齐；Python 工具本身也尚未完全对齐 `M:\png`。
若 C++ 能用更好的实现直接逼近 `M:\png`，即为最优。

由此对第 2 节的调整：

- 「对齐 Python Pillow 回退路径」**不再是验收目标**，降级为**差异定位的诊断手段**。
- 为对齐 Python 而引入的 Pillow 特异性补丁（`Image.resize` 细高图分支、`pySum` 补偿求和等），
  只保留「对引擎同样成立」的部分；若某补丁会把结果推离 `M:\png`，应替换为引擎口径实现。
- 布局/状态链仍以引擎态为准（`M:\png/<相对路径>.state.json`）。

### 9.1 基线框架与运行

新增 `tests/engine_baseline.py`（阶段 0，开发期工具）：逐个 prefab 用
`prefab_preview_c++.exe render` 出图，与 `M:\png` 引擎 PNG 逐像素比较
（不缩放、不对齐、不加容差遮罩）。参考集 `M:\png` 下 2655 个 PNG + 同名 `.state.json`
与 prefab 根一一对应。

```cmd
python tests/engine_baseline.py ^
  --prefab-root G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab ^
  --reference-root M:/png ^
  --output-root M:/prefab_cpp_baseline/full --jobs 12
```

### 9.2 全量基线结果（2655 例，2026-09-28）

产物：`M:/prefab_cpp_baseline/full/report.json`、`summary.md`。

| 指标 | 值 |
|---|---|
| 用例数 / 成功 | 2655 / 2655 |
| 整图 RGBA 完全一致 | 403（其中可见内容 63，空白 340） |
| 可见并集 RGB MAE 均值 | 2.12 |
| 可见并集 RGB MAE 最大 | 81.86 |
| MAE ≤ 0.1 / 0.5 / 1.0 / 2.0 / 5.0 / 10.0 的用例数 | 526 / 1056 / 1439 / 1897 / 2338 / 2538 |
| 耗时 | 317.6 s（12 并发） |

结论：**布局与合成已高度吻合**（约 40% 用例 MAE ≤ 1.0），残差集中在文本字型抗锯齿
与个别资源/混合路径；最差用例多为小尺寸、文本密集的 Cell/Tips 控件。

### 9.3 对路线的影响

基线印证了第 2 节的判断：**主要残差在文本栅格化**。因此阶段 1（可插拔栅格后端 + Skia）
仍是逼近 `M:\png` 的关键路径；且由于不再需要对 Python 逐字节负责，Skia 后端可以采用
最贴近引擎的方式实现，不受 Pillow 行为约束。

### 9.4 残差归因证据（按是否含文本组件分层）

对全部 2655 例按 prefab 内是否含 `cc.Label` / `cc.RichText` 组件分层，统计可见并集 RGB MAE：

| 分层 | 用例数 | 完全一致 | 均值 | 中位数 | P90 | 最大 |
|---|---|---|---|---|---|---|
| 不含任何文本组件 | 240 | 147（61.3%） | 0.769 | 0.000 | 2.474 | 16.02 |
| 含文本组件 | 2415 | 257（10.6%） | 2.256 | 0.963 | 6.284 | 81.86 |

结论（有证据支撑）：

- **文本是主导残差**：不含文本的用例中位数差为 0、61% 完全一致；含文本的用例中位数
  仍有 0.963，完全一致率仅 10.6%，且全部最差用例都含文本组件。
- **但残差不止于文本**：不含文本的用例最大仍有 16.02，说明还有少量非文本机制
  （精灵/混合/资源路径）需要单独定位，不能全部归因于字型栅格。

因此阶段 1 除 Skia 文本后端外，还需对不含文本却仍有差异的用例单独建组排查。

---

## 10. 阶段 1 进展

### 10.1 文本栅格后端接口已抽出（2026-09-28，行为不变）

新增 `src/text_raster.h` / `src/text_raster.cpp`：

- `ITextRaster`：唯一原语 `renderMask(...)`（字形/描边 → 灰度掩码），口径与
  Pillow `getmask2(text, "L", anchor=…, stroke_width=…, stroke_filled=…, start=…)` 对齐。
- `createTextRaster(backend, err)` 工厂 + `defaultTextRasterBackend()`；
  当前注册后端只有 `"freetype"`（`GlyphEngine` 实现，默认；`"pillow"` 为等价别名）。
- 组装层 `drawText` / `blendMask` / `label_paint` / `rich_paint` 改为只依赖 `ITextRaster`，
  与具体栅格库解耦。`render_node` 的 `RenderContext` 用 `std::unique_ptr<ITextRaster>`
  经工厂创建；`RenderOptions` 新增 `textRasterBackend`（默认 `"freetype"`）。
- CLI 新增 `--text-backend NAME`（未知后端明确报错，不做静默降级）。

**验证（无回归）**：

- 默认输出与重构前逐字节相同：`Bag/PanelBag.prefab`、`Public/WidgetItemTipContent13.prefab`
  的 PNG MD5 与参考 `prefab_render.exe` 完全一致。
- 30 例引擎基线子集指标与重构前**逐位相同**（可见并集 RGB MAE 均值
  `2.213242659660971`，最大 `12.63170731707317`）。
- `--text-backend nosuch` 返回 `ok=false` 与清晰错误。

下一步即在此接口上接入 `"skia"` 后端（第 2 节方案 A/B），逐步收敛第 9.2 节的文本残差。

---

## 11. 阶段 2 进展

### 11.1 search_index 移植完成（2026-09-28）

`search_index.py` → `src/search_index.{h,cpp}` + `search` 子命令，见
`doc/archive/STAGE2_search_index_port.md`。要点：

- 新增 CLI：`search` 的 `--query` / `--sprite` / `--similar` / `--analyze` / `--build-index`。
- 保持 schema v9 兼容，可直接读写现网 33MB 索引。
- 对拍（`tests/search_parity.py`、`tests/index_build_parity.py`）：query 37、sprite 7、
  analyze 200、similar 20、索引构建 2655 全量 + 60 样本全字段，**全部 0 失败**。
- 旧索引与 C++ 构建结果的差异经取证**全部为语料漂移**，非移植问题。

阶段 2 剩余：`prefab_id_resolver`、`lua_analyzer`、`slice_exporter`、`cocos_clipboard`
（以及 `screenshot_search` 中的 OCR，属阶段 2/3）。

### 11.2 prefab_id_resolver 移植完成（2026-09-28）

`prefab_id_resolver.py` → `src/prefab_id_resolver.{h,cpp}` + `resolve` 子命令，见
`doc/archive/STAGE2_prefab_id_resolver.md`。

- 新增 CLI：`resolve` 的 `--name` / `--all`；`--client-mui` 可由 `--prefab-root` 自动推导。
- 对拍（`tests/prefab_id_parity.py`）：name→id 1782、id→info 1786、resolve 1782 条路径，
  **全部一致**。
- 关键取证：basename 回退对遍历顺序敏感（`WidgetAcupointTip` 重名），C++ 改用
  `os.walk` 等价的「先文件后子目录」顺序后与 Python 完全一致。

阶段 2 剩余：`lua_analyzer`（含 `core._inject_dynamic_widgets`）、`slice_exporter`、
`cocos_clipboard`（以及 `screenshot_search` 中的 OCR，属阶段 2/3）。

### 11.3 lua_analyzer 分析引擎移植完成（2026-09-28）

`lua_analyzer.py` → `src/lua_analyzer.{h,cpp}` + `lua` 子命令，见
`doc/archive/STAGE2_lua_analyzer.md`。

- 用标准库 `std::regex`（ECMAScript）复刻 30 余条正则；逐条对齐 CRLF/BOM/注释截断/
  插入顺序等行为；加字面量前置过滤提速 5×。
- 对拍（`tests/lua_parity.py`）：原单测 8 用例 + 全量语料 3011 文件
  （2878 动态控件、14 子调用），**全部 0 失败**。
- 剩余：`core._inject_dynamic_widgets`（注入 + 布局 + 渲染集成），需在 C++ 侧新增
  LuaBind 变量映射、`dynamic_children` 存储与动态节点遍历。

阶段 2 剩余：`core._inject_dynamic_widgets`、`slice_exporter`、`cocos_clipboard`
（以及 `screenshot_search` 中的 OCR，属阶段 2/3）。

### 11.4 动态子控件注入完成（2026-09-28）

`core._inject_dynamic_widgets` 等 → `src/dynamic_widgets.{h,cpp}` + `dynamic` 子命令，
并扩展 `prefab_tree`（LuaBind 变量映射 / DynamicChild）、`layout_world`
（`layoutDynamicRoot`）、`pipeline`（`prepareSpriteSizesForTree`）。见
`doc/archive/STAGE2_dynamic_widgets.md`。

- 对拍（`tests/dynamic_parity.py`）：150 个含 `cc.LuaBind` 的 prefab、196 条动态控件
  记录，**全部 0 失败**。
- 渲染：`render --lua`（默认关闭，不改既有基线）。像素对拍
  （`tests/dynamic_render_parity.py`）显示动态净贡献为 0~5,510 / 5,760,000 字节，
  `Camera/PanelAtmosphere` 完全一致；取证见 `doc/archive/STAGE2_dynamic_widgets.md` 第 5 节
  （含 PIL「alpha_composite 预乘」与「ImageDraw.rectangle 覆盖」两处口径纠正）。

阶段 2 剩余：`slice_exporter`、`cocos_clipboard`
（以及 `screenshot_search` 中的 OCR，属阶段 2/3）。

### 11.6 slice_exporter 移植（进行中，2026-09-28）

已完成**富文本 runs 解析**、**像素去重签名（SHA-1）**、**manifest 骨架字段**与
**文本组件字体信息**四个片段：`src/rich_text_runs.{h,cpp}` / `src/sha1.{h,cpp}` /
`src/slice_manifest.{h,cpp}` / `src/font_names.{h,cpp}` / `src/slice_text_info.{h,cpp}` +
`runs`/`sig`/`manifest`/`fontinfo` 子命令；对拍 22 合成 + 400 语料 RichText 组件、
150 例 SHA-1 边界、40 个 prefab 骨架、365 个文本组件字体信息，**全部 0 失败**
（字体名含已取证的「参考实现代码页乱码」明示差异）。
剩余子系统（manifest 的文本/精灵字段、精灵/九宫格切片、合成图、stale 清理、
单节点导出）与明示边界见 `doc/archive/STAGE2_slice_exporter.md`。

### 11.7 slice_exporter 移植完成（2026-09-28）

在 11.6 基础上补齐 **manifest 文本/精灵字段**、**精灵 PNG / 九宫格导出**、**合成图**、
**stale 清理**与**两个导出入口**：`src/slice_sprite_info.{h,cpp}`、`src/slice_exporter.{h,cpp}`
+ `export` / `node-export` 子命令。`slice_exporter.py`（1697 行）到此移植完毕。

- 对拍：`tests/nodeinfo_parity.py`（120 prefab、6047 节点）、`tests/slice_export_parity.py`
  （20 prefab、229 个 PNG 逐像素）、`tests/node_export_parity.py`（20 prefab、50 项），
  **全部 0 失败**；合成图按报告（Pillow 同口径 17/20 为 0 残差）。
- 明示边界：`_build_slice_piece_specs` / `_export_slice_piece_assets` / `_clamp_slice_borders`
  在参考实现中无调用点，未移植；`show_wireframe` / `show_names` 未移植，请求即报错。
- 取证：`fs::path(std::string)` 的中文路径陷阱（见 `doc/archive/STAGE2_slice_exporter.md` 第 4c.2 节）。

### 11.8 cocos_clipboard 移植完成（2026-09-28）

`cocos_clipboard.py` → `src/cocos_clipboard.{h,cpp}` + `clipboard` 子命令，见
`doc/archive/STAGE2_cocos_clipboard.md`。

- 对拍（`tests/cocos_clipboard_parity.py`）：`--payload` 30 个 prefab、115 个节点对象列表；
  `--bridge` payload 文件；`--encode-sample` 5 个合成样本；`--formats` 同一剪贴板逐行；
  `--copy` 无样本报错，**全部 0 失败**。
- 明示边界：写剪贴板需 Cocos 样本格式，无样本时明确报错（与参考实现同语义）；
  gb18030 文本解码以 CP936 近似（仅影响非 Cocos 剪贴板的预览文本）。

### 11.9 screenshot_search 的 OCR 移植完成（2026-09-28）

`screenshot_search.extract_ocr_text` → `src/ocr.{h,cpp}` + `ocr` 子命令，见
`doc/archive/STAGE2_screenshot_ocr.md`。

- 实现路径：参考实现经 Python `winrt` 投影调用 `Windows.Media.Ocr`；本实现改由
  PowerShell 调用**同一 WinRT OCR 引擎**（无需 MSVC / C++/WinRT），子进程封装抽到
  `src/win_process.{h,cpp}`（`font_names` 一并复用）。
- 对拍（`tests/ocr_parity.py`）：8 张渲染图（7 张有文字），**0 失败**。
- 明示边界：需要 Windows 10+ 与 OCR 语言包（失败时输出 `ocrError`）；输入须为 PNG。

### 11.10 screenshot_search 的文本侧移植完成（2026-09-28）

`_build_ocr_signature` / `_score_text_signature_against_item` / `_collect_text_score_map`
及其纯字符串工具 → `src/screenshot_text.{h,cpp}` + `imsearch` 子命令，见
`doc/archive/STAGE2_screenshot_text.md`。

- 复用 `search_index`（新增 `tokenizeText` / `scoreQueryAgainstItemResult` 包装）。
- 对拍（`tests/imsearch_text_parity.py`）：签名 50 项、打分 9 组、structure-terms 3 组，
  **0 失败**；`reasons` 按多重集比较且不截断（沿用 search_index 的 set 顺序口径）。

### 11.11 screenshot_search 的结构侧与总入口移植完成（2026-09-28）

`_infer_structure_from_image` / `_apply_structure_keyword_override` /
`_score_structure_signature_against_item` / `search_prefabs_by_image` →
`src/screenshot_structure.{h,cpp}`（`imsearch --structure` / `--search-image`），见
`doc/archive/STAGE2_screenshot_structure.md`。

- 新增 `raster_image` 原语：`toGrayL`（Pillow L24，6000 随机像素逐位一致）、`resizeL`
  （"L" 单通道 BILINEAR；LANCZOS 分支保留备用）。
- 取证并复刻 numpy float32 归约：1-D 八路展开+树形归约（`np.var` 500/500 一致）、
  轴 0 顺序累加（100/100 一致）。
- 对拍（`tests/imsearch_structure_parity.py`）：结构签名 32 项、总入口 24 项，**0 失败**。
- 明示边界：`_collect_visual_candidates` 及其整条图像特征链（bHASH/dHASH/cosine 等）在参考
  实现中**无调用点**（死代码），未移植；`search_prefabs_by_image` 为 index_only。

阶段 2 至此收尾：`search_index` / `prefab_id_resolver` / `lua_analyzer` / 动态子控件注入与渲染 /
`slice_exporter` / `cocos_clipboard` / `screenshot_search`（OCR + 文本 + 结构）全部移植完成。

### 11.12 阶段 4：Qt 安装与 GUI 骨架（2026-09-29）

- 安装 Qt 6.8.3 (win64_mingw) + MinGW 13.1（约 921 MB，`C:\Qt`），见
  `doc/ENV_qt_install.md`（含镜像安装方式与工具链约束）。
- 关键约束：内核是 zig/MSVC-ABI，Qt 是 MinGW/libstdc++，**GUI 必须与 Qt 同工具链**。
  选择**路线 A**：独立 Qt 前端，通过子进程调用已验证的内核 CLI（内核不动、无需重新验收）。
- `gui/`：最小可运行前端（prefab 列表 + 渲染画布 + 节点树 + 导出/OCR/剪贴板桥 + 日志），
  构建见 `gui/README.md`；无界面自检 `--selftest` 验证 QProcess 接线通过。
- 待定：路线 A 与路线 B（内核改用 MinGW 重建、进程内链接）的最终取舍；
  `gui.py`（约 4598 行）的完整交互面尚未实现。

### 11.13 单 exe 可行性实验：MinGW 重建内核（2026-09-29）

为回答「不自解压的单 exe 能否做到」，先用 MinGW GCC 13.1 重建内核并验证一致性
（`tools/build_mingw.sh`，源列表从 build.cmd 解析），见
`doc/archive/STAGE4_single_exe_feasibility.md`：

- 渲染 PNG md5：25/25 与 zig/MSVC 构建**逐位一致**（哨兵 `9adac4cb…` 相同）；
- `state` JSON：8/8 逐字节一致（仅 `generatedAt` 时间戳不同）；
- `slice_export_parity.py` 用 MinGW exe 对 Python 参考：**0 失败**。

结论：真单 exe（静态 Qt + 内核并入）**可行且不牺牲已验收的像素/状态一致性**；但需投入
静态 Qt 构建、内核/GUI 结构化改造、Skia DLL 取舍（13 MB）与 LGPL 合规，另需全量复验。

### 11.14 不用 Qt 的路线：ImGui 前端探针（2026-09-29）

对比后确认：**不用 Qt 更契合本项目**——可继续用现有 zig 工具链，GUI 与内核同 ABI 即可
进程内链接，单 exe 是自然结果，且不需要 MinGW/静态 Qt，也不用重新验收。

- 体积实测（strip + -O2）：纯 Win32/GDI 探针 **71 KB**；ImGui(Win32+D3D11) 最小应用 **1.02 MB**；
  最终单 exe 由内核主导（内核自身 3.9 MB）→ 约 4.0 / 4.9 MB（Qt 静态是十几 MB 级）。
- 深色能力：ImGui 一行 `StyleColorsDark()` 即可；纯 Win32 需自绘全部控件。且参考实现
  `gui.py` 本身就是深色（ttk `clam`，#1e1e24 底 / #d4dce8 字），可直接照搬配色。
- 已落地 `gui_imgui/`（探针，见其 README）：Win32+D3D11+ImGui，**进程内**调用
  `loadPrefabTree → preparePrefabLayout → renderPreview`，节点树用 `collectSliceSkeleton`；
  vendored `third_party/imgui`（v1.92.9-docking，MIT）。
- 实测：exe 4.8 MB、依赖仅系统 DLL、`--selftest` 进程内渲染 1600x900 ≈ 0.7s、
  `--shot` 自出帧核对 windowBg=#1e1e24、画布适配比例与 `min(w/1600,h/900)` 一致。
- 仍未实现：`gui.py` 的其余交互面（搜索/导出面板、右键菜单、拖拽、命中测试选择等）。

**结论：GUI 框架建议改走 ImGui（不用 Qt）**；Qt 那条线（`gui/`）保留未动，仅作对比。

### 11.15 ImGui 前端推进：交互核心 + 可见性开关（2026-09-29）

按 `gui.py` 的交互面逐步补齐（清单见该轮对话；截图搜图按要求暂不做）：

- 已实现：选中即渲染、画布命中测试（顺序同参考实现口径）、Ctrl+滚轮缩放 / 滚轮切换重叠候选 /
  中键右键平移、树↔画布双向联动（路径做稳定 ID）、节点信息与复制名称/导出节点 PNG/保存 PNG/
  打开输出目录、**常驻节点树**（原版是独立窗口 + 勾选框，本版按需求常驻）、可拖动分隔条、
  **可见性开关**（`●`/`○`，语义照搬原版 _toggle_preview_node_visibility）。
- 内核：`RenderOptions` 新增 `hiddenNodes` / `forcedVisibleNodes`（键 `Node::idx`），
  `renderNode`/`renderNodeContents` 改用统一的 `nodeIsVisible`（对应 renderer._node_is_visible）。
  空集合时行为逐位不变 —— 哨兵 md5 未变、slice_export 对拍复跑 0 失败。
- 验证：隐藏背景节点后渲染帧 19.5% 采样像素变化、命中列表 23→22；`--hide` 供脚本化验证。
- 待做：搜索面板与结果列表、切图/节点导出面板、右键菜单与快捷键、文件拖放/剪贴板取图、
  动态 Widget 列表、界面层级独立窗口（本版为常驻面板）、GUI 状态持久化。**截图搜图暂不做**。

### 11.16 ImGui 前端：搜索面板 + 结果列表（2026-09-29）

按 `gui.py` 左栏主体补齐检索面（截图搜图按要求暂不做）：

- 左栏改为**统一结果列表**，四种来源共用同一模型 `ResultRow`：目录浏览（「刷新目录」+ 相对路径
  过滤）、关键词搜索、精灵名搜索、相似度搜索。列为 `Prefab / 匹配度 / 路径 / 描述`，另把
  `reasons` 附在路径列并作悬停提示（同原版 `_populate_results` 的列口径）。
- 检索分派同原版 `_search_worker`：先 `searchPrefabsBySpriteName` 命中即用（`mode=sprite`），
  否则退回 `searchPrefabs`（`mode=query`，上限 50）；「找当前相似」走 `findSimilarPrefabs`
  （先 `loadPrefabTree` + `analyzePrefab` 现场分析当前 prefab，与 `search --similar` 同口径）。
  展示排序按 `-score → 类型优先级(panel/widget/其它) → rel_path`（对应 `_prepare_results_for_display`）。
- 索引：默认按 环境变量 `PREFAB_SEARCH_INDEX` → exe 同级 → `../../../prefab_preview/` 依次探测
  （原版索引位于 `tools/prefab_preview/prefab_search_index.json`），亦可用 `--index` 指定；
  「重建索引」在**后台线程**调 `buildSearchIndex`，完成后自动重载（避免阻塞界面）。
- 选中结果即加载并渲染该 prefab（对应 `_on_result_selected`）；
  精灵名命中时按 `node_name` 在上游骨架中选中被命中节点（找不到则明确记日志，不静默降级）。
- 验证（进程内直连内核，与 CLI 逐条对齐）：
  - `--search bag` → `mode=sprite`、2 条，与 `search --sprite bag` **完全一致**（PanelHalfBag /
    PanelHalfBag2，score 104）；
  - `--search button` / `--search currency` → `mode=query`，Top-3 名称与分数与 `search --query` 一致；
  - `--find-similar`（以 PanelLeftBag 为模板）→ 前 3 条与 `search --similar` 一致（156/152/151）；
  - 出图 `--shot`：`mode=sprite count=2` / `mode=directory count=2656`；采样像素确认深色主题
    （面板 `#1a1a22`、画布 `#141418`、强调 `#2a6496`）。
- 未做：结构/功能关键词下拉与过滤规则（原版 `gui.py` 的弹窗单选 + `STRUCTURE/FUNCTION_FILTER_RULES`，
  C++ 侧尚未移植这些选项表）、截图搜图（按要求暂不做）、结果列表的右键菜单与键盘上下选择。

### 11.17 ImGui 前端：切图导出 + 节点右键菜单（2026-09-29）

- **切图导出**：工具条「生成切图PNG」→ `pr::exportPrefabSlices`，输出 `out/slice/<prefab>_png/`。
  在**后台线程**执行（同原版 daemon 线程），完成后状态显示「切图完成: 唯一 N / 复用 M」；
  不自动打开目录（原版亦不自动打开）。文本后端固定 `freetype`——GUI 走零外部依赖路线
  （`skia` 需 `libSkiaSharp.dll`，本版没有），与预览渲染一致；用 CLI 同后端对拍确认数字一致。
- **节点右键菜单**（节点树行右键 + 画布右键「点击」；拖动仍是平移）：对应
  `gui.py._show_preview_node_context_menu`，菜单项「复制节点，可粘贴到UI编辑器」/「复制节点名称」/
  「导出png」(raw)/「打开切图所在目录」/「导出png（9宫图拉伸后）」(stretched_9slice)。
  复制走 `pr::writeNodeSubtreeBridgePayload`（写 Cocos 桥接 payload + 把节点名放进系统剪贴板），
  失败时明确报错（不静默降级）。
- 节点 id 口径：一律取骨架 `itemIndex`（= prefab `data` 数组下标 `Node::idx`）——与内核
  `node-export` / `clipboard --node` 完全同口径（`mapStaticNodesById` 也按该键建表）。
- 新增脚本化验证入口：`--export-slices`（同步等待）、`--export-node <idx>`、`--copy-node <idx>`。
- 验证（PanelBag.prefab，进程内直连内核）：
  - `--export-slices` → 「唯一 24 / 复用 33」，与 `export --text-backend freetype` 输出**完全一致**；
  - `--export-node 1` → 文件数 21、模式 raw，与 `node-export --node 1` 的 21 个一致；
    9 宫模式 `stretched_9slice` 经 CLI 确认可用（该节点 2 个文件）；
  - `--copy-node 1` → 成功写入桥接 payload（`%TEMP%\prefab_preview_cocos_bridge\prefab_preview_node.json`）；
  - 内核哨兵 md5 未变（本次未改内核）。
- 未做：切图导出进度条（原版也没有）、「打开切图所在目录」指到**导出**目录而非节点的源切图目录
  （内核未提供源切图目录查询）、结果列表的键盘选择与 Ctrl+C。

### 11.18 ImGui 前端：动态 Widget 列表 + 修正 Lua 注入（2026-09-29）

- **修正一个实际缺陷**：此前 GUI 的「Lua 动态」只设置了 `RenderOptions.lua`，但内核**不会**在
  `renderPreview` 内部注入动态子控件（注入需调用方显式执行，见 `commands_render.cpp`），
  因此该勾选框实际不生效。现在按 `布局 → injectDynamicWidgetsRecursive → 渲染` 的顺序执行，
  与 CLI `render --lua` / `dynamic` 同口径；「Lua 动态」「不渲染文本」切换后立即重渲染。
- **动态 Widget 列表**（对应 `gui.py` 左栏结果列表下方的 `_dynamic_widget_tree`）：
  数据取 `pr::collectDynamicWidgetRecords`；按 `id` 去重、同名追加宿主后缀、`conditional` 追加
  「条件」（口径照搬 `_dynamic_widget_list_text` / `_dynamic_widget_host_label`）；
  列为 `动态 Widget / 宿主`，标题 `<prefab> 动态加载了：`；无控件时不显示（同原版
  pack/pack_forget）。单击行联动选中**宿主节点**（按 `host_node_id` → `itemIndex` 定位骨架路径，
  宿主被隐藏时仍高亮树节点并记日志）；右键菜单 `在资源管理器中定位` / `复制名称`
  （原版该项是拉起其外部编辑器，本版用系统定位替代，已在 README 差异段注明）。
- 新增脚本化验证入口：`--lua`（启动即注入）、`--dump-rgba <file>`（落原始 RGBA 供逐字节对拍）。
- 验证（`Achievement/PanelAchievementContent.prefab`，13 个动态控件）：
  - GUI `--selftest --lua` → `dynamic=13`，与 CLI `dynamic` 的 13 完全一致；
  - **逐字节渲染对拍**：GUI `--lua --dump-rgba` 与 CLI `render --lua --text-backend freetype
    --dump-rgba` 的 md5 **相同**（`99c2d794e7439670fcdd81f7972bc2aa`）；
    不勾 Lua 时亦相同（`8c8f60a9b913da6484d8a4be08f11d22`）——同一 prefab 下两者像素不同，
    说明注入确实生效且口径一致；
  - 内核哨兵 md5 未变（本次未改内核）。
- 未做：动态控件的画布悬停/命中与高亮（原版画布上可命中动态控件并画选中框）、
  原版「打开动态 Widget」的外部编辑器拉起。

### 11.19 ImGui 前端：画布上的动态控件命中与高亮（2026-09-29）

- 补上 11.18 的另一半：`pr::collectDynamicWidgetGeometry`（`left/bottom/width/height`）换算为
  文档 `top`（`top = canvasH - bottom - height`，口径同 `boundsToManifest`），建立画布命中矩形。
- **动态控件优先于节点**（照搬原版 `_on_preview_canvas_motion` / `_on_preview_canvas_click` /
  `_on_preview_canvas_right_click`）：命中动态控件时清空节点悬停候选；滚轮在重叠的**动态控件**
  之间轮换（否则才轮到节点候选）；左键选中动态控件（蓝框 + 联动列表与宿主节点）；右键打开
  动态控件菜单。命中排序为「晚者优先 + 按 id 去重」（同 `_find_dynamic_widgets_at`）。
- 验证（`Achievement/PanelAchievementContent.prefab`，13 个动态控件）：
  - GUI 自检输出的 13 条换算矩形与 CLI `dynamic` 的 `dynamic_widget_geometry` **逐条一致**
    （容差 0.05 像素，实测 mismatch 0）；文档中心 (800,450) 命中 `WidgetAchievementMapScreen`；
  - 渲染逐字节对拍仍相同（`99c2d794e7439670fcdd81f7972bc2aa`）；内核哨兵 md5 未变。
- 未做：动态控件的悬停框用实线（ImDrawList 无虚线 API；原版为虚线），其余同原版。

### 11.20 ImGui 前端：键盘快捷键（2026-09-29）

- `Ctrl+C`（对应 `gui.py` 的 `_copy_selected_result_filename` / `_copy_hierarchy_selected_node` /
  `_copy_selected_preview_node_from_main`，按焦点面板分派）：
  结果/动态控件列表有焦点 → 优先复制选中的动态控件名，否则复制选中结果的 **prefab 文件名去扩展名**；
  画布/节点树有焦点 → 复制选中节点名（无节点时退回动态控件名）。
  焦点面板由各子窗口的 `IsWindowFocused()` 每帧记录；有输入框**持有键盘**时不抢按键——
  判据是 `io.WantTextInput || InputTextState.ID == ActiveId`（只读输入框不置前者，见 §11.20.1）。
- `↑`/`↓`（对应 `_on_main_search_result_key` / `_on_result_tree_arrow_key` →`_move_search_result_selection`）：
  移动结果选择并立即加载渲染；**到边界停住不循环**（`max(0, min(len-1, cur+step))`），
  移动后把该行滚动到视野中间。
- 新增脚本化验证入口：`--focus <1|2|3>`（强制焦点面板）+ `--key <ctrl+c|up|down>`（最后一帧注入
  一次按键），结束后打印焦点、选中行与**剪贴板内容**（`GetClipboardText` 真读系统剪贴板）。
- 验证：
  - `--search bag --key down` → `selResult=1`；`--key up`（已在 0）→ `selResult=0`（边界不循环）；
  - `--search bag --focus 1 --key ctrl+c` → `clipboard=PanelHalfBag`（结果文件名去扩展名）；
  - `--open .../Public/PanelLeftBag.prefab --focus 3 --key ctrl+c` → `clipboard=WidgetAnchorTips`
    （画布中心命中节点名）；
  - 内核哨兵 md5 未变。
- 未做：`Ctrl+V` 粘贴截图（截图搜图整体未做）、主窗口之外的全局热键。

### 11.20.1 修复：只读输入框抢走 Ctrl+C（2026-10-04）

- 现象：在日志区选中文字按 `Ctrl+C`，状态提示 `[Clipboard] copied node name: <节点名>`，剪贴板里
  是节点名而不是选中的日志文字。
- 根因：ImGui 1.92 起**只读**输入框不置 `io.WantTextInput`（`imgui_widgets.cpp` 里
  `ime_data->WantTextInput` 的赋值带 `!is_readonly`），而 §11.20 的让位判据只有这一条，于是
  `handleShortcuts` 没让位，`copySelected` 按焦点面板复制了节点名；日志面板从不写 `focusPanel`，
  所以沿用的是上次的「节点树」值。只读框自己的 Ctrl+C 复制本是生效的（`is_copy` 无只读限制），
  但随后被执行更晚的 `copySelected` 覆盖。
- 修复：让位判据补 `InputTextState.ID == ActiveId`（与 ImGui 内部 `IsItemActiveAsInputText()` 同口径，
  只对 InputText 为真，不误伤普通控件焦点）。画布/节点树的 Ctrl+C 分派口径不变（按确认保留）。
  同样修好了检视器里那些只读文本框（引用预览等）。
- 附带：日志框登记 `log-text` 控件矩形，便于脚本化测试点进日志框。
- 回归测试：`tests/gui_log_copy.py`（`--focus 3`/`--focus 2` 下点日志框 + Ctrl+A + Ctrl+C →
  剪贴板是日志整段文字且不含覆盖痕迹）。

### 11.21 ImGui 前端：预览渲染开关补齐（2026-09-29）

- 工具条补齐预览选项（对应原版 `chk_*` 与 `_current_render_options`）：`显示文字`
  (`showText`)、`显示背景图` (`showBackground`)、`渲染精灵` (`sprites`)、`Lua 动态Widget`
  (`lua`+注入)、`动态控件填充/边框` (`dynamicOverlay`)、`根节点坐标生效`
  (`PipelineOptions.cocosCanvas`)。任一改变**立即重渲染**。
- 两处有意的默认值差异（已在 README 列表说明）：「显示背景图」本版默认**关**（与内核
  `RenderOptions::showBackground` 默认一致，避免预览与 CLI 对拍口径漂移；原版默认开）；
  「根节点坐标生效」当时默认**开**（与 CLI `render` 的 `cocosCanvas=true` 一致；原版默认关）。
  **（11.35 已按用户要求改为默认关，与原版一致。）**
- 内核未移植、故无法暴露：`wireframe` / `names` / `auto_zoom_small_widgets`
  （`slice_exporter` 对 `wireframe`/`names` 显式报「未移植」，不静默降级）。
- 新增脚本化验证入口：`--background` / `--no-sprites` / `--no-text` / `--no-dynamic-overlay`
  （与 CLI `render` 同名选项对应）。
- 验证：**7 种组合**的 GUI 渲染与 CLI `render`（同 `--text-backend freetype`）**逐字节一致**：
  | 组合 | md5 |
  |---|---|
  | 默认（PanelBag） | `7162df54b9a8ea58bbc5ba9f7dd6abdf` |
  | `--background` | `6f672837d8384a96a85061a0dde11673` |
  | `--no-sprites` | `85532a68576af12e5eea449e638d010f` |
  | `--no-text` | `a8abb71bedabcd721e41e75986ee500b` |
  | `--lua`（PanelAchievementContent） | `99c2d794e7439670fcdd81f7972bc2aa` |
  | `--lua --no-dynamic-overlay` | `dc5261e3745d9a7bb11bd0e6705ad3d0` |
  （另：同一 prefab 下开关不同则 md5 不同，证明各开关确实生效而非空转。）
  内核哨兵 md5 未变。

### 11.22 ImGui 前端：GUI 状态持久化（2026-09-29）

- 对应 `gui.py._load_gui_state` / `_save_gui_state`（原版只存输入路径到 `gui_state.json`）。
  本版存 `prefab_root` / `last_prefab` / `index_path` 到 **exe 同级的 `gui_state.json`**；
  启动时读回并恢复上次打开的 prefab（不存在则记日志跳过，不崩），路径变化与退出时落盘；
  状态文件损坏按「无状态」处理（同原版）。
- 新增参数：`--state-file <path>`（改用指定状态文件；给了它则各模式都会读状态）、
  `--no-state`（整体关闭）、`--print-state` / `--save-state-now`（配合 `--selftest` 打印/写入）。
- 验证：
  - `--save-state-now` 写出 JSON，内容为 `prefab_root` / `last_prefab` / `index_path` 三项；
  - `--print-state` 读回同样的值（写入→读回一致）；
  - `--shot --state-file <正常状态>` → `current=PanelBag`（确实恢复并渲染）；
  - 把 `last_prefab` 改成不存在的路径 → `current=-`（跳过恢复并记日志）；
  - `--shot` 输出新增 `current=<prefab 名>` 便于核对；内核哨兵 md5 未变。

### 11.23 阶段 4：结构/功能关键词过滤（2026-09-29）

- **内核新增一个小出口**：`pr::itemMatchesEffectiveTag(item, tag)`（对应
  `search_index.item_matches_effective_tag`）——侧向标签（left_side/right_side）走已有的
  `scoreSideTagMatch` 结构性判定，其余直接查 `tags`。仅新增函数，不改既有路径：
  哨兵 md5 未变，`python tests/search_parity.py --skip-analyze` 全量 0 失败。
- **GUI**：新增两个单选下拉「结构：…」「功能：…」（含「无」），移植
  `search_index.STRUCTURE/FUNCTION_KEYWORD_OPTIONS`（17+8 项，value/label 两列）与
  `gui.py.STRUCTURE/FUNCTION_FILTER_RULES` + `_item_matches_keyword_filters`（规则间「与」，
  规则内 types/tags/tokens「或」）与 `_compose_search_query`（关键词值拼进查询串）。
  过滤只在**文本/相似**模式生效（精灵名命中、目录浏览不套用，同原版
  `apply_keyword_filter = mode != directory and not is_sprite_name_search`）。
  关键词值不在规则表时**明确报错**（不静默降级）。
- 顺带按原版修正两处排序口径：`_result_type_priority` 改为「先 `prefab_kind`/`type`，再看名字
  panel/widget 前缀」；展示排序改用 `score_float` 优先（缺省回落 `score`）。
- 新增对拍脚本 `tests/gui_kwfilter_parity.py`（已登记进 `tests/README.md`）：Python 侧用
  `search_index` + 独立复算的规则表算出「应有结果」，与 GUI 自检输出逐例比对 mode/条数/前 3 条。
  **8 个用例 0 失败**（单一关键词、结构+功能组合、精灵名模式不套过滤、无过滤、中文关键词）。
- Windows 细节：**argv 按 ANSI 代码页解释**，中文参数（含 `@文件` 的路径本身）会乱码；
  故 GUI 的 `--search` / `--struct-kw` / `--func-kw` 支持 `@文件` 从 UTF-8 文件读入，
  对拍脚本把取值写到 ASCII 路径 `C:/tmp/prefab_gui_kwfilter/` 再传入。
- 未做：原版截图搜图相关的关键词联动（`_on_keyword_selection_changed` 在有截图时重跑图搜）。

### 11.24 阶段 4：并发安全加固（内核全局缓存加锁，2026-09-29）

- **背景（本轮自查发现的真实缺陷）**：11.17 起 GUI 把「生成切图PNG」放到后台线程执行（对齐原版
  daemon 线程），但内核有 4 处**进程内全局缓存**是「查不到就建」的无锁静态 map：
  `AssetIndex::forPrefab`（asset_index.cpp）、`acquireFont`（font_resolve.cpp）、
  `loadBmFont`（bmfont.cpp）、`loadFontTables`（font_tables.cpp）。
  后台导出线程与主线程渲染同时命中时会并发读写同一 map → 未定义行为。
  （Python 侧有 GIL 兜底，C++ 没有。）
- **修复**：四处各加一把 `std::mutex`，把「查找 + 构建 + 插入」整体纳入临界区；
  `std::map` 结点地址稳定，故**释放锁后返回的引用/裸指针仍然有效**。单线程调用者行为不变。
  不存在锁序环（font_resolve → font_tables 单向）。
- 回归证据（改内核必须全量复核）：
  - 哨兵 md5 `9adac4cb448ef971a429b9d4b21132f1` 未变；
  - `tests/search_parity.py --skip-analyze` 全量 0 失败；
  - `tests/slice_export_parity.py --limit 3` 0 失败（合成图残差 0 像素）；
  - `tests/fontinfo_parity.py --limit 8` 0 失败；
  - `tests/gui_kwfilter_parity.py` 8 用例 0 失败。
- 新增并发冒烟入口 `--stress-threads`：同一进程内「后台切图导出」与「主线程连续渲染」并行，
  结束再渲染一次并落 RGBA。实测连跑 5 次全部 `stress ok=1`，且并发后渲染结果的 md5
  (`99c2d794e7439670fcdd81f7972bc2aa`) 与无并发的基准**完全相同**——
  既没崩也没把缓存读脏。
  （说明：这只是该路径的冒烟核对，不等于形式化证明无竞争。）

### 阶段 4 剩余缺口（已知，未做）

1. **截图搜图**（OCR / 结构 / 文本打分，内核 `imsearch` 已具备）——用户明确要求暂不做；
   随之的截图拖放与 `Ctrl+V` 取图也一并搁置。
2. **`chk_wireframe` / `chk_names` / `chk_auto_zoom_small_widgets`**：参考实现把它们画在**渲染图内**
   （`renderer.py` 的 `OVERLAY_COLORS` / `WIREFRAME_ACTIVE` / 名称文本），而本内核**没有移植**
   （`render_node.cpp` 注明「wireframe / 名字标签 / 动态控件分支未移植」，
   `slice_exporter` 对 `show_wireframe`/`show_names` 显式报「未移植」）。
   **注意**：交接文档称「内核 `RenderOptions` 都有字段，要加很容易」——实测**不成立**，
   这两个字段只在 `SliceExportOptions` 里有占位且会直接报错。若要做，需要按
   `renderer.py` 的口径真移植（含 overlay 配色与名称字体度量），并新增对拍；
   **未做**，以免做出「看起来像但其实不等价」的近似。
3. 「打开切图所在目录」指向导出目录而非节点源切图目录（内核未提供源切图目录查询）；
   动态控件「打开」用系统定位替代原版的外部编辑器。

> 阶段 4 的**总纲/验收文档**见 `doc/archive/STAGE4_gui_imgui.md`（已实现清单、与原版差异、
> 全部验证证据的 md5/命令、已知缺口）。后续续做请以该文档为入口。

### 11.25 阶段 4：线框 / 名称叠加（近似实现，用户确认接受）（2026-09-29）

用户选择「接受近似」。据此实现，**只改 GUI，渲染管线与导出完全不受影响**。

- **口径照搬 `renderer.py._render_node`**：
  - 线框填充：仅当该节点**未绘制精灵纹理**时，按 `OVERLAY_COLORS` 给 `cc.Button` /
    `cc.Toggle` / `cc.ScrollView` 铺半透明底色；
  - 线框描边：`depth > 0` 且屏幕宽高 > 4 → 1px `WIREFRAME_ACTIVE (60,100,140,200)`；
  - 名称：`show_text && show_names && sw>30 && sh>12 && 非文本节点` → 组件徽标（前 2 个，排除
    `Widget/SpriteExt/PrefabInfo/ClearFlag/Sprite`，`180,220,255,220`）+ 节点名
    （`sw>50 && sh>22 && 无精灵纹理`，`100,160,200,180`）；
  - 动态控件标签（`[Dynamic]`/`[Cond] + 名称`）：`show_names || chk_lua` 时绘制。
  - 可见性沿用与命中测试同一套 `nodeVisibleWith` + 骨架 `effectiveVisible`。
- **明示近似**（已在 README/总纲写明）：本版用 ImDrawList **叠加在画布上**，原版把叠加
  **画进渲染图内**（Pillow draw32 描边 + `alpha_composite` 铺底 + Pillow 字体）；
  字体/抗锯齿不同，故**不做逐像素等价声称**，且保存/导出的 PNG **不含**这些叠加
  （已实测：带/不带 `--wireframe --names` 导出，25 个 PNG 逐字节一致、唯一/复用同为 24/33）。
  `has_sprite_texture` 亦为近似：本版取「有启用的 cc.Sprite 且当前渲染精灵」。
- **前置修正**：GUI 建骨架时原传 `index=nullptr`，骨架缺 `sprite`/`text` 字段，
  导致「是否已画精灵 / 是否文本节点」无从判断。改为传真实 index（骨架多出这两个字段，
  不影响节点树与命中测试）。
- **内核小改动**（为对拍提供精确基准）：`manifest` 新增 `--with-index`
  （`--skeleton-only` 时也带 `sprite`/`text`），并在参数解析器的开关表里登记 `with-index`。
  未改动默认路径。
- **新增对拍** `tests/gui_overlay_stats_parity.py`（已登记 tests/README.md）：把 `renderer.py`
  的相关条件用 Python 独立复算，与 GUI 自检输出的 overlay 统计比对**选取逻辑**（不比对像素）。
  3 个 prefab × 3 种开关 = **9 个用例 0 失败**（例：PanelBag 描边 77 / 底色 16 / 名称 71）。
- 像素侧证据（`--shot` 差分）：线框使 10.74% 像素变化、名称 1.21%、两者 11.06%，
  名称在线框之上另增 17264 像素 —— 叠加确实画出来了且互不吞没。
- 回归：哨兵 md5 未变；`slice_skeleton_parity` / `search_parity` / `slice_export_parity` /
  `fontinfo_parity` / `node_export_parity` / `gui_kwfilter_parity` / `gui_overlay_stats_parity`
  全部 0 失败。
- 仍未做：`chk_auto_zoom_small_widgets`（小控件自动缩放，属预览视图行为，本版用 Ctrl+滚轮 +
  加载时自动适配窗口替代）。

### 11.26 阶段 4：动态控件「打开」= 新开一个本工具实例（2026-09-29）

用户要求与 Python 工具同语义：不再用资源管理器定位，而是**新运行一个本工具实例**打开该动态控件。

- 对应 `gui.py._open_dynamic_widget_external` / `_dynamic_widget_launcher_args`：子实例命令行
  `--open <该控件.prefab> --prefab-root <当前根> --no-state --preview-state <当前预览选项 JSON>`。
  - **继承预览选项**：新增 `--preview-state <json>`，键名沿用原版 `_current_preview_state`
    （`sprites`/`show_background`/`show_text`/`wireframe`/`names`/`lua`/`hide_dynamic_border`/
    `cocos_canvas`/`scale`；原版的 `show_hierarchy`/`auto_zoom_small_widgets` 本版无对应项故不传），
    显式开关参数优先于它。
  - **子实例不写状态**：带 `--no-state`（原版是「带初始 prefab 启动时禁用状态保存」
    `_disable_gui_state_save`），避免子窗口退出覆盖父窗口的 `gui_state.json`。
  - 菜单文案与顺序同原版：`打开` 在前、`复制名称` 在后；文件不存在/启动失败分别报
    `动态 Widget 文件不存在: <名>` / `打开动态 Widget 失败: <名>`（同原版文案）。
  - 命令行转义按 MSVC 文档实现（正确处理内层引号与结尾反斜杠），用 `ShellExecuteW` 启动。
- **顺带修掉一个底层问题（对以后所有中文参数都生效）**：`main(int,char**)` 的 argv 是 CRT 按
  ANSI 代码页（CP936）转出来的，含中文的参数（含 `--open` 路径、`--search` 关键词）会乱码。
  改为在启动时用 `GetCommandLineW` + `CommandLineToArgvW` 取 UTF-16 再转 UTF-8。
  实测：`--search 背包` 现在直接可用（此前 count=0），`--struct-kw 左侧` 规则命中正常。
  `@文件` 传参保留但已无必要。
- 新增脚本化验证钩子：父侧 `--launch-dyn <idx>`（走与右键「打开」完全相同的代码路径）+
  `--spawn-probe <file>`（指定子实例把解析结果写到哪）；子侧 `--probe-dump <file>`
  （写文件后立即退出，不开界面）。父子用不同参数名，避免父实例被自己的参数触发退出。
- 验证：
  - `--selftest <PanelAchievementContent> --lua --wireframe --names --launch-dyn 0 --spawn-probe C:/tmp/child_probe.json`
    → 父实例输出 `launch-dyn ok name=WidgetTraceCellTitle target=G:\...\WidgetTraceCellTitle.prefab`；
    子实例写回的探针显示 `auto_open` 为该控件 prefab、`prefab_root` 为当前语料根、
    `disable_state=true`、`preview_state` 继承了父窗口的 `wireframe/names/lua`。
  - 用同一组子实例参数（去掉探针、加 `--shot`）→ `current=WidgetTraceCellTitle`，
    即子实例确实打开并渲染了指定控件。
  - 哨兵 md5 未变；`gui_kwfilter_parity` 8 用例、`gui_overlay_stats_parity` 9 用例仍 0 失败。

### 11.27 阶段 4：高 DPI（4K 屏）适配（2026-09-29）

问题：程序声明了 DPI 感知（`ImGui_ImplWin32_EnableDpiAwareness`，per-monitor v2），Windows 因此
**不会**替我们缩放；而本版字体固定 16px、控件尺寸固定像素、窗口固定 1500×950 —— 在 4K 屏上字很小。
（本机实测 DPI 缩放本来就是 **150%**，所以之前的截图其实已经偏小。）

- 做法（按 1.92 的正规途径）：
  - 缩放比 `scale = 显示器 DPI / 96`（`ImGui_ImplWin32_GetDpiScaleForHwnd`，异常值回落 1.0）；
  - 字体：`style.FontScaleMain = scale`（1.92 起取代 `io.FontGlobalScale`；字形按最终尺寸
    **按需重光栅**，改倍数即时生效，不需重建图集）；
  - 控件尺寸：`applyStyle()` 复位基准尺寸后 `style.ScaleAllSizes(scale)`（避免累积）；
  - 窗口按 `1500×scale × 950×scale` 物理像素创建，**超出显示器工作区则夹到工作区内**（缩放比不变）；
  - 面板宽度初始按 scale 给出；`WM_DPICHANGED`（拖到另一块不同 DPI 的屏）重算缩放并按比例跟随
    （后端默认只在 `io.ConfigDpiScaleViewports` 时才 SetWindowPos，且标了 FIXME-DPI，不能依赖）。
- 新增 `--ui-scale <f>` 强制缩放（测试/出图固定尺寸用）。
- 验证：
  - 字号：`--selftest --ui-scale 1|1.5|2` → `effFontPx=16|24|32`（`fontBase=16 × FontScaleMain`）；
    不指定时本机为 `uiScale=1.50`；
  - 窗口：`--shot` 尺寸 1500×950 / 2250×1425 / 3000×1900（scale 1 / 1.5 / 2）；
    `--ui-scale 4` 时本应 6000×3800，实测被夹到 3800×2048（工作区内）；
  - **整体等比放大**：非背景像素占比在 scale 1 / 1.5 / 2 下为 16.1% / 15.4% / 16.1%，
    若只是窗口变大而 UI 尺寸不变，该占比会掉到约 1/4；
  - 回归：哨兵 md5 未变；`gui_kwfilter_parity` 8 用例、`gui_overlay_stats_parity` 9 用例仍 0 失败。
- 注：`--shot` 的图片尺寸现在随 DPI 变化；要复现文档里的历史数值请加 `--ui-scale 1`。

### 11.28 阶段 4：悬停白虚线预览 + 点击选中联动节点树（2026-09-29）

用户要求「鼠标移上预览图用白虚线显示点击后将被选中的节点；点击选中后节点树也选中对应节点，
跟 Python 一样」。核对 `gui.py` 后发现**三处真实偏差**，一并修正：

1. **悬停配色/线型错了**：原版是 `HOVER_OUTLINE_COLOR = "#ffffff"`、宽 2、`dash=(4,2)`，
   且**悬停项就是选中项时不画**；本版原来是橙色实线 1.5px。已改为白虚线
   （`ImDrawList` 无虚线图元，按 Tk 语义沿周长铺 4/2 短线段、相位跨角点连续），
   选中框改为 `SELECTION_OUTLINE_COLOR = "#0099ff"`；悬停标签改为贴鼠标
   （`mouse+12`，画布内夹取）的 `#111820` 底 + 白边 + `名称 i/N`。
2. **默认悬停项规则不一致（关键）**：原版 `_preferred_preview_hit_candidate = max(候选元组)`，
   元组为 `(priority, 绘制顺序, -面积, 深度, node_id)`，其中 `priority = 3（有启用可渲染组件）/
   2（有启用可交互组件）/ 1（其他）`；轮换列表另按层级路径（文档序）排序。
   本版原来是 `(sprite 0/label 1/其他 2 升序, 晚绘制优先, 面积小优先)` 且取 `[0]`——
   结果**默认悬停项总是「铺满屏幕的背景精灵」**，而它的框比画布还大被裁掉，
   看起来就像「悬停没反应」。已按原版口径重写（含「候选列表变化才把索引重置到默认项」的语义）。
3. **节点树从来没自动展开过（真 bug）**：`ImGui::SetNextItemOpen()` 的待生效标志会被
   **任意 `ItemAdd()` 清掉**（`imgui.cpp` 里 `ItemAdd` 末尾 `g.NextItemData.HasFlags = None`），
   而本版在 `SetNextItemOpen` 与 `TreeNodeEx` 之间先画了「可见性圆点」`SmallButton`
   —— 于是标志被吃掉、树始终停在折叠状态，画布选中后在树里看不到任何高亮。
   已把 `SetNextItemOpen` 挪到紧贴 `TreeNodeEx` 之前；选中节点只展开祖先路径，不再改变节点树滚动位置。
- 新增脚本化验证入口：`--hover x,y` / `--click x,y`（注入鼠标并报告 doc 坐标、悬停名、
  选中名、`treeSelected`、`treeScroll`）与 `--hover-batch "x,y;x,y;…"`（批量核对默认悬停项）。
- 新增对拍 `tests/gui_hover_pick_parity.py`（已登记 tests/README.md）：用 manifest 骨架按原版元组
  规则独立复算，与 GUI 的 `--hover-batch` 逐点比对。**PanelBag / PanelLeftBag 各 72 个点，
  共 144 点 0 不一致**。
- 交互验证（`--shot --ui-scale 1`）：
  - `--hover 392,572` → `hover=LabelUsualAdorn`（不再是铺满屏的背景），
    像素差分显示**虚线段**：x≈896 处 99px（对应高度 ~260px）、y≈592 处 261px；
  - `--click 392,572` → `selHit=LabelUsualAdorn selPathLen=9 treeSelected=1 treeScroll=0`（选中节点不再改变节点树滚动位置）
    —— 选中、树里出现并选中该行，保持原有滚动位置。
  - （差分中还有左栏 322 像素，来源是状态栏里的「渲染耗时」文字，逐次运行不同，无碍。）
- 已知近似：骨架的 `components` 含**未启用**组件，故 `Mask/Graphics/Button` 等的优先级可能高估；
  精灵/文本以骨架 `sprite`/`text` 字段为准（只在启用时出现）。绘制顺序用前序序号近似
  `layout_rects` 下标（两者都是绘制顺序）。
- 回归：哨兵 md5 未变；`gui_kwfilter_parity` 8 用例、`gui_overlay_stats_parity` 9 用例
  仍 0 失败。

### 11.29 阶段 4：修正「悬停标签/虚线框常驻」（2026-09-29）

用户反馈：预览图上的「控件名 x/y」标签会一直显示，鼠标不在控件上时也应消失。

- 原因：候选列表只在「鼠标在画布内」时重算（`if (hovered && st.hasImage)`），鼠标一旦离开画布
  这段就不再执行，`hoverCands`/`dynHoverCands` 一直保留上一帧的值 → 标签与虚线框残留在画面上。
- 修正：鼠标不在预览图上时清空悬停态（候选列表、悬停索引、`lastHoverName`），
  对应原版 `<Leave>` → `_clear_preview_hover()`。
- 新增验证入口 `--hover-move <x,y>`（倒数第二帧悬停在画面内、最后一帧把鼠标移走），
  报告里多打印 `move=`。
- 验证：
  - `--hover 392,572` → `hover=LabelUsualAdorn`，整图纯白像素 416（虚线段 + 标签白边）；
  - `--hover 392,572 --hover-move 20,20` → `hover=`（空），整图纯白像素 **0**（标签与虚线框都没画）；
  - 哨兵 md5 未变；`gui_hover_pick_parity`（144 点）、`gui_kwfilter_parity`（8 用例）、
    `gui_overlay_stats_parity`（9 用例）全部 0 失败。

### 11.30 阶段 4：界面整体缩放快捷键 Ctrl+`+` / Ctrl+`-` / Ctrl+`0`（2026-09-30）

用户问「界面可以用 Ctrl+`+` 和 Ctrl+`-` 对界面文字进行整体缩放吗」。原实现只有 DPI 基准缩放（11.27），
没有运行中入口，故补上快捷键。

- 缩放拆成「基准 × 用户倍数」：新增 `g_uiScaleBase`（DPI 或 `--ui-scale`）与 `g_uiScaleUser`
  （`Ctrl`+`+`/`Ctrl`+`-` 按 **×1.1 / ÷1.1** 步进，夹在 **50%～400%**），最终
  `g_uiScale = 基准 × 倍数` 交给原有 `applyUiScale()`（`FontScaleMain` + `ScaleAllSizes`）。
  `WM_DPICHANGED` 改为 `setUiScaleBase()`——只换基准，用户微调倍数保留。
- 按键：`ImGuiKey_Equal`（`=`/`+` 那个**物理键**，`Ctrl+Shift+=` 是同一键）、`ImGuiKey_Minus`、
  小键盘 `KeypadAdd`/`KeypadSubtract`、`ImGuiKey_0`（复位）。需要 Ctrl、不会与打字冲突，
  因此放在 `handleShortcuts` 里「输入框有焦点就让位」这条 return **之前**——字太小要放大时，
  往往正是刚点过输入框的时候。
- **窗口跟着缩放**：把 11.27 里启动时的「`1500×scale` 夹到显示器工作区」提取为
  `windowSizeForScale()` 复用，新增 `fitWindowToUiScale()`；在**帧间**执行
  （`g_pendingWindowFit` 标志，主循环与 `--shot` 循环各消费一次），避免帧中途重建后备缓冲；
  窗口最大化/最小化时不动它。不这么做的话，内容放大后顶部工具条会被固定尺寸的窗口挤掉。
- 脚本化验证入口：`--key` 支持 `;` 串多个按键，每个按键占两帧（按下→抬起），故能复现连按与复位
  （`IsKeyPressed` 需要「上一帧没按」才算新按键）；注入函数改为 `injectShotKey(spec, down)`；
  `--key` 报告追加 `uiScale`/`fontScaleMain`/`status`。
- 验证：
  - `ctrl+plus` → `uiScale=1.10`（字号 18px）、`ctrl+minus` → `0.91`（15px）、
    三次 `ctrl+plus` → `1.33`（21px）、四次后 `ctrl+0` → `1.00`（16px）、
    十六次 `ctrl+plus` → `4.00`（64px，夹到上限）；
  - 本机 DPI 基准 1.5：`ctrl+plus` → `1.65`（状态栏 `基准 150% × 微调 1.10x`）；
  - 窗口跟着变：1.33 时出图 1975×1208（≈ 启动口径 1500×1.33）；复位后出图 1478×894
    （= 内容区；启动时给 D3D11 的后备缓冲是**请求尺寸** 1500×950，比内容区大 22×56，属既有口径）；
  - 字高实测（首行文字带高度，总缩放 0.91 / 1.00 / 1.10 / 1.33 / 4.00）→ 10 / 11 / 13 / 15 / 40 px，
    行距同步下移，证明是**整体缩放**（字号 + 控件尺寸 + 窗口），不是只改数字；
  - **不按缩放键时与改动前逐字节一致**：同一命令（`--shot --shot-frames 4 --ui-scale 1 --no-state`）
    在改动前后各出一次图，md5 同为 `dea4a4572a8034d223ec4bf5375ef9ad`；
  - 回归：`gui_hover_pick_parity`（144 点）、`gui_kwfilter_parity`（8 用例）、
    `gui_overlay_stats_parity`（9 用例）全部 0 失败；`--selftest --ui-scale 1|2` 仍 `effFontPx=16|32`。
- 已知边界：工具条里 320/190/160 三个**固定像素宽**的输入框/下拉不随缩放变，界面缩到基准
  **~0.9 以下**时这一行会挤在一起（与 `--ui-scale 0.8` 表现完全相同，属既有排版下限，未在本次范围内）。

> 注：11.31 把基准字号放大到 1.2 倍后，本节所有「字号 Npx」整体 ×1.2（缩放倍数与窗口尺寸不变）。

### 11.31 阶段 4：默认字号放大到 1.2 倍（不动 ui-scale / 窗口）（2026-09-30）

用户要求：「**不是** ui-scale 默认为 1.2，而是**字体大小**改为现在 1.2 左右的大小」——
只放大字，不要把整个界面（缩放基准、窗口、面板宽度）一起放大。
（过程中一度把「默认用户倍数」做成 1.2，那会连窗口一起变大，已按用户说明回退。）

- 做法：把图集基准字号从写死的 `16.0f` 提为常量 `kBaseFontPx = 16.0f * 1.2f`（= **19.2**），
  `loadCjkFont()` 用它调 `AddFontFromFileTTF`；兜底 `AddFontDefault()` 分支同样设
  `style.FontSizeBase = kBaseFontPx`。实际字号 = 它 × 界面缩放（1.92 的 `FontScaleMain` 语义不变），
  于是各档位下的字都大 20%，而 `--ui-scale` 默认值、窗口 1500×950 / 2250×1425、
  面板宽度 300×scale **全都不变**。
- 连带修正：面板宽度没变而字变宽，节点树标题在 `--ui-scale 1`（面板 300px）下被截断到半个字，
  故标题缩短为「节点树（圆点切换可见性）」。（左栏表头「描述」的截断是**既有**现象：
  改字号前后的出图对比可见它一直都截，不属本次引入。）
- 验证：
  - `--selftest --ui-scale 1|1.5|2` → `fontBase=19`、`effFontPx=19|29|38`（原 16|24|32）；
    不加 `--ui-scale`（本机 DPI 150%）→ `uiScale=1.50 effFontPx=29`（原 24），窗口仍是 2250×1425；
  - 出图：`--ui-scale 1` 仍 1500×950，首行文字带墨高 11 → 14px、前三行 y 起点 11/38/97 → 12/43/107；
    `--ui-scale 1.5` 首行 21px（≈14×1.5）——字与行距一起长；
  - 缩放档位随之整体上移：`--ui-scale 1` 下 1.00 / 1.10 / 1.33 / 4.00 → 字号 19 / 21 / 26 / 77px；
    本机默认下 `ctrl+minus` 一次 → 1.36（字号 26px）；
  - 工具条挤压阈值由 ~0.83 升到 ~0.85（0.90 尚可、0.85 已互相压）；
  - 本次是**有意**改变观感：`--ui-scale 1` 不按键的出图 md5 由 `dea4a457…` 变为 `7705520b…`
    （尺寸不变，只有字变大）；11.30 那条「逐字节一致」只在 11.30 那次改动范围内成立；
  - 回归：三个 GUI 对拍脚本仍 0 失败（`gui_hover_pick_parity` 144 点、`gui_kwfilter_parity` 8 用例、
    `gui_overlay_stats_parity` 9 用例）。

### 11.32 阶段 4：结果列表列改为「预制」（只显文件名）+ 行右键复制（2026-09-30）

用户要求：「目录列表里的『路径』改为『预制』，只显示文件名.prefab，不显示目录名，TIP 保持现在不变」，
随后追加：「TIP 变成现在的内容 + 换行显示描述的内容」「右击时弹出菜单『复制文件名』『复制绝对路径』」。

- `ResultRow` 新增 `fileName`（= `rel_path` 的文件名部分；`fileNameOfRel()` 用
  `std::filesystem::path::filename()`，`/` 与 `\` 两种分隔都认），列头 `路径` → `预制`、
  单元格由 `relPath` 改为 `fileName`；列宽比例、排序键（仍用 `relPath`）与 `--search` 自检打印**未动**。
  （11.33 又把 `filename()` 改成 `stem()`，即列里与复制都不带 `.prefab`。）
- 行悬停提示由「`rel_path` [+ ` | reasons`]」改为「上述内容 + 换行 + 描述」，即：
  完整相对路径与 reasons 仍给，另起一行给描述（列表里只剩列名，目录信息靠提示看）。
- 行右键菜单新增两项：`复制文件名`、`复制绝对路径`（`ResultRow::path`）。
  参考实现 `gui.py._on_result_tree_right_click` 只有一项「复制名称」且**去扩展名**；
  本版与它同口径（11.33 定为不含扩展名），确认后把两项文案与效果写进 README。
- 顺带修好脚本化输入钩子（本次验证时发现它其实早就静默失效）：
  - 注入移到 `ImGui_ImplWin32_NewFrame()` **之后**（该后端每帧会按真实光标补 MousePos 事件）；
  - 有注入时关掉 `io.ConfigInputTrickleEventQueue`（同帧第二个 MousePos 会被摊到下一帧）；
  - `--hover/--click` 的位置连给最后两帧、按键事件只在最后一帧；新增 `--rclick`；
    报告追加实际生效的 `pos=`。
  - 已知限制：**表格行**的悬停/右键在脚本化出图里仍不生效（`g.HoveredWindow` 相关判定在
    这种「鼠标只出现一帧」的场景下拿不到表格内部窗口），画布自绘命中测试不受影响
    （`--hover` 仍能打印 `hover=<节点名>`）；表格行的 TIP/右键菜单由用户在界面里确认可用。
- 验证：列表出图确认「预制」列是文件名、描述正常；`gui_hover_pick_parity`（144 点）、
  `gui_kwfilter_parity`（8 用例）、`gui_overlay_stats_parity`（9 用例）仍 0 失败。

### 11.33 「预制」列去掉 .prefab 扩展名（含右键复制）（2026-09-30）

用户续要求：「目录列表的预制列，只显示文件名，不再显示 `.prefab`。复制文件名时也不带 `.prefab`」。

- `fileNameOfRel()` 由 `filename()` 改为 `stem()`：列里、右键「复制文件名」、`Ctrl+C`
  （`resultCopyName` 本来就取 stem）三处口径统一为「不含扩展名的文件名」。
- 顺带把 11.32 里那句「按界面显示的内容复制（含扩展名）」改掉——现在与参考实现
  `_copy_selected_result_filename`（`os.path.splitext(...)[0]`）完全同口径。
- 验证（`--ui-scale 1`，`--prefab-root .../Prefab/Achievement`）：左栏「预制」列出图显示
  `PanelAchievementAward` / `PanelAchievementContent` / …（无 `.prefab`），描述列正常；
  悬停提示出图为两行：第一行 `Achievement/PanelAchievementAward.prefab | 成就系统界面1601`
  （原内容），第二行 `成就系统界面1601`（描述）——即「现在的内容 + 换行 + 描述」。
- 回归：`gui_hover_pick_parity`（144 点）、`gui_kwfilter_parity`（8 用例）、
  `gui_overlay_stats_parity`（9 用例）仍 0 失败。

### 11.34 教训：脚本化验证前先确认「构建真的成功了」（2026-09-30）

本轮排查踩了两个坑，记录下来：

1. **构建失败被忽略**：几次 `build.cmd` 编译失败（我在改调试代码时把一段 `\n` 写成了真换行，
   报 `expected expression`），但我只看输出的最后两行、误以为 `[OK]`，于是**一直在跑旧 exe**，
   出现「代码明明改了、出图却没变」的假象，白查了很久。**新规矩**：构建后必须
   `grep -i error` 确认无错，并核对 exe 的 mtime 是本次构建时间。
2. **判据要靠「必然可见」的改动**：把 `--shot` 的清屏色临时改红，出图角落像素确为 `(255,0,0)`，
   才证明「编辑 → 编译 → 链接 → 运行 → 出图」这条链是通的（此后所有结论才有意义）。
3. `--click/--rclick` 的注入改为跨帧「按下（倒数第二帧）→ 抬起（最后一帧）」：
   ImGui 的 `MouseReleased` = 「上一帧按下 && 本帧抬起」，同帧按下+抬起会被当成没按下过，
   `Selectable` / 右键菜单都因此不触发。改后 `--hover` 的行悬停提示可以正常出图；
   **表格行的点击/右键在该脚本环境下仍不触发**（与真实光标/悬停窗口判定有关），
   已在 README 与 `--hover/--click/--rclick` 选项说明里标为已知限制，菜单由界面点击确认。

### 11.35 「根节点坐标生效」默认改为不勾选（2026-09-30）

用户要求：「『根节点坐标生效』选项默认不勾选」。此前本版默认**勾**（为与 CLI `render` 的
`cocosCanvas=true` 对拍方便，见 11.3），界面标签即 `PipelineOptions.cocosCanvas`。

- 改动：`AppState::cocosCanvas` 默认 `true` → `false`（预览以「按包围盒居中」为准；
  要完全对齐 Cocos/CLI 位置时勾上它，或用 `--preview-state '{"cocos_canvas":true}'`）。
- 验证（`--selftest --no-state --ui-scale 1 --dump-rgba`，同一 prefab 两次跑）：
  - 根节点坐标非零的 `Achievement/WidgetAchievementAward.prefab`：默认 md5 `7b73f35c…`
    ≠ 显式 `cocos_canvas:true` 的 `62217aa2…` → **默认确实是不勾**；
  - 根节点坐标为 (0,0) 的 `Bag/PanelBag.prefab`（`7162df54…`）与 `Public/PanelLeftBag.prefab`
    （`f20212cb…`）：两种口径 md5 相同 —— 与 README 里「根节点坐标为 (0,0) 时两口径图完全一样」
    的说明一致，也解释了为什么对拍脚本不受影响。
- 回归：`gui_hover_pick_parity`（144 点）、`gui_kwfilter_parity`（8 用例）、
  `gui_overlay_stats_parity`（9 用例）仍 0 失败；`--selftest --lua --dump-rgba` 与 CLI
  `render --lua --text-backend freetype` 对 `Achievement/PanelAchievementContent.prefab`
  仍同 md5（`99c2d794…`，该 prefab 根节点坐标为 0，两种口径本就一致）。

### 11.36 阶段 4：主界面改为「左整体块 ｜ 右节点树」两列布局（2026-09-30）

用户要求：节点树不再与画布/结果列表同处一个横行，而是「路径、预览图、目录列表、日志」收成
**一个整体块**，与节点树左右分屏。经确认：节点树仍在**右侧**、**贯通整个窗口高度**；日志
**只属于左列**，不铺到节点树下方。

原布局：顶部工具栏通栏 → 中间一横行「结果列表｜画布｜节点树」→ 底部日志通栏。

- 改动（`gui_imgui/main.cpp` 的 `drawUi()`）：
  - 新增左列容器 `##leftcol`，宽度 `窗口内容宽 − st.rightW − 6`（6 = 分隔条），高度吃满整窗；
    工具栏（路径/搜索/索引）搬进左列顶部；
  - 左列内部维持原有竖向分配：`##list`(宽 `st.leftW`) ＋ 分隔条 ＋ `##canvascol`（宽度改为
    填满左列剩余），底部 `##log` 收在左列之内；
  - 节点树 `##tree` 移出为独立右列，高度由 `availH` 改为吃满整窗（`colH`），宽度仍吃满剩余
    （= `st.rightW`）；
  - 工具栏「搜索」行与「结构/功能关键词 + 目录过滤」行**拆成两行**：左列宽度远小于原来通栏，
    挤在一行时尾部（"目录过滤（回车）"）会被裁掉；
  - `LAYOUT_PROBE` 调试输出同步改为打印「窗口内容宽 / 左列 / 节点树 / 左列内预览列」。
- 验证（`LAYOUT_PROBE=1`，间隔 6s 采样，uiScale=1.50）：
  `窗口内容宽=2198 左列=1742 节点树=450 左列内预览列≈1286`
  —— 1742 = 2198 − 450 − 6、1286 = 1742 − 450 − 6，与公式一致；截图确认工具栏/列表/画布/日志
  均在左列内、节点树独占右列并贯通到底。
- 文档：`gui_imgui/README.md`（运行段与「与原版差异」）与 `doc/archive/STAGE4_gui_imgui.md`（能力表、
  差异第 1 条）中的区域描述已同步。

### 11.37 阶段 4：修「节点树横向滚动后点不中节点」（2026-09-30）

用户报告：节点树能按住 `Shift` 横向滚动，但横向滚动后点节点选不中了。查因结论：

- `TreeNodeEx` 是按**完整名字宽度**登记内容尺寸的（`imgui_widgets.cpp` 里 `ItemSize(text_width)`），
  所以长名字/深层缩进下节点树本就可横向滚动（`ImGui` 把 `Shift`+滚轮换算成横向滚动，
  `io.MouseWheelRequestAxisSwap`），**不需要**开发者写任何滚动代码。
- 但行的「可点矩形」右边界取 `window->WorkRect.Max.x`：没有 `ImGuiWindowFlags_HorizontalScrollbar`
  时它只按**窗口宽度**算、并随 `-Scroll.x` 左移；而节点名文字走 `RenderText`，只受窗口裁剪框限制、
  不裁到该矩形。两者错位 → 横向滚到一定程度后，行矩形已滑出可见区，名字却还画在屏幕上，
  点击落不到任何 item 上，`IsItemClicked()`（`main.cpp` 的选中逻辑）永不成立。
- 排除项：`Shift` 本身不背锅——`TreeNodeBehavior` 确实给「非箭头区域」加了
  `ImGuiButtonFlags_NoKeyModsAllowed`（按住 Ctrl/Shift/Alt 时屏蔽按下），但本项目判的是
  `IsItemClicked()`（只看「本帧按下 + 悬停」），与修饰键无关。

改动（`gui_imgui/main.cpp`）：

- `##tree` 加 `ImGuiWindowFlags_HorizontalScrollbar`：`allow_scrollbar_x` 变真后
  `work_rect_size_x` 跟内容宽度走，行可点矩形与可见文字重新对齐，任何滚动位置都点得中；
  底部出现正式的横向滚动条（内容不超宽时不出现）。附带一行注释说明为什么必须带这个标志。
- 行悬停提示的判据由 `ImGui::GetItemRectMax().x` 改为**可见裁剪框**
  （`GetWindowDrawList()->GetClipRectMin/Max()`）：带滚动条后行矩形比可见区宽，沿用旧判据会让
  长名字在滚动后不再弹提示；新判据同时覆盖「名字左端被滚出视野」，语义仍是「裁了才弹」。
- `##canvascol` 补 `NoScrollbar | NoScrollWithMouse`（与已有的 `##leftcol` 一致）：实测
  `Shift`+滚轮落在预览上会把整列横向滚走（画布区一次差 39 万像素），预览图跟着跳。
  原计划改的是 `##main`，实测其 `ScrollMax.x` 恒为 0（不会滚），故改为这一处。

测试钩子与验证（`--shot` 脚本化，无需人眼）：

- 新增 `--shift-wheel <n>`：前 `n` 帧按住 `Shift` 每帧滚一格（转向鼠标所在窗口的横向滚动），
  下一帧松开 `Shift`，最后两帧照旧执行 `--hover/--click`——完整复现用户的操作顺序。
  另给 `AppState` 加 `treeScrollX/treeScrollMaxX` 探针（测试用），随 `mouse` 那行打印。
- 用例与数值（`--ui-scale 1`，prefab = `PvP/PVPMap/PanelCampMap.prefab`，根行名字很长）：
  - 修前：`--click 1400,59` → `selPathLen=1 treeScrollX=0.0`（不滚时点得中）；
    `--shift-wheel 6 --click 1400,59` → `treeScrollX=137.0` 但 `selPathLen=0`（滚了之后点不中）。
    同一张图核对：点击点 `x=1400` 处该行仍有 52 个文字像素（名字看得见），确为「看得见却点不中」。
  - 修后：同一命令 `treeScrollX=137.0 selPathLen=1 treeSelected=1`（滚到底也点得中）；
    再滚到上限后点最右侧 `1440,59` 亦选中。
  - 滚动条：长名字 prefab 底部出现横向滚动条（滑块 x `1187..1373`，滚到底移到 `1278..1464`），
    短名字 prefab（`treeScrollMaxX=0`）不出现。
  - `##canvascol`：修前「悬停预览 + Shift 滚动」与不滚动的截图在画布区差 391423 像素，
    修后降到 9116（且两次同参数运行的差为 0），其余差异是画布自身「滚轮轮换重叠候选」的悬停叠加。
- 回归：`gui_hover_pick_parity`（144 点）、`gui_kwfilter_parity`（8 用例）、
  `gui_overlay_stats_parity`（9 用例）仍 0 失败。
- 文档：`gui_imgui/README.md`（新增「节点树横向滚动」「不滚动的容器」两条 + `--shift-wheel` 参数行）、
  `doc/archive/STAGE4_gui_imgui.md`（能力表两条）已同步。

### 11.38 阶段 4：「显示背景图」默认改开；「动态控件填充/边框」并入「Lua 动态Widget」（2026-09-30）

用户要求两条：① 「显示背景图」改为默认勾上；② 把「Lua 动态Widget」与「动态控件填充/边框」
合并成一个选项「Lua 动态Widget」。

- 改动（`gui_imgui/main.cpp`）：
  - `AppState::showBackground` 默认 `false` → `true`；
  - 预览工具条的两个复选框合成一个：`Checkbox("Lua 动态Widget", &st.injectLua)`，勾选变化时
    `st.dynamicOverlay = st.injectLua` 并即时重渲染。「动态控件填充/边框」不再单列。
  - `dynamicOverlay` 字段与 `--lua` / `--no-dynamic-overlay` 两个脚本化开关**保留**：
    前者要用于 CLI 逐字节对拍，且没有 Lua 注入时 `dynamicOverlay` 本就是空转
    （动态控件几何为空），所以「合并」不会造成渲染口径漂移。
  - 未动 `applyPreviewState` / `buildPreviewStateJson`：父实例现在写出的 `lua` 与
    `hide_dynamic_border` 天然一致，子实例继承后仍然一致。
- 验证（`--selftest --no-state --ui-scale 1 --dump-rgba`，`Bag/PanelBag.prefab`）：
  - GUI 默认 = `6f672837d8384a96a85061a0dde11673`，与 **CLI `render --background`** 相同；
  - GUI `--background` 同图（该开关现在与默认重复）；
  - GUI `--preview-state '{"show_background":false}'` = `7162df54b9a8ea58bbc5ba9f7dd6abdf`
    = CLI 默认（背景关），即旧文档里的「默认」那一侧。
  - `Achievement/PanelAchievementContent.prefab`：GUI `--lua` = `99c2d794…`、
    GUI `--lua --no-dynamic-overlay` = `dc5261e3…`，与 CLI `render --lua [--background]
    [--no-dynamic-overlay]` 逐字节相同；两个 md5 与合并前一致（实测该 prefab 有无背景图同图）。
- 截图核对：工具条上「显示背景图」默认已勾，只剩一个「Lua 动态Widget」，「动态控件填充/边框」
  已消失。
- 文档：`gui_imgui/README.md`（预览选项表 + 默认值段 + 「关于 Lua 动态Widget」+ `--background`
  参数行 + 对拍示例 + 差异段）、`doc/archive/STAGE4_gui_imgui.md`（能力表 + 差异第 2 条 + 4.1 对拍表）已同步。

### 11.36 去掉面板外框（节点树 / 预览区 / 目录列表 / 日志）（2026-09-30）

用户要求去掉三处「外面的边框」：节点树最外层、预览图（含其外框）、目录列表；确认后底部日志框一并去掉，
列表内表格保留行列线、只去掉表格自带的外圈。

- 机制：这些框全部来自子窗口的 `ImGuiChildFlags_Borders`（1px、`ImGuiCol_Border = palette::kBorder`
  `#2e2e3a`、粗细 `s.ChildBorderSize = 1.0f`），**不是手绘矩形**——预览图本身无边框
  （`dl->AddImage` 只传了 3 个参数，没有 `border_col`），所以「预览图的边框 + 外面的边框」
  实为 `##canvas` 与 `##canvascol` 两层子窗口框。
- 改动（`gui_imgui/main.cpp`）：
  - `##list` / `##canvascol` / `##canvas` / `##log` / `##tree` 的 `ImGuiChildFlags_Borders` → `_None`；
  - `##results` 与 `##dyn` 两张表：`ImGuiTableFlags_Borders` → `ImGuiTableFlags_BordersInner`
    （保留表头下划线与行/列分隔线，去掉表格自带的那圈外框）；
  - `s.ChildBorderSize = 1.0f` 保留（现无 child 引用它，不产生绘制；将来再加 `Borders` 仍按 1px 生效），
    补注释说明。
- 不动（属内部线条/填充，非外框）：两条 6px `splitterBar` 竖向分隔条、三处 `ImGui::Separator()`
  （节点树标题下、动态控件列表上方、日志上方）、画布深色底板 `AddRectFilled #141418`、
  悬停白虚线框/选中蓝框/线框与名称叠加。
- 验证（`--shot --shot-frames 4 --ui-scale 1 --open Achievement/PanelAchievementContent.prefab`）：
  - 用**精确** `#2e2e3a` 扫描整图，长度 >120px 的线段只剩 4 组，全部是预期保留的内部线：
    y=33 `x 1184..1467`（节点树标题下的 Separator）、y=795 `x 10..1161`（日志上方的 Separator）、
    x=318..323 与 x=1170..1175 各 6px 宽（两条 splitterBar）——**没有任何面板外框留下的长直线**；
  - 表格内部线仍在：结果列表里每 23px 一条 288px 长的行分隔线（y=221…750）+ x=166 的列分隔线，
    且列表区域内**没有** x=10 / x=297 的竖向长线（表格外圈已去）；
  - 三个 GUI 对拍脚本仍 0 失败（`gui_hover_pick_parity` 144 点、`gui_kwfilter_parity` 8 用例、
    `gui_overlay_stats_parity` 9 用例）。

### 11.39 预览居中改按「整棵树内容包围盒」（2026-09-30）

用户报：`Character/OutFitPreview/WidgetPartnerListCell.prefab` 预览图没有居中。

**根因**：该 prefab 的**根节点自身带 `cc.Widget`**（`_alignFlags=36 = RIGHT|BOTTOM`、
`_bottom=-13`、`_target=null`）。`computeLayout` 里原「包围盒居中」块先按根节点自身包围盒把
根摆到画布正中，**紧接着**第 456 行无条件 `applyWidgetToNode(root, 画布 1600×900)`；根节点无
parent，走 host 分支（367–375 行），按 `RIGHT|BOTTOM` 把 `absLeft` 算成 `1600-96=1504`、
`absBottom` 算成 `-13`，**直接覆盖居中结果**（文本重排路径第 464 行还会再覆盖一次）。于是
96×134 的格子被钉在 1600×900 画布的右下角，底部 13px 还被裁掉。全仓原先没有任何「跳过根
Widget」或「Widget 之后重新居中」的补救代码。

**改动**：
- `src/layout_world.cpp/.h`：新增 `treeBoundsUnion()`（DFS 求整棵树世界坐标联合 AABB；
  `active=false` 的节点连同子树跳过、只计面积 > 0 的节点，与渲染可见性口径一致）与
  `translateTree()`（整体刚性平移 + 刷新全树 abs，不重跑 Widget/Layout）。
- `computeLayout()`：删掉会被覆盖的「根节点自身包围盒居中」块；改为在全部布局（根 Widget、
  子 Widget/Layout、文本重排）跑完之后，按整棵树联合包围盒把内容平移到画布正中。
- **守门条件（首版漏掉，被对拍抓到）**：平移只在该轴上「内容比画布小」时才做。首版对任何 prefab
  都平移，结果整屏面板 `Public/PanelLeftBag.prefab`（根节点正好 1600×900，但有动画节点使其联合
  包围盒达 2110×1100）被整幅右移 255.275px，右边缘被裁、左半空出——`gui_hover_pick_parity`
  随即报 39/72 点不一致。加守门后该类 prefab 两种口径逐字段相同，对拍恢复 0 失败。
- 改名：`PipelineOptions::centerRootByBounds` → `centerContentByBounds`（语义已变，如实命名；
  `PIPELINE_CENTER_BOUNDS` 环境变量名保持不变）；GUI `AppState::centerByBounds` 同步改名，
  复选框文案「包围盒居中」→「内容包围盒居中」并补 tooltip，说明开启时会覆盖根节点
  `cc.Widget` 的贴边摆放。
- 该开关仍只作用于 GUI 预览（默认开）；CLI / 状态 / 对拍路径默认关闭，口径零变化。

**验证**：
- 目标 prefab（`Character/OutFitPreview/WidgetPartnerListCell.prefab`）：
  `PIPELINE_CENTER_BOUNDS=1 state` 的联合包围盒 = 115×153、中心 = (0,0)（Cocos 世界）→ 画布
  正中；渲染图非透明像素 ink bbox = `[751,849]×[381,526]`、中心 (800.5, 454)，对比画布中心
  (800,450) 偏差 (0.5, 4)（残差来自可见像素不等于布局框，且修复前底部 13px 被裁：ink 高
  133 → 146）。默认口径下同一 prefab 的 ink 中心为 (1556.5, 833.5)，即右下角。
- 默认口径 A/B（`git stash` 出改动前的 exe，63 个 prefab 覆盖各目录，`render` 默认参数）：
  63/63 出图 md5 完全相同 → CLI / 对拍口径零变化。
- 守门选择性：该 63 例样本里居中生效 36 例、保持原样 27 例；生效的全是 `Widget*` / `*Cell`
  （小控件、列表格），保持原样的全是整屏 `Panel*`。
- GUI 对拍：`gui_hover_pick_parity`（144 点）、`gui_kwfilter_parity`（8 用例）、
  `gui_overlay_stats_parity`（9 用例）全部 0 失败。
