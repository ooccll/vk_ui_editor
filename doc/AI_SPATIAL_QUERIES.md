# AI 区域与几何关系查询

通过 `prefab_execute_command` 调用 `node.query`，外层沿用 turnId、documentId、requestId 和可选 workspaceId。
查询当前未保存文档及最新预览帧；修改后使用新 requestId，相同成功请求重放原收据。
不支持跨文档或动态 Lua 子节点引用，不修改文档、选择、悬停、撤销历史或播放状态。

## 区域筛选

以下为 parameters，在指定矩形内查找 Label，按需返回布局：

```json
{
  "select":{"all":[{"field":"componentType","op":"exact","value":"cc.Label"}]},
  "spatial":{
    "reference":{"rect":{"left":100,"top":100,"width":400,"height":200}},
    "relations":["inside"]
  },
  "include":["layout"],"limit":50
}
```

spatial.reference 必填，二选一：

- `rect={left,top,width,height}`：文档像素坐标矩形，宽高必须为正，数值及边界须有限。
- `node={id,token}`：当前文档/视图中的节点或临时参考图，可另带 `bounds={kind,clip}`。

`spatial.candidateBounds={kind,clip}` 指定候选口径。kind 沿用 control、image、textInk、textVisual、visual，
clip 沿用 unclipped、clipped。两端独立选择，默认 control/unclipped，不自动回退；control 不支持 clipped。
查询顶层 bounds 只控制投影，不会改变空间匹配口径。

所有矩形为文档坐标轴对齐外接框：X 向右、Y 向下、单位 px，右下边界为开区间。
旋转后仍按该坐标系判断。root 只限制候选子树，参照节点可位于子树外。
参照默认从候选中排除；`includeReference=true` 可纳入。

## 关系与数值条件

必须至少提供 relations 或 metrics。两者同时提供时按 AND；relations 内按 OR，metrics 内按 AND。

| relations | 含义（A=参照，B=候选） |
| --- | --- |
| inside | B 完全在 A 内，允许边界相等 |
| contains | B 完全包含 A |
| intersects | 正面积交集或至少一个共同有效像素；包含也算，单纯边缘接触不算 |
| outside | B 至少一部分在 A 外，包括完全分离 |

metrics 每项 `{field,min?,max?,absolute?}`；min/max 至少一个，包含端点，absolute 默认 false。
field 支持 distance、gap.x/y、overlap.width/height/area、centerDelta.x/y、edgeDelta.left/right/top/bottom、
insets.aOuter.left/right/top/bottom、insets.bOuter.left/right/top/bottom。
这些指标与 [第三项测距](AI_BOUNDARIES.md) 同义，偏差方向为 B 减 A。
distance 为 `hypot(gap.x,gap.y)`，重叠或接触时为零。

按距离查找 20 px 内的节点，并检查左边缘偏差不超过 0.5 px：

```json
{
  "root":{"id":1,"token":2},
  "spatial":{
    "reference":{"node":{"id":6,"token":101}},
    "metrics":[{"field":"distance","max":20},{"field":"edgeDelta.left","absolute":true,"max":0.5}],
    "orderBy":"distance"
  }
}
```

orderBy 默认 tree，也可 distance；同距离按树顺序稳定排列。筛选、排序均在 offset/limit 分页之前完成。
列表相邻项等距检查不在本次范围，继续使用 measure.get 的 pairs。

## 实际像素形状

`mode="bbox"` 为默认包围盒模式。`mode="pixels"` 必须显式选择候选的非 control 像素 kind。
参照可为矩形、control 框或像素形状。像素使用文档整数网格、alpha >= 32；矩形按像素中心落入范围判定。
空矩形像素参照（未覆盖任何像素中心）不可用。

例如检查文字像素是否超出背景图片的真实形状：

```json
{
  "select":{"all":[{"field":"componentType","op":"exact","value":"cc.Label"}]},
  "spatial":{
    "reference":{"node":{"id":6,"token":101},"bounds":{"kind":"image","clip":"clipped"}},
    "candidateBounds":{"kind":"textInk","clip":"clipped"},
    "mode":"pixels","relations":["outside"],"maxCandidates":200
  }
}
```

像素模式保留透明空洞，visual 使用图片与完整文字层有效像素的并集。
clipped 复用第三项的文字/Mask/画布裁剪；不计算兄弟遮挡。
邻近、对齐、间距仍使用包围盒，明确返回 metricsBasis="aabb"；零距离不证明像素相交。

## 返回、完整性与预算

每个命中节点增加 spatial，包含参照、双方边界口径、resolvedBounds、mode、metricsBasis、relations、
matchedRelations、matchedMetrics 和 metrics。像素关系还返回 relations.pixels 的 reference/candidate/intersection/outside 像素数。
result.spatial 汇总 candidateCount、emptyCount、unavailableCount、unavailableReasons、最多 20 个 unavailableExamples、
complete、revision、frameSerial 等。total 是已确认命中数，分页保持原有 hasMore/nextOffset。

- 像素口径报告无组件、空内容、低于透明度阈值、隐藏、完全裁剪或关闭图层时，视为已知空形状，不匹配，也不按空集规则判为包含。control 仍可查询隐藏节点的几何，unclipped 也允许检查隐藏节点自身内容。
- 缺资源、采样超限等：计为无法判断，complete=false；不能把未返回的未知节点当成符合要求。
- 参照不可用返回 reference_geometry_unavailable；失效引用返回 invalid_reference/stale_object。
- 空间事实不自动提供编辑验收证据；按需同时 include layout，属性和截图验收保持原规则。

先进行 root/select 筛选并排除参照。候选使用像素 kind 时（包括 bbox 模式），maxCandidates 默认 200、范围 1～1000。
超过预算返回 candidate_limit_exceeded 和候选数，不进行像素探测，不返回部分结果；缩小子树或属性条件后重试。
纯 control 候选不受此预算限制。像素单次探测继续受 1600 万像素上限约束。
同一请求固定同一帧，参照保持有效，候选逐个处理；每视图掩码缓存最多 64 MiB，按 LRU 淘汰并在帧变化后失效。
