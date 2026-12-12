#pragma once
// bmfont.h — .fnt 位图字体（对应 renderer._load_bmfont / _parse_bmfont_line / _render_bmfont_text）
//
// 只支持文本格式的 BMFont（`info` / `common` / `page` / `char` / `kerning` 行）。
// 二进制格式不做静默降级：解析不到就会返回没有 chars 的空表。
#include "raster_image.h"
#include "vertical_label_layout.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pr {

class AtlasCache;
struct WrapLabelLayout;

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

struct BmFontLayoutOptions {
    double fontSize = 0.0;
    double lineHeight = 0.0;
    double spacingX = 0.0;
    double boxWidth = 0.0;
    double boxHeight = 0.0;
    int horizontalAlign = 0;
    int verticalAlign = 0;
    int overflow = 0;       // cc.Label.Overflow
    bool enableWrapText = false;
    bool disablePixelClip = false; // 仅探测：不改变排版/SHRINK 结果
    std::optional<VerticalLabelOptions> vertical;
    const WrapLabelLayout* inlineLayout = nullptr;
};

void applyVerticalBmFontOptions(const ordered_json& data, BmFontLayoutOptions& options);

struct BmFontPlacement {
    uint32_t codepoint = 0;
    double x = 0.0;
    double y = 0.0;
    int line = 0;
};

struct BmFontLayout {
    double glyphScale = 1.0;
    double lineHeight = 0.0;
    double contentWidth = 0.0;
    double contentHeight = 0.0;
    double textWidth = 0.0;
    double textHeight = 0.0;
    std::vector<double> lineWidths; // 水平行或竖排列各自的宽度
    std::vector<BmFontPlacement> placements;
};

struct BmFont {
    int fontSize = 0;     // info.size（取绝对值）
    int lineHeight = 0;   // common.lineHeight
    int base = 0;         // common.base
    std::map<int, BmFontChar> chars;   // 码点 → 字形
    std::map<uint64_t, int> kerning;   // (first << 32) | second → amount
    std::map<int, Image> pages;        // page id → 已解码 RGBA 贴图
    std::string sourcePath;
    std::vector<std::string> pagePaths; // 含暂时缺失和解码失败的页图
};

// _load_bmfont：按绝对路径缓存。解析失败（读不出文件）返回 nullptr；
// 能读但没有任何 char/page 时返回一张空表（调用方按参考实现判定为未渲染）。
std::shared_ptr<const BmFont> loadBmFont(const std::string& filePath, AtlasCache* atlas = nullptr);
void invalidateBmFontTextures(const std::function<bool(const std::string&)>& changed);

// 复刻 Cocos BMFont assembler 的测量与断行。返回 false 表示字体不可用或没有可绘制字形。
// 只有自动调整的轴需要用 layout.contentWidth / contentHeight 更新节点。
bool measureBmFontText(const BmFont& font, const std::string& text,
                       const BmFontLayoutOptions& options, BmFontLayout& layout);

// Measures an unwrapped DX line using bitmap-font glyph advances and kerning.
double bmFontLineAdvance(const BmFont& font, const std::string& text, double fontSize, double spacingX);
double bmFontInlineAdvance(const BmFont& font, const std::string& text, double fontSize, double spacingX);

// Pixel rectangles before overflow clipping. Shared by painting and local texture
// allocation so alignment, glyph offsets and ties-to-even rounding cannot drift.
// Glyph pointers remain valid for the lifetime of font.
struct BmFontDrawGlyph {
    const BmFontChar* glyph = nullptr;
    int x = 0, y = 0, width = 0, height = 0;
};
bool layoutBmFontGlyphs(const BmFont& font, const std::string& text,
                        int sx, int sy, int sw, int sh,
                        const BmFontLayoutOptions& options,
                        std::vector<BmFontDrawGlyph>& glyphs, std::string& err);

// renderer._render_bmfont_text：把 text 按位图字体画进 img，并按 Cocos Label 的
// overflow / wrap / 对齐规则排版。返回 false 表示参考实现返回 False（未渲染）。
bool renderBmFontText(Image& img, const std::string& text, const BmFont& font,
                      int sx, int sy, int sw, int sh, const BmFontLayoutOptions& options,
                      const uint8_t nodeColor[4], std::string& err);

} // namespace pr
