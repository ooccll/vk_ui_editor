#pragma once
// rich_text_runs.h — 富文本 runs 解析与样式规范化（对应 slice_exporter.py 的
// _parse_rich_text_runs / _merge_text_runs / 颜色与字体信息辅助）
#include "prefab_cli.h"

namespace pr {

// html.unescape：数字实体完整支持；命名实体覆盖常见集合。
// 未覆盖的命名实体会被收集到 unknownEntities（**不静默**——调用方须显式处理）。
std::string htmlUnescape(const std::string& text, std::vector<std::string>* unknownEntities);

// _rgba_to_color_object
ordered_json rgbaToColorObject(int r, int g, int b, int a = 255);
// _to_u8
int toU8(const ordered_json& value);
// _clone_color_object
ordered_json cloneColorObject(const ordered_json& colorObj);
// _normalize_font_info
ordered_json normalizeFontInfo(const ordered_json& fontInfo);

// _parse_rich_text_runs：返回 runs 数组（已 merge）
ordered_json parseRichTextRuns(const std::string& rawText, const ordered_json& baseStyle,
                               std::vector<std::string>* unknownEntities = nullptr);

} // namespace pr