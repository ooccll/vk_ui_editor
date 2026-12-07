#pragma once

namespace pr {

enum class DxHoverTipPosition {
    ByDirection = 0,
    MouseSide,
    FollowMouse,
    Fixed,
};

enum class DxHoverTipAlignment {
    Auto = 1,
    TopLeft,
    TopCenter,
    TopRight,
    LeftCenter,
    RightCenter,
    BottomLeft,
    BottomCenter,
    BottomRight,
    Middle,
};

constexpr int normalizeDxHoverTipAlignment(int direction) {
    // Only zero unambiguously identifies the old enum. Values 1–7 overlap.
    return direction == 0 ? static_cast<int>(DxHoverTipAlignment::TopCenter) : direction;
}

} // namespace pr
