#pragma once
// slice_text_info.h — 文本字段中的字体信息与文本块（对应 slice_exporter 的
// _collect_font_info / _collect_label_text_info / _collect_rich_text_info /
// _collect_outline_info / _collect_shadow_info）
#include "asset_index.h"
#include "prefab_tree.h"

namespace pr {

// _collect_font_info：字体族 / 系统字体标志 / 引用文件 → manifest 的 font 对象
ordered_json collectFontInfo(const ordered_json& compData, const AssetIndex& index);

// _collect_outline_info：cc.LabelOutline 组件 → {enabled,width,color}，无组件返回 null
ordered_json collectOutlineInfo(Node* node);
// _collect_shadow_info：cc.LabelShadow 组件 → {enabled,blur,offset,color}，无组件返回 null
ordered_json collectShadowInfo(Node* node);

// _collect_label_text_info：cc.Label 组件 → manifest 的 text 块（type=label）
ordered_json collectLabelTextInfo(Node* node, const ordered_json& compData, double canvasH,
                                  const AssetIndex& index);
// _collect_rich_text_info：cc.RichText 组件 → manifest 的 text 块（type=richtext）
ordered_json collectRichTextInfo(Node* node, const ordered_json& compData, double canvasH,
                                 const AssetIndex& index);

} // namespace pr