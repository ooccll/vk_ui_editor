#pragma once
// Creator's vertical-layout.js uses upright code points in em-height cells.
// Coordinates are logical pixels relative to the top-left of the content box.
#include "json_util.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace pr {

struct VerticalLabelGlyph {
    uint32_t codepoint;
    double width;
};

struct VerticalLabelOptions {
    double fontSize = 0, width = 0, height = 0;
    int overflow = 0;
    bool wrap = true;
    int direction = 0; // 0: right-to-left, 1: left-to-right.
    double characterSpacing = 0, columnSpacing = 0;
    int horizontalAlign = 0, verticalAlign = 0;
};

struct VerticalLabelColumn {
    double x = 0, y = 0, width = 0, height = 0;
    size_t count = 0;
};

struct VerticalLabelLetter {
    double x = 0, y = 0, width = 0;
    size_t column = 0;
    bool valid = false;
};

struct VerticalLabelLayout {
    double width = 0, height = 0, desiredWidth = 0, desiredHeight = 0, scale = 1;
    std::vector<VerticalLabelColumn> columns;
    std::vector<VerticalLabelLetter> letters;
};

inline bool verticalLabelEnabled(const ordered_json& data) {
    return firstNonNull(data, "_writingMode", "_N$writingMode", "writingMode") == 1;
}

inline int effectiveLabelOverflow(const ordered_json& data) {
    const int overflow = intOr(firstNonNull(data, "_N$overflow", "_overflow", "overflow"), 0);
    if (verticalLabelEnabled(data)) return overflow == 3 ? 5 : overflow;
    return overflow == 5 ? 3 : overflow;
}

inline VerticalLabelOptions readVerticalLabelOptions(const ordered_json& data, double width,
                                                     double height, double fontSize) {
    VerticalLabelOptions o;
    o.fontSize = fontSize;
    o.width = width;
    o.height = height;
    o.overflow = effectiveLabelOverflow(data);
    const auto& wrap = firstNonNull(data, "_enableWrapText", "_N$enableWrapText", "enableWrapText");
    o.wrap = wrap.is_null() || truthy(wrap);
    o.direction = intOr(firstNonNull(data, "_columnDirection", "_N$columnDirection", "columnDirection"), 0);
    o.characterSpacing = numOr(firstNonNull(data, "_verticalCharacterSpacing", "_N$verticalCharacterSpacing", "verticalCharacterSpacing"), 0);
    o.columnSpacing = numOr(firstNonNull(data, "_verticalColumnSpacing", "_N$verticalColumnSpacing", "verticalColumnSpacing"), 0);
    o.horizontalAlign = intOr(firstNonNull(data, "_N$horizontalAlign", "_horizontalAlign", "horizontalAlign"), 0);
    o.verticalAlign = intOr(firstNonNull(data, "_N$verticalAlign", "_verticalAlign", "verticalAlign"), 0);
    return o;
}

inline VerticalLabelLayout layoutVerticalLabel(const std::vector<VerticalLabelGlyph>& glyphs,
                                               const VerticalLabelOptions& o) {
    const auto nonnegative = [](double n) { return std::isfinite(n) ? std::max(0.0, n) : 0.0; };
    const auto align = [](int mode) { return mode == 2 ? 1.0 : mode == 1 ? 0.5 : 0.0; };
    const double fontSize = std::max(1.0, nonnegative(o.fontSize));
    const double boxWidth = nonnegative(o.width), boxHeight = nonnegative(o.height);
    const bool wrap = (o.wrap || o.overflow == 5) && o.overflow != 0 && o.overflow != 3 && boxHeight > 0;
    constexpr double tolerance = 0.0001;
    auto measure = [&](double scale) {
        VerticalLabelLayout out;
        out.scale = scale;
        out.letters.resize(glyphs.size());
        const double em = fontSize * scale, gap = nonnegative(o.characterSpacing) * scale;
        const double columnGap = nonnegative(o.columnSpacing) * scale;
        const auto newColumn = [&]() { out.columns.push_back({0, 0, em, 0, 0}); };
        if (!glyphs.empty()) newColumn();
        for (size_t i = 0; i < glyphs.size(); ++i) {
            const auto& glyph = glyphs[i];
            if (glyph.codepoint == '\r') continue;
            if (glyph.codepoint == '\n') { newColumn(); continue; }
            if (wrap && out.columns.back().count && out.columns.back().height + gap + em > boxHeight + tolerance)
                newColumn();
            auto& c = out.columns.back();
            auto& letter = out.letters[i];
            letter.column = out.columns.size() - 1;
            letter.valid = true;
            letter.y = c.count ? c.height + gap : 0;
            c.height = letter.y + em;
            c.width = std::max(c.width, nonnegative(glyph.width) * scale);
            ++c.count;
        }
        for (const auto& c : out.columns) {
            out.desiredWidth += c.width;
            out.desiredHeight = std::max(out.desiredHeight, c.height);
        }
        if (!out.columns.empty()) out.desiredWidth += (out.columns.size() - 1) * columnGap;
        out.width = (o.overflow == 0 || o.overflow == 5) ? out.desiredWidth : boxWidth;
        out.height = (o.overflow == 0 || o.overflow == 3) ? out.desiredHeight : boxHeight;
        const double groupX = (out.width - out.desiredWidth) * align(o.horizontalAlign);
        double cursor = 0;
        for (auto& c : out.columns) {
            c.x = groupX + (o.direction == 1 ? cursor : out.desiredWidth - cursor - c.width);
            c.y = (out.height - c.height) * align(o.verticalAlign);
            cursor += c.width + columnGap;
        }
        for (auto& letter : out.letters) {
            if (!letter.valid) continue;
            const auto& c = out.columns[letter.column];
            letter.x = c.x;
            letter.y += c.y;
            letter.width = c.width;
        }
        return out;
    };
    auto layout = measure(1);
    const auto fits = [&](const VerticalLabelLayout& r) {
        return r.desiredWidth <= r.width + tolerance && r.desiredHeight <= r.height + tolerance;
    };
    if (o.overflow != 2 || glyphs.empty() || fits(layout)) return layout;
    // Repartitioning wide glyphs can make fit nonmonotonic. Check integer font sizes
    // from largest to smallest; every nonempty column is at least one em wide.
    double size = std::max(1.0, std::floor(std::min(fontSize, boxWidth + tolerance)));
    for (;;) {
        layout = measure(size / fontSize);
        if (fits(layout) || size <= 1) return layout;
        --size;
    }
}

} // namespace pr
