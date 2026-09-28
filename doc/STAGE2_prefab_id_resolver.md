# 阶段 2 进展（二）：prefab_id_resolver 移植完成并对拍通过

日期：2026-09-28
范围：`prefab_id_resolver.py`（67 行）→ C++，用于把 PrefabID 名映射到 `.prefab` 路径。
状态：**已完成**（两张映射表 + resolve 路径全量对拍一致）。

---

## 1. 交付物

| 类型 | 文件 | 说明 |
|---|---|---|
| 内核 | `src/prefab_id_resolver.{h,cpp}` | `PREFAB_ID.lua` / `UIPrefabTab.lua` 解析 + `resolvePrefabName` |
| CLI | `src/commands_resolve.cpp` | `resolve` 子命令（`--name` 单查 / `--all` 导出映射表） |
| 对拍 | `tests/prefab_id_parity.py` | name→id / id→info / resolve 路径三面对拍 |

## 2. 用法

```cmd
:: 单个名字解析
prefab_preview_c++.exe resolve --client-mui G:/HD/sword3-products/client/mui ^
  --prefab-root G:/HD/.../assets/Prefab --name WidgetBagBottom

:: 导出两张映射表（对拍 / 取证）
prefab_preview_c++.exe resolve --client-mui ... --prefab-root ... --all --out out.json
```

`--client-mui` 缺省时可由 `--prefab-root` 自动推导（`assets` → project → repo → `client/mui`），
也可用环境变量 `PREFAB_CLIENT_MUI` 指定。

## 3. 解析口径（与 Python 逐条对齐）

- `PREFAB_ID.lua`：正则 `(\w+)\s*=\s*(\d+)` 的全部非重叠匹配，后者覆盖前者。
  `\w` 采用「ASCII 字母数字下划线 + 任意 ≥0x80 字节」近似（文件标识符为 ASCII，
  CJK 只出现在注释中）。
- `UIPrefabTab.lua`：正则
  `\[(\d+)\]\s*=\s*\{[^}]*\["szFilePath"\]\s*=\s*"([^"]+)"[^}]*\["szPrefabName"\]\s*=\s*"([^"]+)"`
  （原文带 `re.DOTALL`，但模式中无 `.`，DOTALL 无影响）。C++ 侧为手写等价扫描器
  （`[^}]*` 的贪婪回溯按「取最靠后候选」复刻）。
- 文件按 utf-8 + `errors="replace"` 读取（无效字节 → U+FFFD）。

## 4. 对拍结果（2026-09-28）

| 项 | 数量 | 结果 |
|---|---|---|
| name → id 映射 | 1782 | 完全一致 |
| id → (szFilePath, szPrefabName) 映射 | 1786 | 完全一致 |
| resolve 路径（1782 个名字，按 normpath 比较） | 1782 | 完全一致 |

## 5. 关键取证：basename 回退的顺序对齐

本语料下 `szFilePath` 形如 `Prefab/xxx.prefab.ccreator`，与 prefab 根拼接后会多出
一层 `Prefab/`，故**直接命中基本不存在**——1782 个名字中有 **1757** 个走 basename 递归回退。

回退对**遍历顺序敏感**：`WidgetAcupointTip` 同时存在于
`Skill/WidgetAcupointTip.prefab` 与 `Skill/SkillNew/WidgetAcupointTip.prefab`。
Python `os.walk(topdown=True)` 是「先本目录文件、再按目录项顺序递归子目录」，
而 `std::filesystem::recursive_directory_iterator` 遇到子目录会立即下钻，导致取到不同副本。

C++ 侧改为手写等价的 `walkFindFile`（先文件后子目录、按目录项顺序），修正后与 Python 完全一致。

## 6. 后续

阶段 2 剩余：`lua_analyzer` + `core._inject_dynamic_widgets`（动态控件分析，本模块是它的前置依赖）、
`slice_exporter`、`cocos_clipboard`。