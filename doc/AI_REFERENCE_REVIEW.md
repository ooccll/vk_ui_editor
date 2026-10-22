# 参考图局部复核

这是一套证据和判断流程，不是自动图像配准或像素一致判定。普通编辑不启用；AI 根据本轮用户需求，在首次修改前登记。通过 `prefab_execute_command` 调用，外层提供当前 `turnId`、`documentId` 和唯一 `requestId`。

## 登记

`reference.review.register` 参数：

```json
{"reference":{"id":-2,"token":4503599627370498},"scope":{"id":4,"token":5},"groups":[{"key":"title","nodes":[{"id":25,"token":26}],"checks":["position","center"]},{"key":"body","nodes":[{"id":54,"token":55}],"checks":["position","spacing"]},{"key":"buttons","nodes":[{"id":73,"token":74}],"checks":["position","spacing"]},{"key":"frame","nodes":[{"id":5,"token":6}],"checks":["edges"]}]}
```

示例 ID 仅说明结构，必须使用实际观察到的引用。scope 是用户要求对齐的完整子树。每组 nodes 展开到可见的自身 Sprite/Label/RichText 等视觉节点；全部可见目标必须至少被一组覆盖。未覆盖时返回 missing，不允许仅登记准备修改的节点。checks 支持 position、edges、center、spacing，间距必须包含两端。画布外/无渲染区域列入 excluded，不能据此声称运行时也已对齐。返回 reviewId 和各组 members、initialRect；不能覆盖或删除已登记要求。

## 对照图

`reference.review.capture` 参数为 `reviewId`、`group`，可选 `targets=[{id,token}]`（组内视觉节点）、`rect={left,top,width,height}`、整数 `zoom=1..4`。默认矩形包含登记时及当前的区域边界，并加 16px 上下文。大区域需要显式拆分，最终 submit 引用全部分块证据。

返回 content 中两张标准 MCP PNG：干净界面、参考图。两图使用同一文档左上角坐标、同一范围和尺度；zoom 为最近邻显示放大，不改变 rect 单位。单边最多 2048px，每图最多 4MiB，超限不缩小。参考图忽略编辑辅助透明度和显隐，保留实际变换及源 alpha；界面图不绘制参考图。离屏目标独立于编辑器可见窗口。

文字还必须取得每个 Label/RichText 的紧凑 4 倍局部图：使用 targets 指定该节点并设置 zoom=4，大区域分块。每张细节图的宽高不能超过目标范围加 64px；整组大图不替代文字细节复核。submit 返回 missingTextDetails 时，补拍指定节点并引用整组及细节的全部 evidenceIds。

返回 evidenceId、revision、renderedRevision、frameSerial、rect、zoom、targets、referenceMapping。不要从截图边缘猜测节点 Position，也不能把图中透明空白当成通过证据。图片/文字图层关闭、资源缺失或渲染失败时必须处理阻碍。

## 判断与结束

`reference.review.submit`：

```json
{"reviewId":"review-1","group":"title","evidenceIds":["reference-evidence-1"],"assessments":[{"check":"position","verdict":"matched","deviation":{"x":0,"y":0,"spacing":null},"basis":"同尺度局部图中文字位置重合；仅边缘抗锯齿有差异"},{"check":"center","verdict":"matched","deviation":{"x":0,"y":0,"spacing":null},"basis":"标题水平中心与参考一致"}]}
```

每个登记检查项都要填写，verdict 为 matched/deviation/unknown。不能将已知非零偏差判为 matched；未知数值用 null 并说明视觉判断依据，不能编造零。目标零位置偏差，字体抗锯齿不同不等于整体位移。发现偏差后修正，再拍图复核；连续三次相同未解决结果返回 needsUserInput，AI 应说明阻碍并询问用户。

`verification.referenceReview` 独立于普通 `evidenceCollected`。文档 revision、预览帧、资源代次或参考图状态改变会使证据过期，第一版重新检查该文档全部组。旧请求重放不会产生新证据。普通属性、几何、全图截图无法清除参考复核要求。所有正常完成入口共用拦截；停止/异常保留修改和未完成提示。

测试：`python tests/gui_reference_review.py`；真实模型隔离测试使用 `tests/gui_reference_review_live.py --help`。真实测试仅在评估阶段读取正确范例，模型输入保持原始对齐需求。

## 登记失败和编辑前布局校验

登记尝试即进入 pendingRegistration，校验失败不会清除。所有预制修改入口均拒绝待登记文档；普通未登记任务不受影响。完整状态通过 verification.referenceReview.pendingRegistrations 查看，compact 查询保留 pendingRegistrationCount。正常完成入口也不能绕过待登记状态。

分组错误提供 error.details.groups：index/group/reason/nodes/hint。节点包含 object/name/path/reason，区分无视觉内容、隐藏、画布外、失效引用及越出 scope；missingVisibleNodes 提示遗漏的有效目标。修正空组、引用或检查项后用新 requestId 重试，取得 ok=true 和 reviewId 才能编辑。

成功分组增加 layoutNodes，包含可见目标及到根的全部父子链。对该组进行位置/尺寸/变换、Layout/Widget/文字编辑前，必须读齐当前 revision 和预览状态的有效布局。只认可实际交付的节点；身份、属性、内部计算、旧收据都不能当作布局读取。失败返回 reference_layout_required，details.missing（最多100项）及 missingCount 指明需补读节点；可分批查询，不能跳过中间父节点。整批修改在提交前原子校验，失败不改变文档、revision 或撤销记录。
