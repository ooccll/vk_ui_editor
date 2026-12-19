// text_prepare.cpp — 文本自有尺寸刷新（对应 renderer.prepare_text_layout / refresh_auto_label_sizes）
#include "text_prepare.h"
#include "bmfont.h"
#include "dx_text_catalog.h"
#include "font_resolve.h"
#include "json_util.h"
#include "layout_component.h"
#include "layout_trace.h"
#include "text_label.h"
#include "text_rich.h"
#include "vertical_label_layout.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace pr {

namespace {

std::string toLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size()
        && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// renderer.prepare_text_layout 的字体缺失提示：只看本节点自己的组件（树遍历由调用方递归提供）
void reportMissingFonts(Node* node, const AssetIndex& index, TextRefresh& refresh) {
    Comp* comps[2] = {node->label(), node->richText()};
    for (Comp* comp : comps) {
        if (comp == nullptr || textUsesSystemFont(comp->json())
            || (comp->type == "cc.Label" && node->labelFontScheme)) continue;
        const ordered_json& ref = firstNonNull(comp->json(), "_N$file", "_font", "_N$font");
        const std::string uuid = ref.is_object() ? strOr(member(ref, "__uuid__"), "") : "";
        if (uuid.empty()) continue;
        if (!resolveFontRefPath(comp->json(), index).empty()) continue;
        Diagnostic d("warning", "font-unresolved", "text-measure",
                     "[Font] 引用字体无法解析，节点 " + node->name + " 使用系统回退: " + uuid);
        d.sourceObjectIndex = node->idx;
        d.componentType = comp->type;
        d.componentIndex = componentListIndex(node, comp);
        d.sourceComponentIndex = comp->sourceIndex;
        d.details = ordered_json::object();
        d.details["uuid"] = uuid;
        refresh.report(d);
    }
}

void refreshLabelEllipsis(Node& node, Comp& label, const AssetIndex& index, TextRefresh& refresh) {
    if (node.labelEllipsis) {
        node.labelEllipsis.reset();
        node.labelLayout.reset();
        node.hasLabelLayout = false;
    }
    if (node.width <= 0 || node.height <= 0) return;

    const auto& data = label.json();
    const bool autoEtc = firstNonNull(data, "_autoEtc", "_N$autoEtc", "autoEtc") == true;
    const bool autoTip = firstNonNull(data, "_autoTip", "_N$autoTip", "autoTip") == true;
    if ((!autoEtc && !autoTip) || verticalLabelEnabled(data) || effectiveLabelOverflow(data) != 1 ||
        firstNonNull(data, "_enableWrapText", "_N$enableWrapText", "enableWrapText") != false) return;

    auto text = node.effectiveText(label);
    if (text.empty() || text.find_first_of("\r\n") != std::string::npos) return;
    const auto fontPath = resolveLabelFontRefPath(node, data, index);
    if (fontPath.empty()) return;
    const auto extension = toLower(u8path(fontPath).extension().u8string());
    static const auto ellipsis = codepointsToUtf8({0x2026});
    constexpr char dots[] = "...";

    std::optional<std::string> display;
    if (extension == ".fnt") {
        const auto font = loadBmFont(fontPath, refresh.atlas);
        if (!font || font->chars.empty() || font->pages.empty()) return;
        const auto marker = font->chars.find(0x2026);
        const bool hasEllipsis = marker != font->chars.end() && marker->second.width > 0 && marker->second.height > 0 &&
            font->pages.count(marker->second.page) != 0;
        const double size = numOr(firstNonNull(data, "_fontSize", "_N$fontSize"), 26.0);
        const double spacing = numOr(firstNonNull(data, "_spacingX", "_N$spacingX"), 0.0);
        display = ellipsizeLabel(text, node.width, hasEllipsis ? ellipsis : dots,
            [&](const std::string& line) { return bmFontLineAdvance(*font, line, size, spacing); });
    } else if (extension == ".ttf" || node.labelFontScheme) {
        const auto& displayedFont = node.previewFontFile.empty() ? fontPath : node.previewFontFile;
        const auto* tables = loadFontTables(displayedFont);
        if (!tables) return;
        const double size = node.labelFontScheme ? node.labelFontScheme->fontSize
            : std::max(1.0, numOr(firstNonNull(data, "_N$fontSize", "_fontSize"), 26.0));
        display = ellipsizeLabel(text, node.width, fontCoversText(*tables, ellipsis) ? ellipsis : dots,
                                 FontMeasure{tables, size});
    }
    if (!display) return;

    auto result = std::make_shared<DxLabelEllipsis>();
    result->displayText = std::move(*display);
    if (autoTip) result->tip = std::move(text);
    node.labelEllipsis = std::move(result);
    node.labelLayout.reset();
    node.hasLabelLayout = false;
}

// renderer._label_layout_for_node 的度量部分
bool measureLabelSize(Node* node, const AssetIndex& index, TextRefresh& refresh, LabelLayout& out,
                      std::string* fontFileOut = nullptr) {
    Comp* label = node->label();
    if (label == nullptr) return false;
    Comp* outline = node->getEnabledComponent("cc.LabelOutline");
    Comp* shadow = node->getEnabledComponent("cc.LabelShadow");
    // cacheMode == 2 时参考实现会丢弃 shadow
    const ordered_json& cacheMode = firstNonNull(label->json(), "_N$cacheMode", "_cacheMode");
    if (shadow != nullptr && !cacheMode.is_null() && static_cast<int>(numOr(cacheMode, 0.0)) == 2) {
        shadow = nullptr;
    }
    // 组件数据、方案和盒子尺寸共同决定本次布局期间的测量结果。
    const auto key = std::make_tuple(static_cast<const void*>(label->data),
                                     static_cast<const void*>(outline != nullptr ? outline->data : nullptr),
                                     static_cast<const void*>(shadow != nullptr ? shadow->data : nullptr),
                                     static_cast<const void*>(node->labelFontScheme.get()),
                                     node->labelDisplayOverride(*label), node->width, node->height);
    auto cached = refresh.labelMeasureCache.find(key);
    if (cached != refresh.labelMeasureCache.end()) {
        out = cached->second.first;
        if (fontFileOut != nullptr) *fontFileOut = cached->second.second;
        return out.measured;
    }
    const std::string fontFile = node->previewFontFile.empty()
        ? textComponentFontFile(label->json(), index, true, node->localizedTextFor(*label))
        : node->previewFontFile;
    const FontHandle& handle = acquireFont(fontFile);
    if (handle.tables == nullptr) {
        Diagnostic d("warning", "font-unavailable", "text-measure",
                     "[Font] 无可用字体文件，节点 " + node->name + " 的 Label 尺寸未计算");
        d.sourceObjectIndex = node->idx;
        d.componentType = label->type;
        d.componentIndex = componentListIndex(node, label);
        d.sourceComponentIndex = label->sourceIndex;
        refresh.report(d);
        return false;
    }
    if (fontFileOut != nullptr) *fontFileOut = handle.file;
    out = measureLabel(label->json(), outline != nullptr ? outline->json() : ordered_json(),
                       outline != nullptr, shadow != nullptr ? shadow->json() : ordered_json(),
                       shadow != nullptr, node->width, node->height, handle.tables,
                       node->labelFontScheme.get(), node->labelDisplayOverride(*label));
    if (out.measured) {
        refresh.labelMeasureCache.emplace(key, std::make_pair(out, handle.file));
    }
    return out.measured;
}

// renderer._rich_layout_for_node
bool measureRichTextLayout(Node* node, const AssetIndex& index, TextRefresh& refresh,
                           RichLayout& out) {
    Comp* rich = node->richText();
    if (rich == nullptr) return false;
    // 命中缓存：组件数据对象与节点颜色都不变 → 度量结果相同（成功路径无诊断）。
    const auto key = std::make_tuple(static_cast<const void*>(rich->data), node->localizedTextFor(*rich),
                                     node->colorR, node->colorG, node->colorB, node->colorA);
    auto cached = refresh.richMeasureCache.find(key);
    if (cached != refresh.richMeasureCache.end()) {
        out = cached->second;
        return true;
    }
    const ordered_json& data = rich->json();
    const std::string fontFile = node->previewFontFile.empty()
        ? textComponentFontFile(data, index, false, node->localizedTextFor(*rich))
        : node->previewFontFile;
    const FontHandle& handle = acquireFont(fontFile);
    if (handle.tables == nullptr) {
        Diagnostic d("warning", "font-unavailable", "text-measure",
                     "[Font] 无可用字体文件，节点 " + node->name + " 的 RichText 尺寸未计算");
        d.sourceObjectIndex = node->idx;
        d.componentType = rich->type;
        d.componentIndex = componentListIndex(node, rich);
        d.sourceComponentIndex = rich->sourceIndex;
        refresh.report(d);
        return false;
    }
    const ordered_json& fontSizeValue = firstNonNull(data, "_N$fontSize", "_fontSize");
    const double fontSize = std::max(1.0, fontSizeValue.is_null() ? 24.0 : numOr(fontSizeValue, 24.0));
    const ordered_json& lineHeightValue = firstNonNull(data, "_N$lineHeight", "_lineHeight");
    double lineHeight = lineHeightValue.is_null() ? fontSize : numOr(lineHeightValue, fontSize);
    if (lineHeight == 0.0) lineHeight = fontSize;
    const ordered_json& maxWidthValue = firstNonNull(data, "_N$maxWidth", "_maxWidth");
    const double maxWidth = maxWidthValue.is_null() ? 0.0 : numOr(maxWidthValue, 0.0);
    const ordered_json& alignValue = firstNonNull(data, "_N$horizontalAlign", "_horizontalAlign");
    const int align = alignValue.is_null() ? 0 : static_cast<int>(numOr(alignValue, 0.0));
    const ordered_json& atlas = firstNonNull(data, "_N$imageAtlas", "_imageAtlas");
    const std::string atlasUuid = atlas.is_object() ? strOr(member(atlas, "__uuid__"), "") : "";
    const std::string text = node->effectiveText(*rich);

    RichStyle style;
    style.size = fontSize;
    style.colorR = node->colorR;
    style.colorG = node->colorG;
    style.colorB = node->colorB;
    style.colorA = node->colorA;

    AtlasResolver resolver;
    if (!atlasUuid.empty()) {
        resolver = [&index, atlasUuid](const std::string& name) -> AtlasFrame {
            AtlasFrame frame;
            const SpriteMeta* info = index.resolveAtlasFrame(atlasUuid, name);
            if (info == nullptr) return frame;
            if (info->width <= 0.0 || info->height <= 0.0) return frame;
            std::string texturePath = index.resolveTexturePath(info->rawTextureUuid);
            if (texturePath.empty()) {
                const size_t dot = info->plist.find_last_of('.');
                texturePath = dot == std::string::npos ? info->plist : info->plist.substr(0, dot);
                texturePath += ".png";
            }
            std::error_code ec;
            if (!fs::is_regular_file(u8path(texturePath), ec)) return frame;
            frame.found = true;
            // rotated 帧裁剪后会旋转 90°，宽高互换
            frame.width = info->rotated ? info->height : info->width;
            frame.height = info->rotated ? info->width : info->height;
            return frame;
        };
    }
    out = layoutRichText(text, style, handle.tables, maxWidth, lineHeight, align, resolver);
    refresh.richMeasureCache.emplace(key, out);
    return true;
}

bool refreshBmFontSize(Node* node, const AssetIndex& index, TextRefresh& refresh) {
    Comp* label = node->label();
    if (label == nullptr) return false;
    const std::string fontPath = resolveFontRefPath(label->json(), index);
    if (!endsWith(toLower(fontPath), ".fnt")) return false;

    const auto font = loadBmFont(fontPath, refresh.atlas);
    if (font == nullptr) {
        Diagnostic d("warning", "font-unavailable", "text-measure",
                     "[Font] 无法读取位图字体，节点 " + node->name + " 的尺寸未计算");
        d.sourceObjectIndex = node->idx;
        d.componentType = label->type;
        d.componentIndex = componentListIndex(node, label);
        d.sourceComponentIndex = label->sourceIndex;
        refresh.report(d);
        return false;
    }
    const ordered_json& data = label->json();
    BmFontLayoutOptions options;
    options.fontSize = numOr(firstNonNull(data, "_N$fontSize", "_fontSize"), 0.0);
    options.lineHeight = numOr(firstNonNull(data, "_N$lineHeight", "_lineHeight"), 0.0);
    options.spacingX = numOr(firstNonNull(data, "_N$spacingX", "_spacingX"), 0.0);
    options.boxWidth = node->width;
    options.boxHeight = node->height;
    options.horizontalAlign = intOr(firstNonNull(data, "_N$horizontalAlign", "_horizontalAlign"), 0);
    options.verticalAlign = intOr(firstNonNull(data, "_N$verticalAlign", "_verticalAlign"), 0);
    options.overflow = effectiveLabelOverflow(data);
    options.enableWrapText = truthy(firstNonNull(data, "_N$enableWrapText", "_enableWrapText"));
    applyVerticalBmFontOptions(data, options);
    const bool autoWidth = options.vertical && (options.overflow == 0 || options.overflow == 5);
    const bool autoHeight = options.vertical ? options.overflow == 0 : options.overflow == 3;
    if (!autoWidth && !autoHeight) return false;

    BmFontLayout layout;
    if (!measureBmFontText(*font, node->effectiveText(*label), options, layout)) return false;
    bool changed = false;
    const auto refreshAxis = [&](const char* axis, double& current, double measured) {
        const double nextValue = std::max(0.0, measured);
        changed |= std::fabs(current - nextValue) > 1e-9;
        traceLayoutWrite(node->idx, axis, "bmfont-measure", "cc.Label", label->sourceIndex,
                         "_N$overflow", current, nextValue);
        current = nextValue;
    };
    if (autoWidth) refreshAxis("width", node->width, layout.contentWidth);
    if (autoHeight) refreshAxis("height", node->height, layout.contentHeight);
    return changed;
}

} // namespace

int componentListIndex(const Node* node, const Comp* comp) {
    if (node == nullptr || comp == nullptr) return -1;
    for (size_t i = 0; i < node->comps.size(); i++) {
        if (&node->comps[i] == comp) return static_cast<int>(i);
    }
    return -1;
}

void prepareTextLayout(Node* root, const AssetIndex& index, TextRefresh& refresh) {
    for (Node* child : root->children) prepareTextLayout(child, index, refresh);
    root->wrapLabelLayout.reset();
    root->wrapLabelMetrics.reset();
    reportMissingFonts(root, index, refresh);

    Comp* rich = root->richText();
    if (rich != nullptr) {
        // RichText 刷新受 enabledInHierarchy 门控，与 Label 的强制刷新不同
        bool activeInHierarchy = true;
        for (Node* ancestor = root; ancestor != nullptr; ancestor = ancestor->parent) {
            if (!ancestor->active) { activeInHierarchy = false; break; }
        }
        if (!activeInHierarchy) {
            root->richLayout = nullptr;
            return;
        }
        RichLayout layout;
        if (!measureRichTextLayout(root, index, refresh, layout)) return;
        traceLayoutWrite(root->idx, "width", "text-measure", "cc.RichText", rich->sourceIndex,
                         "_N$maxWidth", root->width, layout.width);
        traceLayoutWrite(root->idx, "height", "text-measure", "cc.RichText", rich->sourceIndex,
                         "_N$maxWidth", root->height, layout.height);
        root->richLayout = std::make_shared<RichLayout>(std::move(layout));
        root->width = root->richLayout->width;
        root->height = root->richLayout->height;
        return;
    }
    Comp* label = root->label();
    if (label == nullptr) return;

    const auto& data = label->json();
    const std::string text = root->displayedLabelText(*label);
    const int overflow = effectiveLabelOverflow(data);
    if (text.empty() && (overflow == 1 || overflow == 2)) return;
    const bool inlineLabel = index.paths().isHd && overflow == 0 && !verticalLabelEnabled(data)
        && root->parent && usesDxWrapLayout(*root->parent);
    const auto fontPath = resolveLabelFontRefPath(*root, data, index);
    if (endsWith(toLower(fontPath), ".fnt")) {
        if (inlineLabel) {
            const auto font = loadBmFont(fontPath, refresh.atlas);
            const double size = numOr(firstNonNull(data, "_fontSize", "_N$fontSize"), 26);
            if (font && font->fontSize > 0 && size > 0 && !font->chars.empty() && !font->pages.empty()) {
                const double spacing = numOr(firstNonNull(data, "_spacingX", "_N$spacingX"), 0);
                const double declaredHeight = numOr(firstNonNull(data, "_N$lineHeight", "_lineHeight"), 0);
                const double height = declaredHeight != 0 ? declaredHeight
                    : font->lineHeight > 0 ? font->lineHeight * size / font->fontSize : size;
                root->wrapLabelMetrics = std::make_shared<WrapLabelMetrics>(WrapLabelMetrics{
                    height, [font, size, spacing](const std::string& line) {
                        return bmFontInlineAdvance(*font, line, size, spacing);
                    }});
                root->labelLayout.reset();
                root->hasLabelLayout = false;
            }
        }
        refreshBmFontSize(root, index, refresh);
        return;
    }

    LabelLayout layout;
    std::string fontFile;
    if (!measureLabelSize(root, index, refresh, layout, &fontFile)) return;
    root->hasLabelLayout = true;
    // 绘制路径（paintLabel）需要完整 layout 与实际字体文件，状态链只用 width/height
    root->labelFontFile = fontFile;
    if (inlineLabel) {
        const FontMeasure measure{acquireFont(fontFile).tables, layout.fontSize};
        root->wrapLabelMetrics = std::make_shared<WrapLabelMetrics>(WrapLabelMetrics{layout.lineStep, measure});
    }
    std::shared_ptr<LabelLayout> stored = std::make_shared<LabelLayout>(std::move(layout));
    traceLayoutWrite(root->idx, "width", "text-measure", "cc.Label", label->sourceIndex,
                     "_N$overflow", root->width, stored->width);
    traceLayoutWrite(root->idx, "height", "text-measure", "cc.Label", label->sourceIndex,
                     "_N$overflow", root->height, stored->height);
    root->width = stored->width;
    root->height = stored->height;
    root->labelLayout = std::move(stored);
}

bool labelLayoutForNode(Node* node, const AssetIndex& index, TextRefresh& refresh,
                        LabelLayout& layout, std::string& fontFile) {
    fontFile.clear();
    if (!measureLabelSize(node, index, refresh, layout, &fontFile)) return false;
    if (node->wrapLabelLayout) applyWrapLabelLayout(layout, *node->wrapLabelLayout);
    return true;
}

void refreshDxLabelEllipsis(Node* root, const AssetIndex& index, TextRefresh& refresh) {
    if (!root || !index.paths().isHd) return;
    for (auto* child : root->children) refreshDxLabelEllipsis(child, index, refresh);
    auto* label = root->label();
    if (!label) {
        root->labelEllipsis.reset();
        return;
    }

    // Label CLAMP never changes node dimensions. The renderer may recompute lazily,
    // but build its final layout here so bounds and text facts share its padding.
    const bool previouslyTruncated = static_cast<bool>(root->labelEllipsis);
    refreshLabelEllipsis(*root, *label, index, refresh);
    if ((!previouslyTruncated && !root->labelEllipsis)
        || endsWith(toLower(resolveLabelFontRefPath(*root, label->json(), index)), ".fnt")) return;

    TextRefresh measurement;
    measurement.diagnostics = refresh.diagnostics;
    LabelLayout layout;
    std::string fontFile;
    if (!measureLabelSize(root, index, measurement, layout, &fontFile)) return;
    root->labelFontFile = std::move(fontFile);
    root->hasLabelLayout = true;
    root->labelLayout = std::make_shared<LabelLayout>(std::move(layout));
}

bool refreshAutoLabelSizes(Node* root, const AssetIndex& index, TextRefresh& refresh) {
    bool changed = false;
    for (Node* child : root->children) {
        if (refreshAutoLabelSizes(child, index, refresh)) changed = true;
    }
    Comp* label = root->label();
    if (label == nullptr || root->wrapLabelLayout) return changed;
    const int overflow = effectiveLabelOverflow(label->json());
    if (overflow != 0 && overflow != 3 && overflow != 5) {
        return changed;
    }
    if (endsWith(toLower(resolveLabelFontRefPath(*root, label->json(), index)), ".fnt")) {
        return refreshBmFontSize(root, index, refresh) || changed;
    }
    LabelLayout layout;
    std::string fontFile;
    if (!measureLabelSize(root, index, refresh, layout, &fontFile)) return changed;
    if (root->width != layout.width || root->height != layout.height) changed = true;
    traceLayoutWrite(root->idx, "width", "auto-label", "cc.Label", label->sourceIndex,
                     "_N$overflow", root->width, layout.width);
    traceLayoutWrite(root->idx, "height", "auto-label", "cc.Label", label->sourceIndex,
                     "_N$overflow", root->height, layout.height);
    root->hasLabelLayout = true;
    root->width = layout.width;
    root->height = layout.height;
    if (!root->labelLayout || root->labelLayout->width != root->width ||
        root->labelLayout->height != root->height) {
        root->labelFontFile = std::move(fontFile);
        root->labelLayout = std::make_shared<LabelLayout>(std::move(layout));
    }
    return changed;
}

} // namespace pr
