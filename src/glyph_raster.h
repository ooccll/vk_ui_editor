#pragma once
// glyph_raster.h — 与 Pillow 12.2.0 同口径的文本栅格化与贴合
//
// 逐字复刻 Pillow 的实现：
//   * `_imagingft.font_render_impl`（getmask2 的 mode="L" 路径）：
//     FT_Request_Size(NOMINAL, trunc(size*64)) → bounding_box_and_anchors →
//     两遍 FT_Load_Glyph（先算 x_min/y_max，再按 round((-x_min+stroke+start)*64) 放置）
//   * `_imagingft.fill_mask_L`（经 ImageDraw.draw_bitmap → ImagingFill2）的混合算术，
//     含 RGBA 目标上 `channel_mask` 的整数除法怪癖
//   * `ImageDraw.text` 的坐标处理：x = int(line.x)（向零截断）、
//     start = modf(line.x)（带符号小数）
//
// 已对拍验证：见 tests/glyph_probe/parity_text.py。
//
// 本文件的 GlyphEngine 是 ITextRaster 的 "freetype" 后端实现（默认）；
// 后端接口见 text_raster.h。
#include "raster_image.h"
#include "text_raster.h"

#include <cstdint>
#include <string>
#include <vector>

namespace pr {

// Pillow 同口径的文本栅格后端。
class GlyphEngine : public ITextRaster {
public:
    explicit GlyphEngine(bool nativeProfile = false);
    ~GlyphEngine() override;
    GlyphEngine(const GlyphEngine&) = delete;
    GlyphEngine& operator=(const GlyphEngine&) = delete;

    // 等价于 Pillow `font.getmask2(text, "L", anchor=..., stroke_width=...,
    // stroke_filled=..., start=(sx, sy))`。anchor 支持 "la"/"ls"/"lt" 等两字符形式。
    bool renderMask(const std::string& fontPath, int faceIndex, double size,
                    const std::string& text, const std::string& anchor, double strokeWidth,
                    bool strokeFilled, double startX, double startY, TextMask& out,
                    std::string& err) override;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

// 一次文本绘制（对应 ImageDraw.text(xy, text, font, fill, anchor, stroke_width, stroke_fill)）
struct TextPaint {
    std::string fontPath;
    std::string systemFontFamily; // empty for explicit font assets
    int faceIndex = 0;
    double size = 0.0;
    std::string anchor = "la";
    double strokeWidth = 0.0;      // ImageDraw 的 stroke_width
    uint8_t fill[4] = {255, 255, 255, 255};
    uint8_t strokeFill[4] = {0, 0, 0, 255};
    double italicShear = 0.0;     // Horizontal shear around the baseline, applied to the glyph mask.
};

// 把文本画到 RGBA 图像上（xy 为浮点坐标；内部按 Pillow 的取整与 start 处理）。
// 只依赖 ITextRaster 接口，与具体后端无关。
bool drawText(Image& image, double x, double y, const std::string& text,
              const TextPaint& paint, ITextRaster& engine, std::string& err);

// Pillow `ImagingFill2`/`fill_mask_L`：把单通道掩码按 ink 混入 RGBA 图像
void blendMask(Image& image, int x, int y, const TextMask& mask, const uint8_t ink[4]);

} // namespace pr
