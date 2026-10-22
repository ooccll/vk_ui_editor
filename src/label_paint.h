#pragma once
// label_paint.h — Label 纹理绘制（对应 label_texture.paint_label）
//
// 纯组装：字形/描边走 glyph_raster，模糊走 raster_filter，仿射与合成走 raster_image。
// 参考实现是"逐簇 draw.text"，故这里也必须逐簇绘制（font_metrics.draw_text 的口径）。
#include "glyph_raster.h"
#include "text_label.h"

namespace pr {

// 参考实现里 font_loader(size) 的落点：文件 + 字面（TTC 下标）
struct LabelFont {
    std::string file;          // 空串表示无可用字体文件
    int faceIndex = 0;
    std::string systemFontFamily;
    double offsetY = 0;
};

struct LabelPaintInput {
    LabelFont font;
    uint8_t color[4] = {255, 255, 255, 255};   // node.color
    double opacity = 255.0;                    // effective_opacity
    // F08 采集用：描边保持几何与笔位不变，只把描边像素设为透明，用于取"纯填充"边界。
    // 无描边（outlineWidth == 0，描边色就是填充色）时不生效。默认 false，像素不变。
    bool transparentStroke = false;
    bool glyphOnly = false;
};

// label_texture.paint_label：返回 false 表示参考实现返回 None（无行或宽高非正）。
// 注意：90% 的实现细节都在这里，pixels 为 RGBA8888（非预乘），尺寸 = 画布尺寸。
bool paintLabel(const LabelLayout& layout, const LabelPaintInput& input, ITextRaster& engine,
                Image& out, std::string& err);

} // namespace pr
