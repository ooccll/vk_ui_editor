#pragma once
#include "json_util.h"
#include <string_view>

namespace pr::dxwidget {

inline constexpr char positionType[] = "_N$targetType";
inline constexpr char sizeType[] = "_N$sizeAnchorTargetType";
inline bool fullscreen(const ordered_json& widget, const char* key) {
    return intOr(member(widget, key), 0) == 1;
}

inline constexpr char target[] = "sizeAnchorTarget";
inline constexpr char width[] = "sizeAnchorWidth";
inline constexpr char height[] = "sizeAnchorHeight";
inline constexpr char widthOffset[] = "sizeAnchorWidthOffset";
inline constexpr char heightOffset[] = "sizeAnchorHeightOffset";

inline bool enabled(const ordered_json& widget, const char* axis) {
    return truthy(member(widget, axis));
}

inline bool isSizeAnchorField(std::string_view key) {
    if (key.rfind("_N$", 0) == 0) key.remove_prefix(3);
    else if (!key.empty() && key.front() == '_') key.remove_prefix(1);
    return key == "targetType" || key == "sizeAnchorTargetType" || key == target || key == width || key == height || key == widthOffset || key == heightOffset;
}

inline constexpr int top = 1;
inline constexpr int bottom = 4;
inline constexpr int left = 8;
inline constexpr int right = 32;

} // namespace pr::dxwidget

namespace pr {

inline int widgetPositionAlignFlags(const ordered_json& widget, bool dxProject) {
    using namespace dxwidget;
    int flags = intOr(member(widget, "_alignFlags"), 0);
    if (dxProject && enabled(widget, width) && (flags & (left | right)) == (left | right)) flags &= ~right;
    if (dxProject && enabled(widget, height) && (flags & (top | bottom)) == (top | bottom)) flags &= ~top;
    return flags;
}

} // namespace pr
