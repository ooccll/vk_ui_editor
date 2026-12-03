#pragma once

#include <string_view>

namespace pr::dxlayout {

inline constexpr int center = 2;
inline constexpr int fixed = 0;
inline constexpr int spaceAround = 1;
inline constexpr char spacingModeX[] = "_N$spacingModeX";
inline constexpr char spacingModeY[] = "_N$spacingModeY";

inline bool isSpacingModeField(std::string_view key) {
    return key == spacingModeX || key == spacingModeY || key == "spacingModeX" ||
           key == "spacingModeY" || key == "_spacingModeX" || key == "_spacingModeY";
}

} // namespace pr::dxlayout
