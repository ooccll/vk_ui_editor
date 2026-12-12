#pragma once

#include "json_util.h"

#include <limits>
#include <string_view>

namespace pr::dxlayout {

inline constexpr int center = 2;
inline constexpr int wrap = 4;
inline constexpr char wrapRowReverse[] = "_wrapRowReverse";
inline constexpr char wrapItemAlign[] = "_wrapItemVerticalAlign";
inline constexpr int fixed = 0;
inline constexpr int spaceAround = 1;
inline constexpr char spacingModeX[] = "_N$spacingModeX";
inline constexpr char spacingModeY[] = "_N$spacingModeY";
inline constexpr char cellMarginType[] = "cc.LayoutCellMargin";
inline constexpr char marginLeft[] = "_N$marginLeft";
inline constexpr char marginRight[] = "_N$marginRight";
inline constexpr char marginTop[] = "_N$marginTop";
inline constexpr char marginBottom[] = "_N$marginBottom";

inline bool isSpacingModeField(std::string_view key) {
    return key == spacingModeX || key == spacingModeY || key == "spacingModeX" ||
           key == "spacingModeY" || key == "_spacingModeX" || key == "_spacingModeY";
}

inline bool isCellMarginField(std::string_view key) {
    if (key.rfind("_N$", 0) == 0) key.remove_prefix(3);
    return key == "marginLeft" || key == "marginRight" || key == "marginTop" || key == "marginBottom";
}

inline int layoutType(const ordered_json& data) {
    return intOr(firstNonNull(data, "_N$layoutType", "_layoutType"), 0);
}

inline bool wrapRowsReversed(const ordered_json& data) {
    const int reverse = intOr(member(data, wrapRowReverse), -1);
    const int vertical = intOr(firstNonNull(data, "_N$verticalDirection", "_verticalDirection"), 1);
    return reverse == -1 ? vertical == 0 : reverse == 1;
}

struct CellMargins {
    double left = 0.0;
    double right = 0.0;
    double top = 0.0;
    double bottom = 0.0;

    bool any() const { return left || right || top || bottom; }
};

inline CellMargins cellMargins(const ordered_json& data) {
    if (member(data, "_enabled") == false) return {};
    const auto side = [&](const char* key) {
        const double value = numOr(firstNonNull(data, key, key + 3), 0.0);
        // Match the float precision of the exported cell margins.
        return value > 0.0 && value <= std::numeric_limits<float>::max() ? static_cast<float>(value) : 0.0f;
    };
    return {side(marginLeft), side(marginRight), side(marginTop), side(marginBottom)};
}

} // namespace pr::dxlayout
