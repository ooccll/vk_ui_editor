// sprite_frame.cpp — 图集帧的裁切与精灵渲染（对应 atlas_reader.py + renderer._apply_tint）
#include "sprite_frame.h"
#include "math_match.h"
#include "parallel.h"
#include "prof.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace pr {

// 精灵取帧管线各段的累计耗时（PREFAB_PROFILE=1 时汇总输出）：
// 解码 PNG / 裁切 / 缩放(两遍重采样) / 九宫格 / 填充遮罩
std::atomic<uint64_t> g_spriteDecodeNs{0};
std::atomic<uint64_t> g_spriteCropNs{0};
std::atomic<uint64_t> g_spriteResizeNs{0};
std::atomic<uint64_t> g_spriteNineSliceNs{0};
std::atomic<uint64_t> g_spriteFillNs{0};
std::atomic<uint64_t> g_spriteResizeCalls{0};
std::atomic<uint64_t> g_spriteResizeSrcPx{0};

void reportSpriteFrameProfile() {
    if (profEnabled()) {
        std::fprintf(stderr, "[prof] %-32s %8llu 次\n", "render.spriteResizeCalls",
                     (unsigned long long)g_spriteResizeCalls.exchange(0));
        std::fprintf(stderr, "[prof] %-32s %8llu 源像素\n", "render.spriteResizeSrcPx",
                     (unsigned long long)g_spriteResizeSrcPx.exchange(0));
    }
    profReportAccum("render.spriteDecode", g_spriteDecodeNs);
    profReportAccum("render.spriteCrop", g_spriteCropNs);
    profReportAccum("render.spriteResize", g_spriteResizeNs);
    profReportAccum("render.spriteNineSlice", g_spriteNineSliceNs);
    profReportAccum("render.spriteFill", g_spriteFillNs);
}

namespace {

constexpr double kPi = 3.14159265358979323846;

// Python round(x) 到整数（平局取偶）
int pyRoundToInt(double value) { return static_cast<int>(std::nearbyint(value)); }

// Pillow BLEND(mask, in1, in2) = DIV255(in1*(255-mask) + in2*mask)
// DIV255(a) = SHIFTFORDIV255(a + 128)；漏掉 +128 会整体偏 1
int div255(int a) {
    const int biased = a + 128;
    return ((biased >> 8) + biased) >> 8;
}
int blendChannel(int mask, int in1, int in2) { return div255(in1 * (255 - mask) + in2 * mask); }

double floorMod(double value, double modulus) {
    const double result = std::fmod(value, modulus);
    return result < 0.0 ? result + modulus : result;
}

Image newTransparent(int w, int h) { return Image(std::max(0, w), std::max(0, h), 0, 0, 0, 0); }


// PIL Image.Transpose.ROTATE_90（逆时针 90°）：dest(x', y') = src(W-1-y', x')
Image rotate90Impl(const Image& src) {
    Image out(src.height, src.width);
    parallelRows(out.height, [&](int rowBegin, int rowEnd) {
        for (int y = rowBegin; y < rowEnd; y++) {
            for (int x = 0; x < out.width; x++) {
                const uint8_t* s = src.at(src.width - 1 - y, x);
                uint8_t* t = out.at(x, y);
                t[0] = s[0]; t[1] = s[1]; t[2] = s[2]; t[3] = s[3];
            }
        }
    });
    return out;
}

// PIL Image.paste(im, (x, y))：无掩码，直接覆盖（越界部分裁剪）
void pastePlain(Image& dst, const Image& src, int x, int y) {
    const int left = std::max(0, x);
    const int top = std::max(0, y);
    const int right = std::min(dst.width, x + src.width);
    const int bottom = std::min(dst.height, y + src.height);
    if (right <= left || bottom <= top) return;
    for (int dy = top; dy < bottom; dy++) {
        std::memcpy(dst.at(left, dy), src.at(left - x, dy - y),
                    static_cast<size_t>(right - left) * 4);
    }
}

// PIL Image.paste(im, (0, 0), mask)：L 掩码混入，对应 paste_mask_L 的 BLEND
Image pasteWithMask(const Image& base, const Image& src, const Mask& mask) {
    Image out = base;
    const int w = std::min({out.width, src.width, mask.width});
    const int h = std::min({out.height, src.height, mask.height});
    parallelRows(h, [&](int rowBegin, int rowEnd) {
        for (int y = rowBegin; y < rowEnd; y++) {
            for (int x = 0; x < w; x++) {
                const int a = mask.at(x, y);
                uint8_t* o = out.at(x, y);
                const uint8_t* s = src.at(x, y);
                for (int i = 0; i < 4; i++) o[i] = static_cast<uint8_t>(blendChannel(a, o[i], s[i]));
            }
        }
    });
    return out;
}

// 精灵缩放。model < 0 = pillow（复刻 PIL.Image.resize，历史口径）；
// model >= 0 = 引擎口径 GPU 双线性变体（见 raster_image.resizeBilinearEngine）。
Image resizeTexture(const Image& src, int width, int height, int model) {
    g_spriteResizeCalls.fetch_add(1, std::memory_order_relaxed);
    g_spriteResizeSrcPx.fetch_add(static_cast<uint64_t>(src.width) * src.height,
                                  std::memory_order_relaxed);
    return model < 0 ? resizeBilinear(src, width, height)
                     : resizeBilinearEngine(src, width, height, model);
}

} // namespace

// Pillow 原语的公共包装（在匿名命名空间之外，避免与内部实现重名）
// PIL Image.crop 语义（越界补 0）与 raster_image.cropImage 是同一份实现，
// 这里只保留导出名，供对拍脚本按原语核对
Image cropPil(const Image& src, int left, int top, int right, int bottom) {
    return cropImage(src, left, top, right, bottom);
}

Image rotate90(const Image& src) { return rotate90Impl(src); }

std::string spriteTexturePath(const AssetIndex& index, const SpriteMeta& info) {
    std::string texturePath = index.resolveTexturePath(info.rawTextureUuid);
    if (texturePath.empty() && !info.plist.empty()) {
        const size_t dot = info.plist.find_last_of('.');
        texturePath = dot == std::string::npos ? info.plist : info.plist.substr(0, dot);
        texturePath += ".png";
    }
    return texturePath;
}

void AtlasCache::prefetch(const std::vector<std::string>& texturePaths) {
    std::vector<std::string> pending;
    for (const std::string& path : texturePaths) {
        if (path.empty() || textures_.find(path) != textures_.end()) continue;
        if (std::find(pending.begin(), pending.end(), path) != pending.end()) continue;
        pending.push_back(path);
    }
    if (pending.size() < 2) return;   // 只有一张时不值得开线程
    std::vector<Image> decoded(pending.size());
    std::vector<std::string> errors(pending.size());
    // 每张 PNG 的解码彼此独立（stb 无共享状态），可安全并行；失败的条目不入缓存，
    // 绘制时仍会按原逻辑再试一次并计入缺失精灵帧。
    parallelRows(static_cast<int>(pending.size()), [&](int rowBegin, int rowEnd) {
        for (int i = rowBegin; i < rowEnd; i++) {
            ProfAccum _accum(g_spriteDecodeNs);
            decodePng(pending[static_cast<size_t>(i)], decoded[static_cast<size_t>(i)],
                      errors[static_cast<size_t>(i)]);
        }
    }, /*minRowsPerThread=*/1);
    for (size_t i = 0; i < pending.size(); i++) {
        usedTextures_.insert(pending[i]);
        if (!decoded[i].empty()) textures_.emplace(pending[i], std::move(decoded[i]));
    }
}

const Image* AtlasCache::getTextureImage(const std::string& texturePath) {
    if (texturePath.empty()) return nullptr;
    usedTextures_.insert(texturePath);
    auto cached = textures_.find(texturePath);
    if (cached == textures_.end()) {
        Image texture;
        std::string err;
        {
            ProfAccum _accum(g_spriteDecodeNs);
            if (profEnabled()) {
                std::fprintf(stderr, "[prof]   decode-on-demand %s\n", texturePath.c_str());
            }
            if (!decodePng(texturePath, texture, err)) return nullptr;
        }
        cached = textures_.emplace(texturePath, std::move(texture)).first;
    }
    return &cached->second;
}

void AtlasCache::releaseDecoded() {
    textures_.clear();
    surfaces_.clear();
    surfaceBytes_ = 0;
}

bool AtlasCache::invalidateTextures(const std::function<bool(const std::string&)>& changed) {
    bool used = false;
    for (const auto& path : usedTextures_) {
        if (!changed(path)) continue;
        textures_.erase(path);
        used = true;
    }
    if (used) {
        surfaces_.clear();
        surfaceBytes_ = 0;
    }
    return used;
}

bool AtlasCache::getSpriteImage(const SpriteMeta& info, Image& out) {
    const Image* source=getTextureImage(spriteTexturePath(index_,info));
    if (!source) return false;
    const Image& atlas=*source;

    const double trimX = info.trimX;
    const double trimY = info.trimY;
    const double frameWidth = info.width;
    const double frameHeight = info.height;
    if (frameWidth <= 0.0 || frameHeight <= 0.0) return false;

    ProfAccum _accumCrop(g_spriteCropNs);
    if (info.rotated) {
        Image crop = cropPil(atlas, static_cast<int>(trimX), static_cast<int>(trimY),
                             static_cast<int>(trimX + frameHeight),
                             static_cast<int>(trimY + frameWidth));
        out = rotate90(crop);
    } else {
        out = cropPil(atlas, static_cast<int>(trimX), static_cast<int>(trimY),
                      static_cast<int>(trimX + frameWidth),
                      static_cast<int>(trimY + frameHeight));
    }
    return true;
}

Image applyFillMask(const Image& base, int fillType, double fillStart, double fillRange,
                    double centerX, double centerY) {
    const int width = base.width;
    const int height = base.height;
    if (width <= 0 || height <= 0) return base;
    if (fillRange >= 1.0 || fillRange <= -1.0) {
        if (fillType == 2 || fillStart == 0.0) return base;
    }

    Mask mask(width, height, 0);
    if (fillType == 0 || fillType == 1) {
        double startNorm = fillStart;
        double endNorm = fillStart + fillRange;
        if (fillRange < 0.0) std::swap(startNorm, endNorm);
        startNorm = std::clamp(startNorm, 0.0, 1.0);
        endNorm = std::clamp(endNorm, 0.0, 1.0);
        if (fillType == 0) {
            const int left = pyRoundToInt(startNorm * width);
            const int right = pyRoundToInt(endNorm * width);
            if (right > left) {
                for (int y = 0; y < height; y++) {
                    for (int x = left; x < right; x++) mask.at(x, y) = 255;
                }
            }
        } else {
            const int top = pyRoundToInt((1.0 - endNorm) * height);
            const int bottom = pyRoundToInt((1.0 - startNorm) * height);
            if (bottom > top) {
                for (int y = top; y < bottom; y++) {
                    for (int x = 0; x < width; x++) mask.at(x, y) = 255;
                }
            }
        }
    } else {
        const double cx = centerX * width;
        const double cy = (1.0 - centerY) * height;
        const double start = fillStart + std::min(0.0, fillRange);
        const double span = std::min(1.0, std::fabs(fillRange));
        parallelRows(height, [&](int rowBegin, int rowEnd) {
            for (int y = rowBegin; y < rowEnd; y++) {
                for (int x = 0; x < width; x++) {
                    const double angle = floorMod(
                        msAtan2(cy - y - 0.5, x + 0.5 - cx) / (2.0 * kPi), 1.0);
                    if (floorMod(angle - start, 1.0) < span) mask.at(x, y) = 255;
                }
            }
        });
    }
    return pasteWithMask(newTransparent(width, height), base, mask);
}

Image renderNineSlice(const Image& src, int targetWidth, int targetHeight, int borderTop,
                      int borderBottom, int borderLeft, int borderRight, int model) {
    const int sw = src.width;
    const int sh = src.height;
    if (targetWidth <= 0 || targetHeight <= 0) return src;
    const int bl = std::min(borderLeft, sw - 1);
    const int br = std::min(borderRight, sw - bl - 1);
    const int bt = std::min(borderTop, sh - 1);
    const int bb = std::min(borderBottom, sh - bt - 1);
    if (bl + br >= sw || bt + bb >= sh) return resizeTexture(src, targetWidth, targetHeight, model);

    const double dx = std::min(1.0, static_cast<double>(targetWidth) / std::max(1, bl + br));
    const double dy = std::min(1.0, static_cast<double>(targetHeight) / std::max(1, bt + bb));
    const int dl = pyRoundToInt(bl * dx);
    const int dr = std::min(targetWidth - dl, pyRoundToInt(br * dx));
    const int dt = pyRoundToInt(bt * dy);
    const int db = std::min(targetHeight - dt, pyRoundToInt(bb * dy));
    const int srcX[4] = {0, bl, sw - br, sw};
    const int srcY[4] = {0, bt, sh - bb, sh};
    const int dstX[4] = {0, dl, targetWidth - dr, targetWidth};
    const int dstY[4] = {0, dt, targetHeight - db, targetHeight};

    Image result = newTransparent(targetWidth, targetHeight);
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) {
            const int w = dstX[col + 1] - dstX[col];
            const int h = dstY[row + 1] - dstY[row];
            if (w <= 0 || h <= 0) continue;
            if (srcX[col + 1] <= srcX[col] || srcY[row + 1] <= srcY[row]) continue;
            const Image patch = cropPil(src, srcX[col], srcY[row], srcX[col + 1], srcY[row + 1]);
            pastePlain(result, resizeTexture(patch, w, h, model), dstX[col], dstY[row]);
        }
    }
    return result;
}

AtlasCache::SurfaceKey AtlasCache::makeSurfaceKey(const SpriteMeta& info, int targetWidth,
                                                 int targetHeight, const SpriteSettings& s) {
    return SurfaceKey(&info, targetWidth, targetHeight, s.type, s.trimmedMode,
                      s.previewNativeTexture, s.noResize, s.samplerModel, s.fillType,
                      s.previewScaleX, s.previewScaleY, s.fillStart, s.fillRange, s.fillCenterX,
                      s.fillCenterY);
}

bool AtlasCache::surfaceLookup(const SpriteMeta& info, int targetWidth, int targetHeight,
                               const SpriteSettings& settings, Image& out) {
    const auto it = surfaces_.find(makeSurfaceKey(info, targetWidth, targetHeight, settings));
    if (it == surfaces_.end()) return false;
    out = it->second.image;              // 复制：调用方会就地翻转/着色，不能共享同一缓冲
    it->second.lastUse = ++surfaceTick_;
    return true;
}

void AtlasCache::surfaceStore(const SpriteMeta& info, int targetWidth, int targetHeight,
                             const SpriteSettings& settings, const Image& image) {
    if (image.empty()) return;
    const SurfaceKey key = makeSurfaceKey(info, targetWidth, targetHeight, settings);
    const size_t bytes = image.pixels.size();
    if (bytes > kSurfaceBudgetBytes) return;   // 单张就超预算：不缓存，避免把整池挤空
    auto existing = surfaces_.find(key);
    if (existing != surfaces_.end()) surfaceBytes_ -= existing->second.image.pixels.size();
    // 超预算时按最近使用时间淘汰，直到装得下
    while (surfaceBytes_ + bytes > kSurfaceBudgetBytes && !surfaces_.empty()) {
        auto oldest = surfaces_.begin();
        for (auto it = surfaces_.begin(); it != surfaces_.end(); ++it)
            if (it->second.lastUse < oldest->second.lastUse) oldest = it;
        surfaceBytes_ -= oldest->second.image.pixels.size();
        surfaces_.erase(oldest);
    }
    SurfaceEntry entry;
    entry.image = image;
    entry.lastUse = ++surfaceTick_;
    surfaceBytes_ += bytes;
    surfaces_.insert_or_assign(key, std::move(entry));
}

namespace {

bool renderSpriteFrameUncached(AtlasCache& cache, const SpriteMeta& info, int targetWidth,
                               int targetHeight, const SpriteSettings& settings, Image& out) {
    Image sprite;
    if (!cache.getSpriteImage(info, sprite)) return false;
    const int targetW = std::max(1, pyRoundToInt(
        targetWidth != 0 ? static_cast<double>(targetWidth) : static_cast<double>(sprite.width ? sprite.width : 1)));
    const int targetH = std::max(1, pyRoundToInt(
        targetHeight != 0 ? static_cast<double>(targetHeight) : static_cast<double>(sprite.height ? sprite.height : 1)));

    if (settings.type == 0 && settings.previewNativeTexture && settings.trimmedMode) {
        out = sprite;
        return true;
    }

    if (settings.type == 1) {
        const double scaleX = std::fabs(settings.previewScaleX);
        const double scaleY = std::fabs(settings.previewScaleY);
        if (scaleX != 1.0 || scaleY != 1.0) {
            ProfAccum _accum(g_spriteResizeNs);
            sprite = resizeTexture(sprite, std::max(1, pyRoundToInt(sprite.width * scaleX)),
                                   std::max(1, pyRoundToInt(sprite.height * scaleY)),
                                   settings.samplerModel);
        }
        const int borderTop = pyRoundToInt(info.borderTop * scaleY);
        const int borderBottom = pyRoundToInt(info.borderBottom * scaleY);
        const int borderLeft = pyRoundToInt(info.borderLeft * scaleX);
        const int borderRight = pyRoundToInt(info.borderRight * scaleX);
        if (borderTop + borderBottom + borderLeft + borderRight > 0) {
            ProfAccum _accum(g_spriteNineSliceNs);
            out = renderNineSlice(sprite, targetW, targetH, borderTop, borderBottom, borderLeft,
                                  borderRight, settings.samplerModel);
            return true;
        }
    }

    if (settings.type == 2) {
        const double unitScaleX = std::fabs(settings.previewScaleX);
        const double unitScaleY = std::fabs(settings.previewScaleY);
        const int tileW = std::max(1, pyRoundToInt(sprite.width * unitScaleX));
        const int tileH = std::max(1, pyRoundToInt(sprite.height * unitScaleY));
        const Image tile = [&] {
            ProfAccum _accum(g_spriteResizeNs);
            return resizeTexture(sprite, tileW, tileH, settings.samplerModel);
        }();
        // Cocos 从底部填充不完整的行
        Image tiled = newTransparent(targetW, targetH);
        for (int y = 0; y < targetH; y++) {
            const int sy = (tileH - 1) - ((targetH - 1 - y) % tileH);
            for (int x = 0; x < targetW; x++) {
                const int sx = x % tileW;
                const uint8_t* s = tile.at(sx, sy);
                uint8_t* t = tiled.at(x, y);
                t[0] = s[0]; t[1] = s[1]; t[2] = s[2]; t[3] = s[3];
            }
        }
        out = tiled;
        return true;
    }

    if (settings.type == 0 && !settings.trimmedMode) {
        const int rawW = std::max(1, static_cast<int>(info.rawWidth != 0.0 ? info.rawWidth
                                                                         : sprite.width));
        const int rawH = std::max(1, static_cast<int>(info.rawHeight != 0.0 ? info.rawHeight
                                                                           : sprite.height));
        Image restored = newTransparent(rawW, rawH);
        const int x = pyRoundToInt((rawW - sprite.width) / 2.0 + info.offsetX);
        const int y = pyRoundToInt((rawH - sprite.height) / 2.0 - info.offsetY);
        pastePlain(restored, sprite, x, y);
        sprite = restored;
    }

    Image rendered;
    if (settings.noResize) {
        rendered = sprite;
    } else {
        ProfAccum _accum(g_spriteResizeNs);
        rendered = resizeTexture(sprite, targetW, targetH, settings.samplerModel);
    }
    if (settings.type != 3) {
        out = rendered;
        return true;
    }
    {
        ProfAccum _accum(g_spriteFillNs);
        out = applyFillMask(rendered, settings.fillType, settings.fillStart, settings.fillRange,
                            settings.fillCenterX, settings.fillCenterY);
    }
    return true;
}

} // namespace

bool renderSpriteFrame(AtlasCache& cache, const SpriteMeta& info, int targetWidth,
                       int targetHeight, const SpriteSettings& settings, Image& out) {
    // 跨帧复用：同一 (帧, 目标尺寸, 全部设置) 的重算结果逐字节相同，命中即省掉缩放/九宫格/
    // 平铺/填充。改属性时绝大多数精灵的显示尺寸没变，因此这一层能吃掉渲染的主体耗时。
    if (cache.surfaceLookup(info, targetWidth, targetHeight, settings, out)) return true;
    if (!renderSpriteFrameUncached(cache, info, targetWidth, targetHeight, settings, out))
        return false;
    cache.surfaceStore(info, targetWidth, targetHeight, settings, out);
    return true;
}

} // namespace pr
