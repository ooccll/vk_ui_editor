// label_layout.cpp — 完整 LabelLayout（对应 label_texture.measure_label 的全部字段）
//
// 状态链只需要 width/height，但绘制（paint_label）还需要每行位置、left/top、
// flags、outline/shadow 与画布尺寸，故把 measure_label 完整移植到本文件。
#include "text_label.h"
#include "dx_text_catalog.h"
#include "math_match.h"
#include "json_util.h"
#include "text_common.h"

#include <algorithm>
#include <cmath>

namespace pr {

namespace {

constexpr double kPiLabel = 3.14159265358979323846;

// label_texture.value：_N$name 优先，其次 _name，都缺/为 null 时用默认值
ordered_json labelValue(const ordered_json& data, const char* name, const ordered_json& def) {
    const std::string prefixed = std::string("_N$") + name;
    const std::string plain = std::string("_") + name;
    auto it = data.find(prefixed);
    if (it != data.end() && !it->is_null()) return *it;
    it = data.find(plain);
    if (it != data.end() && !it->is_null()) return *it;
    return def;
}

double labelNumber(const ordered_json& data, const char* name, double def) {
    return numOr(labelValue(data, name, ordered_json(def)), def);
}

// label_texture.rgba：(data or {}).get(key, default) 逐通道 clamp 到 0..255、round 平局取偶
void rgbaOf(const ordered_json& data, const int defaults[4], int out[4]) {
    const char* keys[4] = {"r", "g", "b", "a"};
    for (int i = 0; i < 4; i++) {
        double value = static_cast<double>(defaults[i]);
        if (data.is_object()) {
            auto it = data.find(keys[i]);
            if (it != data.end() && it->is_number()) value = it->get<double>();
        }
        out[i] = static_cast<int>(std::nearbyint(std::clamp(value, 0.0, 255.0)));
    }
}

// label_texture._shadow_extension
double shadowExtension(double extra, double offset) {
    const double half = extra / 2.0;
    if (-offset > half) return extra;
    if (half > offset) return half - offset;
    return 0.0;
}

} // namespace

LabelLayout measureLabel(const ordered_json& labelData, const ordered_json& outlineData,
                         bool hasOutline, const ordered_json& shadowData, bool hasShadow,
                         double nodeWidth, double nodeHeight, const FontTables* tables,
                         const DxFontSchemeStyle* scheme, const std::string* displayText) {
    LabelLayout out;
    const std::string rawText = displayText ? *displayText
        : strOr(labelValue(labelData, "string", ordered_json("")), "");

    const double requestedSize = scheme ? scheme->fontSize
                                        : std::max(1.0, labelNumber(labelData, "fontSize", 26.0));
    double requestedHeight = labelNumber(labelData, "lineHeight", requestedSize);
    if (requestedHeight == 0.0) requestedHeight = requestedSize;
    const int overflow = effectiveLabelOverflow(labelData);
    const bool wrap = overflow == 3
        || ((overflow == 1 || overflow == 2)
            && truthy(labelValue(labelData, "enableWrapText", ordered_json(false))));
    const int flags = intOr(member(labelData, "_styleFlags"), 0);

    double outlineWidth = 0.0;
    int outlineColor[4] = {0, 0, 0, 255};
    if (scheme) {
        if (scheme->outline) {
            outlineWidth = scheme->outline->width;
            std::copy(scheme->outline->color.begin(), scheme->outline->color.end(), outlineColor);
        }
    } else if (hasOutline) {
        outlineWidth = std::max(0.0, numOr(member(outlineData, "_width"), 0.0));
        const int outlineDefaults[4] = {0, 0, 0, 255};
        rgbaOf(member(outlineData, "_color"), outlineDefaults, outlineColor);
    }

    double left = outlineWidth, right = outlineWidth;
    double top = outlineWidth, bottom = outlineWidth;
    LabelShadow shadow;
    if (scheme) {
        const auto& cacheMode = firstNonNull(labelData, "_N$cacheMode", "_cacheMode");
        hasShadow = scheme->shadow.has_value() && intOr(cacheMode, 0) != 2;
        if (hasShadow) {
            shadow.dx = scheme->shadow->size;
            shadow.dy = -scheme->shadow->size;
            shadow.blur = 0;
            std::copy(scheme->shadow->color.begin(), scheme->shadow->color.end(), shadow.color);
        }
    } else if (hasShadow) {
        const ordered_json& offset = member(shadowData, "_offset");
        shadow.dx = numOr(member(offset, "x"), 2.0);
        shadow.dy = numOr(member(offset, "y"), 2.0);
        shadow.blur = std::max(0.0, numOr(member(shadowData, "_blur"), 2.0));
        const int shadowDefaults[4] = {0, 0, 0, 255};
        rgbaOf(member(shadowData, "_color"), shadowDefaults, shadow.color);
    }
    if (hasShadow) {
        const double extent = shadow.blur + outlineWidth;
        left = std::max(outlineWidth, extent - shadow.dx);
        right = std::max(outlineWidth, extent + shadow.dx);
        top = std::max(outlineWidth, extent + shadow.dy);
        bottom = std::max(outlineWidth, extent - shadow.dy);
    }
    // math.radians(12) 是 12 * (pi/180)（CPython 的 degToRad 常量），
    // 不能写成 (12*pi)/180——两者差 1ulp，tan 后再差 1ulp，会翻像素。
    const double italicWidth = (flags & 2) != 0
        ? requestedSize * msTan(12.0 * (kPiLabel / 180.0)) : 0.0;
    right += italicWidth;

    const double boxWidth = std::max(0.0, nodeWidth);
    const double boxHeight = std::max(0.0, nodeHeight);
    if (tables == nullptr) return out;   // measured = false

    out.paddingLeft = left;
    out.paddingTop = top;
    out.paddingRight = right;
    out.paddingBottom = bottom;
    out.flags = flags;
    out.outlineWidth = outlineWidth;
    for (int i = 0; i < 4; ++i) out.outlineColor[i] = outlineColor[i];
    out.hasShadow = hasShadow;
    out.shadow = shadow;
    // The engine stores the underline width in pixels; zero selects fontSize / 8.
    const double underline = numOr(member(labelData, "_underlineHeight"), 0.0);
    out.underlineHeight = underline == 0.0 ? requestedSize / 8.0 : underline;
    out.measured = true;

    if (verticalLabelEnabled(labelData)) {
        const auto codepoints = utf8ToCodepoints(rawText);
        std::vector<VerticalLabelGlyph> glyphs;
        std::vector<std::string> textByCodepoint;
        glyphs.reserve(codepoints.size());
        textByCodepoint.reserve(codepoints.size());
        const FontMeasure measure{tables, requestedSize};
        for (const uint32_t cp : codepoints) {
            auto character = codepointsToUtf8({cp});
            const double width = cp == '\n' || cp == '\r' ? 0 : measure(character);
            glyphs.push_back({cp, width});
            textByCodepoint.push_back(std::move(character));
        }
        auto layout = layoutVerticalLabel(glyphs, readVerticalLabelOptions(labelData, boxWidth, boxHeight, requestedSize));
        out.vertical = true;
        out.clipVerticalContent = overflow != 0;
        out.verticalColumns = std::move(layout.columns);
        out.verticalContentWidth = layout.desiredWidth;
        out.verticalContentHeight = layout.desiredHeight;
        out.fontSize = requestedSize * layout.scale;
        out.lineStep = out.fontSize;
        out.underlineHeight *= layout.scale;
        out.width = layout.width;
        out.height = layout.height;
        out.canvasWidth = std::max(1.0, std::ceil(out.width + left + right));
        out.canvasHeight = std::max(1.0, std::ceil(out.height + top + bottom));
        out.left = -left;
        out.top = -top;
        for (size_t i = 0; i < glyphs.size(); ++i) {
            const auto& cell = layout.letters[i];
            if (!cell.valid) continue;
            const double advance = glyphs[i].width * layout.scale;
            // Canvas textAlign=center places the left pen half an advance from the cell center.
            out.positions.emplace_back(left + cell.x + (cell.width - advance) / 2.0,
                                       top + cell.y + out.fontSize * 0.87);
            out.lines.push_back(std::move(textByCodepoint[i]));
            out.widths.push_back(advance);
        }
        return out;
    }

    const std::string text = normalizeNewlines(rawText);
    auto linesAt = [&](double size, std::vector<std::string>& lines,
                       std::vector<double>& widths, long& step) {
        const FontMeasure measure{tables, size};
        lines = wrap ? wrapLabelText(text, measure, boxWidth) : splitLines(text);
        widths.clear();
        widths.reserve(lines.size());
        for (const std::string& line : lines) widths.push_back(measure(line));
        step = std::max<long>(1, static_cast<long>(requestedHeight * size / requestedSize));
    };

    double size = requestedSize;
    std::vector<std::string> lines;
    std::vector<double> widths;
    long step = 1;
    linesAt(size, lines, widths, step);

    if (overflow == 2) {
        if (wrap) {
            double low = 1.0;
            double high = requestedSize + 1.0;
            while (low < high) {
                const double mid = std::floor((low + high + 1.0) / 2.0);
                std::vector<std::string> candidate;
                std::vector<double> candidateWidths;
                long candidateStep = 1;
                linesAt(mid, candidate, candidateWidths, candidateStep);
                if (static_cast<double>(candidate.size()) * static_cast<double>(candidateStep)
                    <= boxHeight) {
                    low = mid;
                } else {
                    high = mid - 1.0;
                }
            }
            size = low;
        } else {
            const double maxWidth = widths.empty()
                ? 0.0 : *std::max_element(widths.begin(), widths.end());
            const double available = std::max(0.0, boxWidth - left - right);
            const double ratio = std::min({1.0,
                available / std::max(1.0, maxWidth),
                boxHeight / std::max(1.0, static_cast<double>(lines.size())
                                          * static_cast<double>(step))});
            size = std::max(1.0, static_cast<double>(static_cast<int>(requestedSize * ratio)));
        }
        linesAt(size, lines, widths, step);
    }

    double canvasWidth = boxWidth;
    double canvasHeight = boxHeight;
    double outWidth = boxWidth;
    double outHeight = boxHeight;
    if (!lines.empty() && overflow == 0) {
        const double maxWidth = widths.empty()
            ? 0.0 : *std::max_element(widths.begin(), widths.end());
        const double measuredWidth = roundHalfUp2(maxWidth);
        const double measuredHeight = static_cast<double>(lines.size()) * static_cast<double>(step);
        outWidth = measuredWidth + outlineWidth * 2.0 + italicWidth;
        outHeight = measuredHeight + outlineWidth * 2.0;
        canvasWidth = measuredWidth + left + right;
        canvasHeight = measuredHeight + top + bottom;
    } else if (!lines.empty() && overflow == 3) {
        const double measuredHeight = static_cast<double>(lines.size()) * static_cast<double>(step);
        outHeight = measuredHeight + outlineWidth * 2.0;
        canvasHeight = measuredHeight + top + bottom;
    }
    if (text.empty()) {
        lines.clear();
        widths.clear();
    }

    const int alignmentX = static_cast<int>(labelNumber(labelData, "horizontalAlign", 0.0));
    const int alignmentY = static_cast<int>(labelNumber(labelData, "verticalAlign", 0.0));
    const double textHeight = std::max(0.0, static_cast<double>(lines.size()) - 1.0)
                            * static_cast<double>(step) + size;
    const double freeY = canvasHeight - top - bottom - textHeight;
    const double baseline = top + size * 0.87
        + (alignmentY == 0 ? 0.0 : (alignmentY == 2 ? freeY : freeY / 2.0));
    const double availableWidth = canvasWidth - left - right;
    for (size_t i = 0; i < widths.size(); i++) {
        const double freeX = availableWidth - widths[i];
        const double x = left + (alignmentX == 0 ? 0.0 : (alignmentX == 2 ? freeX : freeX / 2.0));
        out.positions.emplace_back(
            x, baseline + static_cast<double>(i) * static_cast<double>(step));
    }

    const double pixelW = std::max(1.0, static_cast<double>(static_cast<int>(canvasWidth)));
    const double pixelH = std::max(1.0, static_cast<double>(static_cast<int>(canvasHeight)));
    const double extraX = hasShadow ? shadowExtension(pixelW - outWidth, shadow.dx) : 0.0;
    const double extraY = hasShadow ? shadowExtension(pixelH - outHeight, shadow.dy) : 0.0;

    out.lines = std::move(lines);
    out.widths = std::move(widths);
    out.fontSize = size;
    out.lineStep = static_cast<double>(step);
    out.width = outWidth;
    out.height = outHeight;
    out.canvasWidth = canvasWidth;
    out.canvasHeight = canvasHeight;
    out.left = -extraX;
    out.top = outHeight + extraY - pixelH;
    return out;
}

void applyWrapLabelLayout(LabelLayout& label, const WrapLabelLayout& wrap) {
    label.width = wrap.width;
    label.height = wrap.height;
    label.canvasWidth = std::max(1.0, std::ceil(wrap.width + label.paddingLeft + label.paddingRight));
    label.canvasHeight = std::max(1.0, std::ceil(wrap.height + label.paddingTop + label.paddingBottom));
    label.left = -label.paddingLeft;
    label.top = -label.paddingTop;
    label.lines.clear();
    label.widths.clear();
    label.positions.clear();
    for (const auto& line : wrap.lines) {
        label.lines.push_back(line.text);
        label.widths.push_back(line.width);
        label.positions.emplace_back(label.paddingLeft + line.x,
                                     label.paddingTop + line.y + label.fontSize * 0.87);
    }
}

} // namespace pr
