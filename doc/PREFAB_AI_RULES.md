# Prefab 制作与修改规则

以下规则是项目 Prefab 的约束。编辑前先阅读；“必须”是硬性约束，“建议”用于选择结构和布局方案。

## 按需使用项目大脑 UI 查询

- 新建界面或组件、参考已有布局或控件状态、找图换图、采用客户端常用风格、反查引用，或追查显隐、交互、动态加载和 Lua 绑定时，主动查询，无需用户点名。制作中途发现需要原例，也要在选图、复制或相关修改前查。只查当前预制静态属性或明确调整文字、坐标、尺寸时跳过。
- 调用 `prefab_locate_ui_query`，带本轮 turnId 和目标 documentId。空白工作区新建前只传 turnId。按产品分别定位。available=true 时，即使技能未列出，也用原生工具读取 skillPath 的最新 SKILL.md，在 workingDirectory 按其说明检查环境和缓存、执行只读查询。只查所需内容，不启动服务。VK 预制指定移动端 MUI（`-p MUI`）。DX 要先确认技能覆盖 DX 预制，不能用同名 PC 布局代替。
- 按用途、文案、控件或完整图素键查原例，保留平台、预制相对路径、节点完整层级和状态。判断“常用”要比较多个同用途界面和实际引用。导出路径、快照编号和图素键只用于定位。
- 从空白分页执行新建时，查原例后用 document.new 和 prefab_wait_job 取得新文档的 documentId，再核对资源。已打开的原例用 prefab_list_documents 定位，未打开的先用 prefab_search_resources(type=cc.Prefab) 搜索，只把返回的 items[].path 原样交给 prefab_open_document，再用 prefab_wait_document 等待。
- 用 node.query 和属性工具核对本机层级、组件、尺寸模式、九宫格和状态目标，用 prefab_search_resources(type=cc.SpriteFrame) 核实图集帧与 UUID。交互向上核对实际控件，结合 boundScripts 和 prefab_search_bound_script 区分静态声明、脚本条件和实测结果。以目标工程和最新内存文档为准。跨预制复制用 node.copy_to，所有预制编辑仍走编辑器 MCP，查询不代替修改后验收。
- 入口缺失、平台未覆盖、查询失败或未命中、快照与本机不符时，简述缺口，继续用本地预制、资源和绑定脚本核实。共享盘不可达时按技能规则使用有效缓存，不反复重试。未命中不能证明无引用。简述采用的原例和未确认项，不猜写路径、UUID 或绑定。

## 1. Panel、Widget 与命名

### Panel

- 根节点名称必须等于 prefab 文件名，并使用 `Panel` 前缀；弹窗使用 `Pop`，大内容单页可用 `Page`，侧面板可用 `Side`。
- 全屏、贴边或弹窗根节点按场景加 `SafeArea`；Panel 默认保留 `LuaBind`。
- 总控动画壳使用 `AniAll`，动画分块使用 `WidgetAni*`，可交互内容挂在 `WidgetAnchor*` 下，不要直接挂到 `WidgetAni*` 根节点。例如左栏分页、列表、标题行应放在 `WidgetAnchorLeft` 下，不要与 `WidgetBgShadow`、`BtnMask` 并列直接挂到 `WidgetAniLeft` 根下；策划明确要求特殊层级时按需求处理。
- 弹窗通常保留 `WidgetAniMiddle`，侧面板通常保留 `WidgetAniLeft` 或 `WidgetAniRight`。
- 弹窗内容使用 `WidgetAnchorContent`，按规范尺寸设置后居中挂靠到根节点。
- 常见动画名：`Ani_FullScreen_Show/Hide`、`AniPopUpShow/Hide`、`AniLeftShow/Hide`、`AniRightShow/Hide`。

### Widget

- 子模块、列表项、动态加载预制使用 `Widget` 前缀；列表项建议使用 `Cell` 后缀。
- 简单 Widget 不必添加 `AniAll`；复杂 Widget 可按 Panel 结构组织。
- 可切换状态默认保留 `WidgetNormal`、`WidgetLight`、`WidgetUp` 等真实状态容器；动态加载内容常放在 `WidgetContentShell` 内。
- 节点名使用“前缀 + 功能 + 后缀”，无空格，注意大小写。图素命名不能使用中文、空格或中划线，单词用下划线分隔。
- 常见名称包括 `ImgBg`、`ImgIcon`、`ImgLine`、`LabelTitle`、`LabelName`、`LabelCount`、`BtnClose`。富文本新节点使用 `RichText` 前缀加职责名；已有 `Label*` 富文本不要为改名而破坏绑定。

## 2. 控件结构

- **Button**：按钮自身带 `Button`，Target 指向按钮自身；常用 Scale Transition、ZoomScale `0.9`（大按钮可用 `0.96`），锚点 `[0.5, 0.5]`。常见子节点为 `LuaVariable`、`ImgBg`、`LabelContent`；图标按钮可用 `LayoutContent > ImgIcon + LabelContent`。
- **Toggle**：必须使用 `Toggle` 和正确对应选中态的 `ToggleObject`，不能用 Button 或点击事件代替。分组有两种合法方案：静态方案在 Toggle 上使用 `cc.ToggleGroupIndex`，`groupIndex` 大于 0 且同一逻辑组使用同一编号；运行时方案由 Lua/C++ 持有 `cc.ToggleGroup`，通过 `ToggleGroupAddToggle` 或等价 API 动态注册 Toggle。运行时方案下 `groupIndex=0` 或 `toggleGroup=null` 可以是正确状态，不要仅凭这两个字段判错。Transition 常用 Scale，锚点通常为 `[0.5, 0.5]`，状态放入 `WidgetNormal`、`WidgetLight` 或 `WidgetUp`。
- **ScrollView**：结构为 `ScrollView > view > content > Layout`；Layout 挂在 content，动态渐入列表可配 `LayoutExt.fadeIn=true`。`Horizontal` 与 `Vertical` 二选一，滚动条预留宽度约 `20px`；优先复制项目已有 ScrollView 再修改。需要同时与标题对齐并显示滚动条时，可让整个 ScrollView 向外 `-20px` 挂靠，再将内部 Layout 向左挂 `20px`。
- **EditBox**：背景节点 `BACKGROUND_SPRITE`、文字节点 `TEXT_LABEL`、占位节点 `PLACEHOLDER_LABEL` 是内部约定，不改名、不塞入其他节点。背景图常比输入框宽、高各大 `4px`，可通过四边向外 `-2px` 挂靠实现。文字样式通常为 `#D7F6FF`、26 号；数字输入使用 `Numeric`，需要时勾选 `EditBoxExt.ShowGameNumKeyboard`。
- **ProgressBar**：`Total Length` 不会随 Widget 挂靠自动调整，需手动设置；需要自适应长度时应确认程序支持，不能仅修改挂靠就认为长度会同步。
- **MiniScene**：通常对父级四边 `0px` 挂靠，以铺满对应模型预览容器。
- **列表项**：高频稳定结构是 `ListCellXXX > WidgetNormal + WidgetLight`；即使当前只有一个状态也建议预留。

## 3. 修改红线

- 禁止删除工程挂点：`LuaVariable`、`ToggleObject`、`SafeArea`、`WidgetAnchor*`、`AniAll/WidgetAni*`、EditBox 内部约定节点、`cc.BindPersistent`、`cc.PersistentUUID`。
- 不要随意改动已被 `LuaBind` 使用的节点名或层级，不要为了少一层而删壳，也不要因为图片相同而合并节点。
- 不要把 Toggle、ScrollView、EditBox 改成项目中没有出现过的结构。
- 不确定的 `LuaBind.scriptPath`、`LuaVisible.ID`、红点 `idList`、图集帧名、`ClearFlag` 等字段必须保留正确挂点并标记待补，禁止伪造。
- 发现 Toggle 分组字段未生效时，先检查 `LuaBind`、绑定脚本和 `cc.ToggleGroup` 的运行时注册证据。无法读取脚本时只能报告“待代码确认”，不得直接建议填充 `groupIndex`、删除 `cc.ToggleGroup` 或合并分组节点。多个 `cc.ToggleGroup` 组件本身不是错误，只有确认同一 Toggle 被多个有效分组同时管理时才报告冲突。

## 4. 布局、挂靠与锚点

- `cc.Widget` 的 Target 留空时使用直接父节点。VK 可选祖先节点，DX 可选同一预制中的其他节点。`Top / Bottom / Left / Right` 可使用绝对值或百分比，`Horizontal Center / Vertical Center` 可设置偏移。能使用挂靠时优先使用挂靠，便于目标调整后内容跟随适配。
- 设计画布为 `1600 × 900`。本文中的常见尺寸和边距仅在无明确需求时作为参考，明确需求与既有业务布局优先，不要机械套用数值。
- 全屏界面常用参考值：顶部 `96px`，有左导航时左侧 `20px`，右侧内容壳 `Left 290px + Right 20px`，无底部导航底部 `30px`，有底部导航底部 `118px`。
- 弹窗内容区通常 `Top 80px / Bottom 20px`，带按钮时底部约 `100px`；左右常用 `30px`，小弹窗特殊情况可用左右 `80px`。
- 侧面板宽度约 `490`（带导航约 `590`）；右侧板 `WidgetAnchorRight` 贴右边，左侧板对应贴左边。Widget 层级的侧面板容器通常对父级四边 `0px` 挂靠以铺满；四边铺满仅适用于相应容器，不要套用到固定尺寸头像、图标等节点。
- `alignFlags`：`TOP=1`、`MID=2`、`BOT=4`、`LEFT=8`、`CENTER=16`、`RIGHT=32`。固定尺寸头像或图标通常用 `LEFT|MID = 10`；`33` 是 `TOP|RIGHT`，不是左侧垂直居中。
- 水平 Layout 的子节点 Y 锚点为 `0`；垂直 Layout 的子节点 X 锚点为 `0`；Grid Layout 子节点锚点为 `[0, 0]`；内容从中间扩散时 Layout 的 X 锚点为 `0.5`；居右排版时 X 锚点为 `1`。
- 多行、多段文案或图文信息块应增加 `LayoutText` 等容器，容器内部用竖直 Layout 配左/顶对齐、spacing/padding，容器整体再通过 Widget 相对行背景定位。不要让多个 Label 各自对同一父节点使用相同的“左对齐 + 垂直居中”Widget 挂靠，否则容易重叠。
- 表格类全屏界面中，同一行不同信息块需要不同对齐方式时，建议为每个信息块分别套壳，在各自壳内独立对齐和挂靠。
- 固定商品格子不建议直接用 Layout-Grid 做一行 N 格；可用外层 `WidgetxxxCellGroup` 左右挂 0，内部 Cell 采用百分比挂靠。

## 5. Lua、文本与其他组件

- `LuaVariable` 默认优先使用 Node 类型（`type: 0`），只有脚本明确依赖时才使用精确类型：Node 0、Sprite 1、Label 2、Button 3、Toggle 4、EditBox 5、Slider 6、PageView 7、ScrollView 8、ProgressBar 9、Widget 10、VideoPlayer 11、WebView 12、Layout 13、RichText 14。
- 按钮组、Toggle 组和同类标签组优先使用 `LuaVariableTable`，例如 `tbPublicBtn`、`tbToggleList`、`tbLabelList`。
- `cc.LuaVisible.ID` 必须与可见性规则绑定；`cc.LuaRedpoint.idList` 用于红点挂接；`cc.ClearFlag` 会在导出时清空文字或图片，货币、数值和玩家利益相关显示建议优先挂，空图或空字不一定是错误。
- 全屏 Panel、顶部/底部栏和贴边 UI 使用 `cc.SafeArea`；纯中心弹窗或局部 Widget 不机械添加。
- `cc.SFX` 使用 `pssPath + loop`；特效大小受 Scale 影响，不受 Size 控制；特效节点使用 `Eff` 前缀。
- 常用字体为 `HYJinKaiJ`。单行 LineHeight 可等于字号，多行通常为“字号 + 10”；`ResizeHeight` 使用“字号 + 10”。标题和一级按钮可加阴影，原则上少用描边。
- Label Overflow：排入 Layout 时用 `None`，需要截断用 `Clamp`，`Shrink` 少用，大段文本常用 `ResizeHeight`。

### RichText

- 多颜色、多样式、图文混排、超链接或端游 String 表内容使用 RichText；普通单一样式文字使用 Label。
- 字体使用 `HYJinKaiJ`，`MaxWidth` 通常等于节点宽度，`LineHeight` 使用“字号 + 10”。富文本颜色不受 Node 颜色控制，必须修改文本标签中的 `<font color=...>`。
- 内容通常由程序或策划表驱动，占位文本可挂 `cc.ClearFlag`。修改既有节点时保持原节点名。

## 6. 资源引用

- 图集优先级：`UIAtlas2/Public` → 同功能模块已有图集 → 特殊单图。异形遮罩、头像底图和局部特大图才使用特殊单图。
- 九宫格必须选择带 `centerRect` 的可拉伸资源。
- 不要新增老 `UIAtlas_` 风格路径；导出器会按旧资源处理并清空引用。

## 7. 位置修改前检查与修改后验收（强制）

- 无论用户询问“怎么移动”还是要求实际修改位置，都必须先查看工具返回的 `positionControl`，确认自身 Widget 和直接父级 Layout 对 X/Y 各轴的控制来源。不能只读 Label 文本属性就建议改 X/Y；祖先容器整体移动不等于接管子节点局部坐标。
- 自由轴可以修改 Position；Widget 控制轴修改对应边距或居中偏移，保留原对齐方式及 px/百分比单位；水平 Layout 排列 X、垂直 Layout 排列 Y、Grid 排列两轴，应修改 spacing/padding/顺序等布局参数。隐藏不等于解除布局约束，禁用组件和 Layout NONE 则不排列位置。
- 单控件独立偏移优先使用已有布局项容器。可以检查绑定后自动增加容器：外层保持 Layout 占位尺寸、锚点与缩放效果，内部保留原节点名称、组件和对象引用再偏移。无法安全保持脚本路径或动画依赖时，说明具体影响并询问用户。禁止为绕过坐标校验擅自关闭或删除 Layout/Widget。
- 所有实际编辑都必须验收。每次修改后读取 `verification` 的待检查项：读回相关对象属性；结构变化读取覆盖变更关系的节点树；位置、尺寸、Widget/Layout 变化检查最新布局几何，组级调整同时检查受影响子节点；文字、图片、颜色等外观变化查看覆盖目标区域的渲染截图。不能把写入成功当成效果正确。
- 位置与尺寸以布局重算后的局部坐标、尺寸、世界边界为依据，截图裁剪框不是节点 Position。证据必须来自最后一次修改后的当前 revision；失败工具、旧结果和无关节点不能替代验收。修改后发现不符，应继续修正并重新检查。
- 完成相关读取后，必须对照用户需求判断结果，再调用 `prefab_finish_editing` 或 `prefab_finish_task`。`finishEditing=true` 不会跳过待验收项；`verification_required` 表示检查尚不完整，应按返回清单继续读取。工具只保证证据新鲜及覆盖目标，不会替模型自动判断业务正确。
- 隐藏模板或非渲染对象只验证配置/结构，并明确视觉验证范围；渲染失败不能当成验收通过。动画及 Lua 等运行时影响需搜索绑定脚本等证据，无法确定的部分标为待运行时确认。用户停止、CLI 异常或模型自行结束而未取得完整证据时，保留修改但不得声称验收完成。

## 8. 参考图对齐的局部复核

参考图对齐任务必须在本轮首次修改前通过 reference.review.register 登记参考图、完整 scope 和视觉分组；普通坐标编辑不登记。不能只登记准备修改的节点而遗漏已经对齐的内容。通过 prefab_get_capabilities(category=reference) 查看参数。
最后一次修改后，每组调用 reference.review.capture 取得同文档坐标、同尺度的干净界面图与参考图；每个可见 Label/RichText 必须使用 targets=[{id,token}]、zoom=4 取得紧凑细节图，整组大图不能代替文字复核，超限使用 rect 拆分，坐标仍为原文档像素。逐项检查位置、边缘、中心、间距，再以 evidenceIds 调用 reference.review.submit，填写 matched/deviation/unknown、deviation={x,y,spacing} 和 basis。未知数值用 null，不能假造零。目标零位置偏差，已知偏差继续修正并重新复核全部组；字体抗锯齿差异单独说明。连续三次无进展或无法确认时向用户说明阻碍，保留未完成状态。
普通 evidenceCollected、全图截图或取得局部图本身都不能代替逐项判断。完成入口只核验登记范围、最新截图和 AI 判断齐备，不证明自动像素一致；停止或异常仍保留修改并标记参考图复核未完成。

## 9. 批量查询的范围、精简与分页

先定位再读取：首次 node.query 默认只查身份，确需文案/组件时再选择 text/components；找到目标后通过 root 或 select.id 限定范围，显式使用 detail=compact，按任务选择 include/properties。不要一开始读取全树 layout+positionControl，也不要先取大结果再用脚本裁剪。修改后只读取受影响属性、布局及联动子节点；完整世界矩阵、控制链排查再使用 full 或 layoutSources。

full 是兼容默认；compact 不改变数值精度、控制单位和编辑约束。普通批量查询省略 maxResponseBytes，使用默认分页；禁止仅为多装节点或避免翻页而提高预算。只有 single_node 超限且已缩小到单节点必要字段时才提高预算。逐页消费，不把多页或多个大型工具返回合并打印。maxResponseBytes 默认16384、范围4096～65536，包含最终 MCP 文本封装；limit 仍是节点数上限。按 total/hasMore/nextOffset 翻页，不用节点数量猜测已读完。返回 revision/frameSerial 改变时从 offset=0 重新查询，使用新 requestId。单节点或固定元数据超限返回 query_response_too_large；缩小字段/范围或明确提高预算，不跳过超限节点。

compact 的 evidence/verification 只返回覆盖数量和待检查摘要，详情调用 prefab_get_context；只把实际返回的节点和字段计入普通验收。精简和分页不替代参考图局部复核；整体对齐任务不能为了节省输出遗漏需求范围内的内容。

参考图登记一旦尝试，失败也保留 pendingRegistration，成功前禁止修改。必须检查 ok=true 和 reviewId，不能在失败后接着编辑。错误 details.groups 给出分组、节点及不可复核原因；修正分组后重试。成功结果的 layoutNodes 列出该组可见内容至祖先的完整布局链，移动/缩放/尺寸/Widget/Layout/文字修改前用 node.query include=[layout] 读齐最新事实。分页只认可实际返回节点；可按 nextOffset 续页或分别查询缺失节点。reference_layout_required 表示本批未执行，按 missing 补读后重试；不得把父节点居中当成子标题已经居中。修改或预览变化后再次调整要重读。
