// slice_text_info.cpp — 对应 slice_exporter 的 _collect_font_info 与文本块收集
#include "slice_text_info.h"

#include "font_names.h"
#include "font_resolve.h"
#include "json_util.h"
#include "py_semantics.h"
#include "rich_text_runs.h"
#include "slice_manifest.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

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

// renderer._strip_rich_tags：re.sub(r"</?[^>]+>", "", text)（需尖括号间至少 1 字符）。
// 与 search_index.cpp 的同名扫描等价，但此处为独立 TU，故本地实现。
std::string stripRichTags(const std::string& text) {
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '<') {
            const size_t j = text.find('>', i + 1);
            if (j != std::string::npos && j > i + 1) { i = j + 1; continue; }
        }
        out.push_back(text[i]);
        i++;
    }
    return out;
}

// _collect_outline_info / _collect_shadow_info 的颜色分量（Python _to_u8）
int u8Of(const ordered_json& v) {
    return toU8(v);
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
    out["fontPath"] = nativePathSlashes(fontPath);
    out["isSystemFont"] = isSystemFont;
    return out;
}

ordered_json collectOutlineInfo(Node* node) {
    Comp* outlineComp = node->getComponent("cc.LabelOutline");
    if (outlineComp == nullptr) return ordered_json();
    const ordered_json& data = outlineComp->json();
    const ordered_json& color = firstNonNull(data, "_color");
    const ordered_json colorObj = color.is_object() ? color : ordered_json::object();
    ordered_json out = ordered_json::object();
    out["enabled"] = boolMemberOr(data, "_enabled", true);
    out["width"] = pyFloatOr(member(data, "_width"), 0.0);
    out["color"] = rgbaToColorObject(u8Of(member(colorObj, "r")), u8Of(member(colorObj, "g")),
                                     u8Of(member(colorObj, "b")), u8Of(memberOr(colorObj, "a", ordered_json(255))));
    return out;
}

ordered_json collectShadowInfo(Node* node) {
    Comp* shadowComp = node->getComponent("cc.LabelShadow");
    if (shadowComp == nullptr) return ordered_json();
    const ordered_json& data = shadowComp->json();
    const ordered_json& offset = firstNonNull(data, "_offset");
    const ordered_json offsetObj = offset.is_object() ? offset : ordered_json::object();
    const ordered_json& color = firstNonNull(data, "_color");
    const ordered_json colorObj = color.is_object() ? color : ordered_json::object();
    ordered_json offsetOut = ordered_json::object();
    offsetOut["x"] = pyFloatOr(member(offsetObj, "x"), 0.0);
    offsetOut["y"] = pyFloatOr(member(offsetObj, "y"), 0.0);
    ordered_json out = ordered_json::object();
    out["enabled"] = boolMemberOr(data, "_enabled", true);
    out["blur"] = pyFloatOr(member(data, "_blur"), 0.0);
    out["offset"] = std::move(offsetOut);
    out["color"] = rgbaToColorObject(u8Of(member(colorObj, "r")), u8Of(member(colorObj, "g")),
                                     u8Of(member(colorObj, "b")), u8Of(memberOr(colorObj, "a", ordered_json(255))));
    return out;
}

namespace {

// _collect_label_text_info / _collect_rich_text_info 的公共骨架
ordered_json textBlockCommon(const char* type, Node* node, const ordered_json& compData,
                             double canvasH, const ordered_json& bounds,
                             const ordered_json& colorObj, const ordered_json& fontInfo,
                             double sizeValue) {
    ordered_json out = ordered_json::object();
    out["type"] = type;
    out["position"] = ordered_json::array({bounds["left"], bounds["top"]});
    out["size"] = sizeValue;
    out["width"] = roundDigits(node->worldRenderWidth, 3);
    out["height"] = roundDigits(node->worldRenderHeight, 3);
    out["kind"] = type;
    ordered_json justification = ordered_json::object();
    justification["horizontal"] =
        alignmentToText(intFieldOr(compData, "_N$horizontalAlign", "_horizontalAlign", 0));
    justification["vertical"] =
        alignmentToText(intFieldOr(compData, "_N$verticalAlign", "_verticalAlign", 1));
    out["justification"] = std::move(justification);
    out["leading"] = pyFloatOr(firstNonNull(compData, "_lineHeight", "_N$lineHeight"), 0.0);
    out["useAutoLeading"] = false;
    out["horizontalScale"] = roundDigits(std::fabs(node->worldScaleX) * 100.0, 3);
    out["verticalScale"] = roundDigits(std::fabs(node->worldScaleY) * 100.0, 3);
    out["antiAliasMethod"] = "";
    out["color"] = colorObj;
    out["font"] = fontInfo;
    (void)canvasH;
    return out;
}

ordered_json buildLabelRuns(const std::string& contents, const ordered_json& fontInfo,
                            double sizeValue, const ordered_json& colorObj,
                            bool fauxBold, bool fauxItalic, bool underline, bool strikeThru) {
    ordered_json runs = ordered_json::array();
    if (contents.empty()) return runs;
    ordered_json run = ordered_json::object();
    run["text"] = contents;
    run["font"] = normalizeFontInfo(fontInfo);
    run["size"] = sizeValue;
    run["color"] = cloneColorObject(colorObj);
    run["fauxBold"] = fauxBold;
    run["fauxItalic"] = fauxItalic;
    run["underline"] = underline;
    run["strikeThru"] = strikeThru;
    runs.push_back(std::move(run));
    return runs;
}

} // namespace

ordered_json collectLabelTextInfo(Node* node, const ordered_json& compData, double canvasH,
                                  const AssetIndex& index) {
    const ordered_json bounds = boundsToManifest(node, canvasH);
    const ordered_json colorObj = rgbaToColorObject(node->colorR, node->colorG, node->colorB, node->colorA);
    const ordered_json fontInfo = collectFontInfo(compData, index);
    const int overflowVal = intFieldOr(compData, "_N$overflow", "_overflow", 0);
    const bool enableWrap = boolField(compData, "_enableWrapText", "_N$enableWrapText");
    const std::string contents = strFieldOr(compData, "_N$string", "_string");
    const double sizeValue = numFieldOr(compData, "_fontSize", "_N$fontSize", 26.0);
    const bool fauxBold = boolField(compData, "_isBold", "_N$isBold");
    const bool fauxItalic = boolField(compData, "_isItalic", "_N$isItalic");
    const bool underline = boolField(compData, "_isUnderline", "_N$isUnderline");
    const bool strikeThru = boolField(compData, "_isStrikethrough", "_N$isStrikethrough");

    ordered_json out = textBlockCommon("label", node, compData, canvasH, bounds, colorObj, fontInfo, sizeValue);
    out["contents"] = contents;
    out["tracking"] = pyFloatOr(firstNonNull(compData, "_spacingX", "_N$spacingX"), 0.0);
    out["fauxBold"] = fauxBold;
    out["fauxItalic"] = fauxItalic;
    out["underline"] = underline;
    out["strikeThru"] = strikeThru;
    out["outline"] = collectOutlineInfo(node);
    out["shadow"] = collectShadowInfo(node);
    out["overflow"] = overflowVal;
    out["enableWrapText"] = enableWrap;
    out["figmaAutoWidth"] = overflowVal == 0;
    ordered_json inferredFrame = ordered_json::object();
    inferredFrame["x"] = bounds["left"];
    inferredFrame["y"] = bounds["top"];
    inferredFrame["width"] = bounds["width"];
    inferredFrame["height"] = bounds["height"];
    out["inferredFrame"] = std::move(inferredFrame);
    out["runs"] = buildLabelRuns(contents, fontInfo, sizeValue, colorObj, fauxBold, fauxItalic,
                                 underline, strikeThru);
    return out;
}

ordered_json collectRichTextInfo(Node* node, const ordered_json& compData, double canvasH,
                                 const AssetIndex& index) {
    const std::string raw = orEmpty(firstNonNull(compData, "_N$string", "_string"));
    const ordered_json bounds = boundsToManifest(node, canvasH);
    const ordered_json colorObj = rgbaToColorObject(node->colorR, node->colorG, node->colorB, node->colorA);
    const ordered_json fontInfo = collectFontInfo(compData, index);
    const double sizeValue = numFieldOr(compData, "_fontSize", "_N$fontSize", 24.0);

    ordered_json baseStyle = ordered_json::object();
    baseStyle["font"] = fontInfo;
    baseStyle["size"] = sizeValue;
    baseStyle["color"] = colorObj;
    baseStyle["fauxBold"] = false;
    baseStyle["fauxItalic"] = false;
    baseStyle["underline"] = false;
    baseStyle["strikeThru"] = false;
    const ordered_json runs = parseRichTextRuns(raw, baseStyle, nullptr);
    const int overflowVal = intFieldOr(compData, "_N$overflow", "_overflow", 0);
    const bool enableWrap = boolField(compData, "_enableWrapText", "_N$enableWrapText");

    ordered_json out = textBlockCommon("richtext", node, compData, canvasH, bounds, colorObj, fontInfo, sizeValue);
    out["contents"] = stripRichTags(raw);
    out["rawContents"] = raw;
    out["tracking"] = 0;
    out["fauxBold"] = false;
    out["fauxItalic"] = false;
    out["underline"] = false;
    out["strikeThru"] = false;
    out["outline"] = ordered_json();
    out["shadow"] = ordered_json();
    out["segments"] = runs;
    out["runs"] = runs;
    out["overflow"] = overflowVal;
    out["enableWrapText"] = enableWrap;
    out["figmaAutoWidth"] = overflowVal == 0;
    ordered_json inferredFrame = ordered_json::object();
    inferredFrame["x"] = bounds["left"];
    inferredFrame["y"] = bounds["top"];
    inferredFrame["width"] = bounds["width"];
    inferredFrame["height"] = bounds["height"];
    out["inferredFrame"] = std::move(inferredFrame);
    return out;
}

} // namespace pr