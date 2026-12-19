#pragma once

#include "json_util.h"
#include "render_node.h"
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>

namespace pr {

inline bool spriteBackgroundBlur(Node& node) {
    // The DX exporter copies the field from the first SpriteExt, including disabled extensions.
    auto* ext = node.getComponent("cc.SpriteExt");
    if (!ext) return false;
    const auto& value = member(ext->json(), "bBackgroundBlur");
    return value.is_boolean() && value.get<bool>();
}

inline int backgroundBlurCount(Node& node, const RenderOptions& options) {
    if (!options.sprites || node.opacity <= 0 || options.hiddenNodes.count(node.idx) ||
        (!node.active && !options.forcedVisibleNodes.count(node.idx)) ||
        (node.externalImage && !options.showReferenceImages)) return 0;
    int count = 0;
    auto* sprite = node.sprite();
    const auto& override = options.previewSpriteFrame;
    if (node.width > 0 && node.height > 0 && spriteBackgroundBlur(node) &&
        (override.node == &node || (sprite &&
            !strOr(member(member(sprite->json(), "_spriteFrame"), "__uuid__"), "").empty()))) ++count;
    for (auto* child : node.children) count += backgroundBlurCount(*child, options);
    if (options.lua) for (const auto& child : node.dynamicChildren)
        if (child.node) count += backgroundBlurCount(*child.node, options);
    return count;
}

struct BackgroundBlurSize {
    int width, height;
};
struct BackgroundBlurRect {
    int x0, y0, x1, y1; // Half-open pixel coordinates on the full level.
    int width() const { return x1 - x0; }
    int height() const { return y1 - y0; }
};
struct BackgroundBlurLevel {
    BackgroundBlurSize fullSize;
    BackgroundBlurRect region;
};

// Invert a bilinear sample at destination pixel centers. The offset is in input texels.
inline BackgroundBlurRect backgroundBlurFootprint(BackgroundBlurSize input, BackgroundBlurSize output,
                                                  BackgroundBlurRect rect, int offset) {
    auto first = [offset](int x, int in, int out) {
        double p = std::floor((double(x) + 0.5) * in / out - 0.5 - offset);
        return int(std::clamp(p, 0.0, double(in - 1)));
    };
    auto end = [offset](int x, int in, int out) {
        double p = std::floor((double(x) - 0.5) * in / out - 0.5 + offset) + 2.0;
        return int(std::clamp(p, 1.0, double(in)));
    };
    return {first(rect.x0, input.width, output.width), first(rect.y0, input.height, output.height),
            end(rect.x1, input.width, output.width), end(rect.y1, input.height, output.height)};
}

// Every region uses the same full-canvas sampling lattice, including on odd-sized export tiles.
inline std::array<BackgroundBlurLevel, 6> backgroundBlurPlan(BackgroundBlurSize full, BackgroundBlurRect output) {
    auto half = [](BackgroundBlurSize s) -> BackgroundBlurSize {
        return {std::max(1, s.width / 2), std::max(1, s.height / 2)};
    };
    auto halfSize = half(full), quarter = half(halfSize), eighth = half(quarter);
    std::array<BackgroundBlurLevel, 6> levels = {{{full, {}}, {halfSize, {}}, {quarter, {}},
                                                 {eighth, {}}, {quarter, {}}, {halfSize, {}}}};
    levels.back().region = backgroundBlurFootprint(halfSize, full, output, 0);
    for (int i = 5; i > 0; --i)
        levels[i - 1].region = backgroundBlurFootprint(levels[i - 1].fullSize, levels[i].fullSize,
                                                       levels[i].region, i >= 4 ? 2 : 1);
    return levels;
}

inline BackgroundBlurRect backgroundBlurInputRegion(BackgroundBlurSize full, BackgroundBlurRect requested, int count) {
    while (count-- > 0 && (requested.x0 || requested.y0 || requested.x1 != full.width || requested.y1 != full.height)) {
        const auto source = backgroundBlurPlan(full, requested).front().region;
        requested = {std::min(requested.x0, source.x0), std::min(requested.y0, source.y0),
                     std::max(requested.x1, source.x1), std::max(requested.y1, source.y1)};
    }
    return requested;
}

struct BackgroundBlurView {
    BackgroundBlurSize fullSize;
    BackgroundBlurRect requested, region;
};

// All arguments use physical output pixels. Keep the requested pixel centers when panning or
// zooming. Unclipped editor views beyond the design canvas can sample nearby off-canvas nodes.
inline BackgroundBlurView backgroundBlurView(double canvasWidth, double canvasHeight, double x, double y,
                                             int width, int height, int count, bool allowOutside) {
    auto axis = [&](double canvas, double start, int length) -> std::array<int, 2> {
        start = std::round(start);
        const double end = start + length;
        const double canvasEnd = std::round(canvas);
        // 64 pixels bounds one five-pass filter's footprint even on odd-sized levels.
        const double padding = std::min(64.0 * count, double(INT_MAX / 4));
        const double left = start < 0 && allowOutside ? start - padding : std::min(0.0, start);
        const double right = end > canvasEnd && allowOutside ? end + padding : std::max(canvasEnd, end);
        if (right - left > INT_MAX || !std::isfinite(right - left))
            return {int(length + 2 * padding), int(padding)};
        return {std::max(length, int(right - left)), int(start - left)};
    };
    const auto horizontal = axis(canvasWidth, x, width), vertical = axis(canvasHeight, y, height);
    BackgroundBlurView view{{horizontal[0], vertical[0]},
        {horizontal[1], vertical[1], horizontal[1] + width, vertical[1] + height}, {}};
    view.region = backgroundBlurInputRegion(view.fullSize, view.requested, count);
    return view;
}

} // namespace pr
