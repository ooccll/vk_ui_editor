#pragma once

namespace editor {
inline void drawAiContextUsage(Application& app, WorkspaceState& st, const AiConversation& conversation) {
    const float size = ImGui::GetFrameHeight(), scale = app.theme.scale;
    const auto position = ImGui::GetCursorScreenPos();
    const ImVec2 center(position.x + size * .5f, position.y + size * .5f);
    const float radius = std::min(9.0f * scale, size * .35f), thickness = 2.5f * scale;
    ImGui::InvisibleButton("##ai-context-usage", ImVec2(size, size));
    recordUiControl(st, "ai-context-usage");
    auto* draw = ImGui::GetWindowDrawList();
    // Match the model selector's button background, one shade darker.
    const auto& button = ImGui::GetStyleColorVec4(ImGuiCol_Button);
    const ImVec4 track(button.x * .9f, button.y * .9f, button.z * .9f, 1);
    draw->AddCircle(center, radius, ImGui::GetColorU32(track), 40, thickness);
    const auto& usage = conversation.contextUsage;
    if (usage.used && usage.capacity && *usage.used > 0) {
        const float fraction = float(std::clamp(double(*usage.used) / double(*usage.capacity), 0.0, 1.0));
        const float start = -IM_PI * .5f;
        draw->PathArcTo(center, radius, start, start + fraction * IM_PI * 2, std::max(2, int(40 * fraction)));
        draw->PathStroke(ImGui::GetColorU32(ImGuiCol_Text), 0, thickness);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        const auto tooltip = usage.tooltip();
        ImGui::TextUnformatted(tooltip.c_str());
        recordUiControl(st, "ai-context-usage-tooltip");
        ImGui::EndTooltip();
    }
}
}
