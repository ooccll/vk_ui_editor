# 阶段 2 进展（九）：screenshot_search 的结构侧与总入口移植

日期：2026-09-28
范围：`_infer_structure_from_image` / `_apply_structure_keyword_override` /
`_score_structure_signature_against_item` / `search_prefabs_by_image` → 
`src/screenshot_structure.{h,cpp}`（`imsearch` 的 `--structure` / `--search-image`）。

---

## 1. 覆盖范围与实现要点

| Python | C++ |
|---|---|
| `_make_content_mask` / `_crop_to_content` | `makeContentMask` / `cropToContent` |
| `_find_profile_peak` | `findProfilePeak` |
| `_infer_structure_from_image` | `inferStructureFromImage` |
| `_apply_structure_keyword_override`（含 `STRUCTURE_KEYWORD_OVERRIDE_MAP` / `STRUCTURE_OVERRIDE_TAGS`） | `applyStructureKeywordOverride` |
| `_score_structure_signature_against_item` | `scoreStructureSignatureAgainstItem` |
| `search_prefabs_by_image`（index_only） | `searchPrefabsByImage` |

配套原语（`src/raster_image.{h,cpp}` 新增）：`toGrayL`（Pillow `Convert.c` 的 L24 宏，已用
6000 随机像素验证逐位一致）、`resizeL`（`Image.resize` 的 "L" 单通道口径，BILINEAR 已用于
结构推断；LANCZOS 分支保留但当前无可达调用点）。`search_index` 新增 `queryTagTerms` 包装。

### 1.1 numpy float32 归约口径的取证

结构推断里的 `gray/std/mean/axis-mean` 都是 numpy float32 归约，累加顺序会影响末位，进而
可能翻动量化值。实测确定 numpy 2.4 的口径并逐位复刻：

- **1-D 连续**：`n < 8` 顺序累加；`8 ≤ n ≤ 128` 八路展开 + 树形合并；`n > 128` 在 `n/2`
  向下取整到 8 的倍数处二分（`npPairwise8`）。`np.var/std` 用两次该归约（先均值后平方偏差）。
- **轴 0（跨行、内存跨步）归约**：顺序单累加器（`npMeanAxis0Sequential`）。
- 验证：`np.var` 复刻 500/500 逐位一致；均值对 96/95/256/129/200 等长度 300/300 一致；
  轴 0 均值 100/100 一致。

`np.dot` / `np.linalg.norm` 走 BLAS、累加顺序依赖库实现，**不可复刻**——但它们只出现在
已判定为死代码的视觉特征链里（见第 3 节），不在本次范围内。

## 2. 对拍结果（2026-09-28）

工具：`tests/imsearch_structure_parity.py`（8 个 prefab 的渲染图 × 4 组结构关键词 /
3 组总入口参数）。

| 项 | 规模 | 结果 |
|---|---|---|
| `--structure` 结构签名逐字段（含 `split_hints` 等 float32 推导量） | 32 项 | 0 失败 |
| `--search-image` 排序与分数（`rel_path`/`score`/`score_float`） | 24 项 | 0 失败 |
| `--search-image` meta（tags/fill_ratio/candidate_count 等） | 24 项 | 0 失败 |

## 3. 明示边界（不静默降级）

- **`_collect_visual_candidates` 及其整条图像特征链在参考实现中无任何调用点**（死代码）：
  `_extract_image_features_from_pil` / `_make_binary_hash` / `_make_difference_hash` /
  `_appearance_similarity` / `_layout_similarity` / `_local_similarity` /
  `_prefilter_visual_score` / 特征缓存 / `get_preview_image_path` 均只被它引用。故未移植，
  仅在 `raster_image` 里保留了 `resizeL` 的 LANCZOS 分支作为原语。`search_prefabs_by_image`
  本身是 **index_only**（只用结构分 + 文本分），meta 亦写明 `search_mode: index_only`。
- **结果 `reasons` 的比较口径**：参考实现把文本理由截断（`base[:3]` 后 `[:8]`），且其顺序受
  Python `set` 迭代顺序影响；本实现保留完整多重集。故对拍校验 **Python 的 reasons 多重集 ⊆
  C++ 的**，并对 `rel_path`/`score`/`score_float` 做严格（含顺序）比较。与 `search_index` /
  文本侧的既有口径一致。
- 查询图须为 PNG（`decodePng`）；OCR 不可用时文本分为空、结构分仍照常计算。