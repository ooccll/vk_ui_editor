#pragma once
// font_resolve.h — 文本组件 → 字体文件 → 裸表（对应 renderer 的字体解析与 _get_font）
#include "asset_index.h"
#include "font_tables.h"

namespace pr {

struct Node;
struct DxFontSchemeStyle;
// Per-preview value, copied into background jobs; never changes prefab data.
struct PreviewFontOverride {
    std::string file;
    double offsetY = 0;
};
PreviewFontOverride resolveDxSchemeFont(const DxFontSchemeStyle& style, const std::string& assetsRoot,
                                       const PreviewFontOverride& slot = {});
void applyPreviewFontOverride(Node* root, const AssetIndex& index,
                              const PreviewFontOverride& font);

// _first_non_none(data, "_isSystemFontUsed", "_N$isSystemFontUsed", default=True) 的布尔值
bool textUsesSystemFont(const ordered_json& data);
std::string paintSystemFontFamily(const ordered_json& data, bool richText = false);

// _resolve_font_path：字体引用 uuid → 存在的文件路径（不存在或引用缺失时为空）
std::string resolveFontRefPath(const ordered_json& data, const AssetIndex& index);
// A resolved scheme replaces the manual resource, including an authored BMFont.
std::string resolveLabelFontRefPath(const Node& node, const ordered_json& data, const AssetIndex& index);
// _resolve_system_family_path：系统字体家族名 → 字体文件
std::string resolveSystemFamilyFile(const ordered_json& data);
// _usable_system_family_path：家族字体缺字时整标签回退（返回空串）
std::string resolveUsableSystemFamilyFile(const ordered_json& data, const std::string* localizedText = nullptr);

// 文本组件最终使用的字体文件（labelMode 时只接受 ttf/otf/ttc/otc 引用，对应
// _resolve_truetype_font_path；RichText 用 _resolve_font_path）
std::string textComponentFontFile(const ordered_json& data, const AssetIndex& index,
                                 bool labelMode, const std::string* localizedText = nullptr);

// renderer._resolve_truetype_font_path：只认 ttf/otf/ttc/otc 引用，**不做**系统字体族回退。
// 绘制路径复用已存 layout 时参考实现只调它（拿不到就落到 _get_font 的默认链），
// 与 _label_layout_for_node 的 `or _usable_system_family_path` 不是一回事。
std::string resolveTruetypeFontPath(const ordered_json& data, const AssetIndex& index);

struct FontHandle {
    const FontTables* tables = nullptr;   // nullptr 表示取不到任何可用字体（无法度量）
    std::string file;                     // 实际落到的字体文件
};

// _get_font：按 path 落到具体字体；不可用则走默认字体链
const FontHandle& acquireFont(const std::string& resolvedPath);

} // namespace pr
