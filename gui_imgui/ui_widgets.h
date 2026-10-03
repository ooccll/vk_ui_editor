#pragma once

#include "imgui.h"

namespace ui {

// Outline unchecked boxes without changing their fill or native checked colors.
// Keep per-control check marks and restore the caller's style afterwards.
inline bool checkbox(const char* label, bool* value, float scale) {
    if (*value) return ImGui::Checkbox(label, value);

    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0x78, 0x78, 0x78, 0xff));
    ImGui::PushStyleColor(ImGuiCol_BorderShadow, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, scale);
    const bool changed = ImGui::Checkbox(label, value);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    return changed;
}

} // namespace ui
