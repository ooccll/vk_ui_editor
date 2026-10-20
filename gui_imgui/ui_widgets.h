#pragma once

#include "imgui.h"
#include <algorithm>
#include <cstddef>
#include <unordered_map>

namespace ui {

// 将确认类模态框在主界面工作区首次出现时居中；ImGuiCond_Appearing
// 保留用户后续手动拖动的位置，不在每帧把窗口抢回中心。
inline void centerNextModal() {
    const auto* viewport = ImGui::GetMainViewport();
    if (viewport) ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
               viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
        ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
}

// 某些嵌套模态框在首次 Begin 时不会接受 Appearing 条件的位置；在
// BeginPopupModal 已建立窗口后补一次首帧定位，同时仍允许用户随后拖动。
inline void centerCurrentModalIfAppearing() {
    struct ModalState { int frame = -1; ImVec2 size{}; };
    static std::unordered_map<ImGuiID, ModalState> states;
    const ImGuiID id = ImGui::GetID("##center-modal-state");
    const int frame = ImGui::GetFrameCount();
    const ImVec2 size = ImGui::GetWindowSize();
    auto& state = states[id];
    const bool resizedAfterAppearing = state.frame == frame - 1 &&
        (state.size.x != size.x || state.size.y != size.y);
    if (!ImGui::IsWindowAppearing() && !resizedAfterAppearing) {
        state.frame = frame;
        state.size = size;
        return;
    }
    const auto* viewport = ImGui::GetMainViewport();
    if (!viewport) { state.frame = frame; state.size = size; return; }
    const ImVec2 center(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                        viewport->WorkPos.y + viewport->WorkSize.y * 0.5f);
    ImGui::SetWindowPos(ImVec2(center.x - size.x * 0.5f, center.y - size.y * 0.5f), ImGuiCond_Always);
    state.frame = frame;
    state.size = size;
}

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

// Compact grid/list toggle used by resource pickers and image browsers. Draw the
// glyph with primitives instead of relying on a font symbol that may be missing
// from the active CJK font.
inline bool viewButton(const char* id, bool active, bool grid) {
    const float size = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, ImVec2(p.x + size, p.y + size), ImGui::GetColorU32(
        active ? ImGuiCol_ButtonActive : ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_Button), 2);
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    if (grid) {
        for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
            const ImVec2 a(p.x + size * (0.25f + x * 0.30f), p.y + size * (0.25f + y * 0.30f));
            draw->AddRectFilled(a, ImVec2(a.x + size * 0.20f, a.y + size * 0.20f), color);
        }
    } else for (int y = 0; y < 3; ++y) {
        const float top = p.y + size * (0.25f + y * 0.22f);
        draw->AddRectFilled(ImVec2(p.x + size * 0.24f, top),
                            ImVec2(p.x + size * 0.32f, top + size * 0.08f), color);
        draw->AddRectFilled(ImVec2(p.x + size * 0.42f, top),
                            ImVec2(p.x + size * 0.76f, top + size * 0.08f), color);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", grid ? "缩略图网格" : "资源列表");
    return pressed;
}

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
