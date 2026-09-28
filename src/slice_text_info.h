#pragma once
// slice_text_info.h — 文本字段中的字体信息（对应 slice_exporter._collect_font_info）
#include "asset_index.h"
#include "prefab_tree.h"

namespace pr {

// _collect_font_info：字体族 / 系统字体标志 / 引用文件 → manifest 的 font 对象
ordered_json collectFontInfo(const ordered_json& compData, const AssetIndex& index);

} // namespace pr