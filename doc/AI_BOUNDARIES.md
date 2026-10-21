# AI 边界、文字事实与语义测距

所有调用使用 `prefab_execute_command`，外层提供 documentId、requestId，可选 workspaceId。
修改后使用新的 requestId；重复成功请求重放原收据。支持预制节点和当前视图的临时参考图，
不扩展动态 Lua 子节点或跨文档测量。

## 按需查询

`node.query.include` 可选 `bounds`、`textMetrics`，两者读取同一最新预览帧。
原有 `text` 保持声明文本语义。只查询身份或声明属性不会触发像素探测。

```json
{"include":["bounds","textMetrics"],"bounds":{"kinds":["control","textInk","textVisual"],"clips":["unclipped","clipped"]},"limit":20}
```

`bounds.kinds` 默认全部五种：

| kind | 内容 |
| --- | --- |
| control | 控件几何框 |
| image | 自身 Sprite 或参考图图片 |
| textInk | 纯字形，保留粗斜体与原笔位，不含描边、阴影、下划线、内嵌图片 |
| textVisual | 完整文字视觉层，包含上述效果和富文本内嵌图片 |
| visual | 图片与完整文字视觉层边界的并集 |

均不包含子节点或其他节点遮挡。`bounds.clips` 默认两种，control 始终只返回 unclipped：

- `unclipped` 保留实际断行、字号及字形位置，扩展采样画布，在文字、Mask、文档画布裁剪之前取边界；使用当前透明度，允许检查隐藏节点自身内容。
- `clipped` 应用文字本身的纹理/overflow 裁剪、自身及祖先的矩形/椭圆/图片/反相 Mask、文档画布裁剪和预览可见性。不受编辑器缩放、平移和面板遮挡影响。

像素边界为文档坐标轴对齐外接框，阈值 alpha >= 32，右/下边界为开区间；X 向右、Y 向下，单位 px。
旋转节点不是沿旋转轴测量。报告包含 revision、renderedRevision、frameSerial；字形栅格采用 GUI 的 FreeType 后端。

每种结果包含 available、bounds；不可用时 bounds=null 并提供 reason：no_component、empty_content、
transparent_or_below_threshold、hidden、fully_clipped、missing_resource、missing_mask_resource、
layer_disabled、sampling_limit、probe_failed 等。单次探测最多 1600 万像素；采样触边也标为 sampling_limit，
不把截断值当成完整边界。缺资源和未知不能解释为没有内容。

clipping.known/changed/affectedPixels 比较裁剪前后的像素，即使包围盒未变化也能发现内部被挖空。
未知时 changed 为 null。maskNodes 返回遮罩节点引用。visual 只返回合并边界及综合裁剪状态，
不将重叠图层像素数相加充当面积。

## 文字排版事实

textMetrics.components 返回启用 Label/RichText 的对象引用、lineCount、declaredFontSize、
actualFontSizes、actualFontSize、layoutSize、nodeSize、overflow，支持 BMFont。
字号和排版尺寸是局部单位，未乘父级缩放。多字号富文本 actualFontSize=null，使用 actualFontSizes 集合。
overflow.x/y 是排版占用宽高超过节点宽高的非负差值；实际像素裁剪另看 clipping，两者不能混用。
RichText 的 layoutSize.width 使用实际各行内容宽度的最大值（含内嵌图片），不会用 maxWidth 代替；
layoutBoxSize 单独保留排版框尺寸。即使单个字形或图片宽于 maxWidth，也会报告对应的水平 overflow。
组件的 available=false 表示对应排版事实无法取得。

这些信息不自动满足编辑验收；需要最新几何证据时同时 include layout，属性和截图验收沿用原规则。

## 混合口径测距

以下为 measure.get 的 parameters：

```json
{
  "a":{"id":6,"token":101},"b":{"id":8,"token":202},
  "aBounds":{"kind":"textInk","clip":"clipped"},
  "bBounds":{"kind":"image","clip":"unclipped","fallback":"none"}
}
```

aBounds/bBounds 默认 control/unclipped/none。指定像素口径默认不回退，可选 fallback="control"。
返回 measurement.semantic：两端各自的 object、requested、actual、available、bounds、fallbackUsed/fallbackReason；
双方可用才返回 metrics，否则 metrics=null。control + clipped 为参数错误。

| metrics 字段 | 含义 |
| --- | --- |
| relation | separated、touching、overlapping、a_contains_b、b_contains_a、equal |
| gap.x/y | 两轴投影分离距离，相交或接触为 0 |
| overlap.width/height/area | 非负投影重叠长度和交集面积，某轴分离时面积为 0 |
| centerDelta.x/y | B 中心减 A 中心 |
| edgeDelta.left/right/top/bottom | B 同侧边缘减 A 同侧边缘 |
| insets.aOuter | B.left−A.left、A.right−B.right、B.top−A.top、A.bottom−B.bottom，负值表示越界 |
| insets.bOuter | 交换 A/B 的四侧内边距 |

旧的无选项 a/b 继续返回旧线段和回退视觉边界，同时增加 semantic、controlMetrics、visualMetrics、visualStatus。
旧视觉字段仍保留历史裁剪口径，要区分裁剪前后请明确指定新选项。无参数继续读取当前选择/悬停，
新增具名指标和视觉回退状态。无有效配对仍返回 active=false。

## 批量与缓存

批量参数 `{"pairs":[上述单组参数,...]}`，1～100 组，与顶层 a/b、aBounds/bBounds 互斥。
返回 measurements，每项带 index、ok、measurement 或 error；引用失效等单组错误不阻断其他组，
schema 格式错误或共享预览刷新失败则整次失败。边界不可用是成功查询到的事实（semantic.available=false），
不能解释为 0 或自动通过验收。

一次批量固定同一帧；重复节点复用探测缓存。缓存按视图和预览帧隔离，修改、资源失效或预览变化后更新。
分页仅探测当前返回节点，跨页应核对 revision/frameSerial。查询不修改选择、文档、撤销历史或播放状态。
