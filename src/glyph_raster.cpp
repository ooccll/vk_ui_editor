// glyph_raster.cpp — 与 Pillow 12.2.0 同口径的文本栅格化与贴合
#include "glyph_raster.h"
#include "prefab_cli.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_BITMAP_H
#include FT_GLYPH_H
#include FT_STROKER_H

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <limits>

namespace pr {

namespace {

// Pillow _imagingft.c 的 PIXEL 宏（26.6 → 取整到最近像素）
inline long pixelOf(long value) { return ((value + 32) & -64) >> 6; }

// Pillow libImaging/ImagingUtils.h 的整数混合宏
inline int shiftForDiv255(int a) { return ((a >> 8) + a) >> 8; }
inline int div255(int a) { int tmp = a + 128; return shiftForDiv255(tmp); }
inline int mulDiv255(int a, int b) { int tmp = a * b + 128; return shiftForDiv255(tmp); }
inline int blendChannel(int mask, int in1, int in2) {
    return div255(in1 * (255 - mask) + in2 * mask);
}

struct GlyphInfo {
    FT_UInt index = 0;
    FT_Pos xAdvance = 0;
    FT_Pos yAdvance = 0;
    FT_Pos xOffset = 0;
    FT_Pos yOffset = 0;
};

uint32_t nextCodepoint(const std::string& text, size_t& pos) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(text.data());
    if (pos >= text.size()) return 0;
    uint32_t cp = 0;
    size_t len = 1;
    const unsigned char b = p[pos];
    if (b < 0x80) cp = b;
    else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; len = 2; }
    else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; len = 3; }
    else if ((b & 0xF8) == 0xF0) { cp = b & 0x07; len = 4; }
    else cp = b;
    if (pos + len > text.size()) len = 1;
    else {
        for (size_t i = 1; i < len; i++) cp = (cp << 6) | (p[pos + i] & 0x3F);
    }
    pos += len;
    return cp;
}

bool anchorAllowed(const std::string& anchor) {
    return anchor.size() == 2;
}

} // namespace

struct GlyphEngine::Impl {
    FT_Library library = nullptr;
    bool nativeProfile=false;

    struct FaceEntry {
        FT_Face face = nullptr;
        std::unique_ptr<std::string> bytes;
        double size = -1.0;
    };
    std::map<std::string, FaceEntry> faces;

    explicit Impl(bool native) : nativeProfile(native) { FT_Init_FreeType(&library); }
    ~Impl() {
        for (auto& kv : faces) {
            if (kv.second.face != nullptr) FT_Done_Face(kv.second.face);
        }
        if (library != nullptr) FT_Done_FreeType(library);
    }

    // Pillow font_new 的尺寸设置：FT_SIZE_REQUEST_TYPE_NOMINAL + trunc(size*64)
    FT_Face faceFor(const std::string& path, int index, double size, std::string& err) {
        const std::string key = path + "|" + std::to_string(index);
        auto it = faces.find(key);
        if (it == faces.end()) {
            FaceEntry entry;
            // Keep bytes, never a file stream: client updates must be able to replace the font.
            entry.bytes = std::make_unique<std::string>();
            if (!readFileBin(u8path(path), *entry.bytes, err)) return nullptr;
            if (entry.bytes->size() > size_t(std::numeric_limits<FT_Long>::max()) ||
                FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte*>(entry.bytes->data()),
                                   static_cast<FT_Long>(entry.bytes->size()), index, &entry.face)) {
                err = "无法打开字体: " + path;
                return nullptr;
            }
            it = faces.emplace(key, std::move(entry)).first;
        }
        FT_Face face = it->second.face;
        if (it->second.size != size) {
            FT_Size_RequestRec req;
            req.type = FT_SIZE_REQUEST_TYPE_NOMINAL;
            const long width = static_cast<long>(size * 64.0);
            req.width = width;
            req.height = width;
            req.horiResolution = 0;
            req.vertResolution = 0;
            const auto status=nativeProfile?FT_Set_Char_Size(face,width,width,0,0):FT_Request_Size(face,&req);
            if (status) {
                err = "设置字号失败";
                return nullptr;
            }
            it->second.size = size;
        }
        return face;
    }
};

GlyphEngine::GlyphEngine(bool nativeProfile) : impl_(new Impl(nativeProfile)) {}
GlyphEngine::~GlyphEngine() { delete impl_; }

namespace {

// text_layout_fallback：逐码点取字形下标与步进，kerning 累加到前一字形
void layoutFallback(FT_Face face, const std::string& text, std::vector<GlyphInfo>& out, int loadFlags) {
    out.clear();
    const bool kerning = FT_HAS_KERNING(face) != 0;
    FT_UInt lastIndex = 0;
    size_t pos = 0;
    while (pos < text.size()) {
        const uint32_t cp = nextCodepoint(text, pos);
        GlyphInfo info;
        info.index = FT_Get_Char_Index(face, cp);
        if (FT_Load_Glyph(face, info.index, loadFlags)) continue;
        if (kerning && lastIndex != 0 && info.index != 0) {
            FT_Vector delta;
            if (FT_Get_Kerning(face, lastIndex, info.index, FT_KERNING_DEFAULT, &delta) == 0) {
                if (!out.empty()) {
                    out.back().xAdvance += pixelOf(delta.x);
                    out.back().yAdvance += pixelOf(delta.y);
                }
            }
        }
        info.xAdvance = face->glyph->metrics.horiAdvance;
        info.yAdvance = 0;
        lastIndex = info.index;
        out.push_back(info);
    }
}

// bounding_box_and_anchors（横向）
bool boundingBoxAndAnchors(FT_Face face, const std::string& anchor,
                           const std::vector<GlyphInfo>& glyphs, int loadFlags, int& width,
                           int& height, int& xOffset, int& yOffset) {
    long position = 0;
    int xMin = 0, xMax = 0, yMin = 0, yMax = 0;
    for (size_t i = 0; i < glyphs.size(); i++) {
        const int px = static_cast<int>(pixelOf(position + glyphs[i].xOffset));
        const int py = static_cast<int>(pixelOf(glyphs[i].yOffset));
        position += glyphs[i].xAdvance;
        const int advanced = static_cast<int>(pixelOf(position));
        if (advanced > xMax) xMax = advanced;

        if (FT_Load_Glyph(face, glyphs[i].index, loadFlags)) return false;
        FT_Glyph glyph = nullptr;
        if (FT_Get_Glyph(face->glyph, &glyph)) return false;
        FT_BBox bbox;
        FT_Glyph_Get_CBox(glyph, FT_GLYPH_BBOX_PIXELS, &bbox);
        if (bbox.xMax + px > xMax) xMax = bbox.xMax + px;
        if (bbox.xMin + px < xMin) xMin = bbox.xMin + px;
        if (bbox.yMax + py > yMax) yMax = bbox.yMax + py;
        if (bbox.yMin + py < yMin) yMin = bbox.yMin + py;
        FT_Done_Glyph(glyph);
    }

    int xAnchor = 0, yAnchor = 0;
    if (!glyphs.empty()) {
        switch (anchor[0]) {
            case 'l': xAnchor = 0; break;
            case 'm': xAnchor = static_cast<int>(pixelOf(position / 2)); break;
            case 'r': xAnchor = static_cast<int>(pixelOf(position)); break;
            default: return false;
        }
        switch (anchor[1]) {
            case 'a': yAnchor = static_cast<int>(pixelOf(face->size->metrics.ascender)); break;
            case 't': yAnchor = yMax; break;
            case 'm':
                yAnchor = static_cast<int>(pixelOf(
                    (face->size->metrics.ascender + face->size->metrics.descender) / 2));
                break;
            case 's': yAnchor = 0; break;
            case 'b': yAnchor = yMin; break;
            case 'd': yAnchor = static_cast<int>(pixelOf(face->size->metrics.descender)); break;
            default: return false;
        }
    }
    width = xMax - xMin;
    height = yMax - yMin;
    xOffset = -xAnchor + xMin;
    yOffset = -(-yAnchor + yMax);
    return true;
}

} // namespace

bool GlyphEngine::renderMask(const std::string& fontPath, int faceIndex, double size,
                             const std::string& text, const std::string& anchor,
                             double strokeWidth, bool strokeFilled, double startX,
                             double startY, TextMask& out, std::string& err) {
    out = TextMask();
    if (!anchorAllowed(anchor)) {
        err = "不支持的 anchor: " + anchor;
        return false;
    }
    FT_Face face = impl_->faceFor(fontPath, faceIndex, size, err);
    if (face == nullptr) return false;

    if (text.empty()) return true;   // Pillow：count==0 → 空掩码

    std::vector<GlyphInfo> glyphs;
    int loadFlags = strokeWidth != 0.0 ? FT_LOAD_NO_BITMAP : FT_LOAD_DEFAULT;
    // Candidate parameters from the available Classic KG3D_TextFormat source.
    // These are not certified as the HD Cocos client's exact parameters.
    if(impl_->nativeProfile)loadFlags|=FT_LOAD_TARGET_LIGHT|FT_LOAD_IGNORE_GLOBAL_ADVANCE_WIDTH;
    layoutFallback(face, text, glyphs, impl_->nativeProfile?loadFlags:FT_LOAD_DEFAULT);
    int width = 0, height = 0, xOffset = 0, yOffset = 0;
    if (!boundingBoxAndAnchors(face, anchor, glyphs, loadFlags, width, height, xOffset,
                               yOffset)) {
        err = "计算文本包围盒失败";
        return false;
    }
    width += static_cast<int>(std::ceil(strokeWidth * 2.0 + startX));
    height += static_cast<int>(std::ceil(strokeWidth * 2.0 + startY));
    xOffset = static_cast<int>(std::round(xOffset - strokeWidth));
    yOffset = static_cast<int>(std::round(yOffset - strokeWidth));
    if (glyphs.empty() || width == 0 || height == 0) {
        out.offsetX = xOffset;
        out.offsetY = yOffset;
        return true;
    }

    FT_Stroker stroker = nullptr;
    if (strokeWidth != 0.0) {
        if (FT_Stroker_New(impl_->library, &stroker)) {
            err = "创建描边器失败";
            return false;
        }
        FT_Stroker_Set(stroker, static_cast<FT_Fixed>(std::round(strokeWidth * 64.0)),
                       FT_STROKER_LINECAP_ROUND, FT_STROKER_LINEJOIN_ROUND, 0);
    }

    // 第一遍：求 x_min / y_max（决定笔位）
    long penX = 0, penY = 0;
    int xMin = 0, yMax = 0;
    for (size_t i = 0; i < glyphs.size(); i++) {
        const int px = static_cast<int>(pixelOf(penX + glyphs[i].xOffset));
        const int py = static_cast<int>(pixelOf(penY + glyphs[i].yOffset));
        if (FT_Load_Glyph(face, glyphs[i].index, loadFlags | FT_LOAD_RENDER)) {
            if (stroker != nullptr) FT_Stroker_Done(stroker);
            err = "加载字形失败";
            return false;
        }
        const FT_GlyphSlot slot = face->glyph;
        if (static_cast<int>(slot->bitmap_top) + py > yMax) {
            yMax = static_cast<int>(slot->bitmap_top) + py;
        }
        if (static_cast<int>(slot->bitmap_left) + px < xMin) {
            xMin = static_cast<int>(slot->bitmap_left) + px;
        }
        penX += glyphs[i].xAdvance;
        penY += glyphs[i].yAdvance;
    }

    long x = std::lround((-xMin + strokeWidth + startX) * 64.0);
    long y = std::lround((-yMax + (-strokeWidth) - startY) * 64.0);
    if (stroker == nullptr) loadFlags |= FT_LOAD_RENDER;

    out.width = width;
    out.height = height;
    out.pixels.assign(static_cast<size_t>(width) * height, 0);
    out.offsetX = xOffset;
    out.offsetY = yOffset;

    FT_Bitmap converted;
    bool convertedReady = false;
    for (size_t i = 0; i < glyphs.size(); i++) {
        const int px = static_cast<int>(pixelOf(x + glyphs[i].xOffset));
        const int py = static_cast<int>(pixelOf(y + glyphs[i].yOffset));
        if (FT_Load_Glyph(face, glyphs[i].index, loadFlags)) {
            if (convertedReady) FT_Bitmap_Done(impl_->library, &converted);
            if (stroker != nullptr) FT_Stroker_Done(stroker);
            err = "加载字形失败";
            return false;
        }
        FT_Glyph glyph = nullptr;
        FT_Bitmap bitmap = face->glyph->bitmap;
        int xx = 0, yy = 0;
        if (stroker != nullptr) {
            if (FT_Get_Glyph(face->glyph, &glyph)) { err = "取字形失败"; goto fail; }
            FT_Error strokeError = strokeFilled
                ? FT_Glyph_StrokeBorder(&glyph, stroker, 0, 1)
                : FT_Glyph_Stroke(&glyph, stroker, 1);
            if (strokeError) { FT_Done_Glyph(glyph); err = "描边失败"; goto fail; }
            FT_Vector origin = {0, 0};
            if (FT_Glyph_To_Bitmap(&glyph, FT_RENDER_MODE_NORMAL, &origin, 1)) {
                FT_Done_Glyph(glyph);
                err = "字形转位图失败";
                goto fail;
            }
            const FT_BitmapGlyph bitmapGlyph = reinterpret_cast<FT_BitmapGlyph>(glyph);
            bitmap = bitmapGlyph->bitmap;
            xx = px + bitmapGlyph->left;
            yy = -(py + bitmapGlyph->top);
        } else {
            bitmap = face->glyph->bitmap;
            xx = px + face->glyph->bitmap_left;
            yy = -(py + face->glyph->bitmap_top);
        }

        if (bitmap.buffer != nullptr) {
            unsigned int convertScale = 1;
            switch (bitmap.pixel_mode) {
                case FT_PIXEL_MODE_MONO: convertScale = 255; break;
                case FT_PIXEL_MODE_GRAY2: convertScale = 255 / 3; break;
                case FT_PIXEL_MODE_GRAY4: convertScale = 255 / 15; break;
                case FT_PIXEL_MODE_GRAY: convertScale = 1; break;
                default:
                    if (glyph != nullptr) FT_Done_Glyph(glyph);
                    err = "不支持的位图格式";
                    goto fail;
            }
            if (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY) {
                if (!convertedReady) {
                    FT_Bitmap_Init(&converted);
                    convertedReady = true;
                }
                if (FT_Bitmap_Convert(impl_->library, &bitmap, &converted, 1)) {
                    if (glyph != nullptr) FT_Done_Glyph(glyph);
                    err = "位图格式转换失败";
                    goto fail;
                }
                bitmap = converted;
            }

            int x0 = 0;
            int x1 = static_cast<int>(bitmap.width);
            if (xx < 0) x0 = -xx;
            if (xx + x1 > out.width) x1 = out.width - xx;
            const unsigned char* source = bitmap.buffer;
            for (unsigned int bitmapY = 0; bitmapY < bitmap.rows; bitmapY++, yy++) {
                if (yy >= 0 && yy < out.height) {
                    uint8_t* target = out.pixels.data() + static_cast<size_t>(yy) * out.width;
                    for (int k = x0; k < x1; k++) {
                        const unsigned int srcAlpha = source[k] * convertScale;
                        if (srcAlpha == 0) continue;
                        uint8_t& dst = target[xx + k];
                        dst = dst > 0
                            ? static_cast<uint8_t>(std::min(255, static_cast<int>(
                                  srcAlpha + mulDiv255(dst, 255 - static_cast<int>(srcAlpha)))))
                            : static_cast<uint8_t>(std::min(255u, srcAlpha));
                    }
                }
                source += bitmap.pitch;
            }
        }
        x += glyphs[i].xAdvance;
        y += glyphs[i].yAdvance;
        if (glyph != nullptr) FT_Done_Glyph(glyph);
        continue;
    fail:
        if (convertedReady) FT_Bitmap_Done(impl_->library, &converted);
        if (stroker != nullptr) FT_Stroker_Done(stroker);
        return false;
    }
    if (convertedReady) FT_Bitmap_Done(impl_->library, &converted);
    if (stroker != nullptr) FT_Stroker_Done(stroker);
    return true;
}

void blendMask(Image& image, int x, int y, const TextMask& mask, const uint8_t ink[4]) {
    if (mask.empty()) return;
    const int left = std::max(0, x);
    const int top = std::max(0, y);
    const int right = std::min(image.width, x + mask.width);
    const int bottom = std::min(image.height, y + mask.height);
    if (right <= left || bottom <= top) return;
    for (int dy = top; dy < bottom; dy++) {
        const uint8_t* maskRow = mask.pixels.data()
            + static_cast<size_t>(dy - y) * mask.width;
        uint8_t* out = image.at(0, dy);
        for (int dx = left; dx < right; dx++) {
            const int maskValue = maskRow[dx - x];
            uint8_t* pixel = out + static_cast<size_t>(dx) * 4;
            // 对应 fill_mask_L 的 RGBA 目标分支：RGB 通道在目标完全透明时用满掩码
            for (int channel = 0; channel < 4; channel++) {
                int channelMask = maskValue;
                if (channel != 3 && channelMask != 0) {
                    channelMask = 255 - (255 - channelMask)
                        * (1 - (255 - static_cast<int>(pixel[3])) / 255);
                }
                pixel[channel] = static_cast<uint8_t>(
                    blendChannel(channelMask, pixel[channel], ink[channel]));
            }
        }
    }
}

namespace {

void blendGlyphMask(Image& image, int x, int y, double startY, const TextMask& mask,
                    double italicShear, const uint8_t ink[4]) {
    if (mask.empty()) return;
    if (italicShear == 0.0) {
        blendMask(image, x + mask.offsetX, y + mask.offsetY, mask, ink);
        return;
    }
    // Transform just this mask. A whole-canvas transform per upright character is
    // quadratic for a long column, and would shear other baselines together.
    const double baseline = startY - mask.offsetY;
    const double firstShift = italicShear * (baseline - 0.5);
    const double lastShift = italicShear * (baseline - mask.height + 0.5);
    const int leftShift = static_cast<int>(std::floor(std::min(firstShift, lastShift)));
    const int rightShift = static_cast<int>(std::ceil(std::max(firstShift, lastShift)));
    TextMask sheared;
    sheared.width = mask.width + rightShift - leftShift;
    sheared.height = mask.height;
    sheared.pixels.resize(static_cast<size_t>(sheared.width) * sheared.height);
    for (int row = 0; row < mask.height; ++row) {
        const double translation = italicShear * (baseline - row - 0.5) - leftShift;
        const int offset = static_cast<int>(std::floor(translation));
        const double fraction = translation - offset;
        const auto* src = mask.pixels.data() + static_cast<size_t>(row) * mask.width;
        auto* dst = sheared.pixels.data() + static_cast<size_t>(row) * sheared.width + offset;
        double previous = 0;
        for (int col = 0; col < mask.width; ++col) {
            dst[col] = static_cast<uint8_t>(std::lround(src[col] * (1.0 - fraction) + previous * fraction));
            previous = src[col];
        }
        if (offset + mask.width < sheared.width)
            dst[mask.width] = static_cast<uint8_t>(std::lround(previous * fraction));
    }
    blendMask(image, x + mask.offsetX + leftShift, y + mask.offsetY, sheared, ink);
}

} // namespace

bool drawText(Image& image, double x, double y, const std::string& text,
              const TextPaint& paint, ITextRaster& engine, std::string& err) {
    if (text.empty()) return true;
    // Pillow ImageDraw.text：x = int(xy[0])（向零截断）、start = modf(xy[0])
    const int baseX = static_cast<int>(x);
    const int baseY = static_cast<int>(y);
    double intPart = 0.0;
    const double startX = std::modf(x, &intPart);
    const double startY = std::modf(y, &intPart);

    auto render=[&](double stroke,TextMask& mask) {
        return paint.systemFontFamily.empty()
            ?engine.renderMask(paint.fontPath,paint.faceIndex,paint.size,text,paint.anchor,stroke,true,startX,startY,mask,err)
            :engine.renderSystemMask(paint.systemFontFamily,paint.fontPath,paint.faceIndex,paint.size,text,paint.anchor,stroke,true,startX,startY,mask,err);
    };
    TextMask mask;
    if (!render(paint.strokeWidth,mask)) {
        return false;
    }
    const bool hasStroke = paint.strokeWidth != 0.0;
    if (hasStroke) {
        blendGlyphMask(image, baseX, baseY, startY, mask, paint.italicShear, paint.strokeFill);
        // ImageDraw.text 只在 ink != stroke_ink 时才补画一次正常文本；两者同色时
        // 描边那一遍（stroke_filled=True 的掩码）就是最终结果，再画一遍会让抗锯齿
        // 叠加，个别像素差 1。
        if (std::memcmp(paint.fill, paint.strokeFill, 4) == 0) return true;
        TextMask plainMask;
        if (!render(0.0,plainMask)) {
            return false;
        }
        blendGlyphMask(image, baseX, baseY, startY, plainMask, paint.italicShear, paint.fill);
        return true;
    }
    blendGlyphMask(image, baseX, baseY, startY, mask, paint.italicShear, paint.fill);
    return true;
}

} // namespace pr
