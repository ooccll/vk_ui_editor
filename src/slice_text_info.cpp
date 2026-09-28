// slice_text_info.cpp — 对应 slice_exporter._collect_font_info
#include "slice_text_info.h"

#include "font_names.h"
#include "font_resolve.h"
#include "json_util.h"

namespace pr {
namespace {

std::string strOfOrEmpty(const ordered_json& v) {
    return v.is_string() ? v.get<std::string>() : "";
}

std::string basenameOf(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

std::string stemOf(const std::string& name) {
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0) return name;
    return name.substr(0, dot);
}

// Python 的 `a or b or c`（空字符串为假）
std::string firstNonEmpty(std::initializer_list<std::string> values) {
    for (const std::string& v : values) {
        if (!v.empty()) return v;
    }
    return "";
}

} // namespace

ordered_json collectFontInfo(const ordered_json& compData, const AssetIndex& index) {
    const std::string fontPath = resolveFontRefPath(compData, index);
    const std::string fontFamily = strOfOrEmpty(pr::firstNonNull(compData, "_fontFamily", "_N$fontFamily"));
    const ordered_json& systemFlag = pr::firstNonNull(compData, "_isSystemFontUsed", "_N$isSystemFontUsed");
    const bool isSystemFont = systemFlag.is_null() ? true : pr::truthy(systemFlag);

    const std::string fontName = !fontPath.empty() ? basenameOf(fontPath) : fontFamily;
    const std::string postScriptName = !fontName.empty() ? stemOf(fontName) : "";

    const FontDisplayNames resolved = resolveFontDisplayNames(fontPath);
    const std::string englishName = firstNonEmpty({resolved.englishName, resolved.postScriptName,
                                                   postScriptName, fontFamily});
    const std::string localizedName = firstNonEmpty({resolved.localizedName, fontFamily,
                                                     resolved.englishName, fontName});

    ordered_json out = ordered_json::object();
    out["requested"] = firstNonEmpty({fontFamily, fontName});
    out["postScriptName"] = firstNonEmpty({resolved.postScriptName, postScriptName});
    out["displayName"] = firstNonEmpty({localizedName, englishName, fontName});
    out["family"] = firstNonEmpty({localizedName, fontFamily});
    out["style"] = "";
    out["englishName"] = englishName;
    out["localizedName"] = localizedName;
    out["englishNameCandidate"] = englishName;
    out["localizedNameCandidate"] = localizedName;
    out["fontPath"] = fontPath;
    out["isSystemFont"] = isSystemFont;
    return out;
}

} // namespace pr