# node.query 精简输出与体积分页

## 调用方式

新增参数 `detail="full"|"compact"`（默认 full）和 `maxResponseBytes=4096..65536`（默认 16384）。仍通过 prefab_execute_command 调用，外层使用 documentId、turnId、唯一 requestId。

先用身份查询定位，再按目标子树/ID 读取事实：

```json
{"detail":"compact","select":{"all":[{"field":"name","op":"contains","value":"Title"}]}}
```

```json
{"detail":"compact","root":{"id":25,"token":26},"include":["layout","positionControl"],"properties":[{"keys":["position"]}],"limit":50}
```

引用须来自实际查询，示例不是固定 ID。修改后读取受影响属性、实际布局和联动子节点；完整世界矩阵、复杂控制来源排查再使用 full/layoutSources。不要先读全树重型事实再在模型脚本中裁剪。

## compact 字段

- 保留节点身份、路径、父引用及匹配原因。layout 保留 position/size/scale/rotation/anchorPoint/bounds/available/active/activeInHierarchy/coordinateSpace 及不可用原因，移除 world 矩阵和角点、重复 contentSize、color/opacity/eulerAngles。
- positionControl 保留各轴 directEditable、所有控制组件引用、参数路径/原值/单位及适用性；移除 hint/note/sizeNote、重复路径及 ancestorInfluences。数值不舍入，百分比和像素单位不互换。
- properties 保留 object/requestedKey/path/value/type/available/reason/readOnly/array/integer/min/max/enum 等事实和约束，仅移除 name/label/tooltip。
- components/text/resource/bounds/textMetrics/layoutSources 显式请求后保持完整，不私自删除字段或截断值。
- evidence 对外只返回 document/revision/renderedRevision 和 propertyCount/geometryCount；完整内部证据仍来自宿主。verification 返回 required/status/pendingCount/pendingCounts、referenceReview.required/pendingGroupCount，detailsOmitted=true、detailsTool=prefab_get_context 指明详情入口。

## 预算与分页

responseBytes 是完整文本型 MCP 工具结果 JSON 的 UTF-8 字节数，包含 content/text、转义后的 JSON、isError、分页字段、命令标识和验收状态；不包含外层 JSON-RPC 的传输 ID 或平台添加的展示文字。它不是模型 token 数。

limit 与体积预算共同约束一页。返回 total/hasMore/nextOffset、returnedCount、responseBytes、pageLimitedBy（none/limit/maxResponseBytes）。total 是全部已确认匹配数；空间查询原有 complete/unavailable 语义不变。不要根据本页节点数推断查询结束。

只有完整节点被放入一页。按顺序处理投影，至多额外读取一个判断是否超限的候选；筛选/排序本身需要的空间或有效属性计算仍按原规则执行。

单节点或固定元数据超限返回 query_response_too_large，details 包含 reason=single_node|fixed_metadata、原 offset、budget、节点引用（适用时）、主要字段大小及重试提示。错误不返回部分节点、nextOffset 或证据。缩小 include/properties、切换 compact 或显式提高预算后，用新 requestId 重试，不跳过该节点。

按 nextOffset 翻页并核对 revision/frameSerial；文档或预览变化后，从 offset=0 重新开始。相同成功请求返回旧收据并标记 replayed，不重新登记证据。重放的最新验收元数据若已超预算，会返回明确预算错误，不以新页冒充旧页。

## 验收与兼容

宿主对候选页使用验收状态副本估算最终预算，确定返回页后才提交观察记录。被预算排除的节点、错误请求和重放不推进验收。compact 不影响 reference.review 的独立完成拦截。

旧调用仍使用 full 字段结构；一页可能比 limit 少，必须跟随分页字段。完整验收清单使用 prefab_get_context。默认预算保护单个查询响应，调用者也应逐页消费结果，避免把许多页全文合并打印后再次触发展示截断。

## 测试

- `tests/node_query_budget_test.cpp`：字段/精度、单位、属性约束、分页无遗漏、预算及错误场景。
- `python tests/gui_query_budget.py`：最终 MCP 实际封装字节、页内证据、旧收据、参考复核隔离、大属性错误。
- `python tests/gui_query_benchmark.py --project <Creator工程> --source <初始prefab>`：相同预算下比较宽范围 full 与分阶段 compact 查询；隔离副本中的修改和最终节点范围一致。
- `tests/gui_reference_review_live.py`：继续三次真实模型精度验收，并记录查询次数/字节/分页/工具耗时与总耗时。
