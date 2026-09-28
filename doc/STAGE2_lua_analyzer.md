# 阶段 2 进展（三）：lua_analyzer 移植完成并对拍通过

日期：2026-09-28
范围：`lua_analyzer.py`（675 行）→ C++，Lua 脚本动态子控件静态分析。
状态：**分析引擎已完成**（用例 + 全量语料对拍一致）；`core._inject_dynamic_widgets`
（注入 + 布局 + 渲染集成）为下一步。

---

## 1. 交付物

| 类型 | 文件 | 说明 |
|---|---|---|
| 内核 | `src/lua_analyzer.{h,cpp}` | 正则解析 + 方法/变量/池/表分析 + 跨方法参数传播 |
| CLI | `src/commands_lua.cpp` | `lua` 子命令（`--script` 单文件 / `--dir` 批量 / `--context` 上下文） |
| 对拍 | `tests/lua_parity.py` | 复刻原单测用例 + 全量语料 widgets/child_calls 对拍 |

## 2. 用法

```cmd
:: 单文件
prefab_preview_c++.exe lua --script Lua/UI/XxxView.lua --client-mui G:/HD/sword3-products/client/mui

:: 带 call_contexts（复现跨脚本参数传播）
prefab_preview_c++.exe lua --script ... --context ctx.json --pretty

:: 批量（无上下文）
prefab_preview_c++.exe lua --dir G:/HD/sword3-products/client/mui/Lua --out all.json
```

输出：`widgets`（`prefab_name`/`parent_var`/`line_number`/`is_conditional`/`source`）与
`child_calls`（`target_var`/`method_name`/`prefab_args`/`line_number`）。

## 3. 端口策略与明示的等价边界

Python 侧全部基于 `re`，C++ 用标准库 `std::regex`（ECMAScript 方言，无外部依赖）。逐条对齐：

- 命名组 `(?P<x>...)` → 编号组（ECMAScript 不支持命名组）。
- `content.split("\n")` —— **保留** `\r`（语料 3011 个 Lua 文件中 2261 个为 CRLF）。
- BOM 不被 strip（U+FEFF 非空白），`--` 单行注释截断，`\b` 词边界。
- `str.strip()` 按 Python 的 Unicode 空白集实现。
- `\w`/`\b` 为 ASCII 语义（Python 为 Unicode）；Lua 标识符为 ASCII，CJK 只在字符串/注释中。
- 保序点：方法表按「首次出现顺序」迭代（对应 dict 插入顺序）；`prefab_args` 的位序
  与 Python dict 插入顺序一致。

为提速加了**字面量前置过滤**（正则所需子串不存在则跳过），行为等价：全量扫描由
9m45s 降到 2m0s（5×）。

## 4. 对拍结果（2026-09-28）

| 项 | 规模 | 结果 |
|---|---|---|
| 原单测用例（含 4 类上下文传播 / 表映射 / 条件父变量） | 8 | 0 失败 |
| 全量语料 `client/mui/Lua` | 3011 文件（2878 动态控件、14 子调用） | 0 失败 |

widgets / child_calls 均按**有序列表逐字段**比较。

## 5. 后续（本项剩余）

`core._inject_dynamic_widgets`：把分析结果注入 prefab 树并参与布局/渲染，需要新增
LuaBind 变量→节点映射、`dynamic_children` 存储、`layout_dynamic_root` 与渲染/状态/查询
侧的动态节点遍历（C++ 目前完全没有这套支持）。属本项第二部分，单独提交。