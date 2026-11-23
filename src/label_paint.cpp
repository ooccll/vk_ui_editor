// label_paint.cpp — Label 纹理绘制（对应 label_texture.paint_label）
#include "label_paint.h"
#include "math_match.h"

#include "draw_primitive.h"
#include "font_tables.h"
#include "raster_image.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pr {

namespace {

constexpr double kPiPaint = 3.14159265358979323846;

void drawVerticalUnderlines(Image& canvas, const LabelLayout& layout, const uint8_t fill[4]) {
    for (const auto& column : layout.verticalColumns) {
        const double right = layout.paddingLeft + column.x + column.width;
        const double left = right - layout.underlineHeight;
        const double top = layout.paddingTop + column.y;
        const double bottom = top + column.height;
        const int x0 = static_cast<int>(std::clamp(std::floor(left), 0.0, double(canvas.width)));
        const int x1 = static_cast<int>(std::clamp(std::ceil(right), 0.0, double(canvas.width)));
        const int y0 = static_cast<int>(std::clamp(std::floor(top), 0.0, double(canvas.height)));
        const int y1 = static_cast<int>(std::clamp(std::ceil(bottom), 0.0, double(canvas.height)));
        if (x0 >= x1 || y0 >= y1) continue;
        TextMask rectangle;
        rectangle.width = x1 - x0;
        rectangle.height = y1 - y0;
        rectangle.pixels.resize(static_cast<size_t>(rectangle.width) * rectangle.height);
        for (int y = y0; y < y1; ++y) {
            const double height = std::min(bottom, y + 1.0) - std::max(top, double(y));
            for (int x = x0; x < x1; ++x) {
                const double width = std::min(right, x + 1.0) - std::max(left, double(x));
                rectangle.pixels[static_cast<size_t>(y-y0)*rectangle.width + x-x0] =
                    static_cast<uint8_t>(std::lround(width * height * 255.0));
            }
        }
        blendMask(canvas, x0, y0, rectangle, fill);
    }
}

void clipVerticalText(Image& canvas, const LabelLayout& layout, const uint8_t background[4]) {
    const double left = layout.paddingLeft, right = left + layout.width;
    const double top = layout.paddingTop, bottom = top + layout.height;
    if (left <= 0 && top <= 0 && right >= canvas.width && bottom >= canvas.height) return;
    for (int y = 0; y < canvas.height; ++y) {
        const double h = std::max(0.0, std::min(bottom, y + 1.0) - std::max(top, double(y)));
        for (int x = 0; x < canvas.width; ++x) {
            const double w = std::max(0.0, std::min(right, x + 1.0) - std::max(left, double(x)));
            const double coverage = w * h;
            if (coverage == 1.0) continue;
            auto* pixel = canvas.at(x, y);
            if (coverage == 0.0) std::copy_n(background, 4, pixel);
            else pixel[3] = static_cast<uint8_t>(std::lround(background[3] + coverage * (pixel[3] - background[3])));
        }
    }
}

} // namespace

bool paintLabel(const LabelLayout& layout, const LabelPaintInput& input, ITextRaster& engine,
                Image& out, std::string& err) {
    out = Image();
    if (layout.lines.empty() || layout.width <= 0.0 || layout.height <= 0.0) return false;
    if (layout.canvasWidth > 64000000 || layout.canvasHeight > 64000000) {
        err = "Label 纹理超过 6400 万像素";
        return false;
    }
    const int width = std::max(1, static_cast<int>(layout.canvasWidth));
    const int height = std::max(1, static_cast<int>(layout.canvasHeight));
    if (static_cast<long long>(width) * height > 64000000LL) {
        err = "Label 纹理超过 6400 万像素";
        return false;
    }

    uint8_t fill[4] = {input.color[0], input.color[1], input.color[2], 255};
    uint8_t bleed[4] = {fill[0], fill[1], fill[2], 0};
    if (layout.outlineWidth != 0.0) {
        bleed[0] = static_cast<uint8_t>(layout.outlineColor[0]);
        bleed[1] = static_cast<uint8_t>(layout.outlineColor[1]);
        bleed[2] = static_cast<uint8_t>(layout.outlineColor[2]);
    }
    uint8_t strokeColor[4];
    const bool strokeIsFill = layout.outlineWidth == 0.0;
    if (!strokeIsFill) {
        for (int i = 0; i < 4; i++) {
            strokeColor[i] = static_cast<uint8_t>(layout.outlineColor[i]);
        }
    } else {
        for (int i = 0; i < 4; i++) strokeColor[i] = fill[i];
    }
    // F08 采集：无描边时描边色即填充色（同一次绘制只画一遍），此处不能改透明度
    if (input.transparentStroke && !strokeIsFill) strokeColor[3] = 0;

    // bold = max(1, round(font_size / 32)) if flags & 1 else 0（round 为平局取偶）
    const int bold = (layout.flags & 1) != 0
        ? std::max(1, static_cast<int>(std::nearbyint(layout.fontSize / 32.0))) : 0;
    const double stroke = (input.glyphOnly ? 0.0 : std::max(0.0, layout.outlineWidth)) + bold;

    Image glyphs(width, height, bleed[0], bleed[1], bleed[2], 0);

    TextPaint paint;
    paint.fontPath = input.font.file;
    paint.systemFontFamily = input.font.systemFontFamily;
    paint.faceIndex = input.font.faceIndex;
    paint.size = layout.fontSize;
    paint.anchor = "ls";
    if (layout.vertical && (layout.flags & 2)) paint.italicShear = msTan(12.0 * (kPiPaint / 180.0));
    paint.strokeWidth = std::ceil(stroke);   // 回退路径用 math.ceil(stroke)
    for (int i = 0; i < 4; i++) {
        paint.fill[i] = fill[i];
        paint.strokeFill[i] = input.glyphOnly ? fill[i] : strokeColor[i];
    }

    const size_t lineCount = std::min({layout.lines.size(), layout.positions.size(),
                                       layout.widths.size()});
    const FontTables* tables = lineCount && !layout.vertical ? loadFontTables(input.font.file) : nullptr;
    if (lineCount && !layout.vertical && tables == nullptr) {
        err = "无法解析字体表: " + input.font.file;
        return false;
    }
    for (size_t i = 0; i < lineCount; i++) {
        const std::string& line = layout.lines[i];
        const double x = layout.positions[i].first;
        const double baseline = layout.positions[i].second - input.font.offsetY;
        const double advance = layout.widths[i];
        if (layout.vertical) {
            if (!drawText(glyphs, x, baseline, line, paint, engine, err)) return false;
            continue;
        }
        const bool italic = (layout.flags & 2) != 0;

        Image target;
        Image* canvas = italic ? &target : &glyphs;
        if (italic) target = Image(width, height, bleed[0], bleed[1], bleed[2], 0);

        // canvas_text.draw_text 在 DISABLE_SKIA 下返回 False，一律走 Pillow 回退：
        // font_metrics.draw_text 逐簇 draw.text(anchor="ls")
        if (!line.empty()) {
            const std::vector<TextCluster> placements =
                textPlacements(*tables, layout.fontSize, line);
            for (const TextCluster& placement : placements) {
                if (!drawText(*canvas, x + placement.offset, baseline, placement.cluster, paint,
                              engine, err)) {
                    return false;
                }
            }
        }

        if (!input.glyphOnly && (layout.flags & 4) != 0 && advance > 0.0) {
            const double underlineTop = baseline + layout.fontSize / 8.0;
            if (!drawFilledRect(*canvas, x, underlineTop, x + advance,
                                underlineTop + layout.underlineHeight, fill, err)) {
                return false;
            }
        }

        if (italic) {
            const double shear = msTan(12.0 * (kPiPaint / 180.0));
            const double a[6] = {1.0, shear, -shear * baseline, 0.0, 1.0, 0.0};
            glyphs = alphaComposite(glyphs, shearChannels(target, width, height, a));
        }
    }

    bleed[3] = engine.usesNativeFontProfile() ? 0 : 1;
    Image canvas(width, height, bleed[0], bleed[1], bleed[2], bleed[3]);
    if (layout.hasShadow && !input.glyphOnly) {
        Mask alpha = channelOf(glyphs, 3);
        alpha = gaussianBlurL(alpha, static_cast<float>(layout.shadow.blur / 2.0));
        const double shadowA[6] = {1.0, 0.0, -layout.shadow.dx, 0.0, 1.0, layout.shadow.dy};
        alpha = transformAffineBilinearL(alpha, width, height, shadowA);
        alpha = maskPointRound(alpha, layout.shadow.color[3], 255);
        Image shadowImage(width, height, static_cast<uint8_t>(layout.shadow.color[0]),
                          static_cast<uint8_t>(layout.shadow.color[1]),
                          static_cast<uint8_t>(layout.shadow.color[2]), 0);
        shadowImage = putAlpha(shadowImage, alpha);
        canvas = alphaComposite(canvas, shadowImage);
    }
    canvas = alphaComposite(canvas, glyphs);
    if (layout.hasShadow && !input.glyphOnly &&
        (layout.vertical || (!engine.usesNativeFontProfile() && layout.lines.size() > 1))) {
        canvas = alphaComposite(canvas, glyphs);
    }
    if (layout.vertical && !input.glyphOnly && (layout.flags & 4) && layout.underlineHeight > 0)
        drawVerticalUnderlines(canvas, layout, fill);
    if (layout.clipVerticalContent) clipVerticalText(canvas, layout, bleed);

    const double opacity = std::max(0.0, std::min(input.opacity,
                                                  static_cast<double>(input.color[3])));
    if (opacity < 255.0) {
        canvas = putAlpha(canvas,
                         maskPointRoundScaled(channelOf(canvas, 3), opacity, 255.0));
    }
    out = std::move(canvas);
    return true;
}

} // namespace pr
