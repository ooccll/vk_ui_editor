# 阶段 2 进展（八）：screenshot_search 的文本侧移植

日期：2026-09-28
范围：`screenshot_search` 的 OCR 文本特征与打分 → `src/screenshot_text.{h,cpp}` +
`imsearch` 子命令。

---

## 1. 覆盖范围

| Python | C++ |
|---|---|
| `_flatten_cjk_text` | `flattenCjkText` |
| `_compact_ocr_text` | `compactOcrText` |
| `_unique_preserve_order` | `uniquePreserveOrder` |
| `_build_cjk_grams` / `_gram_weight` | `buildCjkGrams` / `gramWeight` |
| `_make_structure_terms` | `makeStructureTerms` |
| `_build_ocr_signature` | `buildOcrSignature` |
| `_score_text_signature_against_item` | `scoreTextSignatureAgainstItem` |
| `_collect_text_score_map` | `collectTextScoreMap` |

依赖 `search_index` 的 `_tokenize` 与 `_score_query_against_item`（C++ 侧新增
`tokenizeText` / `scoreQueryAgainstItemResult` 两个包装，未改动既有实现）。

```cmd
prefab_render imsearch --ocr-signature (--ocr-text TEXT | --image PNG) [--query Q]
prefab_render imsearch --text-scores   --index 索引.json (--ocr-text TEXT | --image PNG) [--query Q]
prefab_render imsearch --query-scores  --index 索引.json --query Q
prefab_render imsearch --structure-terms --tags a,b,c
```

## 2. 对拍结果（2026-09-28）

工具：`tests/imsearch_text_parity.py`（10 个 OCR 文本 × 5 个 query；3 组 `--text-scores`；
3 组 `--query-scores`；3 组 `--structure-terms`）。

| 项 | 规模 | 结果 |
|---|---|---|
| `--ocr-signature` 逐字段 | 50 项 | 0 失败 |
| `--text-scores` / `--query-scores` 打分 | 9 组 | 0 失败 |
| `--structure-terms` | 3 组 | 0 失败 |

## 3. reasons 的多重集口径（沿用 search_index 约定）

`score` 与命中集合逐项一致；`reasons` 按**多重集**比较并**不截断**。原因：参考实现把
`base_reasons[:3]` 拼到 `reasons` 后再 `[:8]` 截断，而 `_score_query_against_item` 的理由
生成依赖 Python `set` 的迭代顺序（受 `PYTHONHASHSEED` 影响），截断后的前缀不可对齐。
这与 `doc/archive/STAGE2_search_index_port.md`、`src/search_index.h` 的既有口径一致。

## 4. 尚未移植

`screenshot_search` 的**图像特征与结构推断**：`_make_content_mask` / `_crop_to_content`、
`_make_binary_hash` / `_make_difference_hash`、`_extract_image_features_from_pil` 与向量量化、
`_appearance_similarity` / `_layout_similarity` / `_local_similarity` / `_prefilter_visual_score`、
`_find_profile_peak` / `_infer_structure_from_image` / `_apply_structure_keyword_override`、
`_score_structure_signature_against_item`、`_collect_visual_candidates`，以及总入口
`search_prefabs_by_image`（把 OCR 文本分、结构分、视觉分合成排序）。这部分需逐条对齐
numpy/PIL 的数值口径，属单独一轮。