#pragma once
#include "collider_creation.h"
#include "sprite_frame.h"
#include "stb_image.h"
#include <cmath>
#include <limits>

namespace inspector {
namespace contour {
struct Pixel { int x, y; };

// Walk the boundary of the first nontransparent blob in the SpriteFrame, as
// Creator's collider editor does. A diagonal saddle depends on the last step.
template <class Opaque>
std::vector<Pixel> trace(int width, int height, Opaque opaque) {
    int x = 0, y = 0;
    for (; y < height; ++y) {
        for (x = 0; x < width && !opaque(x, y); ++x) {}
        if (x < width) break;
    }
    if (y == height) return {};
    const Pixel start{x, y};
    std::vector<Pixel> points{start};
    enum Direction { up, right, down, left };
    constexpr Direction steps[] = {up, up, right, right, left, up, left, right,
                                    down, down, down, down, left, up, left, up};
    constexpr Pixel delta[] = {{0,-1}, {1,0}, {0,1}, {-1,0}};
    Direction last = down;
    do {
        const int mask = int(x > 0 && y > 0 && opaque(x-1, y-1)) |
            (int(x < width && y > 0 && opaque(x, y-1)) << 1) |
            (int(x > 0 && y < height && opaque(x-1, y)) << 2) |
            (int(x < width && y < height && opaque(x, y)) << 3);
        if (mask == 0 || mask == 15) return {};
        if (mask == 6) last = last == up ? left : right;
        else if (mask == 9) last = last == right ? up : down;
        else last = steps[mask];
        x += delta[last].x;
        y += delta[last].y;
        points.push_back({x, y});
    } while (x != start.x || y != start.y);
    return points;
}

// Ramer–Douglas–Peucker with Creator's default one-pixel tolerance. The
// explicit stack also supports very long or jagged sprite outlines.
inline std::vector<Pixel> simplify(const std::vector<Pixel>& points) {
    if (points.empty()) return {};
    std::vector<bool> keep(points.size());
    keep.front() = true;
    std::vector<std::pair<size_t, size_t>> ranges{{0, points.size()-1}};
    while (!ranges.empty()) {
        const auto [first, last] = ranges.back();
        ranges.pop_back();
        const Pixel a = points[first], b = points[last];
        const bool vertical = a.x == b.x;
        const double slope = vertical ? 0.0 : double(b.y - a.y) / (b.x - a.x);
        const double intercept = a.y - slope * a.x;
        const double normal = std::sqrt(1.0 + slope * slope);
        size_t split = first;
        double greatest = 1.0;
        for (size_t i = first + 1; i < last; ++i) {
            // Creator measures the distance to the infinite line. The initial
            // closed curve has coincident endpoints and uses the vertical case.
            const double distance = vertical ? std::abs(points[i].x - a.x)
                : std::abs(slope * points[i].x - points[i].y + intercept) / normal;
            if (distance > greatest) { split = i; greatest = distance; }
        }
        if (split != first) {
            keep[split] = true;
            ranges.emplace_back(first, split);
            ranges.emplace_back(split, last);
        }
    }
    std::vector<Pixel> simplified;
    for (size_t i = 0; i < points.size(); ++i)
        if (keep[i]) simplified.push_back(points[i]);
    return simplified; // The repeated closing point is omitted.
}
} // namespace contour

inline bool readSpriteColliderContour(const fs::path& prefabPath, const std::string& uuid,
                                       const ColliderNodeBounds& bounds, ordered_json& output) {
    const auto index = pr::AssetIndex::forPrefab(prefabPath.u8string());
    const auto* frame = index->resolveSpriteFrame(uuid);
    if (!frame) return false;
    const auto texturePath = pr::spriteTexturePath(*index, *frame);
    if (texturePath.empty()) return false;
    std::string bytes, error;
    pr::Image texture;
    if (!readFileBin(u8path(texturePath), bytes, error) ||
        bytes.size() > size_t(std::numeric_limits<int>::max())) return true;
    int sourceChannels = 0, sourceWidth = 0, sourceHeight = 0;
    if (!stbi_info_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), int(bytes.size()),
                               &sourceWidth, &sourceHeight, &sourceChannels) ||
        !pr::decodeImageBytes(bytes, texture, error)) return true;
    if (frame->width <= 0 || frame->height <= 0 || frame->trimX < 0 || frame->trimY < 0 ||
        frame->trimX + (frame->rotated ? frame->height : frame->width) > texture.width ||
        frame->trimY + (frame->rotated ? frame->width : frame->height) > texture.height) return true;
    const int w = int(frame->width), h = int(frame->height);
    const int left = int(frame->trimX), top = int(frame->trimY);
    if (w == 0 || h == 0) return true;
    const bool hasAlpha = sourceChannels == 2 || sourceChannels == 4;
    const auto points = contour::simplify(contour::trace(w, h, [&](int x, int y) {
        int channel = 3;
        if (!hasAlpha) {
            // Creator walks sharp's raw RGB buffer with the same 4-byte stride
            // as RGBA. Preserve that behavior for existing RGB textures.
            const size_t offset = (size_t(y)*w + x)*4 + 3;
            const size_t pixel = offset / 3;
            if (pixel >= size_t(w)*h) return false;
            x = int(pixel % w);
            y = int(pixel / w);
            channel = int(offset % 3);
        }
        // Creator's contour utility extracts the packed frame then rotates it clockwise.
        const int sx = frame->rotated ? y : x;
        const int sy = frame->rotated ? w - 1 - x : y;
        return texture.at(left + sx, top + sy)[channel] != 0;
    }));
    if (points.empty()) return true;
    output = ordered_json::array();
    double twiceArea = 0;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto a = points[i], b = points[(i+1) % points.size()];
        twiceArea += double(b.x)*a.y - double(a.x)*b.y;
        output.push_back(colliderPoint(a.x * bounds.width / w - bounds.anchorX * bounds.width,
            (h - a.y) * bounds.height / h - bounds.anchorY * bounds.height));
    }
    if (twiceArea * bounds.width * bounds.height < 0) std::reverse(output.begin(), output.end());
    return true;
}
} // namespace inspector
