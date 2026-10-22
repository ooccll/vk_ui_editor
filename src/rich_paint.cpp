// rich_paint.cpp — RichText 纹理绘制（对应 rich_text.render_text_fragment / paint_rich_text）
#include "rich_paint.h"
#include "math_match.h"

#include "draw_primitive.h"
#include "font_tables.h"
#include "raster_image.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pr {

namespace {

constexpr double kPiRich = 3.14159265358979323846;

// rich_text.measure_span：toFixed(2)（半上舍入）后的片段宽度
double measureSpan(const std::string& text, const RichStyle& style, const FontTables* tables) {
    if (tables == nullptr) return 0.0;
    return roundHalfUp2(textAdvance(*tables, style.size, text) + style.outlineWidth * 2.0);
}

} // namespace

bool isSinglePlainCanvas(const RichLayout& layout) {
    if (layout.lines.size() != 1 || layout.lines[0].size() != 1) return false;
    const RichFragment& fragment = layout.lines[0][0];
    const RichStyle& style = fragment.span.style;
    return !fragment.isImage
        && !(style.bold || style.italic || style.underline || style.outlineWidth != 0)
        && !(layout.width <= 500.0 && layout.lineWidths[0] < layout.width * 0.8);
}

bool renderTextFragment(const std::string& text, const RichStyle& style,
                        const FontTables* tables, const RichPaintFont& font, double lineHeight,
                        bool useCanvas, bool integerCanvas, ITextRaster& engine, Image& out,
                        std::string& err, bool glyphOnly) {
    (void)useCanvas;   // 禁用 Skia 时两路都落到 Pillow 回退，不影响像素
    if (tables == nullptr) {
        err = "无可用字体表: " + font.file;
        return false;
    }
    const int outline = style.outlineWidth;
    const double measured = measureSpan(text, style, tables);
    // integer_canvas 走 int(round(measured, 2))：measured 已被 toFixed(2) 归一，round 是恒等
    const int width = std::max(1, integerCanvas ? static_cast<int>(measured)
                                                : static_cast<int>(std::ceil(measured)));
    const int height = std::max(1, static_cast<int>(std::ceil(lineHeight + outline * 2.0)));

    const uint8_t fill[4] = {static_cast<uint8_t>(style.colorR),
                             static_cast<uint8_t>(style.colorG),
                             static_cast<uint8_t>(style.colorB),
                             static_cast<uint8_t>(style.colorA)};
    const uint8_t outlineInk[4] = {static_cast<uint8_t>(style.outlineColorR),
                                   static_cast<uint8_t>(style.outlineColorG),
                                   static_cast<uint8_t>(style.outlineColorB),
                                   static_cast<uint8_t>(style.outlineColorA)};
    // 画布底：一个 alpha 的填充色（避免纹理边缘渗色）
    Image image(width, height, fill[0], fill[1], fill[2], engine.usesNativeFontProfile()?0:1);

    const double baseline = outline + (lineHeight - style.size) / 2.0 + style.size * 0.87 - font.offsetY;
    const int boldExtra = style.bold
        ? std::max(1, static_cast<int>(std::nearbyint(style.size / 32.0))) : 0;
    const double stroke = (glyphOnly ? 0 : outline) + boldExtra;

    TextPaint paint;
    paint.fontPath = font.file;
    paint.systemFontFamily = font.systemFontFamily;
    paint.faceIndex = font.faceIndex;
    paint.size = style.size;
    paint.anchor = "ls";
    paint.strokeWidth = std::ceil(stroke);
    for (int i = 0; i < 4; i++) {
        paint.fill[i] = fill[i];
        paint.strokeFill[i] = outline != 0 && !glyphOnly ? outlineInk[i] : fill[i];
    }
    // font_metrics.draw_text：逐簇 draw.text(anchor="ls")
    for (const TextCluster& placement : textPlacements(*tables, style.size, text)) {
        if (!drawText(image, outline + placement.offset, baseline, placement.cluster, paint,
                      engine, err)) {
            return false;
        }
    }

    if (style.underline && !glyphOnly) {
        const double y = baseline + std::max(1.0, style.size * 0.06);
        const int lineWidth = std::max(1, static_cast<int>(std::nearbyint(style.size / 12.0)));
        if (!drawLine(image, outline, y, width - outline, y, fill, lineWidth, err)) {
            return false;
        }
    }

    if (style.italic) {
        const double shear = msTan(12.0 * (kPiRich / 180.0));
        const double offset = shear * height;
        const double a[6] = {1.0, shear, -offset, 0.0, 1.0, 0.0};
        image = shearChannels(image, width + static_cast<int>(std::ceil(offset)), height, a);
    }
    out = std::move(image);
    return true;
}

bool paintRichText(const RichLayout& layout, const RichPaintInput& input, ITextRaster& engine,
                   RichPaintResult& out, std::string& err) {
    out = RichPaintResult();
    const bool nativeCanvas = input.nativeCanvas && isSinglePlainCanvas(layout);
    const int width = std::max(1, static_cast<int>(std::ceil(layout.width)));
    const int height = std::max(1, static_cast<int>(std::ceil(layout.height)));
    if (static_cast<long long>(width) * height > 64000000LL) {
        err = "RichText 纹理超过 6400 万像素";
        return false;
    }

    const FontTables* tables = loadFontTables(input.font.file);
    if (tables == nullptr) {
        err = "无可用字体表: " + input.font.file;
        return false;
    }

    struct Placement {
        Image image;
        double x = 0.0;
        double y = 0.0;
    };
    std::vector<Placement> placements;

    for (size_t row = 0; row < layout.lines.size(); row++) {
        const std::vector<RichFragment>& line = layout.lines[row];
        const double available = layout.width - layout.lineWidths[row];
        double x = layout.horizontalAlign == 0 ? 0.0
            : (layout.horizontalAlign == 2 ? available : available / 2.0);
        for (const RichFragment& fragment : line) {
            const RichSpan& span = fragment.span;
            if (fragment.isImage) {
                if (input.glyphOnly) { x += fragment.width; continue; }
                // layout 阶段已按 span.imageHeight/lineHeight 定过高度，这里复原同一口径
                const double h = span.imageHeight != 0.0 ? span.imageHeight : layout.lineHeight;
                RichPaintImage source;
                if (input.imageResolver) source = input.imageResolver(span.image);
                if (!source.found || source.image.empty()) {
                    err = "图片片段无法解析: " + span.image;
                    return false;
                }
                Image image = resizeBilinear(
                    source.image, std::max(1, static_cast<int>(std::nearbyint(fragment.width))),
                    std::max(1, static_cast<int>(std::nearbyint(h))));
                if (input.imageOpacity < 255.0) {
                    image = putAlpha(image, maskPointRoundScaled(channelOf(image, 3),
                                                                 input.imageOpacity, 255.0));
                }
                double y = static_cast<double>(row) * layout.lineHeight;
                if (span.align == "top") {
                    y -= layout.lineHeight * 0.13;
                } else if (span.align == "center") {
                    y += layout.lineHeight * 0.37 - h / 2.0;
                } else {
                    y += layout.lineHeight * 0.87 - h;
                }
                placements.push_back(
                    Placement{std::move(image), x + span.offsetX, y - span.offsetY});
            } else {
                // use_canvas = not（单行单片段 + width<=500 + 行宽 < 0.8*width）
                const bool useCanvas = !(layout.lines.size() == 1 && line.size() == 1
                                         && layout.width <= 500.0
                                         && layout.lineWidths[row] < layout.width * 0.8);
                Image image;
                if (!renderTextFragment(fragment.text, span.style, tables, input.font,
                                        layout.lineHeight, useCanvas, nativeCanvas, engine, image,
                                        err, input.glyphOnly)) {
                    return false;
                }
                if (input.textOpacity < 255.0) {
                    image = putAlpha(image, maskPointRoundScaled(channelOf(image, 3),
                                                                 input.textOpacity, 255.0));
                }
                placements.push_back(
                    Placement{std::move(image), x,
                              static_cast<double>(row) * layout.lineHeight
                                  - span.style.outlineWidth});
            }
            x += fragment.width;
        }
    }

    double left = 0.0;
    double top = 0.0;
    double right = width;
    double bottom = height;
    for (const Placement& placement : placements) {
        left = std::min(left, std::floor(placement.x));
        top = std::min(top, std::floor(placement.y));
        right = std::max(right, std::ceil(placement.x + placement.image.width));
        bottom = std::max(bottom, std::ceil(placement.y + placement.image.height));
    }
    const long long spanW = static_cast<long long>(right - left);
    const long long spanH = static_cast<long long>(bottom - top);
    if (spanW * spanH > 64000000LL) {
        err = "RichText 溢出画布超过 6400 万像素";
        return false;
    }

    Image result(static_cast<int>(spanW), static_cast<int>(spanH));
    for (const Placement& placement : placements) {
        alphaCompositeClipped(result, placement.image,
                              static_cast<int>(std::nearbyint(placement.x - left)),
                              static_cast<int>(std::nearbyint(placement.y - top)));
    }
    out.image = std::move(result);
    out.left = left;
    out.top = top;
    return true;
}

} // namespace pr
