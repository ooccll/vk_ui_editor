#pragma once
// text_rich.h — RichText 解析与引擎逐字断行（对应 rich_text.py 的 layout 子集）
#include "font_resolve.h"

#include <array>
#include <optional>

namespace pr {

struct RichStyle {
    double size = 24.0;
    int colorR = 255, colorG = 255, colorB = 255, colorA = 255;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    int outlineWidth = 0;
    int outlineColorR = 255, outlineColorG = 255, outlineColorB = 255, outlineColorA = 255;

    bool operator==(const RichStyle& o) const {
        return size == o.size && colorR == o.colorR && colorG == o.colorG
            && colorB == o.colorB && colorA == o.colorA && bold == o.bold
            && italic == o.italic && underline == o.underline
            && outlineWidth == o.outlineWidth && outlineColorR == o.outlineColorR
            && outlineColorG == o.outlineColorG && outlineColorB == o.outlineColorB
            && outlineColorA == o.outlineColorA;
    }
};

struct RichSpan {
    std::string text;
    RichStyle style;
    std::string image;
    double imageWidth = 0.0;
    double imageHeight = 0.0;
    std::string align = "bottom";
    double offsetX = 0.0;
    double offsetY = 0.0;
    bool newline = false;

    bool operator==(const RichSpan& o) const {
        return text == o.text && style == o.style && image == o.image
            && imageWidth == o.imageWidth && imageHeight == o.imageHeight
            && align == o.align && offsetX == o.offsetX && offsetY == o.offsetY
            && newline == o.newline;
    }
};

struct RichFragment {
    bool isImage = false;
    std::string text;
    double width = 0.0;
    // 所属 span：参考实现的合并判定比较整个 Span（含样式），不只是文本
    RichSpan span;
};

struct RichLayout {
    std::vector<std::vector<RichFragment>> lines;   // 行 → 片段（fragments 按行展平）
    std::vector<double> lineWidths;
    double width = 0.0;
    double height = 0.0;
    double lineHeight = 0.0;
    int horizontalAlign = 0;
};

// 参考实现 atlas 的帧解析结果（对应 _rich_layout_for_node 的 image_resolver）
struct AtlasFrame {
    bool found = false;
    double width = 0.0;
    double height = 0.0;
};
using AtlasResolver = std::function<AtlasFrame(const std::string& name)>;

// 对应 rich_text.parse_rich_text
std::vector<RichSpan> parseRichText(const std::string& text, const RichStyle& baseStyle);

struct LocalizedRichTextStyle {
    int size;
    std::array<int, 3> color;
};
using LocalizedRichTextStyleResolver = std::function<std::optional<LocalizedRichTextStyle>(int)>;

// Converts DX legacy text runs and plain localized text to Creator RichText markup.
std::string localizedRichText(const std::string& text, const LocalizedRichTextStyleResolver& resolveStyle);

// 对应 rich_text.layout_rich_text
RichLayout layoutRichText(const std::string& text, const RichStyle& baseStyle,
                         const FontTables* tables, double maxWidth, double lineHeight,
                         int horizontalAlign, const AtlasResolver& imageResolver);

} // namespace pr