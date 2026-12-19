# 阶段 2 进展（七）：screenshot_search 的 OCR 移植

日期：2026-09-28
范围：`screenshot_search.extract_ocr_text` 及其文本归一化 → `src/ocr.{h,cpp}` + `ocr` 子命令。

---

## 1. 实现路径

参考实现经 Python `winrt` 投影调用 `Windows.Media.Ocr`：

```
StorageFile.GetFileFromPathAsync → BitmapDecoder → SoftwareBitmap
→ OcrEngine.TryCreateFromUserProfileLanguages → RecognizeAsync → _normalize_spaces(text)
```

本实现改由 **PowerShell 调用同一 WinRT OCR 引擎**（与 `font_names` 同一条子进程路径，
封装抽到 `src/win_process.{h,cpp}`）：把输入 PNG 先按参考实现的口径转成 RGBA 落一张
临时 PNG（`_ensure_query_image_path` 的等价），再用一段固定的 PowerShell 脚本调用
`Windows.Media.Ocr`，最后按 `_normalize_spaces`（`\r`/`\n` → 空格、按空白切分再以单空格
连接）归一化。

```cmd
prefab_render ocr <图片.png> [--out 结果.json] [--pretty]
```

## 2. 对拍结果（2026-09-28）

工具：`tests/ocr_parity.py`。先用 C++ `render` 生成 PNG（两侧 OCR 同一文件），再比较
Python `extract_ocr_text` 与 C++ `ocr` 的文本。

| 项 | 规模 | 结果 |
|---|---|---|
| 渲染图 OCR 文本 | 8 个 prefab（7 张有文字） | 0 失败 |

示例（`Bag/PanelBag.prefab` 渲染图，两侧完全一致）：

```
背 包 （ 48 / 150 ） ÷ 任 务 ÷ 装 备 ÷ 材 料 ÷ 书 籍 非 绑 定 ÷ 限 时 背 包 扩 容 整 理 批 量 丢 弃
```

## 3. 明示边界（不静默降级）

- **需要 Windows 10+ 且已装 OCR 语言包**：`OcrEngine.TryCreateFromUserProfileLanguages()`
  为 null 或 PowerShell 调用失败时返回空串，并在 `ocr` 输出里给出 `ocrError` 字段
  （参考实现只写日志、静默返回空串）。
- **输入须为 PNG**：参考实现的 `_ensure_query_image_path` 用 PIL 可读任意格式；本实现只
  解码 PNG（`decodePng`），非 PNG 会明确报错。OCR 实际输入为 RGBA 像素，故 PNG 之外的
  格式需调用方先转换。
- 临时查询图目录：`PREFAB_PREVIEW_QUERY_IMAGE_DIR`（默认 `%TEMP%\prefab_preview_query_images`）。

## 4. 尚未移植

`screenshot_search` 的**视觉与文字打分主体**（内容裁剪、bHASH/dHASH、特征量化、
cosine/hamming 相似度、结构推断与关键词覆盖、候选收集与排序）尚未移植——
它与本项目的搜索索引链（`search_index`）耦合，且需逐条对齐 numpy/PIL 的数值口径，
属单独一轮工作。本文件只覆盖其中的 OCR。