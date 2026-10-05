#pragma once

#include "imgui.h"
#include <algorithm>
#include <cstddef>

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

// 弹窗主按钮配色：常态/悬停/按下三态。普通操作用蓝色，破坏性操作用红色。
inline const ImVec4 kPrimaryButton[3] = {
    {0.16f, 0.36f, 0.69f, 1.0f}, {0.22f, 0.46f, 0.82f, 1.0f}, {0.11f, 0.27f, 0.55f, 1.0f}};
inline const ImVec4 kDangerButton[3] = {
    {0.62f, 0.19f, 0.19f, 1.0f}, {0.78f, 0.26f, 0.26f, 1.0f}, {0.50f, 0.14f, 0.14f, 1.0f}};

// 一组弹窗按钮。key 为控件记录 ID（沿用各弹窗既有键，nullptr 表示不记录）；
// color 为三态配色（nullptr 用主题默认灰）；width<=0 时按文案自适应。
struct DialogButton {
    const char* label = "";
    const char* key = nullptr;
    const ImVec4* color = nullptr;
    bool enabled = true;
    float width = 0.0f;
};

// 不足 4 个汉字的短按钮（确定/取消/保存/放弃…）也按 4 个汉字的最小宽度绘制，
// 使同一行按钮宽度统一；超过 4 字的文案按自身宽度。4 个全角汉字等宽，取 4 字样本即可。
inline float dialogButtonTextWidth(const char* label) {
    const float text = ImGui::CalcTextSize(label).x;
    const float minimum = ImGui::CalcTextSize("确定取消").x;
    return std::max(text, minimum);
}

// 把按钮组整组右对齐绘制（主按钮在左、取消在右），返回被点击按钮下标，未点击返回 -1。
// 每个按钮绘制后立即记录其矩形，保持既有控件 ID 与位置记录不变。
template <class Record>
int dialogButtons(Record&& record, const DialogButton* buttons, int count) {
    const ImGuiStyle& style = ImGui::GetStyle();
    auto buttonWidth = [&](const DialogButton& button) {
        return button.width > 0.0f ? button.width
                                   : dialogButtonTextWidth(button.label) + style.FramePadding.x * 2;
    };
    float total = style.ItemSpacing.x * (count - 1);
    for (int i = 0; i < count; ++i) total += buttonWidth(buttons[i]);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
        std::max(0.0f, ImGui::GetContentRegionAvail().x - total));
    int clicked = -1;
    for (int i = 0; i < count; ++i) {
        const DialogButton& button = buttons[i];
        if (i != 0) ImGui::SameLine();
        if (button.color) {
            ImGui::PushStyleColor(ImGuiCol_Button, button.color[0]);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button.color[1]);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, button.color[2]);
        }
        ImGui::BeginDisabled(!button.enabled);
        if (ImGui::Button(button.label, ImVec2(buttonWidth(button), 0))) clicked = i;
        ImGui::EndDisabled();
        if (button.color) ImGui::PopStyleColor(3);
        if (button.key) record(button.key);
    }
    return clicked;
}

template <std::size_t N, class Record>
inline int dialogButtons(Record&& record, const DialogButton (&buttons)[N]) {
    return dialogButtons(static_cast<Record&&>(record), buttons, static_cast<int>(N));
}

} // namespace ui
