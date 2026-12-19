# 阶段 2 进展（一）：search_index 移植完成并对拍通过

日期：2026-09-28
范围：`search_index.py`（2231 行）→ C++，**保持索引 schema v9 兼容**，打分与结构分析同构。
状态：**已完成**（载入/检索/构建三条路径全量对拍一致）。

---

## 1. 交付物

| 类型 | 文件 | 说明 |
|---|---|---|
| 内核 | `src/search_index.h` / `src/search_index.cpp` | schema v9 载入、查询/精灵/相似度打分、`analyze_prefab`、索引构建与辅助扫描 |
| CLI | `src/commands_search.cpp` | `search` 子命令（query / sprite / similar / analyze / build-index） |
| 对拍 | `tests/search_parity.py` | 检索打分 Python↔C++ 对拍（四入口） |
| 对拍 | `tests/index_build_parity.py` | 索引构建 Python↔C++ 对拍（含 sprite_refs / tab_descs） |

接入：`build.cmd` 增加两个源文件；`main.cpp` 增加 `search` 分发与用法；`util.cpp`
把 `--build-index` 登记为无值开关。

---

## 2. 用法

```cmd
:: 关键词搜索（默认前 30 条）
prefab_preview_c++.exe search --query "背包左侧列表" --pretty

:: 精灵文件名搜索（默认不截断，与 Python 语义一致）
prefab_preview_c++.exe search --sprite "img_bg.png"

:: 相似度搜索（默认前 20 条；现场解析目标 prefab）
prefab_preview_c++.exe search --similar Bag/PanelBag.prefab

:: 输出单个 prefab 的完整索引条目（诊断用）
prefab_preview_c++.exe search --analyze Bag/PanelBag.prefab --pretty

:: 全量构建 schema v9 索引（对应 Python build_search_index）
prefab_preview_c++.exe search --build-index ^
  --prefab-root G:/HD/.../assets/Prefab --out M:/cpp_search_index/index.json
```

默认索引路径：可执行文件同级 `../prefab_preview/prefab_search_index.json`
（环境变量 `PREFAB_SEARCH_INDEX` 可覆盖）。未知/缺版本索引会明确报错，不静默降级。

---

## 3. 对拍验收结果（2026-09-28）

工具：`tests/search_parity.py`、`tests/index_build_parity.py`。

| 用例 | 规模 | 结果 |
|---|---|---|
| query 关键词 | 37 个查询（中文/英文/精确名/路径/空查询） | **0 失败** |
| sprite 精灵名 | 7 个查询（含未命中） | **0 失败** |
| analyze 结构条目 | 200 个样本，逐字段 | **0 失败** |
| similar 相似度 | 20 个样本 | **0 失败** |
| 索引构建 | C++ 全量 2655 例（6.2s，0 失败）+ 60 样本逐字段（含 sprite_refs/tab_descs） | **0 失败** |

补充证据：

- C++ `--build-index` 全量 2655 例，与 Python 遍历的 `.prefab` 数量一致；别名扫描
  得到 12145 个 uuid（与 Python `_build_sprite_aliases_by_uuid` 一致），tab 键 2431 个。
- 现网 33MB 旧索引（2026-09-11 构建）与 C++ 构建结果的字段差异**全部是语料漂移**：
  192 个差异项在当前文件上做 live Python↔C++ 分析对拍为 **0 差异**；且用 live 的
  Python 分析对比该旧索引同样不一致（连 Python 自己都对不上），证明与移植无关。

---

## 4. 明示的等价边界（有意为之，不做静默近似）

1. **`str.lower()` 用 ASCII 规则**：语料为 ASCII + CJK，CJK 不受 lower 影响；
   全角拉丁等未覆盖（如出现会明确体现在对拍中）。
2. **空白判定**按 Unicode `White_Space` 常见集合（含 U+3000/U+00A0）。
3. **`round(x, n)`** 用「正确舍入到 n 位小数」（`snprintf %.nf`），与 Python
   round-half-even 一致；`round(x)`/`int(round(x))` 用 `nearbyint`（半偶舍入）。
4. **`reasons` 完整输出**：Python `search_prefabs` 展示时截断到前 10 条，本实现保留完整
   理由。排名只取决于 score，故不影响结果；且 Python 的 set 迭代顺序不确定，
   截断后的前 10 条无法逐序对齐，因此对拍以**完整多重集**为准。
5. **`search_text` 顺序不计**：Python 用 `set` 拼接 `name_tokens`，token 顺序不确定；
   对拍按分词多重集比较（成员判定语义不变）。
6. **`_decode_tab_text`**：UTF-8（含 BOM）优先，失败退 GB18030（Win32 代码页 54936）。

## 5. 未覆盖 / 后续

- 本模块不含 GUI 侧入口（搜索框、相似度视图），属阶段 4。
- `screenshot_search.py`（截图搜图 + OCR）仍待做，属阶段 2/3（OCR 需平台层）。
- 阶段 2 剩余模块：`prefab_id_resolver`、`lua_analyzer`、`slice_exporter`、`cocos_clipboard`。