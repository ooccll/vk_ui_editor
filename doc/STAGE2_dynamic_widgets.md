# 阶段 2 进展（四）：动态子控件注入完成并对拍通过

日期：2026-09-28
范围：`core._inject_dynamic_widgets` / `_recursive` / `_dynamic_child_exists` /
`_ensure_dynamic_widget_ids` / `_collect_dynamic_widget_records` +
`prefab_parser` 的 LuaBind 变量映射 + `layout_engine.layout_dynamic_root`。
状态：**注入与元数据已完成**（对拍一致）；渲染侧绘制动态子控件为下一步。

---

## 1. 交付物

| 类型 | 文件 | 说明 |
|---|---|---|
| 解析器 | `src/prefab_tree.{h,cpp}`（扩展） | `cc.LuaVariable`/`cc.LuaVariableTable` → `luaVariableNodes`（LuaBind 变量→节点）；`DynamicChild` 存储；`findVariableNode` |
| 布局 | `src/layout_world.{h,cpp}`（扩展） | `layoutDynamicRoot`（对应 `layout_engine.layout_dynamic_root`） |
| 管线 | `src/pipeline.{h,cpp}`（扩展） | 暴露 `prepareSpriteSizesForTree`（对应 `core.prepare_sprite_sizes`） |
| 内核 | `src/dynamic_widgets.{h,cpp}` | 注入（含 `visited_analyses` 防环、跨脚本 call_contexts）、id 生成、记录收集 |
| CLI | `src/commands_dynamic.cpp` | `dynamic` 子命令（对应 `core.collect_preview_metadata`） |
| 对拍 | `tests/dynamic_parity.py` | 逐字段比较 `dynamic_widgets` 记录与 `dynamic_widget_names` |

## 2. 用法

```cmd
prefab_preview_c++.exe dynamic Bag/PanelBag.prefab --pretty
prefab_preview_c++.exe dynamic Bag/PanelBag.prefab --cocos-canvas --verbose
prefab_preview_c++.exe dynamic Bag/PanelBag.prefab --no-lua          :: 关闭注入
```

输出：`prefab_name` / `prefab_ext` / `dynamic_widget_names` / `dynamic_widgets`
（`id`/`name`/`path`/`prefab_path`/`parent_var`/`host_node_id`/`host_node_name`/
`conditional`/`source`/`lua_path`/`line_number`）/ `error`。

## 3. 对齐要点

- `cc.LuaVariable` / `cc.LuaVariableTable` 从 `componentObjects` 中**排除**（与 Python 的
  `parse_prefab` 一致；实测这些对象没有 `node` 字段，此前包含与否都等价，排除后严格对齐）。
- LuaBind 变量映射：`variables` 逐个建立 `name → _node` 目标；`variablesTable` 取
  **第一个**子变量的目标节点，已存在同名变量则跳过。按节点 idx 升序迭代（等价 Python
  dict 插入顺序）。
- `findVariableNode`：先查变量绑定，再按节点名**广度优先**回退。
- 注入谱系：`AddPrefab` / `AddPrefabVar` / `PrefabPool` / `UIPrefabComponent` /
  `UIScrollList`（来自 `lua_analyzer`）；`visited_analyses` 以
  `(宿主节点身份, lua 路径, 上下文键)` 去重，跨脚本 `child_calls` 递归注入。
- 记录遍历顺序：`_iter_dynamic_widget_entries` 先压入逆序真实子节点、再追加动态子节点，
  因此动态子树在真实子节点之前被访问——C++ 逐序复刻（影响 `id` 的 ordinal 兜底与去重计数）。
- `id` 生成：`dynamic:{host}:{name}:{line}`，`_dynamic_widget_id_part` 保留
  字母数字与 `._-`（含 CJK），其余替换为 `_` 并去首尾下划线，空则 `widget`；
  重名追加 `:2`、`:3`。
- `_dynamic_child_exists` 命中同一 `(name, source, line)` 时，若已有条件而新调用无条件，
  会把已有记录改为非条件（C++ 同）。

## 4. 对拍结果（2026-09-28）

| 项 | 规模 | 结果 |
|---|---|---|
| 含 `cc.LuaBind` 的 prefab（采样） | 150 | 0 失败 |
| 其中动态控件记录 | 196 | 逐字段一致 |
| `dynamic_widget_names` | — | 一致 |

## 5. 渲染集成（已完成）

`render` 新增 `--lua`（默认关闭，**不改变既有基线输出**）与 `--no-dynamic-overlay`：
先注入再渲染；渲染时在宿主真实子节点之后遍历 `dynamicChildren`，按 Python
`_render_dynamic_widget` 的顺序绘制「填充 → 子树 → 边框」。

对拍工具 `tests/dynamic_render_parity.py`（Python Pillow 路径 vs
`render --lua --text-backend freetype --sprite-sampler pillow`）。

### 5.1 关键取证：PIL 的两套绘制口径不同

- `_blend_rect`（动态填充）用 **`Image.alpha_composite`**：预乘 alpha 域「over」，
  最后才反预乘。**直通 alpha 的 lerp 是错的**（透明底上会得到 `(30,21,5)` 而非
  `(255,180,50)`）。已按预乘口径实现。
- `ImageDraw.rectangle(outline=...)` 在 RGBA 图上默认是**直接覆盖**（不做 alpha 混合）；
  边框像素按边框色整值写入。按混合实现会把 90000 个像素全部写错。

修正这两点后，动态净贡献（Python 的 lua−no_lua 与 C++ 的 lua−no_lua 逐字节之差）显著收敛。

### 5.2 像素对拍结果（6 例，均含动态控件）

| 用例 | no_lua MAE | with_lua MAE | 动态净贡献（不匹配字节 / 总字节） |
|---|---|---|---|
| Achievement/PanelAchievementAward | 0.163 | 0.070 | 87 / 5,760,000 |
| Achievement/WidgetMapAchievementCell | 0.233 | 0.109 | 730 / 5,760,000 |
| Activity/Examination/PanelExamination | 5.724 | 0.182 | 2,498 / 5,760,000 |
| Baizhan/BZScheme/WidgetBZSkillScheme | 0.634 | 0.077 | 981 / 5,760,000 |
| Camera/PanelAtmosphere | 14.125 | 0.152 | **0**（完全一致） |
| Camera/WidgetCameraMoveSetting | 5.756 | 0.211 | 5,510 / 5,760,000 |

- 动态子控件**几何完全一致**（已逐例核对 abs 包围盒）。
- 剩余净贡献全部落在动态矩形**内部**（子树内容），且与 no_lua 基线同源的
  文本/精灵残差同量级；`PanelAtmosphere` 为零件，说明子树绘制路径本身正确。
- 启用 `--lua` 后与 Python 的整体 MAE 反而显著下降（注入的动态子树覆盖了基线中
  残差最大的区域）。

## 6. 后续

阶段 2 剩余：`slice_exporter`、`cocos_clipboard`（以及 `screenshot_search` 中的 OCR）。