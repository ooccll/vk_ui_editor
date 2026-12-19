# AI 制作功能与界面命令清单

AI 与菜单、快捷键共用现有编辑、搜索、预览、资源和导出实现。下面的清单覆盖当前制作功能与界面操作；模型、连接、技能和对话设置仍由用户管理。

## 调用方式

1. `prefab_get_capabilities({turnId})` 返回分组命令摘要、前置条件与可用状态。指定 `category` 或完整 `command` 获取参数 schema；无文档时仍可发现所有命令，需要文档的命令会注明不可用原因。
2. `prefab_execute_command({turnId,command,parameters,requestId,...})` 执行命令。文档命令携带 `documentId`；文档编辑、保存、复制携带 `expectedRevision`。对象使用工具返回的 `{id,token}`。`workspaceId` 可明确指定同一文档的哪个视图。
3. 相同成功 `requestId` 与原参数重试只返回收据。不同参数必须换 ID。返回值的 `commandRequestId` 表示此次命令；打开文档返回的 `requestId` 保留为异步打开请求 ID，用于 `prefab_wait_document`。
4. 后台操作返回 `jobId`。调用 `prefab_wait_job({turnId,jobId,timeoutMs})`，默认在宿主等待 10 秒，最多 30 秒，0 为立即查询。`loading=true` 表示仍未完成；失败返回真实错误和结果。可取消任务使用 `prefab_cancel_job`；不能中断的工作明确报告，不伪装成已取消。
5. 完成所有编辑、检查、要求的保存和后台任务后，使用 `prefab_finish_task({turnId})`。它不自动保存。原 MCP 工具及 `prefab_finish_editing` 保持兼容；新连续任务避免提前封口。

内置 AI 从空白分页发送时，`prefab_get_context` 返回 `hasDocument=false`、`documentId=null`。此时可按当前工程调用 `prefab_search_resources` 和 `prefab_locate_ui_query`，调用时省略 `documentId`。即使只绑定了一个参考预制，空白页也不会将它推断为编辑目标。新建界面时直接执行 `document.new`，首次创建会复用发起请求的空白分页。等待 `prefab_wait_job` 成功后，用 `result.documentId` 读取新预制的上下文并继续编辑。

跨预制复制示例（ID、token、revision 均取自本轮实际读取结果）：

```json
{
  "turnId": "本轮标识",
  "command": "node.copy_to",
  "documentId": "目标文档标识",
  "expectedRevision": 12,
  "requestId": "copy-branch-1",
  "parameters": {
    "sourceDocumentId": "源文档标识",
    "sourceRevision": 5,
    "nodes": [{"id": 6, "token": 101}],
    "parent": {"id": 8, "token": 202}
  }
}
```

该操作直接复制完整子树、组件和保真数据，沿用现有引用重映射与子树外引用处理规则，父子重复选择按原规则去重，目标一次提交、一步撤销。它不使用或覆盖共享节点剪贴板、系统剪贴板。

## 多条件节点查询与按需事实

`node.query` 查询当前未保存的内存文档。用 `prefab_get_capabilities({turnId,command:"node.query"})` 获取参数 schema，再通过 `prefab_execute_command` 调用：

```json
{
  "turnId": "本轮标识",
  "command": "node.query",
  "documentId": "目标文档标识",
  "requestId": "query-labels-1",
  "parameters": {
    "root": {"id": 6, "token": 101},
    "select": {
      "all": [
        {"field": "componentType", "op": "exact", "value": "cc.Label"},
        {"field": "text", "op": "contains", "value": "领取"}
      ],
      "any": []
    },
    "include": ["layout", "positionControl"],
    "properties": [{"component": "cc.Label", "keys": ["string", "fontSize"]}],
    "offset": 0,
    "limit": 50
  }
}
```

- 外层沿用文档、轮次和请求收据校验；可用 `workspaceId` 指定视图，参考图属于该视图。读命令无需 `expectedRevision`。每次读取最新事实用新的 `requestId`，相同成功请求只重放原收据。
- `root` 是包含自身的子树范围，省略时从文档根查询；支持预制节点和临时参考图，`kind` 分别为 `prefab`、`referenceImage`。动态注入节点不作为本命令的编辑对象。
- `select` 省略或条件全空时匹配范围内全部节点；全部 `all` 成立，且非空 `any` 至少一项成立。可筛选 `name/path/parentName/componentType/text/spriteFrameUuid`，或 `id/kind/activeInHierarchy`，也兼容 `sourceObjectIndex/parentSourceObjectIndex` 整数条件。
- 字符串条件支持 `exact/contains/prefix/suffix/exists`；整数、布尔和属性值只支持 `exact/exists`，`exists` 不带 value。声明属性条件为 `{field:"property",component:"组件类型或cc.Node",key:"序列化键",op:"exact",value:...}`；有效属性条件为 `{field:"effectiveProperty",key:"contentSize.width",op:"exact",value:120}`，键集沿用 CLI 查询（位置、尺寸、锚点、缩放、opacity、activeInHierarchy 和 world 事实），不接受任意表达式。
- `include` 默认空，只返回身份摘要和匹配原因。`layout` 返回最新有效几何，`components` 返回全部组件引用（含自定义组件），`text` 返回 Label/RichText 配置文字，`resource` 返回资源引用和基础解析状态，`positionControl` 返回 X/Y/宽高的配置控制来源，`layoutSources` 按需返回静态布局计算链。文字组不做排版/溢出诊断，资源组不生成图片或颜色统计。
- `properties` 的 `keys` 支持现有属性键或别名，例如 `position/contentSize/_name`、`string/fontSize`；省略 `component` 时读取节点本身，指定类型时读取该节点上所有同类型组件。每项返回所属 `object={id,token}`、真实 `path`、值、类型、只读/数组/枚举/范围等编辑约束。缺少组件或属性逐项返回 `available=false` 和原因；参考图元数据只读。
- 结果 `nodes` 按树的前序顺序排列，身份使用可直接编辑的整数 `id/token`，同名节点不会合并。`offset/limit` 默认 `0/50`，单页最多 200；以 `total/hasMore/nextOffset` 翻页，跨页核对文档 revision；布局查询另返回 `renderedRevision/frameSerial`，状态变化后从头重查。
- `layout.position` 是父级局部坐标（Y 向上），`layout.world` 是画布中心世界坐标（Y 向上），`layout.bounds` 与测距相同，使用画布左上角原点、Y 向下。`coordinateSpace` 明确标记这些口径。没有预览几何的目标返回 `available=false`，不会伪造尺寸。
- 身份、文字和声明属性查询不触发重绘；请求布局或有效属性条件时，才按需生成最新预览。先筛选、分页，再生成所需事实；缓存按文档、参考图、预览帧和资源版本失效。查询不修改内容、选择、悬停或撤销历史。
- `activeInHierarchy` 是静态层级激活状态，不保证可见、未被遮挡或运行时显示。返回的 `evidence` 只允许覆盖本页实际读取的相关属性和最新几何验收；身份、无关属性、旧收据和配置文字不能替代所需验收或截图。新增对象或无法按属性拆分的变更仍需 `prefab_get_properties` 完整读取；部分属性查询后若仍有 properties 待验收项，也可用该入口完整检查对应对象。
- 资源记录的 `assetPath` 是资源文件路径，`propertyPath` 是引用该资源的对象属性指针；参考图资源提供自己的 `assetPath`，避免把属性路径误当作文件路径。

## 尺寸控制与静态布局来源

`positionControl` 在原有 X/Y 摘要上增加 `width/height`，同样提供 `directEditable/controllers`。它描述配置中可能接管局部尺寸的 Widget、Layout、Sprite、Label/RichText 和 ProgressBar，参数含真实属性路径、单位和当前声明值。尺寸项是说明信息，宿主不新增宽高修改拦截；字体类型仅凭声明无法判定时会给出 `applicability=font-kind-dependent`。隐藏、资源缺失或某帧没有写入不等于没有配置控制。

需要解释实际覆盖过程时，使用现有 `node.query`，例如：

```json
{
  "turnId": "本轮标识",
  "documentId": "目标文档标识",
  "command": "node.query",
  "requestId": "explain-layout-1",
  "parameters": {
    "select": {"all": [{"field":"id","op":"exact","value":6}]},
    "include": ["layoutSources", "layout", "positionControl"]
  }
}
```

- `layoutSources` 是按需采集的静态布局报告，固定 `scope=staticLayout`，带 `documentId/revision/frameSerial/resourceGeneration`。只有显式请求该组时才采集；当前帧没有有效轨迹则刷新一次，重复读取同一帧复用结果。普通查询和日常预览不额外记录轨迹。
- `declared` 是最终有效布局轮次开始前的声明/默认值，`present` 区分序列化字段是否存在；`effective` 是静态布局完成、动画应用之前的结果。X/Y 是父级局部坐标（Y 向上），宽高是局部 contentSize。
- `writes` 按实际写入顺序记录 `sequence/axis/stage/componentType/field/before/after/changed`，覆盖图片自动尺寸、文字/BMFont 度量、Widget、Layout、ProgressBar 和 Widget 边距回写。预定位试算和动态注入子树不混入此链。
- 可定位的写入提供来源组件的 `id/token`、`sourceIndex` 和 `triggerPath`。共享的 `sources[sourceIndex]` 提供来源节点、`triggerProperties` 属性 schema 及当前内存文档中的 `declaredParameters`，避免每轮写入重复发送相同参数。写入事件的前后值及 `effective.calculatedWidgetMargins` 来自计算副本，不代表文档已修改。
- `finalSource` 取每轴最后一次真实写入，`changed=false` 也可成为最终来源；无写入且有效值等于初值时标为 `declared/default`，轨迹无法解释的差异标为 `unknown`。配置控制与最后写入者含义不同，例如 CLAMP 文字度量可能原值写回，但宽高仍可由声明设置。
- `previewEffective` 是同一帧动画等后置处理后的预览值；`postLayoutInfluences` 中的动画标记为 `tracked=false`，`previewMatchesStatic` 表示六个局部几何量是否一致。动画、Lua 和未建模组件的运行时影响不伪称已追踪，不能把静态来源解释为它们的最终控制者。
- `transform/ancestorTransforms` 说明缩放、旋转和世界包围盒，世界边界使用画布左上角原点、Y 向下；局部宽高与世界包围盒尺寸不能直接等同。参考图返回 `origin=referenceMetadata`，注明不参与 Prefab Layout，尺寸来源为参考图属性，修改仍使用 `reference.update`。
- 来源报告不替代属性/截图验收；同时请求 `layout` 才沿用已有最新几何证据。跨帧、修改、资源更新、视图变化后使用新 `requestId` 读取最新报告，旧请求重放保留原有收据语义。

## 显式节点测距

先用 `prefab_get_capabilities({turnId,command:"measure.get"})` 获取参数定义，再调用：

```json
{
  "turnId": "本轮标识",
  "command": "measure.get",
  "documentId": "目标文档标识",
  "requestId": "measure-pair-1",
  "parameters": {
    "a": {"id": 6, "token": 101},
    "b": {"id": 8, "token": 202}
  }
}
```

- `a`、`b` 必须同时提供或同时省略；引用取自本轮实际节点树读取结果，支持同一文档中的预制节点和临时参考图。可在外层用 `workspaceId` 指定视图，参考图须存在于该视图。
- 显式测量先确保预览与最新修改一致，从完整骨架读取边界，不依赖选择、悬停或“显示间距”开关；有有效几何的隐藏／被裁剪节点也可测量。它不修改选择、悬停、文档内容或 revision。
- 返回 `measurement.source="explicit"`，兼容字段 `selected` 对应 `a`、`hovered` 对应 `b`；`selectedControl`／`hoveredControl` 是控件边界，`selectedVisual`／`hoveredVisual` 是节点自身图片、文字的非透明像素边界，视觉边界不可用时回退控件边界。
- `control`、`visual` 均为 `{a:[x,y],b:[x,y],px:距离}` 线段数组，坐标以画布左上角为原点、单位为像素，沿用界面的分离、包含和重叠测距规则。`enabled` 只表示界面绘制开关，关闭时仍返回数据。
- 同一节点返回 `invalid_arguments`；过期 token 或非节点引用沿用 `stale_object`／`invalid_reference`；无有效几何或最新预览渲染失败返回 `measurement_unavailable`。
- `parameters={}` 保持原有选中／悬停测距，无有效配对返回 `measurement.active=false`。读命令无需 `expectedRevision`。修改后重新测量必须使用新的 `requestId`，相同成功请求会重放原收据。

## 语义边界与批量测距

`node.query` 新增 `include=["bounds","textMetrics"]`；`measure.get` 新增每端独立的
`aBounds/bBounds` 和最多 100 组的 `pairs` 批量调用。详细口径、字段及示例见
[AI_BOUNDARIES.md](AI_BOUNDARIES.md)。原有无参数、双节点、线段和视觉回退行为保持兼容。

## 区域与几何关系查询

`node.query.spatial` 支持矩形/节点参照、子树内的包含/相交/越界查询、距离和对齐阈值、距离排序，
并可使用实际像素形状识别透明空洞。详情和完整性/预算约定见 [AI_SPATIAL_QUERIES.md](AI_SPATIAL_QUERIES.md)。

## 功能覆盖清单

每组列出用户可调用的命令及对应行为。底层属性和资源类型继续以现有组件 schema、资源目录及实际环境为准。

- **节点编辑与树操作**：`node.copy_to`、`node.copy`、`node.cut`、`node.duplicate`、`node.delete`、`node.create`、`node.move`、`node.step`、`node.paste`、`node.clipboard`、`node.select`、`node.visibility`、`node.tree`、`node.query`。覆盖多选、完整复制、剪切、副本、上下移与跨父级移动、最近一批及指定历史粘贴、清空历史、选择定位、预览显隐、名称搜索及全部/指定节点展开收起，以及内存节点组合筛选、子树分页、按需批量读取事实和指定属性。
- **组件与属性**：`component.copy`、`component.paste`、`component.clipboard`、`component.remove`、`property.apply`。覆盖组件复制/粘贴、同类型覆盖、复制条目删除和清空、依赖删除预检、实际删除；`property.apply` 复用 `prefab_apply_operations` 的完整操作 schema，覆盖属性、数组、资源/对象引用、添加和删除组件。粘贴批次任一条目无效时不提交其它条目。
- **预制文件**：`document.new`、`document.open`、`document.save`、`document.save_node`、`document.undo`、`document.redo`。覆盖空预制新建、后台打开、普通保存、首次选择保存路径、节点另存预制、撤销和重做。打开文档沿用真实路径发现与加载流程，保存仍执行草稿和文件类型等原有校验。
- **分页与目录**：`workspace.list`、`workspace.new`、`workspace.activate`、`workspace.close`、`workspace.reorder`、`workspace.directory`。覆盖分页/最近修改读取、空白分页、新建/切换/关闭/排序、切换根目录。关闭最后一份含未保存内容的文档必须明确 `unsaved=save|discard|cancel`，不会默默丢弃。
- **搜索和索引**：`search.query`、`search.similar`、`search.results`、`search.dynamic_open`、`search.rebuild`。覆盖文件名/文字/图片资源搜索、结构/功能筛选、相似搜索、结果和动态 Widget 读取/打开、后台重建索引。AI 查询不会自动用第一条结果替换任务文档。
- **画布、布局与辅助工具**：`view.get`、`view.set`、`guides.set`、`measure.get`。覆盖预览大小、缩放/平移/适配、标尺/间距/移动工具、线框/名称、Lua 动态、文字/背景/图片、根坐标/居中方式、面板显示/停靠/尺寸、列表目录视图/展开、界面缩放、属性语言、列表/树/属性滚动、当前文件定位、辅助线与测距。原本持久化的偏好继续持久化，临时画布尺寸不新增持久化。
- **临时参考图**：`reference.create`、`reference.update`、`reference.move`、`reference.remove`。覆盖文件导入、位置/尺寸/不透明度（0～1）/显隐调整、上下移、重挂父级和删除；仍不写进 prefab，也不参与布局。
- **动画与特效**：`animation.list`、`animation.control`、`sfx.control`。覆盖动画列表/状态读取、播放/停止/时间定位，以及特效播放/停止/定位/重试。需要工具原有的动画资源或客户端特效环境。
- **日志与程序界面**：`log.read`、`log.copy`、`clipboard.write`、`application.info`、`application.reveal`、`application.close`。覆盖日志读取/复制、名称/路径等文字复制、版本/环境/路径范围读取、资源管理器定位和关闭工具。退出在任务结果送达后执行，仍保留未保存内容处理。
- **资源查询、预览与九宫格**：`asset.search`、`asset.preview`、`asset.nine_slice`。覆盖资源 UUID/路径/类型搜索、SpriteFrame 原图、字体文字试样/字号/背景、九宫格边距读取和应用。九宫格复用现有元数据写入与冲突校验；AI 使用独立编辑实例，避免覆盖用户选择器的草稿。
- **导出与生成**：`export.screenshot`、`export.node`、`export.slices`、`export.ccreator`。覆盖界面 PNG、节点原图/九宫格拉伸图、全预制切图、保存并生成 Ccreator。截图与界面导出共用实现并排除临时参考图；长任务读取发送时的快照。
- **图集与 KTX**：`atlas.list`、`atlas.configuration`、`atlas.inspect`、`atlas.configure`、`atlas.create`、`atlas.import`、`atlas.rename`、`atlas.delete`、`atlas.pack`、`atlas.ktx`、`atlas.refresh`。覆盖浏览、工具/输出目录查询、输入与目标预检、图集/KTX 面板打开关闭和显示设置、新建图集、导入 PNG/目录、改名、移入回收站、后台打包、PNG 转 KTX、刷新全部 Atlas。`atlas.refresh` 同步 Creator META、成对发布游戏 JSON 与 META，再调用原程序生成游戏映射表，无需运行 Cocos。图集部分失败仍生成映射表，整体 `ok=false`；`completed/failed/remaining` 只统计图集，`index_status` 单独返回 `succeeded/failed/skipped`，仅生成成功时返回 `index` 路径。映射失败或取消会恢复旧映射表，已完成的图集保留。执行复用原工具链、命名规则、输出校验与回滚；AI 与界面写任务互斥。

## 文件与任务边界

- 默认输入/输出范围为当前项目、项目已配置资源入口、工具既有输出目录。用户在本轮明确指定的额外路径才加入范围；模型自己传参数不能授权新路径。路径按 Windows 实际解析结果校验，避免 `..` 和目录联接绕过。
- 普通编辑不落盘。要求保存、生成或另存时才调用保存；覆盖/删除对象不明确时通过现有 AI 提问界面补充。已经明确要求的操作不重复确认；取消提问不授予路径或执行权限。
- 编辑命令校验轮次、文档身份、revision 和 token。当前任务的受校验调用可保存/撤销，人工界面的任务锁保持生效。切页、关闭、另存路径变化不会把旧引用自动改指向别的文档。
- 任务结束前检查后台结果；CLI 提前结束时，宿主仍等待已经启动的后台任务并显示实际结果。停止只取消可取消任务，已提交的内存修改和文件产物保留并如实返回。关闭分页后移除对应的文档绑定，避免继续编辑已关闭对象。原始 PNG 可通过 `asset.preview(path=...)` 直接预览，不要求先有 UUID；`atlas.list` 支持 offset/limit 并返回 total/hasMore，完整浏览不会静默截断。

## 验收入口

- `tests/ai_editor_commands_test.cpp`：跨预制引用/未知字段/组件保真、父子去重、原子失败、一步撤销/重做、版本/token/轮次过期、审批、重放、异步请求身份、资源加载收据、空白任务与关闭文档。
- `python tests/gui_ai_commands.py` 覆盖生产 GUI 分发下的复制、编辑、保存、导出、空白分页查询、原页新建和连续编辑等流程。编译本地协议测试程序后，追加 `--session-fixture tests/out/ai_session_test.exe` 可通过真实发送按钮离线验证三个 CLI 通道的空白页会话启动。
- `python tests/ai_capability_coverage.py`：核对本清单与实际 GUI 返回的能力列表一致，新增功能不会只接入代码而漏记清单，或只写清单却没有命令。
- `python tests/gui_ai_commands_live.py --provider kscc|codex|grok`：使用本机 CLI 登录和默认模型进行真实发现及跨预制复制，核对一步撤销/重做和源文件未保存。
- 现有 `gui_ai_panel.py`、`gui_ai_performance.py`、`gui_workspace_tabs.py`、`gui_node_clipboard.py`、`gui_component_clipboard.py`、`gui_nine_slice.py`、`gui_ccreator_export.py`、`gui_atlas_tools.py` 继续验证原界面和底层流程。
