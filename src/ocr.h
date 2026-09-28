#pragma once
// ocr.h — 截图文字识别（对应 screenshot_search.extract_ocr_text / _normalize_spaces）
//
// 参考实现经 Python `winrt` 投影调用 Windows.Media.Ocr；本实现改由 PowerShell 走同一
// WinRT OCR 引擎（同 font_names 的子进程方式），因此文本与参考实现一致。
#include "prefab_cli.h"

namespace pr {

// 返回 _normalize_spaces(OCR 文本)。输入须为 PNG（参考实现会先转 RGBA 再 OCR，
// 本实现同样先解码为 RGBA 落临时 PNG）；失败时返回空串并把原因写入 err。
std::string extractOcrText(const std::string& imagePath, std::string& err);

// 对应 _normalize_spaces：把 \r \n 替换为空格后按空白切分再以单空格连接
std::string normalizeOcrSpaces(const std::string& text);

} // namespace pr