#pragma once
// rich_paint.h — RichText 纹理绘制（对应 rich_text.render_text_fragment / paint_rich_text）
//
// 与 label_paint 同一层次：纯组装，几何原语走 draw_primitive，缩放/合成走 raster_image，
// 字形走 glyph_raster。区别是 RichText 的片段有自己的样式（字号/颜色/粗体/斜体/下划线/
// 描边）、可以带图片片段，并且最终画布按所有落位的外包盒扩展。
#include "draw_primitive.h"
#include "glyph_raster.h"
#include "text_rich.h"

namespace pr {

// 参考实现里 font_loader(size) 的落点
struct RichPaintFont {
    std::string file;
    int faceIndex = 0;
    std::string systemFontFamily;
    double offsetY = 0;
};

// 参考实现里 image_resolver 返回的图集帧像素（RGBA）
struct RichPaintImage {
    bool found = false;
    Image image;
};
using RichPaintImageResolver = std::function<RichPaintImage(const std::string& name)>;

// rich_text.is_single_plain_canvas
bool isSinglePlainCanvas(const RichLayout& layout);

// rich_text.render_text_fragment：单个文本片段的纹理。
// useCanvas 对应参考实现的 use_canvas（禁用 Skia 时两路都落到 Pillow 回退，不影响像素，
// 保留参数只为口径一致）；integerCanvas 对应 integer_canvas（渲染器的 native_canvas）。
bool renderTextFragment(const std::string& text, const RichStyle& style,
                        const FontTables* tables, const RichPaintFont& font, double lineHeight,
                        bool useCanvas, bool integerCanvas, ITextRaster& engine, Image& out,
                        std::string& err, bool glyphOnly = false);

struct RichPaintInput {
    RichPaintFont font;
    double textOpacity = 255.0;   // text_opacity
    double imageOpacity = 255.0;  // image_opacity
    bool nativeCanvas = false;    // native_canvas（渲染器按视口/世界缩放决定）
    bool glyphOnly = false;
    RichPaintImageResolver imageResolver;
};

struct RichPaintResult {
    Image image;
    double left = 0.0;    // 画布相对逻辑框的左偏移（paint_rich_text 的返回值之一）
    double top = 0.0;
};

// rich_text.paint_rich_text：整块 RichText 纹理 + (left, top)。
// 返回 false 表示参考实现抛错（尺寸超限）或遇到不支持的路径，原因写入 err。
bool paintRichText(const RichLayout& layout, const RichPaintInput& input, ITextRaster& engine,
                   RichPaintResult& out, std::string& err);

} // namespace pr
