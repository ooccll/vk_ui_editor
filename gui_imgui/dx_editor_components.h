#pragma once
#include "dx_layout.h"
#include <string_view>

namespace inspector::dxcomponent {
inline constexpr char buttonDrag[] = "cc.ButtonTargetDrag";
inline constexpr char followAlpha[] = "cc.FollowGlobalUIAlpha";
inline constexpr char loadPrefab[] = "cc.NodeLoadPrefab-EditorOnly";

inline const char* displayName(std::string_view type) {
    if (type == buttonDrag) return "Button Target Drag";
    if (type == followAlpha) return "Follow Global UI Alpha";
    if (type == loadPrefab) return "Node Load Prefab (EditorOnly)";
    if (type == pr::dxlayout::cellMarginType) return "Layout Cell Margin";
    return nullptr;
}
} // namespace inspector::dxcomponent
