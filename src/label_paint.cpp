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

} // namespace

bool paintLabel(const LabelLayout& layout, const LabelPaintInput& input, ITextRaster& engine,
                Image& out, std::string& err) {
    out = Image();
    if (layout.lines.empty() || layout.width <= 0.0 || layout.height <= 0.0) return false;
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
    paint.strokeWidth = std::ceil(stroke);   // 回退路径用 math.ceil(stroke)
    for (int i = 0; i < 4; i++) {
        paint.fill[i] = fill[i];
        paint.strokeFill[i] = input.glyphOnly ? fill[i] : strokeColor[i];
    }

    const size_t lineCount = std::min({layout.lines.size(), layout.positions.size(),
                                       layout.widths.size()});
    const FontTables* tables = lineCount == 0 ? nullptr : loadFontTables(input.font.file);
    if (lineCount != 0 && tables == nullptr) {
        err = "无法解析字体表: " + input.font.file;
        return false;
    }
    for (size_t i = 0; i < lineCount; i++) {
        const std::string& line = layout.lines[i];
        const double x = layout.positions[i].first;
        const double baseline = layout.positions[i].second - input.font.offsetY;
        const double advance = layout.widths[i];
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

    Image canvas(width, height, bleed[0], bleed[1], bleed[2], engine.usesNativeFontProfile()?0:1);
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
    if (!engine.usesNativeFontProfile() && layout.hasShadow && !input.glyphOnly && layout.lines.size() > 1) {
        canvas = alphaComposite(canvas, glyphs);
    }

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
