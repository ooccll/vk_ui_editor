# 阶段 4：ImGui 前端（`gui_imgui/`）实现与验收

历史记录，汇总阶段 4（GUI 前端）当时实现的功能、与原版的差异、验证结果和已知缺口。
逐轮记录见[实施计划](IMPLEMENTATION_PLAN.md)第 11.12–11.24 节。当前使用说明见[前端 README](../../gui_imgui/README.md)。

---

## 1. 选型与架构

- 正式前端采用 **Dear ImGui（Win32 + Direct3D 11）**。早期 Qt 方案见[单 exe 可行性实验](STAGE4_single_exe_feasibility.md)。
- **与内核同工具链**（zig c++，MSVC ABI）→ 内核源码**进程内静态链入**，单个 exe、零第三方 DLL。
- 渲染路径不经 CLI、不落中间 PNG：
  `loadPrefabTree → preparePrefabLayout →（可选 injectDynamicWidgetsRecursive）→ AssetIndex::forPrefab
  → AtlasCache → renderPreview → pr::Image(RGBA) → D3D11 纹理 → ImDrawList::AddImage`。
- 文本后端固定 **freetype**（内核内已编译），避免 `libSkiaSharp.dll`。
- **预览视口口径**：参考实现 `renderer._build_viewport` 的非 `cocos_canvas` 分支在本版以
  **布局期整体平移**实现（`PipelineOptions::centerContentByBounds`）——① 根节点自身包围盒尺寸
  ≈ 画布尺寸时，按 `-abs_left/-abs_bottom` 把根节点包围盒对到画布原点
  （`_root_matches_canvas_size` 分支；根节点被自身 `cc.Widget` 推出画布时靠这条兜底出图）；② 否则
  按整棵树联合包围盒居中，且只在「内容比画布小」的轴上平移。放布局期而非视口的原因：线框、节点名与
  命中测试都用画布空间世界坐标（`slice_manifest` 的 `canvasH - absBottom - absHeight`），平移布局
  才能让图像与叠加层一起对齐。仍缺的只有「小控件按内容自适应缩放」分支（见第 5 节）。
- 节点树数据 = `collectSliceSkeleton`（即 manifest 骨架字段）。

## 2. 已实现（对照 `gui.py` 的交互面）

| 能力 | 说明 |
|---|---|
| 布局 | **左右两列**：左列把「顶部工具栏 + 结果列表 + 预览画布 + 底部日志」收成一个整体块，右列是节点树、贯通整个窗口高度；两列之间一条可拖动分隔条调节点树宽度 |
| 结果列表 | 左列中部左侧的统一列表，列为 `预制 / 描述`（「预制」= 文件名、**不含 `.prefab`**，完整路径与描述在悬停提示里，右键可复制文件名/绝对路径）；目录浏览、关键词、精灵名、相似度共用 |
| 关键词搜索 | 先精灵名（`searchPrefabsBySpriteName`）命中即用，否则文本打分（`searchPrefabs`，不限条数） |
| 结构/功能关键词 | 两个单选下拉（17+8 项）+ `STRUCTURE/FUNCTION_FILTER_RULES` 过滤（文本/相似模式生效） |
| 相似度搜索 | 「找当前相似」→ `findSimilarPrefabs`（现场 `analyzePrefab` 目标） |
| 索引 | 自动定位（`PREFAB_SEARCH_INDEX` → exe 同级 → `../../../prefab_preview/`）；重建走后台线程，触发点是启动时与「打开目录」之后（界面无重建按钮） |
| 画布交互 | Ctrl+滚轮以光标为锚缩放、滚轮在重叠候选间轮换、中键/右键拖动平移、新图加载时自动适配窗口 |
| 命中与高亮 | 骨架包围盒命中；**悬停＝白色虚线框**（`#ffffff`，宽 2，`dash=(4,2)`，且悬停项就是选中项时不画）+ 贴鼠标的 `名称 i/N` 标签（`#111820` 底 + 白边）；**选中＝`#0099ff` 实线框**；默认悬停项与轮换顺序同原版（`priority 3/2/1` → 绘制顺序晚者 → 面积小者 → 层级深者 → node_id） |
| 节点树 | 右列**常驻**面板、**贯通整个窗口高度**（原版是独立窗口 + 勾选框）；路径做稳定 ID；树↔画布双向联动；自动展开到选中 |
| 节点树横向滚动 | `Shift`+滚轮左右滚、面板底部横向滚动条，滚到底可见长名字全长；名字被裁时（左端滚出视野或右端未显示完）行悬停弹全名提示。`##tree` 带 `ImGuiWindowFlags_HorizontalScrollbar`——`TreeNodeEx` 按**完整名字宽度**登记内容尺寸，缺这个标志时 ImGui 只按窗口宽度算行可点矩形却仍照画超出部分，横向滚动后会出现「名字看得见、点不中」 |
| 不滚动的容器 | 左列整体块与「预览画布 + 工具条」列都是固定尺寸容器（`NoScrollbar`+`NoScrollWithMouse`），装不下的工具条行直接裁掉；缺这两个标志时 `Shift`+滚轮会把整列横向滚走、预览图跟着跳 |
| 可见性开关 | 行首 `●`/`○`，隐藏整棵子树；重显时沿祖先链清隐藏并对 `active=false` 祖先登记 forcedVisible |
| 动态 Widget | 勾选「Lua 动态Widget」后注入；结果列表下方列表（`动态 Widget / 宿主`）+ 画布命中高亮（**动态控件优先于节点**）+ 宿主联动 |
| 切图导出 | 「生成切图PNG」后台线程 → `exportPrefabSlices` → `out/slice/<prefab>_png/` |
| 节点右键菜单 | 复制节点到 Cocos 桥接（+复制名）/ 复制节点名 / 导出png / 9 宫拉伸导出 / 打开切图目录 |
| 导出与保存 | 保存整图 `out/`、导出节点 PNG `out/node_png/`、打开输出目录 |
| 预览开关 | 显示文字 / 显示背景图 / 渲染精灵 / Lua 动态Widget（**已并入**「动态控件填充/边框」，勾上即同时注入 Lua 并画填充/边框）/ 根节点坐标生效 / 显示线框 / 显示节点名（前者改变即重渲染；线框与名称是画布叠加、即时生效） |
| 快捷键 | `Ctrl+C`（按焦点面板分派：节点名 / 动态控件名 / 结果文件名去扩展名；**有输入框持有键盘时让位**——含日志框与检视器的只读文本框，此时 Ctrl+C 复制其选中文字）、`↑`/`↓` 移动结果选择、`Ctrl`+`+`/`Ctrl`+`-` **整体缩放界面**（字号+控件尺寸+窗口，×1.1 步进）、`Ctrl`+`0` 复位到 DPI 基准 |
| 状态持久化 | `gui_state.json`（exe 同级）：`prefab_root` / 上次打开的 prefab / 索引路径；启动恢复 |
| 分隔条 | 左列内部的「结果列表｜画布」一条、左列与右列节点树之间一条，均可拖动（原版用 `ttk.Panedwindow`） |
| 弹窗按钮 | 所有确认/取消类弹窗（图片、字体、节点/组件、特效选择器，粘贴组件、删除组件、未保存修改）统一由 `ui::dialogButtons`（`ui_widgets.h`）绘制：**右下角对齐、主按钮在左、「取消」在右**；主按钮蓝色（含悬停/按下三态），破坏性操作（「删除」）红色，文案沿用各自语义；按钮宽度按**至少 4 个汉字**设定（短按钮宽度一致） |

## 3. 与原版的明示差异

1. **节点树常驻**：原版把「界面层级」放独立窗口、由勾选框控制；本版为主界面**右侧独立一列**的
   常驻面板（贯通整个窗口高度；左侧的工具栏/结果列表/画布/日志是一个整体块），
   因此没有该勾选框，命中测试/选中始终可用。
2. **默认值差异**：`显示背景图` 本版默认**开**（用户要求，与原版一致）——
   因此**开箱即渲染的图等于 CLI `render --background`**，要与 CLI 默认（背景关）逐字节对拍需加
   `--preview-state '{"show_background":false}'`；`根节点坐标生效` 本版默认**关**（与原版一致；
   要看 CLI `render`（`cocosCanvas=true`）的效果时显式勾上或用
   `--preview-state '{"cocos_canvas":true}'`；根节点坐标为 (0,0) 的 prefab 两种口径结果相同）。
2b. **「动态控件填充/边框」已并入「Lua 动态Widget」**（用户要求）：界面只留一个开关，勾上即
   `injectLua` 与 `dynamicOverlay` 同时开。底层两字段仍分开保留，`--lua` / `--no-dynamic-overlay`
   脚本化开关照旧可用（无 Lua 注入时 `dynamicOverlay` 为空转），供与 CLI 逐字节对拍。
3. **动态 Widget 的「打开」**：与 Python 工具同语义——**新运行一个本工具实例**打开该动态控件
   （`--open <控件> --prefab-root <根> --no-state --preview-state <继承的预览选项>`）；
   子实例不读写 `gui_state.json`，避免覆盖父窗口状态。
4. **「打开切图所在目录」**指向**导出**目录（内核未提供节点源切图目录查询）。
5. 动态控件悬停框用实线（ImDrawList 无虚线 API；原版为虚线）。
6. **切图导出文本后端**：本版固定 freetype（原版走 skia/Pillow 口径）；用 CLI 同后端对拍确认数字一致。
7. **线框 / 名称是画布叠加（近似）**：原版把这两者画进**渲染图内**（`renderer.py` 的
   `OVERLAY_COLORS` 铺底用 PIL `alpha_composite`、描边用 draw32、名称用 Pillow 字体）；
   本版用 `ImDrawList` 叠在画布上，字体/抗锯齿不同，**不做逐像素等价声称**，
   且**不影响保存/导出**（导出走内核切片管线，不接收这两个开关——已实测带与不带时
   25 个 PNG 逐字节一致、唯一/复用同为 24/33）。判定条件照搬 `renderer.py`，
   选取逻辑有独立对拍（`tests/gui_overlay_stats_parity.py`，9 用例 0 失败）。
   `has_sprite_texture` 亦为近似：本版取「有启用的 cc.Sprite 且当前渲染精灵」。

## 4. 验证证据（命令与结论）

**高 DPI（4K 屏）**：界面按 `DPI/96` 整体缩放（字体 `style.FontScaleMain`、控件 `ScaleAllSizes`、
窗口 `1500×scale`）；`--selftest` 打印 `uiScale/fontBase/fontScaleMain/effFontPx`，
实测 19 / 29 / 38 px（scale 1 / 1.5 / 2；基准字号 19.2 = 原 16px 的 1.2 倍，见下），
非背景像素占比 16.1% / 15.4% / 16.1%（16px 基准字号时代测得）证明是整体等比放大。
本机 DPI 缩放为 150% ⇒ 默认窗口按「目标画布区 1634×920 + 界面占用×缩放」算出后，宽度被显示器工作区夹取（客户区约 2498×1225、画布区约 1532×922）；用 `--ui-scale 1` 可固定画布区为 1634×920（适配缩放 1.00，预览按原始像素显示 1600×900、四周约 2% 余量）。窗口在主显示器工作区居中打开。
（下文各表的历史数值均在 `--ui-scale 1` 等效条件下测得。）

**默认字号放大 1.2 倍**（2026-09-30 追加）：用户要求「默认字就是现在微调 1.2x 那个大小，
但不要把整个界面（ui-scale/窗口）放大」。故把**图集基准字号**从 16 改为 `16 × 1.2 = 19.2`
（`kBaseFontPx`），它不参与界面缩放，只是让各档位下的字都大 20%：`effFontPx` 由 16/24/32 →
**19/29/38**（scale 1/1.5/2），本机默认 24 → **29px**；窗口（1500×950 / 2250×1425）与面板宽度**未变**。
出图实测首行文字带墨高 `--ui-scale 1` 下 11 → 14px、`--ui-scale 1.5` 下 21px，行距同步下移。
副作用：面板宽度没变而字变宽，长标签更早被截断——节点树标题缩短为「节点树（圆点切换可见性）」；
工具条挤压阈值由 ~0.83 升到 ~0.85（0.90 尚可）。

**运行中缩放**（2026-09-30 追加）：`Ctrl`+`+` / `Ctrl`+`-` 在 DPI 基准之上再乘用户倍数
（`Ctrl`+`0` 复位），字号/控件尺寸/**窗口大小**一起变，改完即时生效、只作用于本进程。
`Ctrl+=`/`Ctrl+Shift+=`（`+` 键）与小键盘 `+`/`-` 都认，输入框有焦点时也让位给缩放。
脚本化：`--key` 支持 `;` 串按键（按帧「按下→抬起」，同一键可连按），报告打印
`uiScale`/`fontScaleMain`/`status`；三次 `ctrl+plus` → `1.33`、再 `ctrl+0` → `1.00`、
十六次 `ctrl+plus` → `4.00`（夹到 400% 上限）。

回归哨兵（每次改内核必跑，必须逐位不变）：

```cmd
prefab_preview_c++.exe render Bag/PanelBag.prefab --out tests/out/rN.png
:: md5 = 9adac4cb448ef971a429b9d4b21132f1
```

### 4.1 渲染逐字节对拍（GUI 进程内 vs CLI `render --text-backend freetype`）

`--selftest <prefab> [开关] --dump-rgba a.rgba` 与 CLI 同开关的 `--dump-rgba b.rgba` 必须 md5 相同。

| 组合 | md5 |
|---|---|
| GUI 默认（`Bag/PanelBag.prefab`）＝ CLI `--background` | `6f672837d8384a96a85061a0dde11673` |
| CLI 默认＝GUI `--preview-state '{"show_background":false}'` | `7162df54b9a8ea58bbc5ba9f7dd6abdf` |
| GUI `--background` | `6f672837d8384a96a85061a0dde11673`（与 GUI 默认同图） |
| `--no-sprites` | `85532a68576af12e5eea449e638d010f` |
| `--no-text` | `a8abb71bedabcd721e41e75986ee500b` |
| `--lua`（`Achievement/PanelAchievementContent.prefab`） | `99c2d794e7439670fcdd81f7972bc2aa` |
| `--lua --no-dynamic-overlay` | `dc5261e3745d9a7bb11bd0e6705ad3d0` |

同一 prefab 下开关不同则 md5 不同 ⇒ 各开关确实生效（非空转）。

**「显示背景图」默认改为开（2026-09-30）后，GUI 的开箱口径 = CLI `render --background`**；
上一版表格里的「默认 = `7162df54…`」现在对应 CLI 默认（背景关）那一侧，需在 GUI 侧用
`--preview-state '{"show_background":false}'` 复现。两个 Lua 组合的 md5 未变——该 prefab
有无背景图同图（已实测 `--lua` 与 `--lua --background` 同为 `99c2d794…`）。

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

界面缩放（`--key ctrl+plus|ctrl+minus|ctrl+0`，可 `;` 连按）打印 `uiScale`/`fontScaleMain`/`status`：
`ctrl+plus` → 1.10（字号 21px）、`ctrl+minus` → 0.91（17px）、`ctrl+plus;ctrl+plus;ctrl+plus` → 1.33（26px）、
四次 `ctrl+plus` 后 `ctrl+0` → 1.00（19px）、十六次 `ctrl+plus` → 4.00（77px，夹到上限）。
对照实验：`--ui-scale 1` 基准下不注入按键 → `uiScale=1.00` 且出图 1500×950（加缩放快捷键那次改动
与改动前逐字节同构：md5 `dea4a457…`；随后把默认字号放大 1.2 倍是**有意**改变观感，md5 变为
`7705520b…`，出图尺寸不变）。

### 4.6 状态持久化

写入 → 读回一致；`--shot --state-file <正常状态>` 得 `current=PanelBag`；把 `last_prefab`
改为不存在路径则 `current=-`（跳过恢复并记日志）。

### 4.7 并发冒烟

`--stress-threads`（后台切图导出 ∥ 主线程连续渲染）连跑 5 次均 `stress ok=1`，
且并发后渲染 md5 与无并发基准**完全相同**。

### 4.8 线框 / 名称叠加（近似功能）

选取逻辑：`python tests/gui_overlay_stats_parity.py` → 3 个 prefab × 3 种开关 **9 用例 0 失败**
（例：PanelBag 描边 77 / 铺底 16 / 名称 71）。
像素侧（`--shot` 差分）：线框使 10.74% 像素变化、名称 1.21%、两者 11.06%，
名称在线框之上另增 17264 像素。
导出不受影响：带与不带 `--wireframe --names` 各导出一次，25 个 PNG 逐字节一致、唯一/复用同为 24/33。
（注：切图导出的 `manifest.json` / `warnings.json` 含 `exportedAt`/`generatedAt` 时间戳，
逐次运行会不同；比对导出应只比 PNG 与数值字段。）

### 4.9 动态控件「打开」（新开实例）

`--selftest <PanelAchievementContent> --lua --wireframe --names --launch-dyn 0 --spawn-probe C:/tmp/child_probe.json`
→ 父实例 `launch-dyn ok name=WidgetTraceCellTitle`；子实例探针写回：
`auto_open` = 该控件 prefab、`prefab_root` = 当前语料根、`disable_state=true`（不覆盖父状态）、
`preview_state` 继承父窗口的 `wireframe/names/lua`。
用同一组子实例参数（去探针、加 `--shot`）→ `current=WidgetTraceCellTitle`（确实打开并渲染）。

中文参数：`--search 背包` 直接可用（启动时改用 `GetCommandLineW` 取参再转 UTF-8）。

### 4.10 画布悬停/选中与树联动

新增“优先选可见渲染节点”（位于“Lua 动态Widget”下，默认关闭）。关闭时按面积小、层级深、绘制晚、节点 ID 字符串大排序；开启时保留原组件优先排序。悬停、点击与批量命中共用规则，零面积节点排除。选项按分页保存并通过 `prefer_visible_renderable` 传递，旧配置默认关闭；切换不重渲染、不改变选择。动态 Widget 继续独立优先。

以下数字是旧模式的历史验证记录；当前对拍脚本覆盖两种模式。

`python tests/gui_hover_pick_parity.py` → 2 个 prefab × 72 个点 = **144 点 0 不一致**
（默认悬停项按原版 `_preferred_preview_hit_candidate` 元组规则复算）。

交互（`--shot --ui-scale 1`）：

- `--hover 392,572` → `hover=LabelUsualAdorn`，像素差分显示为**虚线段**
  （x≈896 处 99px / 对应高度约 260px；y≈592 处 261px），非实线；
- `--click 392,572` → `selHit=LabelUsualAdorn selPathLen=9 treeSelected=1 treeScroll=0`（选中节点不再改变节点树滚动位置）
  （选中 + 树里出现并选中该行，保持原有滚动位置）。

鼠标**离开预览图**时悬停态立即清空（对应原版 `_clear_preview_hover`）：
`--hover 392,572` 整图纯白像素 416（虚线段 + 标签白边）；加 `--hover-move 20,20` 把鼠标移走后
纯白像素 **0**（标签与虚线框都不再绘制）。

### 4.11 内核侧回归

| 测试 | 结果 |
|---|---|
| 哨兵 md5 | 未变 |
| `tests/slice_skeleton_parity.py --limit 10` | 0 失败 |
| `tests/search_parity.py --skip-analyze` | 0 失败 |
| `tests/slice_export_parity.py --limit 3` | 0 失败（合成图残差 0 像素） |
| `tests/fontinfo_parity.py --limit 8` | 0 失败 |
| `tests/node_export_parity.py --limit 3` | 0 失败 |
| `tests/gui_kwfilter_parity.py` | 8 用例 0 失败 |
| `tests/gui_overlay_stats_parity.py` | 9 用例 0 失败 |

## 5. 已知缺口（未做）

1. **截图搜图**（OCR / 结构 / 文本打分；内核 `imsearch` 已具备）——**用户明确要求暂不做**；
   随之的截图拖放与 `Ctrl+V` 取图一并搁置。
2. **`chk_auto_zoom_small_widgets`**（小控件自动缩放）：属预览视图行为，本版用 Ctrl+滚轮与
   加载时自动适配窗口替代，未实现同名自动行为。视口侧只剩「按内容自适应**缩放**」这一分支未移植
   （`_build_viewport` 的 fit/scale 分支）；`_root_matches_canvas_size` 与「根节点覆盖画布」两条
   已在 `centerContentByBounds` 落地（见第 1 节）。
   （`chk_wireframe` / `chk_names` 已按**用户确认的近似方案**实现为画布叠加，见第 3 节第 7 条。）
3. 源切图目录定位、动态 Widget 的外部编辑器拉起（见第 3 节第 3/4 条）。

## 6. 常用命令

```cmd
:: 构建
cmd //c build.cmd                       :: 内核
cd gui_imgui && cmd //c build.cmd       :: ImGui 前端 → gui_imgui\build\vk_ui_editor.exe

:: 运行
gui_imgui\build\vk_ui_editor.exe
gui_imgui\build\vk_ui_editor.exe --open <某.prefab>

:: 自检 / 出图（无界面）
gui_imgui\build\vk_ui_editor.exe --selftest <prefab> [--lua] [--search <q|@file>] [--dump-rgba f]
gui_imgui\build\vk_ui_editor.exe --shot out.png --shot-frames 3 [--lua] [--open <prefab>]

:: 对拍
python tests/gui_kwfilter_parity.py
python tests/search_parity.py --skip-analyze
python tests/slice_export_parity.py --prefab-root G:/.../assets/Prefab --limit 3
```
