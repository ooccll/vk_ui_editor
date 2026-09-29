# 阶段 4：ImGui 前端（`gui_imgui/`）实现与验收

本文件汇总阶段 4（GUI 前端）**已完成的范围、与原版的明示差异、验证证据与已知缺口**。
逐轮的详细记录见 `doc/IMPLEMENTATION_PLAN.md` 第 11.12–11.24 节；使用说明见 `gui_imgui/README.md`。

---

## 1. 选型与架构

- **Dear ImGui（Win32 + Direct3D 11）**，弃 Qt（对比与证据见 `doc/STAGE4_single_exe_feasibility.md`）。
- **与内核同工具链**（zig c++，MSVC ABI）→ 内核源码**进程内静态链入**，单个 exe、零第三方 DLL。
- 渲染路径不经 CLI、不落中间 PNG：
  `loadPrefabTree → preparePrefabLayout →（可选 injectDynamicWidgetsRecursive）→ AssetIndex::forPrefab
  → AtlasCache → renderPreview → pr::Image(RGBA) → D3D11 纹理 → ImDrawList::AddImage`。
- 文本后端固定 **freetype**（内核内已编译），避免 `libSkiaSharp.dll`。
- 节点树数据 = `collectSliceSkeleton`（即 manifest 骨架字段）。

## 2. 已实现（对照 `gui.py` 的交互面）

| 能力 | 说明 |
|---|---|
| 结果列表 | 左栏统一列表，列为 `Prefab / 匹配度 / 路径 / 描述`；目录浏览、关键词、精灵名、相似度共用 |
| 关键词搜索 | 先精灵名（`searchPrefabsBySpriteName`）命中即用，否则文本打分（`searchPrefabs`，上限 50） |
| 结构/功能关键词 | 两个单选下拉（17+8 项）+ `STRUCTURE/FUNCTION_FILTER_RULES` 过滤（文本/相似模式生效） |
| 相似度搜索 | 「按当前找相似」→ `findSimilarPrefabs`（现场 `analyzePrefab` 目标） |
| 索引 | 自动定位（`PREFAB_SEARCH_INDEX` → exe 同级 → `../../../prefab_preview/`）；「重建索引」后台线程 |
| 画布交互 | Ctrl+滚轮以光标为锚缩放、滚轮在重叠候选间轮换、中键/右键拖动平移、适配窗口 |
| 命中与高亮 | 骨架包围盒命中；悬停橙框 + `名称 (i/N)`；选中强调蓝框；顺序同原版（可绘制组件优先、晚绘制靠上、面积小者优先） |
| 节点树 | 右侧**常驻**面板（原版是独立窗口 + 勾选框）；路径做稳定 ID；树↔画布双向联动；自动展开到选中 |
| 可见性开关 | 行首 `●`/`○`，隐藏整棵子树；重显时沿祖先链清隐藏并对 `active=false` 祖先登记 forcedVisible |
| 动态 Widget | 勾选「Lua 动态Widget」后注入；左栏下方列表（`动态 Widget / 宿主`）+ 画布命中高亮（**动态控件优先于节点**）+ 宿主联动 |
| 切图导出 | 「生成切图PNG」后台线程 → `exportPrefabSlices` → `out/slice/<prefab>_png/` |
| 节点右键菜单 | 复制节点到 Cocos 桥接（+复制名）/ 复制节点名 / 导出png / 9 宫拉伸导出 / 打开切图目录 |
| 导出与保存 | 保存整图 `out/`、导出节点 PNG `out/node_png/`、打开输出目录 |
| 预览开关 | 显示文字 / 显示背景图 / 渲染精灵 / 动态控件填充边框 / Cocos PNG 对照 / 选中即渲染（改变即重渲染） |
| 快捷键 | `Ctrl+C`（按焦点面板分派：节点名 / 动态控件名 / 结果文件名去扩展名）、`↑`/`↓` 移动结果选择 |
| 状态持久化 | `gui_state.json`（exe 同级）：`prefab_root` / 上次打开的 prefab / 索引路径；启动恢复 |
| 分隔条 | 左列表与右节点树各一条可拖动分隔条（原版用 `ttk.Panedwindow`） |

## 3. 与原版的明示差异

1. **节点树常驻**：原版把「界面层级」放独立窗口、由勾选框控制；本版为主界面右侧常驻面板，
   因此没有该勾选框，命中测试/选中始终可用。
2. **默认值差异**：`显示背景图` 本版默认**关**（内核 `RenderOptions::showBackground` 默认，
   避免与 CLI 对拍口径漂移；原版默认开）；`Cocos PNG 对照` 本版默认**开**
   （与 CLI `render` 的 `cocosCanvas=true` 一致；原版默认关）。
3. **动态 Widget 的「打开」**：原版拉起其外部编辑器工具；本版改为「在资源管理器中定位」。
4. **「打开切图所在目录」**指向**导出**目录（内核未提供节点源切图目录查询）。
5. 动态控件悬停框用实线（ImDrawList 无虚线 API；原版为虚线）。
6. **切图导出文本后端**：本版固定 freetype（原版走 skia/Pillow 口径）；用 CLI 同后端对拍确认数字一致。

## 4. 验证证据（命令与结论）

回归哨兵（每次改内核必跑，必须逐位不变）：

```cmd
prefab_preview_c++.exe render Bag/PanelBag.prefab --out tests/out/rN.png
:: md5 = 9adac4cb448ef971a429b9d4b21132f1
```

### 4.1 渲染逐字节对拍（GUI 进程内 vs CLI `render --text-backend freetype`）

`--selftest <prefab> [开关] --dump-rgba a.rgba` 与 CLI 同开关的 `--dump-rgba b.rgba` 必须 md5 相同。

| 组合 | md5 |
|---|---|
| 默认（`Bag/PanelBag.prefab`） | `7162df54b9a8ea58bbc5ba9f7dd6abdf` |
| `--background` | `6f672837d8384a96a85061a0dde11673` |
| `--no-sprites` | `85532a68576af12e5eea449e638d010f` |
| `--no-text` | `a8abb71bedabcd721e41e75986ee500b` |
| `--lua`（`Achievement/PanelAchievementContent.prefab`） | `99c2d794e7439670fcdd81f7972bc2aa` |
| `--lua --no-dynamic-overlay` | `dc5261e3745d9a7bb11bd0e6705ad3d0` |

同一 prefab 下开关不同则 md5 不同 ⇒ 各开关确实生效（非空转）。

### 4.2 检索与过滤对拍

- `--search bag` → `mode=sprite` 2 条，与 CLI `search --sprite bag` 完全一致；
  文本路径 Top-3 与 `search --query` 一致；`--find-similar` 与 `search --similar` 一致。
- `python tests/gui_kwfilter_parity.py` → 8 个用例（含结构+功能组合、精灵名模式不套过滤、中文关键词）
  与 Python 独立复算 0 失败。

### 4.3 导出对拍

- 切图：GUI「生成切图PNG」= 唯一 24 / 复用 33，与 CLI `export --text-backend freetype` 一致。
- 节点 PNG：`--export-node 1` = 21 个文件，与 CLI `node-export --node 1` 一致。
- 复制桥：`--copy-node 1` 写入 `%TEMP%\prefab_preview_cocos_bridge\prefab_preview_node.json`，与 `clipboard --bridge` 同路径。

### 4.4 动态控件几何

`--selftest --lua` 输出的 13 条换算矩形与 CLI `dynamic` 的 `dynamic_widget_geometry` 逐条一致
（容差 0.05 像素，mismatch 0）。

### 4.5 快捷键（脚本化）

`--focus <1|2|3> --key <ctrl+c|up|down>` 结束后打印剪贴板内容，实测三条分支均得预期值
（`PanelHalfBag` / `WidgetAnchorTips`；`↑` 在首行停住不循环）。

### 4.6 状态持久化

写入 → 读回一致；`--shot --state-file <正常状态>` 得 `current=PanelBag`；把 `last_prefab`
改为不存在路径则 `current=-`（跳过恢复并记日志）。

### 4.7 并发冒烟

`--stress-threads`（后台切图导出 ∥ 主线程连续渲染）连跑 5 次均 `stress ok=1`，
且并发后渲染 md5 与无并发基准**完全相同**。

### 4.8 内核侧回归（本轮改动过内核）

| 测试 | 结果 |
|---|---|
| 哨兵 md5 | 未变 |
| `tests/search_parity.py --skip-analyze` | 0 失败 |
| `tests/slice_export_parity.py --limit 3` | 0 失败（合成图残差 0 像素） |
| `tests/fontinfo_parity.py --limit 8` | 0 失败 |

## 5. 已知缺口（未做）

1. **截图搜图**（OCR / 结构 / 文本打分；内核 `imsearch` 已具备）——**用户明确要求暂不做**；
   随之的截图拖放与 `Ctrl+V` 取图一并搁置。
2. **`chk_wireframe` / `chk_names` / `chk_auto_zoom_small_widgets`**：参考实现把它们画在**渲染图内**
   （`renderer.py` 的 `OVERLAY_COLORS` / `WIREFRAME_ACTIVE` / 名称文本度量），本内核**未移植**
   （`render_node.cpp` 注明「wireframe / 名字标签 / 动态控件分支未移植」；
   `slice_exporter` 对 `show_wireframe` / `show_names` 显式报「未移植」）。
   **更正交接文档**：其称「内核 `RenderOptions` 都有字段，要加很容易」**不成立**——
   这两个字段只在 `SliceExportOptions` 中有占位且会直接报错。若要补，需按 `renderer.py`
   口径真移植并新增对拍，**不建议**用「看起来像」的近似替代。
3. 源切图目录定位、动态 Widget 的外部编辑器拉起（见第 3 节第 3/4 条）。

## 6. 常用命令

```cmd
:: 构建
cmd //c build.cmd                       :: 内核
cd gui_imgui && cmd //c build.cmd       :: ImGui 前端 → gui_imgui\build\prefab_gui_imgui.exe

:: 运行
gui_imgui\build\prefab_gui_imgui.exe
gui_imgui\build\prefab_gui_imgui.exe --open <某.prefab>

:: 自检 / 出图（无界面）
gui_imgui\build\prefab_gui_imgui.exe --selftest <prefab> [--lua] [--search <q|@file>] [--dump-rgba f]
gui_imgui\build\prefab_gui_imgui.exe --shot out.png --shot-frames 3 [--lua] [--open <prefab>]

:: 对拍
python tests/gui_kwfilter_parity.py
python tests/search_parity.py --skip-analyze
python tests/slice_export_parity.py --prefab-root G:/.../assets/Prefab --limit 3
```