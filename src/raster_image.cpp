// raster_image.cpp — RGBA 软件帧缓冲与合成原语（对应 raster_ops.py）
#include "raster_image.h"
#include "math_match.h"
#include "parallel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

#define STB_IMAGE_IMPLEMENTATION
// 特效贴图多为 .tga（KVG/粒子材质引用），与既有的 PNG 一并编入同一份内置 stb，
// 不引入任何新依赖。其余格式仍不编入。
#define STBI_ONLY_PNG
#define STBI_ONLY_TGA
#include "stb_image.h"

// 只编到内存（STBI_WRITE_NO_STDIO）：落盘由下面的宽字符路径写文件负责
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

namespace pr {

namespace {

// stb 走 fopen，Windows 下按 ANSI 代码页解释字节，非 ASCII 路径必然打不开。
// 这里自己按宽字符路径读文件再交给 stbi_load_from_memory。
// 注意不要用 std::filesystem::u8path：libc++ 在本机环境下对非 ASCII 路径会抛
// std::runtime_error("locale not supported")（prefab_tool 的 u8path 也是自己做
// UTF-8 → 宽字符转换，故这里同样手写）。
#ifdef _WIN32
FILE* openBinary(const std::string& utf8Path) {
    if (utf8Path.empty()) return nullptr;
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8Path.data(),
                                           static_cast<int>(utf8Path.size()), nullptr, 0);
    if (length <= 0) return nullptr;
    std::wstring wide(static_cast<size_t>(length), 0);
    MultiByteToWideChar(CP_UTF8, 0, utf8Path.data(), static_cast<int>(utf8Path.size()),
                        &wide[0], length);
    return _wfopen(wide.c_str(), L"rb");
}
#else
FILE* openBinary(const std::string& utf8Path) {
    return std::fopen(utf8Path.c_str(), "rb");
}
#endif

bool readFileBytes(const std::string& path, std::string& out) {
    constexpr size_t kMaxBytes = 256u * 1024u * 1024u;
    FILE* file = openBinary(path);
    if (file == nullptr) return false;
    out.clear();
    char buffer[64 * 1024];
    while (true) {
        const size_t got = std::fread(buffer, 1, sizeof(buffer), file);
        if (got == 0) break;
        if (out.size() + got > kMaxBytes) {
            std::fclose(file);
            out.clear();
            return false;
        }
        out.append(buffer, got);
    }
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    if (!ok) out.clear();
    return ok;
}

// 与 openBinary 同口径的宽字符路径写入
#ifdef _WIN32
bool writeFileBytes(const std::string& path, const std::string& bytes) {
    if (path.empty()) return false;
    const int length = MultiByteToWideChar(CP_UTF8, 0, path.data(),
                                           static_cast<int>(path.size()), nullptr, 0);
    if (length <= 0) return false;
    std::wstring wide(static_cast<size_t>(length), 0);
    MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), &wide[0], length);
    FILE* file = _wfopen(wide.c_str(), L"wb");
    if (file == nullptr) return false;
    const size_t written = bytes.empty() ? 0 : std::fwrite(bytes.data(), 1, bytes.size(), file);
    const bool ok = written == bytes.size();
    std::fclose(file);
    return ok;
}
#else
bool writeFileBytes(const std::string& path, const std::string& bytes) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) return false;
    const size_t written = bytes.empty() ? 0 : std::fwrite(bytes.data(), 1, bytes.size(), file);
    const bool ok = written == bytes.size();
    std::fclose(file);
    return ok;
}
#endif

} // namespace

Image::Image(int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    : width(w), height(h), pixels(static_cast<size_t>(std::max(0, w)) * std::max(0, h) * 4, 0) {
    if (w <= 0 || h <= 0) return;
    for (size_t i = 0; i < pixels.size(); i += 4) {
        pixels[i] = r; pixels[i + 1] = g; pixels[i + 2] = b; pixels[i + 3] = a;
    }
}

Mask::Mask(int w, int h, uint8_t value)
    : width(w), height(h), pixels(static_cast<size_t>(std::max(0, w)) * std::max(0, h), value) {}

bool decodePng(const std::string& path, Image& out, std::string& err) {
    std::string bytes;
    if (!readFileBytes(path, bytes)) {
        err = "PNG 读取失败: " + path;
        return false;
    }
    int w = 0, h = 0, channels = 0;
    stbi_uc* data = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()),
                                          static_cast<int>(bytes.size()), &w, &h, &channels, 4);
    if (data == nullptr) {
        err = "PNG 解码失败: " + path;
        return false;
    }
    out.width = w;
    out.height = h;
    out.pixels.assign(data, data + static_cast<size_t>(w) * h * 4);
    stbi_image_free(data);
    return true;
}

namespace {

uint16_t ddsU16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t ddsU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8)
        | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void ddsStore565(uint16_t c, uint8_t* out) {
    out[0] = static_cast<uint8_t>(((c >> 11) & 0x1F) * 255 / 31);
    out[1] = static_cast<uint8_t>(((c >> 5) & 0x3F) * 255 / 63);
    out[2] = static_cast<uint8_t>((c & 0x1F) * 255 / 31);
    out[3] = 255;
}

// DXT1/3/5 的颜色块（8 字节）→ 16 个 RGBA 像素（行优先 4x4）
void ddsDecodeColorBlock(const uint8_t* src, uint8_t out[16][4], bool allowAlpha) {
    const uint16_t c0 = ddsU16(src);
    const uint16_t c1 = ddsU16(src + 2);
    uint8_t colors[4][4];
    ddsStore565(c0, colors[0]);
    ddsStore565(c1, colors[1]);
    const bool transparentMode = allowAlpha && c0 <= c1;
    if (!transparentMode) {
        for (int c = 0; c < 3; c++) {
            colors[2][c] = static_cast<uint8_t>((2 * colors[0][c] + colors[1][c]) / 3);
            colors[3][c] = static_cast<uint8_t>((colors[0][c] + 2 * colors[1][c]) / 3);
        }
        colors[2][3] = colors[3][3] = 255;
    } else {
        for (int c = 0; c < 3; c++) {
            colors[2][c] = static_cast<uint8_t>((colors[0][c] + colors[1][c]) / 2);
            colors[3][c] = 0;
        }
        colors[2][3] = 255;
        colors[3][3] = 0;
    }
    const uint32_t bits = ddsU32(src + 4);
    for (int i = 0; i < 16; i++) {
        const int idx = (bits >> (2 * i)) & 0x3;
        out[i][0] = colors[idx][0];
        out[i][1] = colors[idx][1];
        out[i][2] = colors[idx][2];
        out[i][3] = colors[idx][3];
    }
}

void ddsDecodeAlphaDxt3(const uint8_t* src, uint8_t alpha[16]) {
    for (int i = 0; i < 16; i++) {
        const int nib = (src[i / 2] >> ((i % 2) * 4)) & 0xF;
        alpha[i] = static_cast<uint8_t>(nib * 17);
    }
}

void ddsDecodeAlphaDxt5(const uint8_t* src, uint8_t alpha[16]) {
    const uint8_t a0 = src[0];
    const uint8_t a1 = src[1];
    uint8_t table[8];
    table[0] = a0;
    table[1] = a1;
    if (a0 > a1) {
        for (int i = 1; i <= 6; i++) {
            table[i + 1] = static_cast<uint8_t>(((7 - i) * a0 + i * a1) / 7);
        }
    } else {
        for (int i = 1; i <= 4; i++) {
            table[i + 1] = static_cast<uint8_t>(((5 - i) * a0 + i * a1) / 5);
        }
        table[6] = 0;
        table[7] = 255;
    }
    // 48 位 3-bit 索引
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= static_cast<uint64_t>(src[2 + i]) << (8 * i);
    for (int i = 0; i < 16; i++) alpha[i] = table[(bits >> (3 * i)) & 0x7];
}

// 极简 DDS 解码：支持 DXT1/DXT3/DXT5 与 32 位未压缩 BGRA/RGBA。只取首个 mip。
bool decodeDds(const std::string& bytes, Image& out, std::string& err) {
    if (bytes.size() < 128) { err = "文件过短"; return false; }
    const uint8_t* p = reinterpret_cast<const uint8_t*>(bytes.data());
    const uint32_t height = ddsU32(p + 12);
    const uint32_t width = ddsU32(p + 16);
    const uint32_t fourCC = ddsU32(p + 84);
    const uint32_t rgbBits = ddsU32(p + 88);
    if (width == 0 || height == 0 || width > 8192 || height > 8192) {
        err = "尺寸异常";
        return false;
    }
    const size_t dataOff = 128;
    out.width = static_cast<int>(width);
    out.height = static_cast<int>(height);
    out.pixels.assign(static_cast<size_t>(width) * height * 4, 0);

    const uint32_t DXT1 = 0x31545844u, DXT3 = 0x33545844u, DXT5 = 0x35545844u;
    const bool compressed = fourCC == DXT1 || fourCC == DXT3 || fourCC == DXT5;
    if (compressed) {
        const int blockSize = (fourCC == DXT1) ? 8 : 16;
        const size_t bw = (width + 3) / 4;
        const size_t bh = (height + 3) / 4;
        if (bytes.size() < dataOff + bw * bh * static_cast<size_t>(blockSize)) {
            err = "DXT 数据不完整";
            return false;
        }
        for (size_t by = 0; by < bh; by++) {
            for (size_t bx = 0; bx < bw; bx++) {
                const uint8_t* blk = p + dataOff + (by * bw + bx) * blockSize;
                uint8_t px[16][4];
                uint8_t alpha[16];
                for (int i = 0; i < 16; i++) alpha[i] = 255;
                if (fourCC == DXT1) {
                    ddsDecodeColorBlock(blk, px, true);
                } else if (fourCC == DXT3) {
                    ddsDecodeAlphaDxt3(blk, alpha);
                    ddsDecodeColorBlock(blk + 8, px, false);
                } else {
                    ddsDecodeAlphaDxt5(blk, alpha);
                    ddsDecodeColorBlock(blk + 8, px, false);
                }
                for (int i = 0; i < 16; i++) {
                    const size_t x = bx * 4 + (i % 4);
                    const size_t y = by * 4 + (i / 4);
                    if (x >= width || y >= height) continue;
                    uint8_t* dst = out.at(static_cast<int>(x), static_cast<int>(y));
                    dst[0] = px[i][0];
                    dst[1] = px[i][1];
                    dst[2] = px[i][2];
                    dst[3] = fourCC == DXT1 ? px[i][3] : alpha[i];
                }
            }
        }
        return true;
    }
    if (rgbBits == 32) {
        const uint32_t rMask = ddsU32(p + 92), gMask = ddsU32(p + 96);
        const uint32_t bMask = ddsU32(p + 100), aMask = ddsU32(p + 104);
        const size_t need = dataOff + static_cast<size_t>(width) * height * 4;
        if (bytes.size() < need) { err = "32 位数据不完整"; return false; }
        auto shift8 = [](uint32_t v, uint32_t mask) -> uint8_t {
            if (mask == 0) return 255;
            int shift = 0;
            uint32_t m = mask;
            while ((m & 1u) == 0 && shift < 32) { m >>= 1; shift++; }
            const uint32_t val = (v & mask) >> shift;
            const uint32_t maxv = mask >> shift;
            return maxv == 0 ? 0 : static_cast<uint8_t>(val * 255 / maxv);
        };
        for (size_t i = 0; i < static_cast<size_t>(width) * height; i++) {
            const uint32_t v = ddsU32(p + dataOff + i * 4);
            uint8_t* dst = out.pixels.data() + i * 4;
            dst[0] = shift8(v, rMask);
            dst[1] = shift8(v, gMask);
            dst[2] = shift8(v, bMask);
            dst[3] = aMask == 0 ? 255 : shift8(v, aMask);
        }
        return true;
    }
    err = "不支持的 DDS 像素格式";
    return false;
}

} // namespace

bool decodeImage(const std::string& path, Image& out, std::string& err) {
    std::string bytes;
    if (!readFileBytes(path, bytes)) {
        err = "贴图读取失败: " + path;
        return false;
    }
    // DDS（引擎编译产物，多为 DXT1/3/5）stb 不支持，走自写解码器。
    if (bytes.size() >= 4 && bytes.compare(0, 4, "DDS ") == 0) {
        if (decodeDds(bytes, out, err)) return true;
        err = "DDS 解码失败: " + path + " (" + err + ")";
        return false;
    }
    int w = 0, h = 0, channels = 0;
    // stb 按魔数自动识别 PNG/TGA，无需按扩展名分派。
    stbi_uc* data = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()),
                                          static_cast<int>(bytes.size()), &w, &h, &channels, 4);
    if (data == nullptr) {
        err = "贴图解码失败（支持 PNG/TGA/DDS）: " + path;
        return false;
    }
    out.width = w;
    out.height = h;
    out.pixels.assign(data, data + static_cast<size_t>(w) * h * 4);
    stbi_image_free(data);
    return true;
}

Image cropImage(const Image& src, int left, int top, int right, int bottom) {
    // PIL Image.crop：输出尺寸恒为 (right-left, bottom-top)，窗口越界部分按 0 填充
    // （**不是**取交集——越界时裁剪出更小的图会与参考实现分叉）
    const int width = std::max(0, right - left);
    const int height = std::max(0, bottom - top);
    Image out(width, height);
    const int x0 = std::max(0, std::min(left, src.width));
    const int x1 = std::max(x0, std::min(right, src.width));
    const int y0 = std::max(0, std::min(top, src.height));
    const int y1 = std::max(y0, std::min(bottom, src.height));
    for (int y = y0; y < y1; y++) {
        std::memcpy(out.at(x0 - left, y - top), src.at(x0, y),
                    static_cast<size_t>(x1 - x0) * 4);
    }
    return out;
}

namespace {

constexpr double kPi = 3.14159265358979323846;

double clampByte(double value) {
    if (value < 0.0) return 0.0;
    if (value > 255.0) return 255.0;
    return value;
}

} // namespace

bool transformSurface(const Image& image, const TransformNode& node, const Viewport& viewport,
                      double left, double top, bool hasLocalSize, double localSizeW,
                      double localSizeH, bool halfGridSprite, Image& out, int& outX,
                      int& outY) {
    out = Image();
    outX = 0;
    outY = 0;
    if (image.empty()) return false;

    const double scale = viewport.scale;
    const double sx = node.worldScaleX * scale;
    const double sy = node.worldScaleY * scale;
    const double angle = node.worldRotationZ * (kPi / 180.0);
    const double co = msCos(angle);
    const double si = msSin(angle);
    double a = co * sx;
    double b = si * sy;
    double c = -si * sx;
    double d = co * sy;
    const double ox = left - node.anchorX * node.width;
    const double oy = (1.0 - node.anchorY) * node.height - top;
    double tx = viewport.offsetX + node.worldAnchorX * scale + co * sx * ox - si * sy * oy;
    double ty = viewport.imgH - viewport.offsetY - node.worldAnchorY * scale
              - si * sx * ox - co * sy * oy;
    if (hasLocalSize) {
        const double rx = localSizeW / image.width;
        const double ry = localSizeH / image.height;
        // 注意 Python 的解包顺序 (a, c, b, d) = (a*rx, c*rx, b*ry, d*ry)
        const double na = a * rx, nc = c * rx, nb = b * ry, nd = d * ry;
        a = na; b = nb; c = nc; d = nd;
    }
    if (halfGridSprite) {
        a = 1.0; b = 0.0; c = 0.0; d = 1.0;
        tx = std::round(tx * 2.0) / 2.0;
        ty = std::round(ty * 2.0) / 2.0;
    }
    const double determinant = a * d - b * c;
    if (std::fabs(determinant) < 1e-12) return false;

    const double corners[4][2] = {{0.0, 0.0},
                                 {static_cast<double>(image.width), 0.0},
                                 {0.0, static_cast<double>(image.height)},
                                 {static_cast<double>(image.width), static_cast<double>(image.height)}};
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    for (int i = 0; i < 4; i++) {
        const double px = tx + a * corners[i][0] + b * corners[i][1];
        const double py = ty + c * corners[i][0] + d * corners[i][1];
        if (i == 0) { minX = maxX = px; minY = maxY = py; }
        else {
            minX = std::min(minX, px); maxX = std::max(maxX, px);
            minY = std::min(minY, py); maxY = std::max(maxY, py);
        }
    }
    const int x0 = std::max(0, static_cast<int>(std::floor(minX)));
    const int y0 = std::max(0, static_cast<int>(std::floor(minY)));
    const int x1 = std::min(viewport.imgW, static_cast<int>(std::ceil(maxX)));
    const int y1 = std::min(viewport.imgH, static_cast<int>(std::ceil(maxY)));
    outX = x0;
    outY = y0;
    if (x1 <= x0 || y1 <= y0) return false;

    // 整数平移且无旋转缩放：直接原图落位
    if (std::fabs(a - 1.0) < 1e-9 && std::fabs(d - 1.0) < 1e-9
        && std::fabs(b) + std::fabs(c) < 1e-9
        && std::fabs(tx - std::round(tx)) + std::fabs(ty - std::round(ty)) < 1e-9) {
        out = image;
        outX = static_cast<int>(std::round(tx));
        outY = static_cast<int>(std::round(ty));
        return true;
    }

    out = Image(x1 - x0, y1 - y0);
    parallelRows(y1 - y0, [&](int rowBegin, int rowEnd) {
        for (int y = y0 + rowBegin; y < y0 + rowEnd; y++) {
            for (int x = x0; x < x1; x++) {
                const double dx = x + 0.5 - tx;
                const double dy = y + 0.5 - ty;
                const double u = (d * dx - b * dy) / determinant;
                const double v = (-c * dx + a * dy) / determinant;
                const bool covered = halfGridSprite
                    ? (u >= 0.0 && u < image.width && v > 0.0 && v <= image.height)
                    : (u >= 0.0 && u < image.width && v >= 0.0 && v < image.height);
                uint8_t* target = out.at(x - x0, y - y0);
                if (!covered) {
                    target[0] = target[1] = target[2] = target[3] = 0;
                    continue;
                }
                const double fx = u - 0.5;
                const double fy = v - 0.5;
                const int ix = static_cast<int>(std::floor(fx));
                const int iy = static_cast<int>(std::floor(fy));
                const double wx = fx - ix;
                const double wy = fy - iy;
                const int p = std::max(0, std::min(ix, image.width - 1));
                const int q = std::max(0, std::min(iy, image.height - 1));
                const int r = std::max(0, std::min(ix + 1, image.width - 1));
                const int s = std::max(0, std::min(iy + 1, image.height - 1));
                for (int ch = 0; ch < 4; ch++) {
                    const double v00 = image.at(p, q)[ch];
                    const double v10 = image.at(r, q)[ch];
                    const double v01 = image.at(p, s)[ch];
                    const double v11 = image.at(r, s)[ch];
                    const double value = ((v00 * (1.0 - wx) + v10 * wx) * (1.0 - wy)
                                        + (v01 * (1.0 - wx) + v11 * wx) * wy);
                    const double rounded = halfGridSprite
                        ? std::ceil(value - 0.5) : std::floor(value + 0.5);
                    target[ch] = static_cast<uint8_t>(clampByte(rounded));
                }
            }
        }
    });
    return true;
}

namespace {

// raster_ops._factor：source/dest 为归一化 RGBA，返回逐通道系数。
// 参考实现里 src/dst 是 **float32** 数组（np.asarray(..., dtype=np.float32) / 255.0），
// 系数也全是 float32，故这里一律用 float：全库 2655 个 prefab 里有 6 个会在
// `floor(result*255+0.5)` 的 .5 边界上因 float32/double 之差出现 ±1 像素。
void blendFactor(int value, const float src[4], const float dst[4], float out[4]) {
    switch (value) {
        case 0: out[0] = out[1] = out[2] = out[3] = 0.0f; return;
        case 1: out[0] = out[1] = out[2] = out[3] = 1.0f; return;
        case 768: std::copy(src, src + 4, out); return;
        case 769: for (int i = 0; i < 4; i++) out[i] = 1.0f - src[i]; return;
        case 770: for (int i = 0; i < 4; i++) out[i] = src[3]; return;
        case 771: for (int i = 0; i < 4; i++) out[i] = 1.0f - src[3]; return;
        case 772: for (int i = 0; i < 4; i++) out[i] = dst[3]; return;
        case 773: for (int i = 0; i < 4; i++) out[i] = 1.0f - dst[3]; return;
        case 774: std::copy(dst, dst + 4, out); return;
        case 775: for (int i = 0; i < 4; i++) out[i] = 1.0f - dst[i]; return;
        case 776: {
            const float rgb = std::min(src[3], 1.0f - dst[3]);
            out[0] = out[1] = out[2] = rgb;
            out[3] = 1.0f;
            return;
        }
        default:
            // 参考实现抛 ValueError；这里按 0 处理并由调用方保证取值范围
            out[0] = out[1] = out[2] = out[3] = 0.0f;
            return;
    }
}

} // namespace

void composite(Image& base, const Image& source, int x, int y, int srcFactor, int dstFactor,
               const Mask* clip, const ClipRect* rect) {
    int left = std::max(0, x);
    int top = std::max(0, y);
    int right = std::min(base.width, x + source.width);
    int bottom = std::min(base.height, y + source.height);
    if (rect != nullptr && rect->active) {
        left = std::max(left, rect->x0);
        top = std::max(top, rect->y0);
        right = std::min(right, rect->x1);
        bottom = std::min(bottom, rect->y1);
    }
    if (right <= left || bottom <= top) return;

    parallelRows(bottom - top, [&](int rowBegin, int rowEnd) {
        for (int by = top + rowBegin; by < top + rowEnd; by++) {
            for (int bx = left; bx < right; bx++) {
                const uint8_t* sp = source.at(bx - x, by - y);
                uint8_t* dp = base.at(bx, by);
                if (clip != nullptr && clip->at(bx, by) == 0) continue;   // 遮罩外保持原值
                // 与参考实现同精度：float32 除法、逐项乘加（不加 FMA）、最后 floor(v*255+0.5)
                float src[4], dst[4];
                for (int i = 0; i < 4; i++) {
                    src[i] = static_cast<float>(sp[i]) / 255.0f;
                    dst[i] = static_cast<float>(dp[i]) / 255.0f;
                }
                float sf[4], df[4];
                blendFactor(srcFactor, src, dst, sf);
                blendFactor(dstFactor, src, dst, df);
                float result[4];
                for (int i = 0; i < 4; i++) result[i] = src[i] * sf[i] + dst[i] * df[i];
                result[3] = src[3] + dst[3] * (1.0f - src[3]);
                for (int i = 0; i < 4; i++) {
                    dp[i] = static_cast<uint8_t>(clampByte(std::floor(result[i] * 255.0f + 0.5f)));
                }
            }
        }
    });
}

// 特效粒子四边形绘制：以 (cx, cy) 为中心、尺寸 (w, h)、绕 Z 旋转 rotationRad，
// 把纹理子矩形 [u0,v0]-[u1,v1]（归一化 UV）逆向映射采样到帧缓冲。
// 双线性采样 + clamp-to-edge；tint 与 alpha 乘入；按 srcFactor/dstFactor 与 base 混合
// （复用与 composite 完全相同的 float32 口径与量化）。
// 仅用于 SFX 近似预览，不参与既有 prefab 渲染路径，故不影响像素对拍。
void drawTexturedQuad(Image& base, const Image& tex, double cx, double cy, double w, double h,
                      double rotationRad, double u0, double v0, double u1, double v1, int r,
                      int g, int b, double alpha, int srcFactor, int dstFactor,
                      const ClipRect* rect, double uvOffsetU, double uvOffsetV, bool uvWrap,
                      double uvRotationDeg, int shapeMask) {
    if (base.empty() || tex.empty() || w <= 0.0 || h <= 0.0 || alpha <= 0.0) return;
    const double cosA = std::cos(rotationRad);
    const double sinA = std::sin(rotationRad);
    const double hw = w * 0.5;
    const double hh = h * 0.5;
    const double ex = std::fabs(hw * cosA) + std::fabs(hh * sinA);
    const double ey = std::fabs(hw * sinA) + std::fabs(hh * cosA);
    int left = static_cast<int>(std::floor(cx - ex));
    int top = static_cast<int>(std::floor(cy - ey));
    int right = static_cast<int>(std::ceil(cx + ex));
    int bottom = static_cast<int>(std::ceil(cy + ey));
    left = std::max(0, left);
    top = std::max(0, top);
    right = std::min(base.width, right);
    bottom = std::min(base.height, bottom);
    if (rect != nullptr && rect->active) {
        left = std::max(left, rect->x0);
        top = std::max(top, rect->y0);
        right = std::min(right, rect->x1);
        bottom = std::min(bottom, rect->y1);
    }
    if (right <= left || bottom <= top) return;

    const float tint[4] = {static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f,
                           static_cast<float>(b) / 255.0f, static_cast<float>(alpha)};
    const double tw = static_cast<double>(tex.width);
    const double th = static_cast<double>(tex.height);

    parallelRows(bottom - top, [&](int rowBegin, int rowEnd) {
        for (int y = top + rowBegin; y < top + rowEnd; y++) {
            for (int x = left; x < right; x++) {
                const double px = static_cast<double>(x) + 0.5 - cx;
                const double py = static_cast<double>(y) + 0.5 - cy;
                const double lx = px * cosA + py * sinA;
                const double ly = -px * sinA + py * cosA;
                if (lx < -hw || lx > hw || ly < -hh || ly > hh) continue;
                if (shapeMask != 0) {
                    const double nx = lx / hw;
                    const double ny = ly / hh;
                    const double radius2 = nx * nx + ny * ny;
                    if (shapeMask == 1 && radius2 > 1.0) continue; // sphere/hemisphere/cylinder
                    if (shapeMask == 2 && (radius2 > 1.0 || radius2 < 0.42)) continue; // torus/cirque
                }
                const double u = u0 + (u1 - u0) * ((lx / hw + 1.0) * 0.5);
                const double v = v0 + (v1 - v0) * ((ly / hh + 1.0) * 0.5);
                // 材质 UV 动画：绕纹理中心旋转 → 平移（随时间推进）
                double fu = u, fv = v;
                if (uvRotationDeg != 0.0) {
                    const double rad = uvRotationDeg * kPi / 180.0;
                    const double rc = std::cos(rad), rs = std::sin(rad);
                    const double du = fu - 0.5, dv = fv - 0.5;
                    fu = 0.5 + du * rc - dv * rs;
                    fv = 0.5 + du * rs + dv * rc;
                }
                fu += uvOffsetU;
                fv += uvOffsetV;
                const double sx = fu * tw - 0.5;
                const double sy = fv * th - 0.5;
                const int ix = static_cast<int>(std::floor(sx));
                const int iy = static_cast<int>(std::floor(sy));
                const double fx = sx - ix;
                const double fy = sy - iy;
                auto wrapIndex = [](int idx, int n) {
                    const int m = idx % n;
                    return m < 0 ? m + n : m;
                };
                float src[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                for (int c2 = 0; c2 < 2; c2++) {
                    for (int c1 = 0; c1 < 2; c1++) {
                        const int tx = uvWrap ? wrapIndex(ix + c1, tex.width)
                                              : std::min(std::max(ix + c1, 0), tex.width - 1);
                        const int ty = uvWrap ? wrapIndex(iy + c2, tex.height)
                                              : std::min(std::max(iy + c2, 0), tex.height - 1);
                        const uint8_t* tp = tex.at(tx, ty);
                        const float wx = static_cast<float>(c1 == 0 ? 1.0 - fx : fx);
                        const float wy = static_cast<float>(c2 == 0 ? 1.0 - fy : fy);
                        const float wgt = wx * wy;
                        for (int c = 0; c < 4; c++) {
                            src[c] += (static_cast<float>(tp[c]) / 255.0f) * wgt;
                        }
                    }
                }
                for (int c = 0; c < 4; c++) src[c] *= tint[c];
                uint8_t* dp = base.at(x, y);
                float dst[4];
                for (int c = 0; c < 4; c++) dst[c] = static_cast<float>(dp[c]) / 255.0f;
                float sf[4], df[4];
                blendFactor(srcFactor, src, dst, sf);
                blendFactor(dstFactor, src, dst, df);
                float result[4];
                for (int c = 0; c < 4; c++) result[c] = src[c] * sf[c] + dst[c] * df[c];
                result[3] = src[3] + dst[3] * (1.0f - src[3]);
                for (int c = 0; c < 4; c++) {
                    dp[c] = static_cast<uint8_t>(clampByte(std::floor(result[c] * 255.0f + 0.5f)));
                }
            }
        }
    });
}

// 引擎口径的融合精灵绘制（见头文件说明）。
// left/top/width/height 为**屏幕空间的非整数四边形**；目标像素中心映射到纹理后
// 双线性采样（clamp-to-edge），再按 tint 着色、按 770/771 与帧缓冲混合，只在写入时
// 量化一次。不做整数尺寸/整数落位的量化——这正是与引擎的差异来源。
void drawSpriteFused(Image& base, const Image& frame, double left, double top, double width,
                     double height, int r, int g, int b, double opacity, const ClipRect* rect) {
    drawSpriteFusedRect(base, frame, 0.0, 0.0, static_cast<double>(frame.width),
                        static_cast<double>(frame.height), left, top, width, height, r, g, b,
                        opacity, rect);
}

void drawSpriteFusedRect(Image& base, const Image& frame, double srcX, double srcY, double srcW,
                         double srcH, double left, double top, double width, double height,
                         int r, int g, int b, double opacity, const ClipRect* rect) {
    if (base.empty() || frame.empty() || width <= 0.0 || height <= 0.0 || srcW <= 0.0
        || srcH <= 0.0) {
        return;
    }
    const float factors[4] = {static_cast<float>(r / 255.0), static_cast<float>(g / 255.0),
                              static_cast<float>(b / 255.0), static_cast<float>(opacity / 255.0)};
    int yBegin = std::max(0, static_cast<int>(std::floor(top)));
    int yEnd = std::min(base.height, static_cast<int>(std::ceil(top + height)));
    int xBegin = std::max(0, static_cast<int>(std::floor(left)));
    int xEnd = std::min(base.width, static_cast<int>(std::ceil(left + width)));
    if (rect != nullptr && rect->active) {
        yBegin = std::max(yBegin, rect->y0);
        yEnd = std::min(yEnd, rect->y1);
        xBegin = std::max(xBegin, rect->x0);
        xEnd = std::min(xEnd, rect->x1);
    }
    parallelRows(yEnd - yBegin, [&](int rowBegin, int rowEnd) {
        for (int by = yBegin + rowBegin; by < yBegin + rowEnd; by++) {
            const double v = (by + 0.5 - top) / height;
            if (v < 0.0 || v >= 1.0) continue;
            const double sy = srcY + v * srcH - 0.5;
            int y0 = static_cast<int>(std::floor(sy));
            const double fy = sy - y0;
            int y1 = y0 + 1;
            y0 = std::clamp(y0, 0, frame.height - 1);
            y1 = std::clamp(y1, 0, frame.height - 1);
            for (int bx = xBegin; bx < xEnd; bx++) {
                const double u = (bx + 0.5 - left) / width;
                if (u < 0.0 || u >= 1.0) continue;
                const double sx = srcX + u * srcW - 0.5;
                int x0 = static_cast<int>(std::floor(sx));
                const double fx = sx - x0;
                int x1 = x0 + 1;
                x0 = std::clamp(x0, 0, frame.width - 1);
                x1 = std::clamp(x1, 0, frame.width - 1);
                const uint8_t* p00 = frame.at(x0, y0);
                const uint8_t* p10 = frame.at(x1, y0);
                const uint8_t* p01 = frame.at(x0, y1);
                const uint8_t* p11 = frame.at(x1, y1);
                float src[4];
                for (int c = 0; c < 4; c++) {
                    const double topv = p00[c] + (p10[c] - p00[c]) * fx;
                    const double botv = p01[c] + (p11[c] - p01[c]) * fx;
                    float value = static_cast<float>(topv + (botv - topv) * fy) * factors[c];
                    if (value < 0.0f) value = 0.0f;
                    if (value > 255.0f) value = 255.0f;
                    src[c] = value / 255.0f;
                }
                uint8_t* dp = base.at(bx, by);
                float dst[4];
                for (int c = 0; c < 4; c++) dst[c] = static_cast<float>(dp[c]) / 255.0f;
                float sf[4], df[4], result[4];
                blendFactor(770, src, dst, sf);
                blendFactor(771, src, dst, df);
                for (int c = 0; c < 4; c++) result[c] = src[c] * sf[c] + dst[c] * df[c];
                result[3] = src[3] + dst[3] * (1.0f - src[3]);
                for (int c = 0; c < 4; c++) {
                    dp[c] = static_cast<uint8_t>(clampByte(std::floor(result[c] * 255.0f + 0.5f)));
                }
            }
        }
    });
}

namespace {

// libImaging/Resample.c：PRECISION_BITS = 32 - 8 - 2 = 22；clip8 即移位后截断到 0..255
constexpr int kPrecisionBits = 32 - 8 - 2;

int clip8(int value) {
    const int shifted = value >> kPrecisionBits;
    if (shifted <= 0) return 0;
    if (shifted >= 255) return 255;
    return shifted;
}

// Resample.c bilinear_filter（support = 1.0）
double bilinearFilter(double x) {
    if (x < 0.0) x = -x;
    if (x < 1.0) return 1.0 - x;
    return 0.0;
}

// Resample.c sinc_filter / lanczos_filter（support = 3.0）
double sincFilter(double x) {
    if (x == 0.0) return 1.0;
    x = x * 3.14159265358979323846;
    return std::sin(x) / x;
}

double lanczosFilter(double x) {
    if (x < 0.0) x = -x;
    if (x < 3.0) return sincFilter(x) * sincFilter(x / 3.0);
    return 0.0;
}

// 重采样滤波口径（对应上面两个 filter）
enum class ResampleFilter { Bilinear, Lanczos };

double filterSupport(ResampleFilter filter) {
    return filter == ResampleFilter::Lanczos ? 3.0 : 1.0;
}

double filterValue(ResampleFilter filter, double x) {
    return filter == ResampleFilter::Lanczos ? lanczosFilter(x) : bilinearFilter(x);
}

struct ResampleCoeffs {
    int ksize = 0;
    std::vector<int> bounds;      // outSize*2：起点与个数
    std::vector<int> k;           // outSize*ksize：22 位定点系数
};

// Resample.c precompute_coeffs + normalize_coeffs_8bpc（box = [0, inSize]）
ResampleCoeffs precomputeCoeffsFilter(int inSize, int outSize, ResampleFilter filter) {
    ResampleCoeffs coeffs;
    const double scale = static_cast<double>(inSize) / outSize;
    const double filterScale = scale < 1.0 ? 1.0 : scale;
    const double support = filterSupport(filter) * filterScale;
    coeffs.ksize = static_cast<int>(std::ceil(support)) * 2 + 1;
    coeffs.bounds.assign(static_cast<size_t>(outSize) * 2, 0);
    std::vector<double> weights(static_cast<size_t>(outSize) * coeffs.ksize, 0.0);

    for (int xx = 0; xx < outSize; xx++) {
        const double center = (xx + 0.5) * scale;
        const double inv = 1.0 / filterScale;
        int xmin = static_cast<int>(center - support + 0.5);
        if (xmin < 0) xmin = 0;
        int xmax = static_cast<int>(center + support + 0.5);
        if (xmax > inSize) xmax = inSize;
        xmax -= xmin;
        double* k = weights.data() + static_cast<size_t>(xx) * coeffs.ksize;
        double sum = 0.0;
        for (int x = 0; x < xmax; x++) {
            const double w = filterValue(filter, (x + xmin - center + 0.5) * inv);
            k[x] = w;
            sum += w;
        }
        for (int x = 0; x < xmax; x++) {
            if (sum != 0.0) k[x] /= sum;
        }
        for (int x = xmax; x < coeffs.ksize; x++) k[x] = 0.0;
        coeffs.bounds[xx * 2] = xmin;
        coeffs.bounds[xx * 2 + 1] = xmax;
    }

    coeffs.k.assign(weights.size(), 0);
    for (size_t i = 0; i < weights.size(); i++) {
        const double value = weights[i];
        coeffs.k[i] = value < 0.0
            ? static_cast<int>(-0.5 + value * (1 << kPrecisionBits))
            : static_cast<int>(0.5 + value * (1 << kPrecisionBits));
    }
    return coeffs;
}

ResampleCoeffs precomputeCoeffs(int inSize, int outSize) {
    return precomputeCoeffsFilter(inSize, outSize, ResampleFilter::Bilinear);
}

} // namespace

namespace {

// Resample.c ImagingResampleInner 的那条"横向先、纵向后"两遍。它只是 Pillow
// Image.resize 的一部分——细高图会被 Image.resize 换成另一条路径，见下面 resizeBilinear。
Image resizeTwoPass(const Image& src, int outWidth, int outHeight) {
    if (src.empty() || outWidth <= 0 || outHeight <= 0) return Image();
    const bool needHorizontal = outWidth != src.width;
    const bool needVertical = outHeight != src.height;
    const ResampleCoeffs horizontal = precomputeCoeffs(src.width, outWidth);
    ResampleCoeffs vertical = precomputeCoeffs(src.height, outHeight);

    const int yboxFirst = vertical.bounds[0];
    const int yboxLast = vertical.bounds[(outHeight - 1) * 2]
                       + vertical.bounds[(outHeight - 1) * 2 + 1];

    Image temp;
    const Image* vertSrc = &src;
    if (needHorizontal) {
        for (int i = 0; i < outHeight; i++) vertical.bounds[i * 2] -= yboxFirst;
        temp = Image(outWidth, yboxLast - yboxFirst);
        parallelRows(temp.height, [&](int rowBegin, int rowEnd) {
            for (int y = rowBegin; y < rowEnd; y++) {
                // 该输出行对应的源行基址：只在行首算一次，内层按列偏移取像素。
                // （等价于逐次 src.at(x+xmin, y+yboxFirst)，省掉每次的 64 位下标乘法）
                const uint8_t* srcRow = src.pixels.data()
                    + static_cast<size_t>(y + yboxFirst) * src.width * 4;
                for (int xx = 0; xx < outWidth; xx++) {
                    const int xmin = horizontal.bounds[xx * 2];
                    const int xmax = horizontal.bounds[xx * 2 + 1];
                    const int* k =
                        horizontal.k.data() + static_cast<size_t>(xx) * horizontal.ksize;
                    uint8_t* target = temp.at(xx, y);
                    const uint8_t* taps = srcRow + static_cast<size_t>(xmin) * 4;
                    for (int band = 0; band < 4; band++) {
                        int sum = 1 << (kPrecisionBits - 1);
                        const uint8_t* p = taps + band;
                        for (int x = 0; x < xmax; x++) {
                            sum += *p * k[x];
                            p += 4;
                        }
                        target[band] = static_cast<uint8_t>(clip8(sum));
                    }
                }
            }
        });
        vertSrc = &temp;
    }

    if (!needVertical) {
        if (!needHorizontal) return src;   // 尺寸未变：Pillow 走 ImagingCopy
        return temp;
    }

    Image out(outWidth, outHeight);
    const size_t vstride = static_cast<size_t>(vertSrc->width) * 4;
    parallelRows(outHeight, [&](int rowBegin, int rowEnd) {
        for (int yy = rowBegin; yy < rowEnd; yy++) {
            const int ymin = vertical.bounds[yy * 2];
            const int ymax = vertical.bounds[yy * 2 + 1];
            const int* k = vertical.k.data() + static_cast<size_t>(yy) * vertical.ksize;
            for (int xx = 0; xx < outWidth; xx++) {
                uint8_t* target = out.at(xx, yy);
                // 该输出列对应的源列基址：同样只在列首算一次，内层沿行步进
                const uint8_t* taps =
                    vertSrc->pixels.data() + (static_cast<size_t>(ymin) * vertSrc->width + xx) * 4;
                for (int band = 0; band < 4; band++) {
                    int sum = 1 << (kPrecisionBits - 1);
                    const uint8_t* p = taps + band;
                    for (int y = 0; y < ymax; y++) {
                        sum += *p * k[y];
                        p += vstride;
                    }
                    target[band] = static_cast<uint8_t>(clip8(sum));
                }
            }
        }
    });
    return out;
}

// Resample.c 单通道（"L"）两遍：与 resizeTwoPass 同口径，band 数 1
Mask resizeTwoPassL(const Mask& src, int outWidth, int outHeight, ResampleFilter filter) {
    if (src.empty() || outWidth <= 0 || outHeight <= 0) return Mask();
    const bool needHorizontal = outWidth != src.width;
    const bool needVertical = outHeight != src.height;
    const ResampleCoeffs horizontal = precomputeCoeffsFilter(src.width, outWidth, filter);
    ResampleCoeffs vertical = precomputeCoeffsFilter(src.height, outHeight, filter);

    const int yboxFirst = vertical.bounds[0];
    const int yboxLast = vertical.bounds[(outHeight - 1) * 2]
                       + vertical.bounds[(outHeight - 1) * 2 + 1];

    Mask temp;
    const Mask* vertSrc = &src;
    if (needHorizontal) {
        for (int i = 0; i < outHeight; i++) vertical.bounds[i * 2] -= yboxFirst;
        temp = Mask(outWidth, yboxLast - yboxFirst, 0);
        parallelRows(temp.height, [&](int rowBegin, int rowEnd) {
            for (int y = rowBegin; y < rowEnd; y++) {
                const uint8_t* srcRow =
                    src.pixels.data() + static_cast<size_t>(y + yboxFirst) * src.width;
                for (int xx = 0; xx < outWidth; xx++) {
                    const int xmin = horizontal.bounds[xx * 2];
                    const int xmax = horizontal.bounds[xx * 2 + 1];
                    const int* k =
                        horizontal.k.data() + static_cast<size_t>(xx) * horizontal.ksize;
                    int sum = 1 << (kPrecisionBits - 1);
                    const uint8_t* p = srcRow + xmin;
                    for (int x = 0; x < xmax; x++) sum += *p++ * k[x];
                    temp.at(xx, y) = static_cast<uint8_t>(clip8(sum));
                }
            }
        });
        vertSrc = &temp;
    }

    if (!needVertical) {
        if (!needHorizontal) return src;
        return temp;
    }

    Mask out(outWidth, outHeight, 0);
    const size_t vstride = static_cast<size_t>(vertSrc->width);
    parallelRows(outHeight, [&](int rowBegin, int rowEnd) {
        for (int yy = rowBegin; yy < rowEnd; yy++) {
            const int ymin = vertical.bounds[yy * 2];
            const int ymax = vertical.bounds[yy * 2 + 1];
            const int* k = vertical.k.data() + static_cast<size_t>(yy) * vertical.ksize;
            for (int xx = 0; xx < outWidth; xx++) {
                const uint8_t* p =
                    vertSrc->pixels.data() + static_cast<size_t>(ymin) * vertSrc->width + xx;
                int sum = 1 << (kPrecisionBits - 1);
                for (int y = 0; y < ymax; y++) {
                    sum += *p * k[y];
                    p += vstride;
                }
                out.at(xx, yy) = static_cast<uint8_t>(clip8(sum));
            }
        }
    });
    return out;
}

} // namespace

// Pillow Image.resize：raster_ops.resize_texture（逐通道）与 bmfont 字形缩放都走它。
// 源图"高 > 宽 * 100"且高度在缩小时（PIL/Image.py 的细高图分支），Image.resize 不会调用
// C 层的两遍实现，而是拆成"先只缩纵向、再只缩横向"两次调用——两次的中间量分别是
// (src.width, outHeight) 与 (outWidth, outHeight) 的 8 位图，与一次两遍的结果不同。
// 细长贴图（本语料里 40x900 的九宫格中带被裁成 6x900）会命中，故必须复刻。
Image resizeBilinear(const Image& src, int outWidth, int outHeight) {
    if (src.empty() || outWidth <= 0 || outHeight <= 0) return Image();
    if (src.height > src.width * 100 && outHeight < src.height) {
        const Image vertical = resizeTwoPass(src, src.width, outHeight);
        if (vertical.empty()) return Image();
        return resizeTwoPass(vertical, outWidth, outHeight);
    }
    return resizeTwoPass(src, outWidth, outHeight);
}

// PIL Image.resize 的单通道（"L"）口径：filter 0=BILINEAR、1=LANCZOS。
// 细高图分支与 resizeBilinear 同规则（Image.py：height > width*100 且高度缩小时拆两次）。
Mask resizeL(const Mask& src, int outWidth, int outHeight, int filter) {
    if (src.empty() || outWidth <= 0 || outHeight <= 0) return Mask();
    const ResampleFilter f = filter == 1 ? ResampleFilter::Lanczos : ResampleFilter::Bilinear;
    if (src.height > src.width * 100 && outHeight < src.height) {
        const Mask vertical = resizeTwoPassL(src, src.width, outHeight, f);
        if (vertical.empty()) return Mask();
        return resizeTwoPassL(vertical, outWidth, outHeight, f);
    }
    return resizeTwoPassL(src, outWidth, outHeight, f);
}

// PIL Image.convert("L")：Pillow Convert.c 的 L24 宏（R*19595+G*38470+B*7471+0x8000)>>16
Mask toGrayL(const Image& src) {
    Mask out(src.width, src.height, 0);
    for (int y = 0; y < src.height; y++) {
        for (int x = 0; x < src.width; x++) {
            const uint8_t* px = src.at(x, y);
            out.at(x, y) = static_cast<uint8_t>(
                (px[0] * 19595 + px[1] * 38470 + px[2] * 7471 + 0x8000) >> 16);
        }
    }
    return out;
}

Image tintFloat32(const Image& src, int r, int g, int b, double opacity) {
    // 参考实现：float32 数组就地乘（乘数先降为 float32），clip 后 astype 截断
    const float factor[4] = {static_cast<float>(r / 255.0), static_cast<float>(g / 255.0),
                             static_cast<float>(b / 255.0), static_cast<float>(opacity / 255.0)};
    Image out(src.width, src.height);
    const uint8_t* sp = src.pixels.data();
    uint8_t* op = out.pixels.data();
    const int width = src.width;
    parallelRows(src.height, [&](int rowBegin, int rowEnd) {
        for (int y = rowBegin; y < rowEnd; y++) {
            const size_t base = static_cast<size_t>(y) * width * 4;
            for (int x = 0; x < width; x++) {
                const size_t i = base + static_cast<size_t>(x) * 4;
                for (int c = 0; c < 4; c++) {
                    const float value = static_cast<float>(sp[i + c]) * factor[c];
                    const float clamped = value < 0.0f ? 0.0f : (value > 255.0f ? 255.0f : value);
                    op[i + c] = static_cast<uint8_t>(clamped);
                }
            }
        }
    });
    return out;
}

Image applyTint(const Image& src, int r, int g, int b, double opacity) {
    if (r == 255 && g == 255 && b == 255 && opacity >= 254.0) return src;
    return tintFloat32(src, r, g, b, opacity);
}

// 原地版本：与 tintFloat32 同一套算术，只是源与目标是同一块缓冲（逐像素只读写自己）。
// 渲染路径上每个精灵的位图都是本次新建、无人共享，用它可以省掉一次整图拷贝。
void applyTintInPlace(Image& image, int r, int g, int b, double opacity) {
    if (r == 255 && g == 255 && b == 255 && opacity >= 254.0) return;
    if (image.width <= 0 || image.height <= 0) return;
    const float factor[4] = {static_cast<float>(r / 255.0), static_cast<float>(g / 255.0),
                             static_cast<float>(b / 255.0), static_cast<float>(opacity / 255.0)};
    uint8_t* op = image.pixels.data();
    const int width = image.width;
    parallelRows(image.height, [&](int rowBegin, int rowEnd) {
        for (int y = rowBegin; y < rowEnd; y++) {
            const size_t base = static_cast<size_t>(y) * width * 4;
            for (int x = 0; x < width; x++) {
                const size_t i = base + static_cast<size_t>(x) * 4;
                for (int c = 0; c < 4; c++) {
                    const float value = static_cast<float>(op[i + c]) * factor[c];
                    const float clamped = value < 0.0f ? 0.0f : (value > 255.0f ? 255.0f : value);
                    op[i + c] = static_cast<uint8_t>(clamped);
                }
            }
        }
    });
}

namespace {

// libImaging/ImagingUtils.h：MULDIV255 / SHIFTFORDIV255 / CLIP8
int shiftForDiv255R(int a) { return ((a >> 8) + a) >> 8; }
int mulDiv255R(int a, int b) { int tmp = a * b + 128; return shiftForDiv255R(tmp); }
int clip8R(int v) { return v <= 0 ? 0 : (v < 256 ? v : 255); }

} // namespace

Image resizeBilinearRgba(const Image& src, int outWidth, int outHeight) {
    if (src.empty() || outWidth <= 0 || outHeight <= 0) return Image();
    if (src.width == outWidth && src.height == outHeight) return src;
    // Convert.c rgbA2rgba：预乘（RGB 各通道 × alpha）
    Image premultiplied(src.width, src.height);
    for (size_t i = 0; i < src.pixels.size(); i += 4) {
        const int alpha = src.pixels[i + 3];
        for (int c = 0; c < 3; c++) {
            premultiplied.pixels[i + c] =
                static_cast<uint8_t>(mulDiv255R(src.pixels[i + c], alpha));
        }
        premultiplied.pixels[i + 3] = src.pixels[i + 3];
    }
    const Image resized = resizeBilinear(premultiplied, outWidth, outHeight);
    // Convert.c rgba2rgbA：还原（整数除法后 CLIP8；alpha 为 0 或 255 时原样拷贝）
    Image out(outWidth, outHeight);
    for (size_t i = 0; i < resized.pixels.size(); i += 4) {
        const unsigned int alpha = resized.pixels[i + 3];
        if (alpha == 255 || alpha == 0) {
            for (int c = 0; c < 3; c++) out.pixels[i + c] = resized.pixels[i + c];
        } else {
            for (int c = 0; c < 3; c++) {
                out.pixels[i + c] =
                    static_cast<uint8_t>(clip8R((255 * resized.pixels[i + c]) / alpha));
            }
        }
        out.pixels[i + 3] = resized.pixels[i + 3];
    }
    return out;
}

// 引擎口径：GPU 双线性采样（clamp-to-edge、逐通道 4 texel 加权、半像素中心映射）。
// 同尺寸映射退化为恒等拷贝，不引入额外误差。
// model: 0 = 直通 alpha + round（朴素 GPU 口径）
//        1 = 预乘 alpha 域采样后还原
//        2 = 缩小先用 2x2 盒式 mip 近似预滤波，再双线性采样
//        3 = 直通 alpha + 截断取整
Image resizeBilinearEngine(const Image& src, int outWidth, int outHeight, int model) {
    if (src.empty() || outWidth <= 0 || outHeight <= 0) return Image();
    if (src.width == outWidth && src.height == outHeight) return src;

    // model 2：按 mip 层级做 2x2 盒式预滤波（盒式平均即最邻近 mip 的生成方式）
    Image prefiltered;                     // 只有 model 2 会物化
    if (model == 2) {
        Image base = src;
        while (base.width / 2 >= outWidth && base.height / 2 >= outHeight &&
               base.width >= 2 && base.height >= 2) {
            Image half(base.width / 2, base.height / 2);
            parallelRows(half.height, [&](int rowBegin, int rowEnd) {
                for (int y = rowBegin; y < rowEnd; y++) {
                    for (int x = 0; x < half.width; x++) {
                        const uint8_t* p00 = base.at(2 * x, 2 * y);
                        const uint8_t* p10 = base.at(2 * x + 1, 2 * y);
                        const uint8_t* p01 = base.at(2 * x, 2 * y + 1);
                        const uint8_t* p11 = base.at(2 * x + 1, 2 * y + 1);
                        uint8_t* t = half.at(x, y);
                        for (int c = 0; c < 4; c++) {
                            const int sum = p00[c] + p10[c] + p01[c] + p11[c];
                            t[c] = static_cast<uint8_t>((sum + 2) / 4);
                        }
                    }
                }
            });
            base = std::move(half);
        }
        prefiltered = std::move(base);
    }
    const Image* sampleSource = (model == 2) ? &prefiltered : &src;

    // model 1：转到预乘 alpha 域（预乘后再插值，避免透明像素的 RGB 泄色）。
    // model 0/3 直接读 src，不再像原先那样先拷两份整图。
    Image premultiplied;
    if (model == 1) {
        premultiplied = *sampleSource;
        uint8_t* px = premultiplied.pixels.data();
        const int width = premultiplied.width;
        parallelRows(premultiplied.height, [&](int rowBegin, int rowEnd) {
            for (int y = rowBegin; y < rowEnd; y++) {
                const size_t base = static_cast<size_t>(y) * width * 4;
                for (int x = 0; x < width; x++) {
                    const size_t i = base + static_cast<size_t>(x) * 4;
                    const int alpha = px[i + 3];
                    for (int c = 0; c < 3; c++) {
                        px[i + c] = static_cast<uint8_t>(mulDiv255R(px[i + c], alpha));
                    }
                }
            }
        });
        sampleSource = &premultiplied;
    }
    const Image& work = *sampleSource;

    Image out(outWidth, outHeight);
    const double sw = work.width;
    const double sh = work.height;
    const int workWidth = work.width;
    const uint8_t* workPixels = work.pixels.data();
    parallelRows(outHeight, [&](int rowBegin, int rowEnd) {
        for (int j = rowBegin; j < rowEnd; j++) {
            const double sy = (j + 0.5) * sh / outHeight - 0.5;
            int y0 = static_cast<int>(std::floor(sy));
            const double fy = sy - y0;
            int y1 = y0 + 1;
            y0 = std::clamp(y0, 0, work.height - 1);
            y1 = std::clamp(y1, 0, work.height - 1);
            const uint8_t* row0 = workPixels + static_cast<size_t>(y0) * workWidth * 4;
            const uint8_t* row1 = workPixels + static_cast<size_t>(y1) * workWidth * 4;
            for (int i = 0; i < outWidth; i++) {
                const double sx = (i + 0.5) * sw / outWidth - 0.5;
                int x0 = static_cast<int>(std::floor(sx));
                const double fx = sx - x0;
                int x1 = x0 + 1;
                x0 = std::clamp(x0, 0, work.width - 1);
                x1 = std::clamp(x1, 0, work.width - 1);
                const uint8_t* p00 = row0 + static_cast<size_t>(x0) * 4;
                const uint8_t* p10 = row0 + static_cast<size_t>(x1) * 4;
                const uint8_t* p01 = row1 + static_cast<size_t>(x0) * 4;
                const uint8_t* p11 = row1 + static_cast<size_t>(x1) * 4;
                uint8_t* t = out.at(i, j);
                for (int c = 0; c < 4; c++) {
                    const double top = p00[c] + (p10[c] - p00[c]) * fx;
                    const double bottom = p01[c] + (p11[c] - p01[c]) * fx;
                    double v = top + (bottom - top) * fy;
                    if (model == 3) {
                        v = std::trunc(v);          // 截断取整
                    } else {
                        v = std::round(v);
                    }
                    if (v < 0.0) v = 0.0;
                    if (v > 255.0) v = 255.0;
                    t[c] = static_cast<uint8_t>(v);
                }
            }
        }
    });
    if (model == 1) {
        uint8_t* px = out.pixels.data();
        const int width = out.width;
        parallelRows(out.height, [&](int rowBegin, int rowEnd) {
            for (int y = rowBegin; y < rowEnd; y++) {
                const size_t base = static_cast<size_t>(y) * width * 4;
                for (int x = 0; x < width; x++) {
                    const size_t i = base + static_cast<size_t>(x) * 4;
                    const unsigned int alpha = px[i + 3];
                    if (alpha == 0) {
                        px[i] = 0; px[i + 1] = 0; px[i + 2] = 0;
                    } else if (alpha != 255) {
                        for (int c = 0; c < 3; c++) {
                            px[i + c] = static_cast<uint8_t>(
                                clip8R((px[i + c] * 255 + alpha / 2) / alpha));
                        }
                    }
                }
            }
        });
    }
    return out;
}

bool encodePngRgba(const Image& image, std::string& out, std::string& err) {
    if (image.empty()) {
        err = "PNG 编码失败: 图像为空";
        return false;
    }
    int length = 0;
    unsigned char* data = stbi_write_png_to_mem(image.pixels.data(), image.width * 4,
                                                image.width, image.height, 4, &length);
    if (data == nullptr || length <= 0) {
        err = "PNG 编码失败";
        return false;
    }
    out.assign(reinterpret_cast<const char*>(data), static_cast<size_t>(length));
    STBIW_FREE(data);
    return true;
}

bool writePngRgba(const std::string& path, const Image& image, std::string& err) {
    std::string bytes;
    if (!encodePngRgba(image, bytes, err)) return false;
    if (!writeFileBytes(path, bytes)) {
        err = "PNG 写入失败: " + path;
        return false;
    }
    return true;
}

} // namespace pr
