#pragma once
// bmfont.h — .fnt 位图字体（对应 renderer._load_bmfont / _parse_bmfont_line / _render_bmfont_text）
//
// 只支持文本格式的 BMFont（`info` / `common` / `page` / `char` 行）；这是语料里 7 个
// Label 用的形态。二进制格式不做静默降级：解析不到就会返回没有 chars 的空表。
#include "raster_image.h"

#include <map>
#include <string>

namespace pr {

struct BmFontChar {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int xoffset = 0;
    int yoffset = 0;
    int xadvance = 0;
    int page = 0;
};

struct BmFont {
    int fontSize = 0;     // info.size（取绝对值）
    int lineHeight = 0;   // common.lineHeight
    int base = 0;         // common.base
    std::map<int, BmFontChar> chars;   // 码点 → 字形
    std::map<int, Image> pages;        // page id → 已解码 RGBA 贴图
};

// _load_bmfont：按绝对路径缓存。解析失败（读不出文件）返回 nullptr；
// 能读但没有任何 char/page 时返回一张空表（调用方按参考实现判定为未渲染）。
const BmFont* loadBmFont(const std::string& filePath);

// renderer._render_bmfont_text：把 text 按位图字体画进 img。
// sx/sy/sw/sh 是节点的屏幕矩形，hAlign/vAlign 是 Label 的对齐，
// spacingX 是 _spacingX，nodeColor 是 text_color（4 个 0..255 整数），
// targetFontSize 是 _fontSize 原值。返回 false 表示参考实现返回 False（未渲染）。
bool renderBmFontText(Image& img, const std::string& text, const std::string& bmfontPath,
                      int sx, int sy, int sw, int sh, int hAlign, int vAlign, double spacingX,
                      const uint8_t nodeColor[4], double targetFontSize, std::string& err);

} // namespace pr