// raster_filter.cpp — 高斯模糊与节点遮罩（对应 libImaging/BoxBlur.c 与 raster_ops.node_mask）
//
// 与 raster_image.cpp 同一模块族：raster_image 放帧缓冲与合成原语，
// 本文件放"需要多遍扫描/遮罩判定"的滤波器，二者共用 raster_image.h 的声明。
#include "raster_image.h"
#include "background_blur.h"
#include "math_match.h"
#include "parallel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace pr {

namespace {

constexpr double kPiF = 3.14159265358979323846;

using BlurPixel = std::array<float, 4>;

struct BlurSample {
    int x, y;
    float weight;
};

constexpr BlurSample kBlurDown[] = {{0, 0, 4}, {-1, -1, 1}, {1, 1, 1}, {-1, 1, 1}, {1, -1, 1}};
constexpr BlurSample kBlurUp[] = {{-2, 0, 1}, {-1, 1, 2}, {0, 2, 1}, {1, 1, 2},
                                  {2, 0, 1}, {1, -1, 2}, {0, -2, 1}, {-1, -1, 2}};

uint8_t blurByte(float value) {
    return static_cast<uint8_t>(std::clamp(std::floor(value + 0.5f), 0.0f, 255.0f));
}

BlurPixel sampleBlurPixel(const Image& image, const BackgroundBlurRect& region, double x, double y) {
    // Source may be a cropped view of the full canvas. The shared plan supplies the exact
    // footprint of the requested output, so only unused pixels at the outer edge need clamping here.
    const double u = std::clamp(x - region.x0, 0.0, double(image.width - 1));
    const double v = std::clamp(y - region.y0, 0.0, double(image.height - 1));
    const int x0 = int(u), x1 = std::min(x0 + 1, image.width - 1);
    const int y0 = int(v), y1 = std::min(y0 + 1, image.height - 1);
    const float dx = float(u - x0), dy = float(v - y0);
    const auto* topLeft = image.at(x0, y0);
    const auto* topRight = image.at(x1, y0);
    const auto* bottomLeft = image.at(x0, y1);
    const auto* bottomRight = image.at(x1, y1);
    BlurPixel result;
    for (size_t channel = 0; channel < result.size(); ++channel) {
        const float top = topLeft[channel] + dx * (topRight[channel] - topLeft[channel]);
        const float bottom = bottomLeft[channel] + dx * (bottomRight[channel] - bottomLeft[channel]);
        result[channel] = top + dy * (bottom - top);
    }
    return result;
}

template<size_t N>
Image filterBackgroundBlur(const Image& input, const BackgroundBlurLevel& in,
                           const BackgroundBlurLevel& out, const BlurSample (&kernel)[N],
                           float scale, float alphaScale) {
    Image result(out.region.width(), out.region.height());
    const double ratioX = double(in.fullSize.width) / out.fullSize.width;
    const double ratioY = double(in.fullSize.height) / out.fullSize.height;
    parallelRows(result.height, [&](int first, int last) {
        for (int row = first; row < last; ++row) {
            const double y = (out.region.y0 + row + 0.5) * ratioY - 0.5;
            for (int column = 0; column < result.width; ++column) {
                const double x = (out.region.x0 + column + 0.5) * ratioX - 0.5;
                BlurPixel pixel{};
                for (const auto& tap : kernel) {
                    const auto value = sampleBlurPixel(input, in.region, x + tap.x, y + tap.y);
                    for (size_t channel = 0; channel < pixel.size(); ++channel)
                        pixel[channel] += value[channel] * tap.weight;
                }
                auto* filtered = result.at(column, row);
                for (size_t channel = 0; channel < 3; ++channel)
                    filtered[channel] = blurByte(pixel[channel] * scale);
                filtered[3] = blurByte(pixel[3] * alphaScale);
            }
        }
    });
    return result;
}

// BoxBlur.c _gaussian_blur_radius：float 精度逐字对应
float gaussianBlurRadius(float radius, int passes) {
    const float sigma2 = radius * radius / static_cast<float>(passes);
    const float bigL = static_cast<float>(std::sqrt(12.0 * sigma2 + 1.0));
    const float l = static_cast<float>(std::floor((bigL - 1.0) / 2.0));
    float a = (2.0f * l + 1.0f) * (l * (l + 1.0f) - 3.0f * sigma2);
    a /= 6.0f * (sigma2 - (l + 1.0f) * (l + 1.0f));
    return l + a;
}

// BoxBlur.c ImagingLineBoxBlur8（acc 为 UINT32，负增量按无符号回绕）
void lineBoxBlur8(uint8_t* out, const uint8_t* in, int lastx, int radius, int edgeA,
                  int edgeB, uint32_t ww, uint32_t fw) {
    auto moveAcc = [&](uint32_t& acc, int subtract, int add) {
        acc += static_cast<uint32_t>(static_cast<int>(in[add]) - static_cast<int>(in[subtract]));
    };
    auto emit = [&](uint32_t acc, int left, int right, int x) {
        const uint32_t bulk = (acc * ww)
            + (static_cast<uint32_t>(in[left]) + static_cast<uint32_t>(in[right])) * fw;
        out[x] = static_cast<uint8_t>((bulk + (1u << 23)) >> 24);
    };

    uint32_t acc = static_cast<uint32_t>(static_cast<int>(in[0]) * (radius + 1));
    for (int x = 0; x < edgeA - 1; x++) acc += in[x];
    acc += static_cast<uint32_t>(static_cast<int>(in[lastx]) * (radius - edgeA + 1));

    if (edgeA <= edgeB) {
        for (int x = 0; x < edgeA; x++) {
            moveAcc(acc, 0, x + radius);
            emit(acc, 0, x + radius + 1, x);
        }
        for (int x = edgeA; x < edgeB; x++) {
            moveAcc(acc, x - radius - 1, x + radius);
            emit(acc, x - radius - 1, x + radius + 1, x);
        }
        for (int x = edgeB; x <= lastx; x++) {
            moveAcc(acc, x - radius - 1, lastx);
            emit(acc, x - radius - 1, lastx, x);
        }
    } else {
        for (int x = 0; x < edgeB; x++) {
            moveAcc(acc, 0, x + radius);
            emit(acc, 0, x + radius + 1, x);
        }
        for (int x = edgeB; x < edgeA; x++) {
            moveAcc(acc, 0, lastx);
            emit(acc, 0, lastx, x);
        }
        for (int x = edgeA; x <= lastx; x++) {
            moveAcc(acc, x - radius - 1, lastx);
            emit(acc, x - radius - 1, lastx, x);
        }
    }
}

// BoxBlur.c ImagingHorizontalBoxBlur（单通道，就地）
void horizontalBoxBlurL(Mask& work, float floatRadius) {
    const int radius = static_cast<int>(floatRadius);
    const uint32_t ww = static_cast<uint32_t>(
        static_cast<float>(1 << 24) / (floatRadius * 2.0f + 1.0f));
    const uint32_t fw = ((1u << 24) - static_cast<uint32_t>(radius * 2 + 1) * ww) / 2u;
    const int edgeA = std::min(radius + 1, work.width);
    const int edgeB = std::max(work.width - radius - 1, 0);
    std::vector<uint8_t> line(static_cast<size_t>(work.width), 0);
    for (int y = 0; y < work.height; y++) {
        uint8_t* row = work.pixels.data() + static_cast<size_t>(y) * work.width;
        lineBoxBlur8(line.data(), row, work.width - 1, radius, edgeA, edgeB, ww, fw);
        std::memcpy(row, line.data(), static_cast<size_t>(work.width));
    }
}

Mask transposeMask(const Mask& src) {
    Mask out(src.height, src.width, 0);
    for (int y = 0; y < out.height; y++) {
        for (int x = 0; x < out.width; x++) out.at(x, y) = src.at(y, x);
    }
    return out;
}

} // namespace

void compositeSpriteBackgroundBlur(Image& base, const Image& source, int x, int y,
                                   int r, int g, int b, double opacity, const Mask* clip,
                                   const BackgroundBlurLevel& target) {
    const int left = std::max(x, 0), top = std::max(y, 0);
    const int right = std::min(x + source.width, base.width);
    const int bottom = std::min(y + source.height, base.height);
    if (right <= left || bottom <= top) return;

    const auto& canvas = target.region;
    const auto plan = backgroundBlurPlan(target.fullSize,
        {canvas.x0 + left, canvas.y0 + top, canvas.x0 + right, canvas.y0 + bottom});
    Image blurred = filterBackgroundBlur(base, target, plan[1], kBlurDown, 0.125f, 0.125f);
    for (int i = 2; i <= 3; ++i)
        blurred = filterBackgroundBlur(blurred, plan[i - 1], plan[i], kBlurDown, 0.125f, 0.125f);
    for (int i = 4; i <= 5; ++i)
        blurred = filterBackgroundBlur(blurred, plan[i - 1], plan[i], kBlurUp, 0.0833f, 1.0f / 12.0f);

    const auto& filtered = plan.back();
    const double ratioX = double(filtered.fullSize.width) / target.fullSize.width;
    const double ratioY = double(filtered.fullSize.height) / target.fullSize.height;
    const float tint[3] = {r / 255.0f, g / 255.0f, b / 255.0f};
    const float nodeAlpha = float(opacity / 255.0);
    parallelRows(bottom - top, [&](int first, int last) {
        for (int row = top + first; row < top + last; ++row) {
            const double v = (canvas.y0 + row + 0.5) * ratioY - 0.5;
            for (int column = left; column < right; ++column) {
                const auto* sprite = source.at(column - x, row - y);
                const float alpha = sprite[3] / 255.0f;
                const float mask = clip ? clip->at(column, row) / 255.0f : 1.0f;
                if (alpha < 0.01f || mask == 0.0f) continue;
                const double u = (canvas.x0 + column + 0.5) * ratioX - 0.5;
                const auto backdrop = sampleBlurPixel(blurred, filtered.region, u, v);
                const float t = std::clamp((alpha - 0.01f) / 0.03f, 0.0f, 1.0f);
                const float coverage = t * t * (3.0f - 2.0f * t) * nodeAlpha;
                const float tintAlpha = alpha * nodeAlpha;
                const float spriteWeight = tintAlpha * mask;
                const float glassWeight = coverage * (1.0f - tintAlpha) * mask;
                const float rawWeight = 1.0f - spriteWeight - glassWeight;
                auto* dest = base.at(column, row);
                for (int c = 0; c < 3; ++c)
                    dest[c] = blurByte(sprite[c] * tint[c] * spriteWeight + backdrop[c] * glassWeight + dest[c] * rawWeight);
                // The canvas can have no scene behind it; filter the accumulated coverage along with RGB.
                dest[3] = blurByte(255.0f * spriteWeight + backdrop[3] * glassWeight + dest[3] * rawWeight);
            }
        }
    });
}

Mask gaussianBlurL(const Mask& src, float radius) {
    Mask out = src;
    if (src.empty()) return out;
    const int passes = 3;
    const float xr = gaussianBlurRadius(radius, passes);
    const float yr = xr;
    if (xr == 0.0f && yr == 0.0f) return out;
    if (xr != 0.0f) {
        for (int i = 0; i < passes; i++) horizontalBoxBlurL(out, xr);
    }
    if (yr != 0.0f) {
        Mask transposed = transposeMask(out);
        for (int i = 0; i < passes; i++) horizontalBoxBlurL(transposed, yr);
        out = transposeMask(transposed);
    }
    return out;
}

Mask intersectMasks(const Mask& parent, const Mask& child) {
    Mask out = parent;
    const int w = std::min(parent.width, child.width);
    const int h = std::min(parent.height, child.height);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            out.at(x, y) = std::min(parent.at(x, y), child.at(x, y));
        }
    }
    return out;
}

Mask nodeMask(const MaskNode& node, const Viewport& viewport, int kind, bool inverted,
              double alphaThreshold, const Image* spriteTexture) {
    const int width = viewport.imgW;
    const int height = viewport.imgH;
    Mask mask(width, height, static_cast<uint8_t>(inverted ? 255 : 0));
    const double scale = viewport.scale;
    if (kind==1 && node.ellipseSegments>=3) {
        const double angle=node.worldRotationZ*(kPiF/180.);
        const double a=node.hasLinear?node.linA:std::cos(angle)*node.worldScaleX;
        const double b=node.hasLinear?node.linB:std::sin(angle)*node.worldScaleX;
        const double c=node.hasLinear?node.linC:-std::sin(angle)*node.worldScaleY;
        const double d=node.hasLinear?node.linD:std::cos(angle)*node.worldScaleY;
        if (node.width<=0 || node.height<=0 || std::abs(a*d-b*c)<1e-12) return mask;
        struct Point { int64_t x,y; };
        std::vector<Point> points;points.reserve(node.ellipseSegments);
        for(int i=0;i<node.ellipseSegments;++i) {
            const double theta=2*kPiF*i/node.ellipseSegments;
            const double x=node.width*(.5-node.anchorX+.5*std::cos(theta));
            const double y=node.height*(.5-node.anchorY+.5*std::sin(theta));
            const float px=float(viewport.offsetX+(node.worldAnchorX+a*x+c*y)*scale);
            const float py=float(height-viewport.offsetY-(node.worldAnchorY+b*x+d*y)*scale);
            if(!std::isfinite(px)||!std::isfinite(py)||std::abs(double(px))>1e16||std::abs(double(py))>1e16)return mask;
            points.push_back({int64_t(std::nearbyint(double(px)*256)),int64_t(std::nearbyint(double(py)*256))});
        }
        // D3D's 8-bit subpixel grid and top/left inclusion. A convex polygon's
        // scanline is [left,right); integer rational ceil avoids rounding an
        // exact diagonal boundary to the wrong side during bounds queries.
        for(int y=0;y<height;++y) {
            const int64_t row=int64_t(y)*256+128;
            int first=width,last=0;bool found=false;
            for(size_t i=0;i<points.size();++i) {
                Point lo=points[i],hi=points[(i+1)%points.size()];
                if(lo.y>hi.y)std::swap(lo,hi);
                if(row<lo.y||row>=hi.y)continue;
                using Wide=__int128;
                const Wide dy=Wide(hi.y)-lo.y,dx=Wide(hi.x)-lo.x;
                const Wide numerator=2*(Wide(lo.x)*dy+(Wide(row)-lo.y)*dx)-dy*256;
                const Wide denominator=dy*512;
                const Wide column=numerator>=0?(numerator+denominator-1)/denominator:numerator/denominator;
                const int clipped=column<0?0:column>width?width:int(column);
                first=std::min(first,clipped);last=std::max(last,clipped);found=true;
            }
            if(found&&last>first)std::fill(mask.pixels.begin()+size_t(y)*width+first,
                mask.pixels.begin()+size_t(y)*width+last,uint8_t(inverted?0:255));
        }
        return mask;
    }
    const double sx = node.worldScaleX * node.width * scale;
    const double sy = node.worldScaleY * node.height * scale;
    if (std::fabs(sx) < 1e-8 || std::fabs(sy) < 1e-8) return mask;

    const double ax = viewport.offsetX + node.worldAnchorX * scale;
    const double ay = height - viewport.offsetY - node.worldAnchorY * scale;
    const int left = std::max(0, static_cast<int>(std::floor(
        viewport.offsetX + node.absLeft * scale)));
    const int top = std::max(0, static_cast<int>(std::floor(
        height - viewport.offsetY - (node.absBottom + node.absHeight) * scale)));
    const int right = std::min(width, static_cast<int>(std::ceil(
        viewport.offsetX + (node.absLeft + node.absWidth) * scale)));
    const int bottom = std::min(height, static_cast<int>(std::ceil(
        height - viewport.offsetY - node.absBottom * scale)));
    if (right <= left || bottom <= top) return mask;

    const double angle = node.worldRotationZ * (kPiF / 180.0);
    const double cosine = msCos(angle);
    const double sine = msSin(angle);
    for (int y = top; y < bottom; y++) {
        for (int x = left; x < right; x++) {
            const double dx = x + 0.5 - ax;
            const double dy = ay - y - 0.5;
            const double u = (cosine * dx + sine * dy) / sx + node.anchorX;
            const double v = (-sine * dx + cosine * dy) / sy + node.anchorY;
            bool inside = u >= 0.0 && u < 1.0 && v >= 0.0 && v < 1.0;
            if (kind == 1) {
                const double cu = (u - 0.5) * 2.0;
                const double cv = (v - 0.5) * 2.0;
                inside = inside && (cu * cu + cv * cv <= 1.0);
            } else if (kind == 2) {
                if (spriteTexture == nullptr || spriteTexture->empty()) {
                    inside = false;
                } else {
                    const int tx = std::clamp(static_cast<int>(u * spriteTexture->width), 0,
                                              spriteTexture->width - 1);
                    const int ty = std::clamp(static_cast<int>((1.0 - v) * spriteTexture->height),
                                              0, spriteTexture->height - 1);
                    const int alpha = spriteTexture->at(tx, ty)[3];
                    inside = inside && static_cast<double>(alpha) >= alphaThreshold * 255.0;
                }
            }
            if (inverted) inside = !inside;
            // 参考实现把整块 inside 数组 paste 进掩码：盒内每像素都要写（含 0）
            mask.at(x, y) = static_cast<uint8_t>(inside ? 255 : 0);
        }
    }
    return mask;
}

Mask backgroundBlurImageMask(const MaskNode& node, const Viewport& viewport,
                             bool inverted, const Image* spriteTexture) {
    Mask coverage(viewport.imgW, viewport.imgH, inverted ? 255 : 0);
    if (!spriteTexture || spriteTexture->empty() || node.width <= 0 || node.height <= 0) return coverage;
    const double angle = node.worldRotationZ * (kPiF / 180.0);
    const double a = node.hasLinear ? node.linA : msCos(angle) * node.worldScaleX;
    const double b = node.hasLinear ? node.linB : msSin(angle) * node.worldScaleX;
    const double c = node.hasLinear ? node.linC : -msSin(angle) * node.worldScaleY;
    const double d = node.hasLinear ? node.linD : msCos(angle) * node.worldScaleY;
    const double determinant = a * d - b * c;
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12) return coverage;
    const double scale = viewport.scale;
    const double anchorX = viewport.offsetX + node.worldAnchorX * scale;
    const double anchorY = viewport.imgH - viewport.offsetY - node.worldAnchorY * scale;
    const double left = viewport.offsetX + node.absLeft * scale;
    const double top = viewport.imgH - viewport.offsetY - (node.absBottom + node.absHeight) * scale;
    const int x0 = int(std::clamp(std::floor(left), 0.0, double(viewport.imgW)));
    const int y0 = int(std::clamp(std::floor(top), 0.0, double(viewport.imgH)));
    const int x1 = int(std::clamp(std::ceil(left + node.absWidth * scale), 0.0, double(viewport.imgW)));
    const int y1 = int(std::clamp(std::ceil(top + node.absHeight * scale), 0.0, double(viewport.imgH)));
    const BackgroundBlurRect texels{0, 0, spriteTexture->width, spriteTexture->height};
    parallelRows(y1 - y0, [&](int first, int last) {
        for (int y = y0 + first; y < y0 + last; ++y) {
            const double dy = (anchorY - y - 0.5) / scale;
            for (int x = x0; x < x1; ++x) {
                const double dx = (x + 0.5 - anchorX) / scale;
                const double u = node.anchorX + (d * dx - c * dy) / (determinant * node.width);
                const double v = 1.0 - node.anchorY - (a * dy - b * dx) / (determinant * node.height);
                if (u < 0.0 || u >= 1.0 || v < 0.0 || v >= 1.0) continue;
                const auto sample = sampleBlurPixel(*spriteTexture, texels, u * texels.width() - 0.5,
                                                   v * texels.height() - 0.5);
                coverage.at(x, y) = blurByte(inverted ? 255.0f - sample[3] : sample[3]);
            }
        }
    });
    return coverage;
}

// ---------------- PIL Image.alpha_composite / point / putalpha ----------------

namespace {

int shiftForDiv255C(int a) { return ((a >> 8) + a) >> 8; }

} // namespace

Image alphaComposite(const Image& dst, const Image& src) {
    Image out(dst.width, dst.height);
    const int w = std::min(dst.width, src.width);
    const int h = std::min(dst.height, src.height);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint8_t* s = src.at(x, y);
            const uint8_t* d = dst.at(x, y);
            uint8_t* o = out.at(x, y);
            if (s[3] == 0) {
                for (int i = 0; i < 4; i++) o[i] = d[i];
                continue;
            }
            constexpr int kPrecisionBits = 7;
            const uint32_t blend = static_cast<uint32_t>(d[3]) * (255 - s[3]);
            const uint32_t outa255 = static_cast<uint32_t>(s[3]) * 255 + blend;
            if (outa255 == 0) {   // 与参考实现一致：除零在两方 alpha 皆为 0 时不发生
                for (int i = 0; i < 4; i++) o[i] = d[i];
                continue;
            }
            const uint32_t coef1 = static_cast<uint32_t>(s[3]) * 255u * 255u
                                 * (1u << kPrecisionBits) / outa255;
            const uint32_t coef2 = 255u * (1u << kPrecisionBits) - coef1;
            for (int c = 0; c < 3; c++) {
                const uint32_t tmp = static_cast<uint32_t>(s[c]) * coef1
                                   + static_cast<uint32_t>(d[c]) * coef2;
                const uint32_t biased = tmp + (0x80u << kPrecisionBits);
                o[c] = static_cast<uint8_t>(shiftForDiv255C(static_cast<int>(biased))
                                            >> kPrecisionBits);
            }
            o[3] = static_cast<uint8_t>(shiftForDiv255C(static_cast<int>(outa255 + 0x80u)));
        }
    }
    return out;
}

void alphaCompositeClipped(Image& base, const Image& overlay, int x, int y) {
    if (overlay.empty() || base.empty()) return;
    const int left = std::max(0, x);
    const int top = std::max(0, y);
    const int right = std::min(base.width, x + overlay.width);
    const int bottom = std::min(base.height, y + overlay.height);
    if (right <= left || bottom <= top) return;   // 完全落在画布外
    const int cropLeft = left - x;
    const int cropTop = top - y;
    // 由上面的裁剪关系可保证 [cropLeft, cropLeft+w) × [cropTop, cropTop+h) 落在 overlay 内
    Image crop(right - left, bottom - top);
    for (int row = 0; row < crop.height; row++) {
        std::memcpy(crop.at(0, row), overlay.at(cropLeft, cropTop + row),
                    static_cast<size_t>(crop.width) * 4);
    }
    const Image composited = alphaComposite(cropImage(base, left, top, right, bottom), crop);
    for (int row = top; row < bottom; row++) {
        std::memcpy(base.at(left, row), composited.at(0, row - top),
                    static_cast<size_t>(right - left) * 4);
    }
}

Mask maskPointRound(const Mask& src, int numerator, int denominator) {
    Mask out(src.width, src.height, 0);
    for (int y = 0; y < src.height; y++) {
        for (int x = 0; x < src.width; x++) {
            const int value = src.at(x, y);
            const double scaled = static_cast<double>(value * numerator)
                                / static_cast<double>(denominator);
            out.at(x, y) = static_cast<uint8_t>(std::min(255.0, std::max(0.0,
                                                                            std::nearbyint(scaled))));
        }
    }
    return out;
}

Mask maskPointRoundScaled(const Mask& src, double numerator, double denominator) {
    Mask out(src.width, src.height, 0);
    for (int y = 0; y < src.height; y++) {
        for (int x = 0; x < src.width; x++) {
            const double scaled = static_cast<double>(src.at(x, y)) * numerator / denominator;
            out.at(x, y) = static_cast<uint8_t>(std::min(255.0, std::max(0.0,
                                                                            std::nearbyint(scaled))));
        }
    }
    return out;
}

Image putAlpha(const Image& src, const Mask& alpha) {
    Image out = src;
    const int w = std::min(src.width, alpha.width);
    const int h = std::min(src.height, alpha.height);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) out.at(x, y)[3] = alpha.at(x, y);
    }
    return out;
}

// ---------------- PIL Image.transform(AFFINE, BILINEAR) ----------------

namespace {

int xclip(int x, int xsize) { return x < 0 ? 0 : (x < xsize ? x : xsize - 1); }
int yclip(int y, int ysize) { return y < 0 ? 0 : (y < ysize ? y : ysize - 1); }

// Geometry.c FLOOR：向负无穷取整
int floorCoord(double v) {
    return v < 0.0 ? static_cast<int>(std::floor(v)) : static_cast<int>(v);
}

// Geometry.c 的仿射坐标映射：(x+0.5, y+0.5) 经 a 变换
void affineCoord(double& xx, double& yy, int x, int y, const double a[6]) {
    const double xin = x + 0.5;
    const double yin = y + 0.5;
    xx = a[0] * xin + a[1] * yin + a[2];
    yy = a[3] * xin + a[4] * yin + a[5];
}

// bilinear_filter8 / bilinear_filter32RGB 的公共采样：返回 false 表示越界
bool bilinearSample(const std::vector<uint8_t>& pixels, int xsize, int ysize, int step,
                    int offset, double xin, double yin, uint8_t out[4], int bands) {
    if (xin < 0.0 || xin >= xsize || yin < 0.0 || yin >= ysize) return false;
    xin -= 0.5;
    yin -= 0.5;
    const int x = floorCoord(xin);
    const int y = floorCoord(yin);
    const double dx = xin - x;
    const double dy = yin - y;
    const int x0 = xclip(x, xsize) * step;
    const int x1 = xclip(x + 1, xsize) * step;
    const int row0 = yclip(y, ysize) * xsize * step;
    for (int b = 0; b < bands; b++) {
        const double a0 = pixels[static_cast<size_t>(row0 + x0 + offset + b)];
        const double a1 = pixels[static_cast<size_t>(row0 + x1 + offset + b)];
        double v1 = a0 + (a1 - a0) * dx;
        double v2 = v1;
        if (y + 1 >= 0 && y + 1 < ysize) {
            const int row1 = (y + 1) * xsize * step;
            const double b0 = pixels[static_cast<size_t>(row1 + x0 + offset + b)];
            const double b1 = pixels[static_cast<size_t>(row1 + x1 + offset + b)];
            v2 = b0 + (b1 - b0) * dx;
        }
        v1 = v1 + (v2 - v1) * dy;
        out[b] = static_cast<uint8_t>(v1);   // C 的截断转换，与参考实现一致
    }
    return true;
}

} // namespace

Image transformAffineBilinear(const Image& src, int outWidth, int outHeight, const double a[6]) {
    Image out(outWidth, outHeight);   // 新图为全零（对应 fill=1）
    if (src.empty() || outWidth <= 0 || outHeight <= 0) return out;
    for (int y = 0; y < outHeight; y++) {
        for (int x = 0; x < outWidth; x++) {
            double xx = 0.0, yy = 0.0;
            affineCoord(xx, yy, x, y, a);
            uint8_t pixel[4] = {0, 0, 0, 0};
            if (!bilinearSample(src.pixels, src.width, src.height, 4, 0, xx, yy, pixel, 4)) {
                continue;   // fill=1：保持零
            }
            uint8_t* target = out.at(x, y);
            for (int i = 0; i < 4; i++) target[i] = pixel[i];
        }
    }
    return out;
}

Mask transformAffineBilinearL(const Mask& src, int outWidth, int outHeight, const double a[6]) {
    Mask out(outWidth, outHeight, 0);
    if (src.empty() || outWidth <= 0 || outHeight <= 0) return out;
    for (int y = 0; y < outHeight; y++) {
        for (int x = 0; x < outWidth; x++) {
            double xx = 0.0, yy = 0.0;
            affineCoord(xx, yy, x, y, a);
            uint8_t pixel[4] = {0, 0, 0, 0};
            if (!bilinearSample(src.pixels, src.width, src.height, 1, 0, xx, yy, pixel, 1)) {
                continue;
            }
            out.at(x, y) = pixel[0];
        }
    }
    return out;
}

Mask channelOf(const Image& src, int channel) {
    Mask out(src.width, src.height, 0);
    parallelRows(src.height, [&](int rowBegin, int rowEnd) {
        for (int y = rowBegin; y < rowEnd; y++) {
            for (int x = 0; x < src.width; x++) out.at(x, y) = src.at(x, y)[channel];
        }
    });
    return out;
}

Image flipLeftRight(const Image& src) {
    Image out(src.width, src.height);
    parallelRows(src.height, [&](int rowBegin, int rowEnd) {
        for (int y = rowBegin; y < rowEnd; y++) {
            for (int x = 0; x < src.width; x++) {
                std::memcpy(out.at(x, y), src.at(src.width - 1 - x, y), 4);
            }
        }
    });
    return out;
}

Image flipTopBottom(const Image& src) {
    Image out(src.width, src.height);
    parallelRows(src.height, [&](int rowBegin, int rowEnd) {
        for (int y = rowBegin; y < rowEnd; y++) {
            std::memcpy(out.at(0, y), src.at(0, src.height - 1 - y),
                        static_cast<size_t>(src.width) * 4);
        }
    });
    return out;
}

namespace {

// Python round(value, 15)：按 15 位小数正确舍入。printf 的十进制转换与 strtod 都是
// 正确舍入（平局取偶），组合起来与 CPython 的 round(x, ndigits) 等价。
// 必须做这一步：cos/sin 取整到 15 位小数后与原始 double 常常不是同一个值。
double roundTo15(double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.15f", value);
    return std::strtod(buffer, nullptr);
}

// Python 的 angle % 360.0（结果符号跟随除数，故恒非负）
double modPositive(double value, double modulus) {
    const double result = std::fmod(value, modulus);
    return result < 0.0 ? result + modulus : result;
}

} // namespace

Mask rotateMask(const Mask& src, double angleDeg, double centerX, double centerY) {
    if (src.empty()) return Mask();
    const double angle = modPositive(angleDeg, 360.0);
    const double radians = -(angle * (kPiF / 180.0));
    const double cosV = roundTo15(msCos(radians));
    const double sinV = roundTo15(msSin(radians));
    double m[6] = {cosV, sinV, 0.0, roundTo15(-msSin(radians)), cosV, 0.0};

    auto transform = [](const double matrix[6], double x, double y, double& outX, double& outY) {
        outX = matrix[0] * x + matrix[1] * y + matrix[2];
        outY = matrix[3] * x + matrix[4] * y + matrix[5];
    };
    transform(m, -centerX, -centerY, m[2], m[5]);
    m[2] += centerX;
    m[5] += centerY;

    // expand=True：按四角变换后的包围盒放大输出
    const double width = static_cast<double>(src.width);
    const double height = static_cast<double>(src.height);
    const double corners[4][2] = {{0.0, 0.0}, {width, 0.0}, {width, height}, {0.0, height}};
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    for (int i = 0; i < 4; i++) {
        double x = 0.0, y = 0.0;
        transform(m, corners[i][0], corners[i][1], x, y);
        if (i == 0) { minX = maxX = x; minY = maxY = y; }
        else {
            minX = std::min(minX, x); maxX = std::max(maxX, x);
            minY = std::min(minY, y); maxY = std::max(maxY, y);
        }
    }
    const int newWidth = static_cast<int>(std::ceil(maxX) - std::floor(minX));
    const int newHeight = static_cast<int>(std::ceil(maxY) - std::floor(minY));
    double shiftX = 0.0, shiftY = 0.0;
    transform(m, -(newWidth - width) / 2.0, -(newHeight - height) / 2.0, shiftX, shiftY);
    m[2] = shiftX;
    m[5] = shiftY;
    return transformAffineBilinearL(src, newWidth, newHeight, m);
}

Image rotateTexture(const Image& src, double angleDeg, double centerX, double centerY) {
    if (src.empty()) return Image();
    const Mask first = rotateMask(channelOf(src, 0), angleDeg, centerX, centerY);
    if (first.empty()) return Image();
    Image out(first.width, first.height);
    for (int y = 0; y < out.height; y++) {
        for (int x = 0; x < out.width; x++) out.at(x, y)[0] = first.at(x, y);
    }
    for (int c = 1; c < 4; c++) {
        const Mask band = rotateMask(channelOf(src, c), angleDeg, centerX, centerY);
        if (band.width != out.width || band.height != out.height) return Image();
        for (int y = 0; y < out.height; y++) {
            for (int x = 0; x < out.width; x++) out.at(x, y)[c] = band.at(x, y);
        }
    }
    return out;
}

Image shearChannels(const Image& src, int outWidth, int outHeight, const double a[6]) {
    Image out(outWidth, outHeight);
    for (int c = 0; c < 4; c++) {
        const Mask transformed = transformAffineBilinearL(channelOf(src, c), outWidth, outHeight, a);
        for (int y = 0; y < outHeight; y++) {
            for (int x = 0; x < outWidth; x++) out.at(x, y)[c] = transformed.at(x, y);
        }
    }
    return out;
}

} // namespace pr
