# 阶段 2 进展（六）：cocos_clipboard 移植

日期：2026-09-28
范围：`cocos_clipboard.py`（482 行）→ `src/cocos_clipboard.{h,cpp}` + `clipboard` 子命令。

---

## 1. 覆盖范围

```cmd
prefab_render clipboard --formats
prefab_render clipboard --payload <prefab> --node ID [--out 结果.json]
prefab_render clipboard --bridge  <prefab> --node ID [--name N]
prefab_render clipboard --copy    <prefab> --node ID
prefab_render clipboard --encode-sample --sample 样本.json --objects 对象数组.json   :: 对拍入口
```

| Python | C++ |
|---|---|
| `_collect_node_subtree_ids` / `_iter_ref_ids` / `_ref_id` / `_component_node_id` / `_should_copy_ref_object` / `_collect_clipboard_object_ids` | 同名的匿名命名空间函数 |
| `_remap_refs` / `build_node_subtree_payload` | `remapRefs` / `buildNodeSubtreePayload` |
| `write_node_subtree_bridge_payload` / `_resolve_bridge_runtime_dir` | `writeNodeSubtreeBridgePayload` / `bridgeRuntimeDir` |
| `_replace_sample_json` / `_encode_like_sample` | `replaceSampleJson` / `encodeLikeSample` |
| `sample_cocos_clipboard` / `_format_name` / `_read_format_bytes` / `_decode_text` | 同名（Win32） |
| `describe_clipboard_formats` / `_is_cocos_candidate` / `_looks_like_cocos_objects` / `_find_cocos_json_container` / `_parse_json_payload` | 同名 |
| `_set_clipboard_payload` / `_alloc_clipboard_data` / `copy_node_subtree_to_cocos` | 同名 |

## 2. 对拍结果（2026-09-28）

工具：`tests/cocos_clipboard_parity.py`。

| 项 | 规模 | 结果 |
|---|---|---|
| `--payload`（对象列表逐字段） | 30 个 prefab、115 个节点 | 0 失败 |
| `--bridge`（payload 文件，忽略 `createdAt`） | 30 个 prefab | 0 失败 |
| `--encode-sample`（数组/容器键/单 cc.Node、CF_UNICODETEXT、UTF-16 前缀） | 5 个合成样本 | 0 失败 |
| `--formats`（同一剪贴板状态逐行） | 当前剪贴板 | 0 失败 |
| `--copy`（无 Cocos 样本时的报错） | 1 例 | 0 失败 |

## 3. 明示边界（不静默降级）

- **写剪贴板需要 Cocos 样本格式**：`--copy` 先用剪贴板现有格式里的 Cocos 样本形状
  （JSON 容器）替换后写回；无样本时明确报错「请先在 Cocos Creator 中复制任意节点…」，
  与参考实现同语义。因此对拍只能在「无样本」路径比较；**有样本的写回路径需要一份来自
  Cocos Creator 的剪贴板样本才能验证**，属阶段 3 平台层。
- **gb18030 文本解码以 Windows CP936(GBK) 近似**：Python 的 `_decode_text` 回退链为
  `utf-8-sig → utf-16-le → utf-16 → gb18030`。前三级已按 CPython 严格语义实现；
  末级 gb18030 的 4 字节序列未覆盖（CP936 不支持），仅影响「非 Cocos 剪贴板」的预览文本
  与候选判定，不影响 payload/bridge 的确定性逻辑。
- `--encode-sample` 是对拍入口（同 `runs` / `sig` 的性质），用于验证
  `_replace_sample_json` / `_encode_like_sample` 的纯逻辑；样本描述为
  `{fmt, name, dataBase64, text, jsonContainerKey}`。