# gui_imgui/ — ImGui 前端（不用 Qt 的路线）

Win32 + Direct3D 11 + [Dear ImGui](../../third_party/imgui/README.vendor.md) 的前端，
验证「不用 Qt 也能做出深色工具界面，且与内核同工具链 → 单个 exe、零第三方 DLL」。

> 阶段 4 的整体进度、与原版差异与全部验证证据见 **`doc/STAGE4_gui_imgui.md`**；
> 本文件只写构建/运行/选项等使用细节。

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

## 高 DPI（4K 屏）适配

程序声明了 DPI 感知（`ImGui_ImplWin32_EnableDpiAwareness`，per-monitor v2），因此 **Windows 不会
替我们做缩放**——必须自己按显示器 DPI 放大，否则 4K 屏上字会小到看不清。现在的做法：

| 项 | 处理 |
|---|---|
| 界面缩放 | `基准 = 显示器 DPI / 96`（`ImGui_ImplWin32_GetDpiScaleForHwnd`），可用 `--ui-scale <f>` 强制；**用户可在其上用 `Ctrl`+`+` / `Ctrl`+`-` 微调（`Ctrl`+`0` 复位）** |
| 字体 | `style.FontScaleMain = 最终缩放`（1.92 起取代 `io.FontGlobalScale`；字形按最终尺寸**按需重光栅**，改倍数即时生效，无需重建图集）。**图集基准字号 19.2px**（= 原 16px 的 1.2 倍，见下「默认字号」），实际字号 = 19.2 × 缩放，实测 19 / 29 / 38 px（scale 1 / 1.5 / 2） |
| 控件尺寸 | `style.ScaleAllSizes(缩放)`（内边距/滚动条/行高等一并放大） |
| 窗口 | 尺寸 = **目标画布区 `kPreviewCanvasW/H`(1634×920 = 1600/0.98、900/0.98) + 界面占用 `kStageOverheadW/H`(648×203)×缩放 + 窗框**，即默认打开时让**预览按渲染画布大小 1600×900 显示**（`--ui-scale 1` 下画布区 1634×945、适配缩放 1.00，移除信息行释放的 25px 作为额外纵向余量；适配留 2% 边距 × 画布区放大 2% 两者相抵，预览正好 1:1 且四周留约 2% 余量）；**启动时窗口放在主显示器工作区正中**；**缩放改变时同步调整**（最大化/最小化时不动它）；若超出显示器工作区则夹到工作区内（此时画布区会小于 1600×900） |
| 后备缓冲 | 按**客户区**取尺寸（= 上面的窗口尺寸减去窗框；`--ui-scale 1` 下窗口 2304×1179 → 出图 **2282×1123**）。启动时即按客户区创建，所以首帧与「改过窗口尺寸之后」的可视区域一致 |
| 面板宽度 | 初始按 scale 给出；**拖到另一块不同 DPI 的屏时**由 `WM_DPICHANGED` 重算基准缩放并按比例跟随（用户微调倍数保留） |
| 左列布局基准 | 底部预留高度 `kFooterBaseH`(57)、动态 Widget 面板预留 `kDynPanelBaseH`(160)、结果列表最小高度 `kResultsMinBaseH`(60) 都是**96 DPI 基准值，用时乘 `g_uiScale`**。底部只保留分隔线和日志；移除选中节点信息行后，预留高度由 82 减少一个基准行距（25px），默认窗口大小保持不变，释放的高度归结果列表和预览区 |

**默认字号**：基准字号定为 `kBaseFontPx = 16 × 1.2 = 19.2`（用户要求「默认字就大一点，但不要把整个
界面/窗口放大」）。它**不参与界面缩放**，只是让所有缩放档位下的字都大 20%，窗口尺寸与面板宽度都不变
（本机 DPI 150% ⇒ 按目标画布区算出的窗口会被工作区夹取，客户区约 2498×1225、画布区约 1532×922（预览约 0.94 倍），字号 24 → **29px**；`--ui-scale` 默认值也仍是 1.0）。

验证（本机 DPI 缩放实测为 **150%**，故默认窗口会被工作区夹取到客户区 2498×1225；`--ui-scale 1` 可固定窗口为
2304×1179，对应出图客户区 2282×1123、画布区 1634×945）：

```
--selftest ... --ui-scale 1   → uiScale=1.00 fontBase=19 fontScaleMain=1.00 effFontPx=19
--selftest ... --ui-scale 1.5 → uiScale=1.50 fontBase=19 fontScaleMain=1.50 effFontPx=29
--selftest ... --ui-scale 2   → uiScale=2.00 fontBase=19 fontScaleMain=2.00 effFontPx=38
--selftest ... （自动）        → uiScale=1.50 ... effFontPx=29
```

字号的直接观感也有历史实测：旧版出图里首行文字带（当时的 `Prefab 路径` 行）的墨高在 `--ui-scale 1` 下
由 **11px → 14px**，行距（前三行的 y 起点 11/38/97 → 12/43/107）同步变大，`--ui-scale 1.5` 下为 21px
（≈14×1.5），可见是整行一起长而不是只有字挤大。
（整屏像素统计同样确认是**整体等比放大**而非只放大窗口：非背景像素占比在 scale=1 / 1.5 / 2 下
分别为 16.1% / 15.4% / 16.1%，该组数字是 16px 基准字号时代测的，仅供参考。）

**运行中缩放界面（`Ctrl`+`+` / `Ctrl`+`-` / `Ctrl`+`0`）**：在 DPI 基准之上再乘一个用户倍数
（步进 **×1.1 / ÷1.1**，范围 **50%～400%**），字号、控件尺寸、窗口大小一起变——所以放大后
排版不会被窗口挤掉。倍数只作用于本进程（重启回到 DPI 基准，不按这些键时与之前完全一致）。
字号实测（`--ui-scale 1` 基准，注入按键后打印）：

```
--key ctrl+plus  → uiScale=1.10  字号 21px     --key ctrl+minus → uiScale=0.91  字号 17px
三次 ctrl+plus   → uiScale=1.33  字号 26px     再 ctrl+0        → uiScale=1.00  字号 19px
十六次 ctrl+plus → uiScale=4.00  字号 77px（夹到上限 400%）
```

> 已知边界：顶部工具条里几个输入框/下拉是**固定像素宽**（320/190/160），不随缩放变，
> 因此把界面缩到基准的 **~0.85 以下**时这一行会互相压（0.90 尚可、0.85 已重叠；与「直接
> `--ui-scale 0.85`」表现相同，属既有排版下限）；放大的方向没有这个问题，按 `Ctrl`+`0` 即可复位。
> 节点树标题为「节点树」，属性面板的长字段名自动换行；左栏表头「描述」在 `--ui-scale 1`
> 下被截断是**既有**现象（改字号前也一样）。

> 注：`--shot` 输出的图片尺寸随 DPI 变化，也随 `Ctrl`+`+`/`-` 变化（窗口跟着缩放）。
> 需要固定尺寸（复现本文档里的历史数值）时加 `--ui-scale 1` 且不注入缩放按键。

## 运行

```cmd
gui_imgui\build\prefab_gui_imgui.exe
gui_imgui\build\prefab_gui_imgui.exe --prefab-root <目录> --open <某.prefab>
gui_imgui\build\prefab_gui_imgui.exe --no-auto-index
```

- **浏览器式工作区分页**：菜单栏下的标签栏支持“＋”/`Ctrl+T` 新建同目录空白页、拖动排序、关闭按钮/中键/`Ctrl+W` 关闭，以及 `Ctrl+Tab`/`Ctrl+Shift+Tab` 切换。关闭最后一页会留下同目录空白页。
  每页独立保留目录、搜索结果、显示选项、画布缩放和平移、节点选择、树展开及滚动、面板宽度和收起状态。
  列表单击在当前页预览；`Ctrl+单击`、中键和右键“在新分页打开”会新建并激活页面。
  标签显示文件名，空白页显示目录名；圆点表示该文件的共享修改或本页草稿，悬停可查看完整路径。
  同一 Prefab 共用一份内存文档，修改和保存状态同步；切页只提交有效草稿到内存，无效草稿留在原页。
  草稿与其他页的字段修改冲突时阻止提交，可在该字段右键“恢复当前值”后重新输入。
  关闭仍有其他页面引用的文档时保留共享修改；本页草稿、最后一个文档引用和退出工具仍使用保存/放弃/取消流程。
  后台索引和切图导出结果回到发起页；自动索引输出按根目录隔离到用户数据目录的 `indexes/<SHA256>.pbi`。

- **启动即后台重建索引**：交互式启动（非 `--selftest` / `--shot`）会在恢复根目录后自动在
  后台跑一次**增量**重建（内容未变时不回写文件），完成后自动重载，并把目录列表的「描述」列
  就地刷新。加 `--no-auto-index` 可关闭。索引输出位置按
  `--index` > 环境变量 `PREFAB_SEARCH_INDEX` > 用户数据目录下按根隔离的缓存 定（界面上没有重建按钮，
  重建发生在工作区首次加载与「打开目录」之后，同一输出路径串行处理）。

- **窗口顶部菜单栏**：「文件 → 打开目录」弹出系统文件夹选择框，选中后载入该目录的 prefab
  到列表并**后台重建索引**；取消选择时目录和标题不变。原目录标签、路径输入框及打开目录按钮已移除。
  标题栏显示 `Prefab预览 - <当前目录完整路径>`，使用 Windows 反斜杠格式并支持中文；启动时显示
  默认目录、命令行指定目录或上次保存的目录，切换目录后立即更新。
- **菜单栏下整体分两列**：左列把「带顶部搜索栏的结果列表 + 预览画布及工具条 + 底部日志」收成**一个整体块**，
  右列是**可收起的节点树/属性面板**、**贯通菜单栏下的内容区高度**；两列之间一条可拖动分隔条调整节点树宽度
  （默认 `300×ui-scale`，夹取 200–900），调宽即把空间让给左列
- **收起预制列表**：左侧「预制列表」标题行右端的向左箭头收起搜索栏、结果列表和动态 Widget 列表，
  左边只保留向右的展开箭头，其余宽度归预览画布；展开后恢复原宽度、搜索条件、选中项和列表滚动位置。
  左右面板可独立或同时收起，画布选择和后台索引照常工作；隐藏期间的搜索回顶部和选中定位在展开后执行。
  每个分页独立保存收起状态，重启后恢复；旧会话与新建分页默认展开，切换 prefab 保持当前状态。
- **搜索栏固定在左侧预制列表标题下方**：带「搜文件名、所含文字或图片资源」提示的输入框（回车即搜）、方形漏斗筛选图标、紧凑的 `搜索` 按钮共用一行。
  搜索栏只占列表列的宽度，输入框按扣除按钮与间距后的剩余空间伸缩，拖动列表分隔条时同步变化；
  搜索按钮宽度仅为文字加内边距，与输入框等高。列表最小宽度为 `160×ui-scale`，高 DPI 下也保留输入空间。
  搜索栏所在容器不滚动，结果表独立滚动，动态 Widget 面板仍预留在列表下方；原顶部整行释放的高度归预览区，默认窗口尺寸不变。
  漏斗图标弹出统一的结构/功能关键词与「找当前相似」面板；结构和功能选项共用一个全局单选组，
  点击任意选项立即生效并关闭面板。行末「搜索」与列表列右边界对齐。
  搜索输入框右端内嵌一个 `×`：存在搜索状态（关键词非空 / 选了结构或功能关键词 / 当前不是目录列表）
  时出现，点击即清空关键词与结构/功能选择并回到该根下的全部预制列表（**当前已加载的 prefab 不动**）
- 左列整体块与「预览画布 + 工具条」那一列都**不参与滚动**（`NoScrollbar | NoScrollWithMouse`）：
  它们是固定尺寸容器，工具条行装不下时尾部直接裁掉；否则 `Shift`+滚轮会把整列横向滚走
  （工具条那几行的内容比列宽时，ImGui 就会认为该列可横向滚动），预览图会跟着跳一下
- 左列中部左侧：**结果列表**（对齐原版 `gui.py` 左栏主体），四种来源共用一张表，列为
  `预制 / 描述`——「预制」列只显示**文件名**（**不含 `.prefab`**、不带目录），
  **悬停提示**给出原内容（完整相对路径 + `reasons`）**换行**再接描述，**右键**弹出
  `复制文件名`/`复制绝对路径`（文件名即列里显示的那个，**不含扩展名**，与 `Ctrl+C` 同口径）。
  提示框位置**固定**：起点在列表**右上角**、顶边与列表顶对齐，内容向**列表右侧**展开，与鼠标、
  与悬停的是哪一行都无关——跟随行/跟随鼠标的提示框会在列表里跳来跳去，固定位置则不跳，也不受
  列表滚动影响。单行宽度上限 420px，再受右侧剩余空间约束（超了会被工作区顶回左侧、盖住列表）。
  列表右缘取**列表与画布之间分隔条的左缘**（子窗口自身的 item 矩形不含右侧滚动条，右缘会少算
  一截，提示框会缩在列表里）：
  - **目录浏览**：「文件 → 打开目录」选中目录后按该根递归扫描
    （列出该根下全部 `.prefab`）
  - **关键词搜索**：先按精灵名（`searchPrefabsBySpriteName`）命中即用，否则退回文本打分
    （`searchPrefabs`，**不限条数**，命中多少显示多少）——分派口径同原版 `_search_worker`
  - **相似度搜索**：漏斗面板中的「找当前相似」以当前已加载的 prefab 为模板（`findSimilarPrefabs`）
  - **结构 / 功能关键词**（统一单选面板，对应原版的两个弹窗单选按钮，含「不限」）：**选中即搜索**
    （不用再点「搜索」，选择结构会清空功能，反之亦然）；取值会
    拼进查询串（`_compose_search_query`），并作为**过滤规则**（`STRUCTURE_FILTER_RULES` /
    `FUNCTION_FILTER_RULES` + `_item_matches_keyword_filters`）在文本/相似模式下再筛一遍；
    精灵名命中与目录浏览**不套用**过滤（同原版 `apply_keyword_filter` 口径）
  - 选中某行**即加载并渲染**该 prefab；精灵名命中时按 `node_name` 自动选中被命中节点
  - 搜索 / 相似搜索**完成后**列表自动**滚回顶部并选中第一条**（即加载渲染第一条），
    省去手工滚动与点选；状态行仍显示本次搜索的条数与耗时（`渲染 WxH，N ms…` 那行照常进日志面板）。
    点「搜索」时若列表此前被滚动过，这一步会把它拉回顶部，首条结果不会被埋在旧滚动位置里
- 左侧下方：**动态 Widget 列表**（对应原版 `gui.py` 的 `_dynamic_widget_tree`，仅在
  勾选「Lua 动态」且实际解析到动态控件时出现，同原版的 pack/pack_forget）。列为
  `动态 Widget / 宿主`；标题为 `<prefab> 动态加载了：`；同名控件追加宿主后缀、`conditional`
  追加「条件」（口径同原版 `_dynamic_widget_list_text`）。单击某行会联动选中其**宿主节点**；
  右键菜单：`打开` / `复制名称`。

  **`打开`** 在同一窗口的新分页中打开动态控件，继承来源页的根目录和显示选项。
  新页参与工作区会话保存。文件不存在时报 `动态 Widget 文件不存在: <名>`。

- **画布上的动态控件命中与高亮**：动态控件**优先于节点**（同原版 `_on_preview_canvas_motion`）——
  悬停画**白色虚线框** + 贴鼠标的 `名称 i/N` 标签、滚轮在重叠的动态控件间轮换；左键单击选中
  （蓝框，同时联动列表与宿主节点）；右键打开动态控件菜单。离开动态控件范围才回落到节点命中。
- 左列中部右侧：画布。对齐参考实现 `gui.py` 的交互：
  - **Ctrl+滚轮** = 以光标为锚缩放（0.05–8.0，步长 1.15）
  - **滚轮（无 Ctrl）** = 在光标处的重叠候选间轮换，标签显示 `名称 i/N`
  - **中键或右键拖动** = 平移；新图加载时自动适配窗口
  - **图片缩放滑条** = 以画布中心为锚缩放（5%–800%，对数刻度，显示当前百分比；Ctrl+单击可输入百分比）
  - **默认缩放** = 适配当前预览区域，保留 2% 边距并居中，同时清除平移；无图片时缩放滑条和按钮禁用
  - **界面尺寸变化**（缩放窗口、拖动分隔条、Ctrl+`+`/`-` 改界面缩放、换屏触发 DPI 变化）= 预览
    跟着**等比缩放**：系数取「适配比例」的新旧之比，所以处于适配状态的图依旧正好适配，手动缩放
    过的图也保持同样的相对大小（不是每帧重算适配，不会覆盖用户的缩放/平移）
  - **鼠标移到预览图上** = 用**白色虚线框**标出「点击后将被选中的节点」（`HOVER_OUTLINE_COLOR`
    `#ffffff`，宽 2，`dash=(4,2)`；**若该节点已经是选中项则不画**），并在鼠标旁显示
    `名称 i/N` 标签（`#111820` 底 + 白边，位置贴鼠标并在画布内夹取）；
    **鼠标离开预览图时立即清空**（对应原版 `_on_preview_canvas_leave` → `_clear_preview_hover`），
    不会残留标签或虚线框
  - **左键单击** = 选中该节点（`SELECTION_OUTLINE_COLOR` `#0099ff` 实线框），
    同时**节点树自动展开到该节点、选中该行并滚动到可见**（对应 `_select_preview_node_from_canvas`
    的 `selection_set` + `see`）
  - **左键单击空白区域** = **取消当前选中**（`selHit` / `selPath` / `selDyn` 一起清掉，节点树那行高亮
    与动态控件的蓝框随之消失，状态栏给「已取消选中」）。「空白」= 点击处没有任何节点命中，
    **或只命中根节点而根节点自身没有可渲染内容**（`priority < 3`）——根节点的包围盒≈整张设计图，
    点它肉眼上就是「没点到东西」，故按空白处理；根节点仍可在**节点树**里点选。
    悬停时同样按空白处理（不画「点击后将被选中」的虚线框），保证虚线框与点击结果一致。
    **本版新增行为**，Python 参考版没有（`gui.py._on_preview_canvas_click` 命中为空时直接 `return None`，
    参考版也不会把「只命中根节点」当空白）；命中规则本身（`collectHitsAt` / `_preferred_preview_hit_candidate`）
    未改动，`tests/gui_hover_pick_parity.py` 仍走原口径
  - 默认悬停项按原版口径（`_preferred_preview_hit_candidate` = 候选元组最大者）：
    `priority 3（有启用可渲染组件）/ 2（有启用可交互组件）/ 1（其他）` → 绘制顺序晚者 →
    面积小者 → 层级深者 → `node_id`；轮换列表按层级路径（文档序）排列
    （`_order_preview_hit_candidates`）。有对拍：`tests/gui_hover_pick_parity.py`
- 右列：节点树（内核 manifest 骨架字段）、**贯通整个窗口高度**；用**路径**做稳定 ID，
  展开状态跨帧保留；点树行与点画布双向联动（画布选中会自动展开、选中并**滚动**到该节点）。
  **悬停节点树行**时，预览区立即显示该节点区域的白色虚线框（宽 2，`dash=(4,2)`），
  不增加名称标签或改变选择；已选中节点保留蓝色实线框。隐藏节点及隐藏祖先下的节点同样标示布局区域，
  已选中的隐藏节点使用蓝框；无有效面积时不画。边框跟随缩放、平移并裁剪在画布内，移出节点行立即清除，
  切换预制、分页、属性视图或收起面板不会残留；仅界面叠加，不影响保存或导出的 PNG。
- **收起节点面板**：节点树和节点属性标题栏最右侧的向右箭头收起整个右列，右边只保留向左箭头，
  其余宽度让给预览；点击向左箭头恢复原面板宽度、树/属性视图、层级展开及滚动位置。
  收起期间画布选择照常工作，不会自动展开面板；展开后定位到最新选择。
  属性输入按原有失焦规则提交到内存，未保存修改和无效草稿保留，收起不保存文件或弹出放弃提示。
  切换 prefab 保持收起状态，各分页随工作区会话保存并在重启后恢复；旧会话与新建分页默认展开。
- **节点属性编辑**：双击节点名称后，右列切换为 Cocos 2.4 风格的属性检查器；点击顶部「返回」或在
  属性面板的标题、字段及空白处单击鼠标右键，恢复节点树的选中、展开和滚动状态，并保留未保存修改。
  引用选择器、下拉菜单等弹窗打开期间不触发右键返回；其他区域沿用原有右键操作。
  属性面板跟随画布选择，隐藏节点也可从树中进入编辑。
  支持节点变换、颜色、启用状态和全部已有组件；内置及项目扩展字段使用随 exe 分发的属性描述，
  未知组件按 JSON 字段类型显示。枚举用下拉、资源和节点引用用搜索选择器，Lua 变量及数组可展开编辑。
- **添加组件**：节点属性末尾的「添加组件」打开分类菜单，可按名称、类型或中文分类搜索。
  目录随 exe 内置本机 Creator 2.4.9 的 **71 个内置及定制组件**，包含 LuaBind、SpriteExt、Mask、Camera、
  Spine 和 DragonBones；正常使用无需启动 Creator。单击条目立即添加到当前节点，Esc 或点击菜单外关闭。
  自动补齐声明的依赖（例如 LabelOutline → Label、Sprite → SpriteExt），复用已有依赖，遵守继承链上的
  重复限制；冲突条目禁用并在悬停时说明原因。全部依赖通过检查后一次性加入，不留下部分修改。
  添加前校验属性草稿，无效或分页冲突草稿阻止添加。成功后展开并滚动到新组件，保持节点选择，
  共享分页同步更新；点击「保存」才写回 prefab，放弃可恢复。非 `cc.*` 组件也参与节点引用、复制和保存。
  使用组件声明的序列化默认值，不执行编辑器生命周期，不自动生成组合控件子节点；预览保持已有能力。
- **Widget 方向图示**：外方框表示对齐范围，内部矩形表示节点；Top/Bottom/Left/Right 勾选项位于对应方向，
  勾选后显示约束箭头和边距输入，双边对齐显示拉伸示意。Horizontal Center、Vertical Center 在方框下方，
  与同轴的边缘对齐互斥；取消方向后保留原边距。边距支持 `10px`、`-2.5px`、`25%`，省略单位沿用当前单位。
  数值和单位一起校验、提交；Target 使用祖先节点下拉框（None 表示默认父节点），Align Mode 下拉保留 Creator 枚举。
  Widget 组件标题、方向文字、Target、Align Mode 和边距输入均支持 Cocos 中文悬停 TIP；输入错误直接在属性面板中显示。
- **属性中文 TIP**：鼠标移到属性标题上立即显示本机 Cocos Creator 2.4.9 的原文说明；长说明自动换行，
  随界面 DPI 缩放，移开后消失。覆盖 Node、内置组件及有声明说明的 Lua/定制组件；没有原文的字段保持原有提示。
  文案编入 exe，正常运行无需安装 Creator。Size、SpriteFrame、事件子字段等专用属性也使用 Creator 的对应说明。
- **SpriteFrame 引用选择器**：**左侧图集文件树 + 中间缩略图 + 右侧预览**三列。左列顶部是「全部」（显示所有
  SpriteFrame，括号内为总帧数），下面是从各资源的相对来源路径建出的可展开文件树：目录与图集按名称排序，
  目录括号内是**含所有子目录的聚合帧数**，叶子图集括号内是该图集的帧数；节点 ID 用**完整相对路径**，
  同名目录或图集不会互相冲突。展开箭头只控制展开/收起、不改变筛选；点击目录节点递归筛选该目录自身及全部
  子路径，点击叶子节点只精确筛选该图集。打开窗口时自动展开当前引用所在图集的所有父目录并选中该图集，
  无法定位（或图集已失效）时选中「全部」且不展开任何目录。
  中间默认缩略图网格，可切换资源列表；每项显示帧名、相对来源路径及透明棋盘格，缩略图默认 96px，
  可调至 64–160px，缩略图项悬停**不弹 TIP**（正常资源与缺图都一样）。
  搜索支持名称、路径和 UUID，在当前选中的树节点范围内筛选；当前筛选无匹配时提示「全部」中还有多少项，
  搜索框右侧 × 仅清除搜索。
  顶部「当前引用」「待选引用」右侧的复制图标分别复制对应帧的文件名，去除目录与末尾 `.png`（兼容 `.PNG`）；
  空引用或无法解析名称时禁用。复制保持弹窗和选择状态，不修改文档。
  工具中的同款复制图标在复制成功后显示「已成功复制：实际复制内容」提示，2 秒后自动消失；
  鼠标移开仍显示，连续复制会更新内容并重新计时。适用于文件名、路径、UUID、路径和 UUID 及节点引用路径。
  右侧显示实际图集裁剪和旋转后的帧，支持适应、1×、2×、4×；展开资源详情可选择、复制路径和 UUID。
  单击只暂存，方向键移动选择，双击/回车/「确定」提交；Esc/「取消」/标题关闭按钮放弃。
  底部「清除引用」暂存空引用，确认后才写入；预览失败不阻止确认。确认修改内存文档后仍需「保存」才落盘。
  预览和缩略图由同一后台线程加载，优先处理待选预览，仅预取可见行及相邻行；CPU/GPU 缩略图缓存最多 256 项，
  纹理上传和释放在主线程进行，项目切换和资源刷新会使缓存失效。节点/组件引用改用层级树选择器：所有节点保留在树中，
  不可选节点以禁用态显示但仍可展开；合法节点和组件支持单击暂存、双击或回车确认，右侧显示类型与完整路径并可复制。
- **字体引用选择器**：Font、TTFFont、BitmapFont 使用专用的“字体列表＋文字试样”弹窗；列表显示文件名、
  类型及相对来源路径，同名资源可直接区分，字体列表行不显示悬停 TIP。支持全部/矢量/位图筛选及名称、路径、UUID 搜索，
  候选字体遵守属性允许的类型。打开时定位当前字体，当前与待选引用独立显示。
  试样直接使用选中的 TTF/OTF/TTC/OTC 或文本格式 BMFont 文件绘制；数字位图字体自动展示 `0123456789+-`，
  其他字体优先使用当前组件文本，RichText 提取纯文本；没有当前文本时使用中英数字混合样例。
  可切换当前文本/中文/字母/数字预设，编辑试样文字、调整 8–128px 字号和深浅背景；初始字号沿用组件字号，
  无有效值时为 32px。用户编辑或选择预设后切换字体会保留试样设置，位图字体保留原色；大试样可滚动查看。
  缺字明确列出，不使用其他字体代替；缺少字体文件、图片页及不支持的格式显示具体错误，但仍允许确认引用。
  单击暂选，方向键切换，双击/回车/确定提交；取消/Esc/标题关闭放弃。“清除引用”需要确认，搜索 × 仅清除搜索。
  默认收起资源详情，展开后可选择或分别复制路径和 UUID。试样与字体名称分别后台加载，过期试样丢弃，
  中文路径支持直接加载；预览文字、字号和背景仅影响试样，确认引用后仍需保存才写入源 prefab。
- **属性数值滚轮调整**：数值输入框获得焦点且鼠标位于框内时，向上滚增加、向下滚减少。
  锚点、Scale 各轴、填充比例/中心及范围为 0～1 的小数属性每格调整 `0.1`，其他数值每格调整 `1`；
  按住 Shift 时步长扩大到 10 倍。Widget 边距按显示单位调整（例如 `25% → 26%`）。
  滚轮调整立即提交到内存并更新预览，不同时滚动面板；移出输入框后恢复正常滚动。
  到达已有属性上下限时停在边界，无效输入或分页冲突保留草稿和错误提示，保存后才写入 prefab。
- **保存 prefab**：文本和数字在回车/失去焦点时提交（多行文本失去焦点时提交），滚轮调整和其他控件立即提交。
  预览使用内存文档并保留画布视图，标题右侧的「保存」出现后才可将修改写回源文件。
  保存全部已修改节点与组件，保持原 JSON 顺序、引用、未知字段及换行风格；恢复全部原值后隐藏按钮。
  切换分页保留编辑；替换或关闭最后一个文档引用时提供「保存 / 放弃 / 取消」，失败保留编辑。
  退出时按共享文档处理一次；源文件被外部修改时阻止覆盖。
  圆点显隐仅影响预览，Active 才会保存节点启用状态。节点复制、切图导出及相似分析读取内存快照。
  预览沿用现有渲染能力，组件编辑不依赖正在运行的 Creator。
- **节点树横向滚动**：`Shift`+滚轮左右滚，面板底部有横向滚动条；滚动范围由最宽的那行决定
  （节点名的完整宽度 + 层级缩进），滚到底即可看全长名字。行内只画名字、装不下时文件名被裁，
  故名字**超出可见区域**（左端滚出去或者右端没显示完）时行悬停会弹提示给全名（不裁就不弹）。
  实现上给 `##tree` 带了 `ImGuiWindowFlags_HorizontalScrollbar`：`TreeNodeEx` 是按**完整名字
  宽度**登记内容尺寸的，不带这个标志时 ImGui 只按窗口宽度算行的可点矩形、却仍照画超出的文字，
  于是横向滚动后「名字看得见、点上去选不中」——带标志后行矩形跟内容宽度走，滚到哪都能点中
- **可见性开关**：每行左侧圆点 `●`/`○`（点击切换）。语义与参考实现 `gui.py` 一致：
  隐藏该节点及其子树；重新显示时沿祖先链清除隐藏，并把 `active=false` 的祖先登记为
  「强制显示」。切换后立即重渲染；隐藏的节点在树里灰显、且不参与画布命中测试。
  内部使用内核 `RenderOptions.hiddenNodes / forcedVisibleNodes`（键为 `Node::idx`），
  两个集合为空时渲染行为与既有逐位一致（哨兵 md5 未变）
- 两条**可拖动分隔条**（左列内部的「结果列表｜画布」一条、左列与右列节点树之间一条，
  悬停变 I 形光标）可调面板宽度
- **节点右键菜单**（节点树行或画布上右键；对应 `gui.py._show_preview_node_context_menu`）：
  「复制节点，可粘贴到UI编辑器」（写 Cocos 桥接 payload + 复制节点名）、「复制节点名称」、
  「导出png」（`export_prefab_node_slices`，mode=raw）、「打开切图所在目录」、
  「导出png（9宫图拉伸后）」（mode=stretched_9slice）
- 左列底部（**只占左列宽度**，不铺到节点树下方）：显示分隔线和日志，切图任务运行时在日志上方显示「导出中…」，
  切换分页后仍可见；提示占用固定底部区域的一行，不改变画布高度。不显示选中节点信息，
  选中/取消选中时布局保持稳定；分隔线以下是日志，装在自己的子窗口里，行数多时由日志区
  自己滚动（**有新日志时自动滚到最新一行**；平时不动滚动位置，所以往上翻看历史不会被拽回来）。
  该分隔线画在日志子窗口**外面**（父窗口里），所以它**钉在日志区顶端不随日志滚动**——
  否则日志滚到底时它会一起滚出视野。不设操作按钮——复制名称/导出节点 PNG 走节点右键菜单，
  整图/切图导出和打开输出目录在顶部「导出」菜单

  **日志文字可选中复制**：整块日志交给一个**只读多行输入框**渲染（原来是逐行 `TextWrapped`，只能看不能选），
  鼠标拖选 / 双击选词 / `Ctrl+A` 全选 / `Ctrl+C` 复制都由它提供（多行要选中才复制，与普通文本框一致）；
  日志区上**右键**另有「复制全部日志」——只读输入框自带 Ctrl+A/Ctrl+C 但没有右键菜单，所以这个菜单是自己加的
  （用 `IsWindowHovered(ChildWindows)` 判定，不能用 `BeginPopupContextItem`：鼠标其实悬停在输入框的**内层子窗口**上，
  外层那个 item 不算 hovered）。两点随之而来的差异：

  - 滚动归输入框**自己的内层子窗口**管，所以「自动滚到最新一行」改用 `SetNextWindowScroll` 设在那一层上，
    并**连请求两帧**——第一帧那一刻它的 `ScrollMax` 还是 0（内层窗口刚出现/内容刚变高），目标会被夹成 0（见 `main.cpp` 注释）
  - 输入框**激活时会占住键盘**（`io.WantTextInput`），此时全局快捷键（`handleShortcuts` 的 `Ctrl+C` / 上下键 / 界面缩放）
    让位给输入框，`Ctrl+C` 于是走「复制选中」；点一下别处即恢复

  **宽度要显式给满**（踩过的坑）：`InputTextMultiline(..., ImVec2(0.0f, h), ...)` 里的 `0.0f` **不是「铺满」**，
  而是「用 `CalcItemWidth()`」——ImGui 给**子窗口**的默认项宽是「窗口宽度 × 0.65」
  （`imgui.cpp`：`DC.ItemWidthDefault = ImTrunc(window->Size.x * 0.65f)`）。第一版就是栽在这里：日志只占日志区右边
  65%（本机 1956×0.65 = 1271，出图实测一致）就折行，长路径被折成两三行；改成 `ImVec2(avail.x, avail.y)` 后铺满。
  日志区高度仍是 `kFooterBaseH` 里的固定预留（96 DPI 基准 57px，不再包含节点信息行），行太长时往上滚一点即可看全。

- **打开 prefab 的那行日志带绝对路径**：渲染完成行现为
  `渲染 <W>x<H>，<N> ms，缺失精灵帧 <M>：<prefab 绝对路径>`（同名 prefab 分处不同目录时才分得清）。
  脚本化核对这两件事（出图后打印剪贴板，`--key`/`--click`/`--rclick` 见下方选项表）：

  ```
  :: 双击选词 + Ctrl+C（复制到的就是日志里的词；--shot-frames 8 让按键落在第二次点击那一帧）
  gui_imgui\build\prefab_gui_imgui.exe --shot k.png --shot-frames 8 --ui-scale 1 ^
      --click "400,1105;400,1105" --key ctrl+c --open <某.prefab>
  :: → clipboard=prefab … status=渲染 1600x900，125 ms，缺失精灵帧 0：G:/HD/…/PanelBag.prefab

  :: 右键「复制全部日志」（第 2 个点先只移动不点击：弹出菜单要一帧才量好尺寸）
  gui_imgui\build\prefab_gui_imgui.exe --shot k.png --shot-frames 10 --ui-scale 1 ^
      --rclick "400,1110;hover:470,1108;click:470,1108" --open <某.prefab>
  :: → 系统剪贴板 = 整个日志（含上面那行绝对路径）
  ```
- 菜单栏在「文件」右侧提供 **「导出」**：**「导出整图 PNG」/「导出切图 PNG」/ 分隔线 /「打开输出目录」**。
  导出作用于当前分页，输出路径和文件名沿用原行为。无渲染图片时禁用整图导出，未加载 Prefab 时禁用切图导出；
  切图任务运行或等待结果处理期间，全窗口禁用切图导出，整图导出和打开输出目录仍可用。
  完成或失败记录回任务所属分页的日志；「打开输出目录」在空白页也可用。
- 工具条右侧为 **「显示选项」下拉框 + 无标题的缩放滑条 /「默认缩放」**，缩放控件紧接在
  「显示选项」右边；宽度不足时缩放控件独占下一行。滑条与 Ctrl+滚轮、窗口适配及分页恢复
  共用当前缩放状态，只改变预览视图，不重新渲染图片，也不影响保存/导出。滑条提示还说明
  可在预览图上按住鼠标右键拖动图片。预览选项全部收进「显示选项」
  下拉：**Lua 动态Widget / 显示文字 / 显示背景图 / 渲染精灵 / 根节点坐标生效 /
  内容包围盒居中 / 显示线框 / 显示节点名**（前者改变**立即重渲染**，线框与名称是画布叠加、
  即时生效）；「Lua 动态Widget」勾上即注入动态子控件并画其填充/边框
- 预览选项对应原版 `chk_*` 与 `_current_render_options`：

  | 界面标签 | 内核字段 | 本版默认 | 原版默认 |
  |---|---|---|---|
  | 显示文字 | `RenderOptions.showText` | 开 | 开 |
  | 显示背景图 | `RenderOptions.showBackground` | **开** | **开** |
  | 渲染精灵 | `RenderOptions.sprites` | 开 | 开 |
  | Lua 动态Widget | `RenderOptions.lua` + 注入，并同时控制 `RenderOptions.dynamicOverlay`（填充/边框） | 关 | 关 |
  | 根节点坐标生效 | `PipelineOptions.cocosCanvas` | **关** | 关 |
  | 显示线框 | 画布叠加（**近似**，见下） | 关 | 关 |
  | 显示节点名 | 画布叠加（**近似**，见下） | 关 | 关 |

  两处默认值：「显示背景图」本版默认**开**（用户要求，与原版一致）——因此**开箱即渲染的图等于
  CLI `render --background`**；要与 CLI 不带 `--background` 的默认逐字节对拍，请加
  `--preview-state '{"show_background":false}'`（脚本化开关本身没有 `--no-background`）。
  「根节点坐标生效」本版默认**不勾**（用户要求，与原版一致）——
  要看与 CLI `render`（`PipelineOptions.cocosCanvas=true`）逐字节一致的效果时把它勾上，
  或用 `--preview-state '{"cocos_canvas":true}'` 启动。
  **该开关只影响布局里的根节点摆放**（对应 `PipelineOptions.cocosCanvas`，界面标签已从
  容易误解的「Cocos PNG 对照」改名为「根节点坐标生效」）：
  勾选=把根节点自身的 x/y 计入摆放；不勾选=根节点坐标视为 (0,0)，内容摆到画布正中。
  因此**根节点坐标非零、且根节点没有生效的 `cc.Widget`（Widget 对齐时会覆盖根节点 x/y）时
  才会看出差异**，差异是整幅画面的平移；根节点坐标为 (0,0) 的 prefab（如多数列表 cell）
  两种口径图完全一样。要完全复现 Cocos 里的位置，还需关闭「内容包围盒居中」（GUI 默认开，
  见 `PipelineOptions::centerContentByBounds`）。该开关不读取任何 Cocos 截图或引擎状态文件。

  **关于「内容包围盒居中」（预览专用，原「包围盒居中」）**：在全部布局（含根节点自身的
  `cc.Widget`、子节点 Widget/Layout、文本重排）跑完之后，取整棵树内容的世界坐标联合包围盒，
  把它整体平移到画布正中；只做刚性平移、不重排，所以 prefab 内部相对摆放分毫不变。
  不能改用「根节点自身包围盒」居中：根节点若带 `cc.Widget` 的 left/right/top/bottom，Widget
  会把它贴到画布边上，居中结果随即被覆盖——例如
  `Character/OutFitPreview/WidgetPartnerListCell.prefab`（根节点 Widget = `RIGHT|BOTTOM`、
  `_bottom=-13`、`_target=null`）会被钉在画布右下角，底部还裁掉 13px。开关默认开，只影响预览；
  CLI / 对拍路径默认关闭（可用环境变量 `PIPELINE_CENTER_BOUNDS=1` 临时启用以复现预览口径）。
  平移**只在该轴上「内容比画布小」时才做**：整屏面板的根节点本就等于画布大小，只是有动画节点向外
  溢出（如 `Public/PanelLeftBag.prefab` 根节点正好 1600×900、联合包围盒 2110×1100），此时画布
  本身就是取景框，平移只会把可见的那部分推出画布，故保持 Cocos 口径不动。
  例外（对应参考实现 `renderer._build_viewport` 的 `_root_matches_canvas_size` 分支）：**根节点
  自身包围盒尺寸恰等于画布尺寸（±2px）时**，直接按 `-abs_left / -abs_bottom` 把根节点包围盒对到
  画布原点，不再走上面的联合包围盒逻辑。根节点被自身 `cc.Widget` 推出画布时靠这条兜底出图——例如
  `ActivityCalendar/PanelActivityCalendar.prefab`（根 Widget 四边全对齐，`_left=1784.956`、
  `_top=1844.859`，整块 1600×900 面板被推到 `x∈[1784.956,3384.956]`、`y∈[-1844.859,-944.859]`），
  缺这条分支时画布内一个像素都不落、预览全透明。
  原版界面上未暴露、本版已暴露的还有 `chk_sprites`（「渲染精灵」）；
  仍缺的只有 `chk_auto_zoom_small_widgets`（小控件自动缩放，本版用「加载时自动适配 + 滚轮缩放」替代）。

**关于「Lua 动态Widget」**：勾选后按 `布局 → 注入动态子控件 → 渲染` 的顺序执行（与 CLI
`render --lua` / `dynamic` 一致）。**原独立的「动态控件填充/边框」复选框已并入本开关**
（用户要求）：勾上即同时 `injectLua=true` 与 `dynamicOverlay=true`，取消则两者都关。
底层两个字段仍分开保留——`--lua` / `--no-dynamic-overlay` 两个脚本化开关照旧可用
（没有注入 Lua 时 `dynamicOverlay` 本就是空转），供与 CLI 做逐字节对拍。
渲染结果与 CLI 逐字节一致的前提是**根节点摆放口径相同**：
GUI 现在默认**不勾**「根节点坐标生效」，所以对拍时要显式勾上（或
`--preview-state '{"cocos_canvas":true}'`）——根节点坐标为 (0,0) 的 prefab 两种口径本来就一样，
不勾也对得上（见下方对拍示例）。
未勾选时不做注入，动态控件列表隐藏。

**快捷键**（对应 `gui.py._bind_shortcuts`；焦点所在面板决定 Ctrl+C 的内容）：

| 按键 | 行为 |
|---|---|
| `Ctrl+C` | 结果/动态控件列表有焦点：优先复制选中的**动态控件名**，否则复制选中结果的 **prefab 文件名（去扩展名）**；画布或节点树有焦点：复制**选中节点名**（无节点时退回动态控件名） |
| `↑` / `↓` | 在结果列表中上下移动选择并立即加载渲染（到边界停住，不循环） |
| `Ctrl`+`+` / `Ctrl`+`-` | **整体放大/缩小界面**（字号 + 控件尺寸 + 窗口一起变，步进 ×1.1 / ÷1.1，范围基准的 50%～400%）。主键盘 `=`/`+` 键与小键盘 `+`/`-` 都认；本机键盘的 `+` 在上档，需要 `Ctrl`+`Shift`+`=` |
| `Ctrl`+`0` | 界面缩放**复位**到显示器 DPI 基准（相当于用户倍数回到 ×1.00） |

在输入框内打字时 `Ctrl+C` / `↑` / `↓` 让位给文本输入；**缩放键不受此限制**（字太小想放大时，
往往正是刚点过输入框的时候）。

**显示线框 / 显示节点名（近似叠加）**：勾选即时生效（纯画布叠加，不需要重渲染）。
判定条件照搬 `renderer.py._render_node`：线框描边给 `depth>0` 且屏幕宽高 > 4 的节点画
1px `(60,100,140,200)` 边框；无精灵纹理的节点按 `OVERLAY_COLORS` 给
`cc.Button`/`cc.Toggle`/`cc.ScrollView` 铺底；名称给非文本节点画组件徽标（前 2 个，
排除 `Widget/SpriteExt/PrefabInfo/ClearFlag/Sprite`）与节点名；动态控件标签为
`[Dynamic]/[Cond] + 名称`（`显示节点名` 或 `Lua 动态Widget` 开启时）。

> **明示近似**：原版把这些画进**渲染图内**（Pillow draw32 描边 + `alpha_composite` 铺底 +
> Pillow 字体），本版是用 `ImDrawList` **叠加在画布上**——字体/抗锯齿不同，**不做逐像素等价声称**，
> 且**保存/导出的 PNG 不含这些叠加**（已实测带与不带这两个开关导出，PNG 逐字节一致）。
> 选取逻辑有独立对拍：`tests/gui_overlay_stats_parity.py`。

**GUI 状态持久化**：默认使用 `%LOCALAPPDATA%\PrefabPreview\gui_state.json`，兼容旧版 exe 同级状态文件。
版本 2 保存全部分页顺序、活动页、目录、搜索条件/模式、相似搜索来源、当前文件、显示选项、缩放/平移、节点选择和面板布局。
重启恢复全部分页，活动页先加载，其余页在切换时加载；搜索结果根据当前索引重新生成。
旧单页记录迁移为一个页面；损坏条目跳过，缺失目录/文件保留页面并记日志。
未保存文档与草稿在退出时处理，不写入会话文件。
`--no-state` 整体关闭读写，`--state-file <path>` 可指定文件；显式 `--open`/`--prefab-root` 不恢复多页。

命中顺序与参考实现同口径：优先可绘制组件（sprite → 文本 → 容器），其次越晚绘制越靠上，
再按面积小者优先。

输出目录（均在 exe 同级的 `out/` 下）：

| 内容 | 目录 | 入口 |
|---|---|---|
| 整图 PNG | `out/` | 「导出」菜单 →「导出整图 PNG」 |
| 节点精灵 PNG | `out/node_png/` | 右键菜单「导出png」「导出png（9宫图拉伸后）」 |
| 切图（唯一文件+复用引用+合成图） | `out/slice/<prefab>_png/` | 「导出」菜单 →「导出切图 PNG」 |

切图导出在**后台线程**执行（界面不卡），完成后在发起分页的日志中记录「切图完成: 唯一 N / 复用 M」；
文本后端固定用内核内已编译的 **freetype**（与预览一致，避免 `libSkiaSharp.dll` 依赖）。
节点 id 一律取骨架 `itemIndex`（= prefab `data` 数组下标），与内核 `node-export` / `clipboard` 同口径。

> **线程安全**：后台线程会与渲染线程共享内核的进程内全局缓存
> （`AssetIndex::forPrefab` / `acquireFont` / `loadBmFont` / `loadFontTables`），
> 这四处已加锁（见 `doc/IMPLEMENTATION_PLAN.md` 11.24）；
> 可用 `--stress-threads` 做并发冒烟核对。

命令行选项（开发用）：

| 选项 | 说明 |
|---|---|
| `--prefab-root <dir>` | prefab 根目录（默认 `G:/HD/.../assets/Prefab`） |
| `--index <path>` | 搜索索引（`prefab_search_index.json`）。默认依次探测：环境变量 `PREFAB_SEARCH_INDEX` → exe 同级 → `../../../prefab_preview/`（原版索引位置） |
| `--open <prefab>` | 启动后自动选中并渲染该 prefab |
| `--search <q>` | 启动即执行一次关键词搜索（进程内直连内核，输出 `mode`/`count`/前 3 条，可与 CLI `search` 对拍）。取值支持 `@文件` 从 UTF-8 文件读入（现已无必要，见下注） |
| `--struct-kw <v>` / `--func-kw <v>` | 预置结构/功能关键词（同样支持 `@文件`） |

> **中文参数**：本版启动时用 `GetCommandLineW` + `CommandLineToArgvW` 取参数再转 UTF-8，
> 因此 `--search 背包`、`--struct-kw 左侧`、含中文的 `--open` 路径都能直接传
> （此前 `main(int,char**)` 的 argv 由 CRT 按 ANSI 代码页转换，中文会乱码，`@文件` 是为绕开它）。
| `--find-similar` | 以当前 prefab 为模板执行一次相似度搜索（配合 `--selftest`/`--open` 使用） |
| `--export-slices` | 自检时同步触发一次切图导出并等到完成（验证 `out/slice/` 产物，可与 CLI `export` 对拍） |
| `--export-node <idx>` | 自检时按 `itemIndex` 定位节点并导出节点 PNG（raw） |
| `--copy-node <idx>` | 自检时按 `itemIndex` 定位节点并执行「复制节点到 Cocos 桥接」 |
| `--lua` | 启动即勾选「Lua 动态」（注入动态子控件；`--selftest` 输出会带 `dynamic=<N>`） |
| `--dump-rgba <file>` | 自检时把渲染结果按原始 RGBA 落盘，供与 CLI `render --dump-rgba` 逐字节对拍 |
| `--focus <n>` | （配合 `--shot`）强制快捷键的焦点面板：1=结果列表 2=画布 3=节点树 |
| `--key <k>` | （配合 `--shot`）注入按键：`ctrl+c` / `up` / `down` / `ctrl+plus` / `ctrl+minus` / `ctrl+0`；可用 `;` 串多个（如 `ctrl+plus;ctrl+plus;ctrl+0`）按帧依次「按下→抬起」，故能复现连按与复位（需 `--shot-frames ≥ 2×按键数`）。结束后打印焦点、选中行、**剪贴板内容**与 `uiScale`/`fontScaleMain`/`status` |
| `--hover <x,y>` / `--click <x,y>` / `--rclick <x,y>` | （配合 `--shot`）把鼠标移到该屏幕点／再按左键／再按右键；结束后打印 `doc` 坐标、悬停名、选中名、`pos`（实际生效的鼠标位置）、`treeSelected`（树里选中了该行）与 `treeScroll`（滚动到该行）。**可用 `;` 串多个点**（如 `--click "2077,759;1500,1100"`）：每个点占两帧（按下/抬起）依次排在最后几帧，用来复现「先选中、再点空白」这类多步操作（同 `--key` 的设计，需 `--shot-frames ≥ 2×点数`）。**已知限制**：表格行（结果列表）的脚本化点击/右键在出图里仍不触发（悬停提示可用；画布自绘命中不受影响），菜单请在界面里点 |
| `--hover-batch <x1,y1;x2,y2;...>` | 批量：按当前视图把每个屏幕点换算成文档坐标，用与界面相同的规则算出**默认悬停项**并逐点打印（供 `tests/gui_hover_pick_parity.py` 对拍） |
| `--shift-wheel <n>` | （配合 `--shot`，需与 `--hover`/`--click` 同给，用来指定鼠标停在哪）先按 `Shift` 滚 `n` 帧（= 鼠标所在窗口的横向滚动），再松开 `Shift`，最后两帧才按 `--hover/--click` 的口径操作——用来脚本化复现「横向滚动后点击」（节点树那条 bug 的回归用例）。结束后 `mouse` 那行会多打印 `treeScrollX` / `treeScrollMaxX` |
| `--ctrl-wheel <n>` | （配合 `--shot`，需与 `--hover`/`--click` 同给）按住 `Ctrl` 在鼠标点滚 `n` 帧，验证预览按光标位置缩放；松开后最后两帧按 `--hover/--click` 的口径操作 |
| `--hover-move <x,y>` | 配合 `--hover <x,y>`：倒数第二帧悬停在画面内、最后一帧把鼠标移到该点，用于核对「鼠标离开预览图后悬停态被清空」（报告里会打印 `move=`） |
| `--background` / `--no-sprites` / `--no-text` / `--no-dynamic-overlay` | 预置预览开关（与 CLI `render` 同名选项对应，供逐字节对拍）。注意「显示背景图」本版**默认已开**，故 `--background` 现在与默认同图；要对拍 CLI 的不带 `--background` 口径，用 `--preview-state '{"show_background":false}'`。`--no-dynamic-overlay` 仍用于复现 `--lua --no-dynamic-overlay` 这一（界面已不再单独暴露的）组合 |
| `--wireframe` / `--names` | 预置「显示线框」「显示节点名」叠加；配合 `--selftest` 会打印 `overlay` 统计（outline/names/fills）供对拍 |
| `--ui-scale <f>` | 强制界面缩放（默认按显示器 DPI 自动）；`--ui-scale 1` 可固定出图客户区为 2282×1123、画布区 1634×920（预览 1:1、四周约 2% 余量），便于复现文档中的历史数值 |
| `--state-file <path>` | 改用指定的 GUI 状态文件（默认用户数据目录下 `gui_state.json`）；给了它就各模式都会读状态 |
| `--no-state` | 完全不读/不写 GUI 会话状态 |
| `--preview-state <json>` | 继承预览选项（键名同原版 `_current_preview_state`：`sprites`/`show_background`/`show_text`/`wireframe`/`names`/`lua`/`hide_dynamic_border`/`cocos_canvas`/`scale`）；显式开关参数会覆盖它 |
| `--launch-dyn <idx>` | （配合 `--selftest --lua`）保留旧的跨实例测试入口，新开实例打开第 idx 条动态控件；界面右键已改为新分页 |
| `--spawn-probe <file>` / `--probe-dump <file>` | 测试用：父实例用前者指定「子实例把解析结果写到哪」，子实例收到后者后写文件并直接退出（不开界面） |
| `--print-state` / `--save-state-now` | （配合 `--selftest --state-file`）打印读回的状态 / 立即写一次状态 |
| `--stress-threads` | 并发冒烟：同一进程内后台切图导出与主线程连续渲染并行，结束后打印 `stress ok=1`（用于核对内核全局缓存加锁后无竞争） |
| `--selftest <prefab> [--selftest-out <file>]` | 无界面自检：进程内渲染 + 骨架树，打印结果后退出 |
| `--shot <png> [--shot-frames N]` | 跑 N 帧后把**后备缓冲读回写成 PNG**（不依赖外部截屏），用于出图核对 |
| `--hide <itemIndex>`（可重复） | 预置隐藏节点，便于脚本化验证可见性开关 |
| `--inspect-node <itemIndex>` | 配合 `--shot`，打开指定节点的属性面板 |
| `--edit-script <json>` / `--edit-report <json>` | 配合 `--shot`，按帧执行属性编辑和鼠标/键盘操作，输出文档、选择、未保存状态和控件位置；脚本示例见 `tests/gui_inspector_edit.py` |

属性元数据更新（仅开发时需要，正常运行无需 Node 或 Creator）：

```cmd
npm install --prefix gui_imgui/build/inspector_tools --no-audit --no-fund acorn@8.15.0
node tools/generate_inspector_schema.js <定制引擎目录> [Creator工程目录] --creator-resources <Creator安装目录/resources>
```

生成器使用 Acorn 解析属性声明和中文语言包，直接读取 Creator `app.asar` 中的节点中文说明，输出
`inspector_schema_data.h`；不执行引擎/编辑器脚本。支持 `tooltip` 原文、国际化键、字符串拼接和私有存储字段。
同时提取组件分类、继承、依赖、重复限制及完整序列化默认值，支持 ES module、导入别名、mixins、
默认值工厂和装饰器声明。明确为 `undefined` 或不可序列化的字段不进入模板。
定制声明补充位于 `tools/inspector_component_supplements.json`；菜单继承、分类翻译或默认值无法解析时
生成失败并列出问题，避免漏掉可添加组件或输出不完整模板。补充的私有字段只在实际存储时显示，保留旧文件面板布局。
省略 `--creator-resources` 时仅提取引擎内的说明；无法解析的国际化键给出开发期警告并省略，不在界面显示原始键。
`--output <header>` 可将生成结果写到指定路径，供隔离验证。无法静态解析的属性声明由类型化字段编辑器补充。

自检示例：

```cmd
build\prefab_gui_imgui.exe --selftest "G:/.../Bag/PanelBag.prefab"
:: → selftest ok=1 inproc=1 render=1600x900 children=1

:: 进程内检索自检（与内核 CLI search 对拍）
build\prefab_gui_imgui.exe --selftest "G:/.../Public/PanelLeftBag.prefab" --search bag
:: → search mode=sprite count=2
build\prefab_gui_imgui.exe --selftest "G:/.../Public/PanelLeftBag.prefab" --find-similar
:: → similar count=50 mode=similar

:: 切图 / 节点导出 / 复制桥（与 CLI export / node-export / clipboard 对拍）
build\prefab_gui_imgui.exe --selftest "G:/.../Bag/PanelBag.prefab" --export-slices
:: → 切图完成: 唯一 24 / 复用 33
build\prefab_gui_imgui.exe --selftest "G:/.../Bag/PanelBag.prefab" --export-node 1 --copy-node 1
:: → 节点 PNG 导出 ... （文件数 21，模式 raw）；已复制节点到Cocos桥接 ...

:: Lua 动态：动态控件数 + 渲染逐字节对拍（GUI 用 freetype，故 CLI 也指定同后端）
::   注意 GUI「显示背景图」默认已开，CLI 侧要对齐就加 --background；
::   该 prefab 有无背景图同图，所以这里加不加 --background 的 md5 是一样的
build\prefab_gui_imgui.exe --selftest "G:/.../Achievement/PanelAchievementContent.prefab" --lua --dump-rgba gui.rgba
:: → selftest ok=1 ... dynamic=13
prefab_preview_c++.exe render "G:/.../Achievement/PanelAchievementContent.prefab" --lua --background --text-backend freetype --out cli.png --dump-rgba cli.rgba
:: → 两个 .rgba 的 md5 相同（99c2d794…）

:: 用探针验证「新开一个本工具实例打开动态控件」（子实例写文件后即退出）
build\prefab_gui_imgui.exe --selftest "G:/.../Achievement/PanelAchievementContent.prefab" --lua --launch-dyn 0 --spawn-probe C:/tmp/child_probe.json
:: → launch-dyn ok name=WidgetTraceCellTitle target=G:\...\Public\TraceTip\WidgetTraceCellTitle.prefab
::   子实例写回的 auto_open / prefab_root / disable_state(true) / preview_state(继承 wireframe、names、lua)

:: 快捷键（脚本化：注入按键后打印剪贴板内容）
build\prefab_gui_imgui.exe --shot k.png --shot-frames 2 --search bag --focus 1 --key ctrl+c
:: → shortcut key=ctrl+c focus=1 selResult=0 clipboard=PanelHalfBag
build\prefab_gui_imgui.exe --shot k.png --shot-frames 2 --search bag --key down
:: → shortcut key=down focus=0 selResult=1

:: 界面缩放快捷键（打印 uiScale / fontScaleMain / status；出图尺寸也随之变化）
build\prefab_gui_imgui.exe --shot k.png --shot-frames 4 --ui-scale 1 --key ctrl+plus
:: → shot wrote=1 1628x989 uiScale=1.10 ... shortcut ... uiScale=1.10 fontScaleMain=1.10
::    status=界面缩放 110%（基准 100% × 微调 1.10x）  字号 21px  Ctrl+0 复位
build\prefab_gui_imgui.exe --shot k.png --shot-frames 10 --ui-scale 1 --key "ctrl+plus;ctrl+plus;ctrl+plus;ctrl+0"
:: → 三次放大到 uiScale=1.33，再 Ctrl+0 回到 1.00（出图尺寸也回到 2282x1123）

> 注：出图尺寸就是**窗口客户区**尺寸——D3D11 后备缓冲启动时即按客户区创建（旧口径里「请求尺寸比内容区
> 大一圈空白边」的差异已修掉），所以首帧与改过窗口尺寸之后的出图尺寸一致。
```

## 与原版（gui.py）的差异

- **节点树内嵌**：原版把「界面层级」放在独立窗口、由「显示界面层级」勾选框控制；本版把节点树
  作为主界面**右侧独立一列**的可收起面板（贯通整个窗口高度，左侧的工具栏/列表/画布/日志是一个
  整体块），通过标题栏箭头收起/展开，命中测试/选中始终可用。
- **分隔条**：原版用 `ttk.Panedwindow`；本版用可拖动分隔条调宽度。
- **动态 Widget 的「打开」**：在同一窗口的新工作区分页中打开该动态控件
  （命令行为 `--open <控件> --prefab-root <根> --no-state --preview-state <继承的选项>`）。
- **预览开关的默认值**：见上方表格（「显示背景图」本版默认**开**，故开箱口径 = CLI
  `render --background`；「根节点坐标生效」本版默认关，与原版一致。与 CLI 默认对拍时显式把
  「根节点坐标生效」勾上或用 `--preview-state '{"cocos_canvas":true}'`，并视需要回退背景图）。
  「动态控件填充/边框」已按用户要求并入「Lua 动态Widget」一个开关。
- **线框 / 名称是画布叠加（近似）**：原版把这两者画进渲染图内；本版用 `ImDrawList` 叠在画布上，
  字体/抗锯齿不同、**不做逐像素等价声称**，且**不影响保存/导出**（导出走内核切片管线，
  根本不接收这两个开关）。判定条件照搬 `renderer.py`，选取逻辑有独立对拍
  （`tests/gui_overlay_stats_parity.py`，9 用例 0 失败）。
- 仍未做的开关：`chk_auto_zoom_small_widgets`（小控件自动缩放，本版用加载时自动适配窗口替代）。
  `scale_var` 已由图片缩放滑条与 Ctrl+滚轮提供；`chk_sprites` 本版已暴露为「渲染精灵」；`chk_hide_dynamic_border`
  也已支持，但按用户要求**并入「Lua 动态Widget」一个开关**（勾上=同时注入 Lua 并画填充/边框），
  界面不再单列；脚本化验证仍可用 `--no-dynamic-overlay` 单独关掉它。

## 状态

已实现：选结果 → 进程内渲染 → 节点树/画布双向选择 → 命中测试与重叠候选轮换 →
节点信息行；导出整图 / 打开输出目录（顶部「导出」菜单）与复制名称 / 导出节点 PNG（右键菜单）；
**可见性开关**（节点树行首 `●`/`○`）；
**搜索面板 + 结果列表**（目录浏览 / 关键词 / 精灵名 / 相似度，选中即渲染）；
**切图导出**（「导出」菜单 →「导出切图 PNG」，后台线程）与**节点右键菜单**（复制到 Cocos 桥接 / 复制名 /
导出节点 PNG / 9 宫拉伸导出 / 打开切图目录）；**动态 Widget 列表 + 画布命中高亮**
（Lua 动态注入、宿主联动、动态控件优先于节点命中）；**键盘快捷键**（Ctrl+C / 上下键）；
**预览渲染开关**（显示文字/背景/精灵/动态填充/根节点坐标生效）；**GUI 状态持久化**（`gui_state.json`）。

尚未实现（对照 `gui.py` 的完整交互面）：截图搜图（OCR + 结构 + 文本分，内核 `imsearch` 已具备，
按要求暂不接界面）、文件拖放与系统剪贴板取图、`chk_auto_zoom_small_widgets`（小控件自动缩放，
本版用 Ctrl+滚轮 + 加载时自动适配窗口替代）。
深色配色取自 `gui.py` 的 ttk clam 配置（`#1e1e24` 底 / `#1a1a22` 面板 / `#d4dce8` 字 /
`#2a6496` 强调，见 `main.cpp` 顶部 `palette`）。
