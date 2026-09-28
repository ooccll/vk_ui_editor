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
#include "raster_image.h"

#include <cstdint>
#include <string>
#include <vector>

namespace pr {

// 文本掩码（Pillow getmask2 返回的 "L" 掩码与 offset）
struct TextMask {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels;   // width*height
    int offsetX = 0;
    int offsetY = 0;

    bool empty() const { return width <= 0 || height <= 0 || pixels.empty(); }
};

class GlyphEngine {
public:
    GlyphEngine();
    ~GlyphEngine();
    GlyphEngine(const GlyphEngine&) = delete;
    GlyphEngine& operator=(const GlyphEngine&) = delete;

    // 等价于 Pillow `font.getmask2(text, "L", anchor=..., stroke_width=...,
    // stroke_filled=..., start=(sx, sy))`。anchor 支持 "la"/"ls"/"lt" 等两字符形式。
    bool renderMask(const std::string& fontPath, int faceIndex, double size,
                    const std::string& text, const std::string& anchor, double strokeWidth,
                    bool strokeFilled, double startX, double startY, TextMask& out,
                    std::string& err);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

// 一次文本绘制（对应 ImageDraw.text(xy, text, font, fill, anchor, stroke_width, stroke_fill)）
struct TextPaint {
    std::string fontPath;
    int faceIndex = 0;
    double size = 0.0;
    std::string anchor = "la";
    double strokeWidth = 0.0;      // ImageDraw 的 stroke_width
    uint8_t fill[4] = {255, 255, 255, 255};
    uint8_t strokeFill[4] = {0, 0, 0, 255};
};

// 把文本画到 RGBA 图像上（xy 为浮点坐标；内部按 Pillow 的取整与 start 处理）
bool drawText(Image& image, double x, double y, const std::string& text,
              const TextPaint& paint, GlyphEngine& engine, std::string& err);

// Pillow `ImagingFill2`/`fill_mask_L`：把单通道掩码按 ink 混入 RGBA 图像
void blendMask(Image& image, int x, int y, const TextMask& mask, const uint8_t ink[4]);

} // namespace pr