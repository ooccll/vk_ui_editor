#pragma once

#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <cstddef>
#include <unordered_map>

namespace ui {

struct ModalCenterState {
    bool tracking = false;
    bool forceCenter = false;
    ImVec2 size{};
};

inline std::unordered_map<ImGuiID, ModalCenterState>& modalCenterStates() {
    static std::unordered_map<ImGuiID, ModalCenterState> states;
    return states;
}

inline ImVec2 modalCenter() {
    const auto* viewport = ImGui::GetMainViewport();
    return viewport ? ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                             viewport->WorkPos.y + viewport->WorkSize.y * 0.5f) : ImVec2();
}

// 在 ImGui 完成本帧自动尺寸计算前提交 pivot 居中位置。弹窗尺寸稳定后
// 停止提交位置，保留用户后续手动拖动的位置。
inline void centerNextModal(const char* popupName) {
    const ImGuiID id = ImGui::GetID(popupName);
    auto& state = modalCenterStates()[id];
    if (!ImGui::IsPopupOpen(popupName)) {
        state = {};
        return;
    }
    if (!state.tracking || state.forceCenter)
        ImGui::SetNextWindowPos(modalCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
}

// 在 BeginPopupModal 成功后只记录本帧尺寸，不移动已经绘制的窗口。
inline void updateModalCenterState(const char* popupName) {
    const ImGuiID id = ImGui::GetID(popupName);
    auto& state = modalCenterStates()[id];
    if (!ImGui::IsPopupOpen(popupName)) {
        state = {};
        return;
    }
    const ImVec2 size = ImGui::GetWindowSize();
    state.forceCenter = !state.tracking || state.size.x != size.x || state.size.y != size.y;
    state.tracking = true;
    state.size = size;
}

// Let the dialog route the title-bar X through its own cancellation or close action.
inline bool modalCloseButton(bool enabled = true) {
    auto* window = ImGui::GetCurrentWindow();
    const auto title = window->TitleBarRect();
    const auto& style = ImGui::GetStyle();
    const ImVec2 position(title.Max.x - style.FramePadding.x - ImGui::GetFontSize(),
                          title.Min.y + style.FramePadding.y);
    const auto layer = window->DC.NavLayerCurrent;
    window->DC.NavLayerCurrent = ImGuiNavLayer_Menu;
    ImGui::PushClipRect(title.Min, title.Max, false);
    ImGui::PushItemFlag(ImGuiItemFlags_NoNavDefaultFocus | ImGuiItemFlags_NoFocus, true);
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::CloseButton(window->GetID("#CLOSE"), position);
    ImGui::EndDisabled();
    ImGui::PopItemFlag();
    ImGui::PopClipRect();
    window->DC.NavLayerCurrent = layer;
    return pressed;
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

enum class DialogEnterPolicy { RespectInput, ConfirmSingleLine, Disabled };
struct DialogOptions {
    int primaryIndex = 0; // -1: no default action (e.g. a running task's Stop button).
    DialogEnterPolicy enter = DialogEnterPolicy::RespectInput;
    int escapeIndex = -1; // Explicit cancel/close action; never infer from button labels.
};

// Snapshot before NewFrame: ImGui navigation may close a child menu during
// NewFrame. That same Escape must never be reassigned to its parent dialog.
struct ModalEscapeFrame {
    ImGuiContext* context = nullptr;
    int frame = -1, openedFrame = -1;
    ImGuiID popup = 0;
    bool modal = false, pressed = false, consumed = false;
};
inline ModalEscapeFrame& modalEscapeFrame() {
    static ModalEscapeFrame state;
    return state;
}
inline void prepareModalEscapeFrame() {
    auto& g = *ImGui::GetCurrentContext();
    auto& state = modalEscapeFrame();
    state = {};
    state.context = &g; state.frame = g.FrameCount + 1;
    if (!g.OpenPopupStack.empty()) {
        const auto& popup = g.OpenPopupStack.back();
        state.popup = popup.PopupId; state.openedFrame = popup.OpenFrameCount;
        state.modal = popup.Window && (popup.Window->Flags & ImGuiWindowFlags_Modal);
    }
}
inline void beginModalEscapeFrame(bool imeBlocked) {
    auto& g = *ImGui::GetCurrentContext();
    auto& state = modalEscapeFrame();
    if (state.context != &g || state.frame != g.FrameCount || !state.popup) return;
    const auto& io = ImGui::GetIO();
    // InputText owns Escape while editing. Read the physical press, then reserve
    // it before drawing inputs so cancellation cannot revert or leak elsewhere.
    state.pressed = !imeBlocked && !io.AppFocusLost && !io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.KeySuper &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, ImGuiKeyOwner_Any);
    if (state.pressed && (state.modal || g.OpenPopupStack.empty() || g.OpenPopupStack.back().PopupId != state.popup))
        ImGui::SetKeyOwner(ImGuiKey_Escape, state.popup, ImGuiInputFlags_LockUntilRelease);
}
inline bool modalEscapeAvailable() {
    const auto& g = *ImGui::GetCurrentContext();
    const auto& state = modalEscapeFrame();
    if (state.context != &g || state.frame != g.FrameCount || !state.pressed || state.consumed ||
        !state.popup || g.OpenPopupStack.empty() || (g.CurrentItemFlags & ImGuiItemFlags_Disabled)) return false;
    const auto& popup = g.OpenPopupStack.back();
    return popup.PopupId == state.popup && popup.OpenFrameCount == state.openedFrame &&
        popup.OpenFrameCount < g.FrameCount && popup.Window && !popup.Window->Appearing &&
        popup.Window == ImGui::GetCurrentWindow()->RootWindow;
}
inline void consumeModalEscapeEvent() {
    auto& state = modalEscapeFrame();
    state.consumed = true;
    if (state.pressed && state.popup)
        ImGui::SetKeyOwner(ImGuiKey_Escape, state.popup, ImGuiInputFlags_LockUntilRelease);
}
// For image previews without a footer button, use the same routing and cleanup.
inline bool consumeModalEscape() {
    if (!modalEscapeAvailable()) return false;
    consumeModalEscapeEvent();
    return true;
}

struct ModalEnterFrame {
    ImGuiContext* context = nullptr;
    int frame = -1, openedFrame = -1;
    ImGuiID popup = 0, active = 0;
    bool pressed = false, consumed = false, textInput = false, multiline = false;
};
inline ModalEnterFrame& modalEnterFrame() {
    static ModalEnterFrame state;
    return state;
}

// Called once after NewFrame, before any dialog/input is drawn. In particular,
// InputText may release its ActiveId on Enter; that must not turn a search or
// multiline edit into a dialog confirmation later in the same frame.
inline void beginModalEnterFrame(bool imeBlocked) {
    beginModalEscapeFrame(imeBlocked);
    auto& g = *ImGui::GetCurrentContext();
    auto& state = modalEnterFrame();
    state = {};
    state.context = &g; state.frame = g.FrameCount;
    state.active = g.ActiveId;
    state.textInput = g.ActiveId != 0 && g.InputTextState.ID == g.ActiveId;
    state.multiline = state.textInput && (g.InputTextState.Flags & ImGuiInputTextFlags_Multiline);
    const auto& io = ImGui::GetIO();
    state.pressed = !imeBlocked && !io.AppFocusLost && !io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.KeySuper &&
        (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
    if (!g.OpenPopupStack.empty()) {
        const auto& popup = g.OpenPopupStack.back();
        if (popup.Window && (popup.Window->Flags & ImGuiWindowFlags_Modal)) {
            state.popup = popup.PopupId; state.openedFrame = popup.OpenFrameCount;
        }
    }
}

inline bool modalEnterAvailable() {
    auto& g = *ImGui::GetCurrentContext();
    const auto& state = modalEnterFrame();
    if (state.context != &g || state.frame != g.FrameCount || !state.pressed || state.consumed ||
        !state.popup || g.OpenPopupStack.empty()) return false;
    const auto& popup = g.OpenPopupStack.back();
    return popup.PopupId == state.popup && popup.OpenFrameCount == state.openedFrame &&
        popup.OpenFrameCount < g.FrameCount && popup.Window && !popup.Window->Appearing &&
        popup.Window == ImGui::GetCurrentWindow()->RootWindow;
}

// Search fields retain their own Enter action while sharing the IME, popup,
// keypad and single-consumption guards with dialog buttons.
inline void consumeModalEnterEvent() {
    auto& state = modalEnterFrame();
    state.consumed = true;
    if (state.pressed && state.popup) {
        // Closing a dialog restores focus immediately. Also claim the keys so
        // ordinary editor shortcuts cannot see this press (or its repeat).
        for (auto key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter})
            if (ImGui::GetKeyData(key)->Down)
                ImGui::SetKeyOwner(key, state.popup, ImGuiInputFlags_LockUntilRelease);
    }
}

inline bool consumeModalInputEnter() {
    if (!modalEnterAvailable()) return false;
    consumeModalEnterEvent();
    return true;
}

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
int dialogButtons(Record&& record, const DialogButton* buttons, int count, DialogOptions options = {}) {
    if (count <= 0) return -1;
    auto& state = modalEnterFrame();
    const auto& g = *ImGui::GetCurrentContext();
    auto allowsInput = [&](ImGuiID active, bool text, bool multiline) {
        return active == 0 || (options.enter == DialogEnterPolicy::ConfirmSingleLine && text && !multiline);
    };
    const bool currentText = g.ActiveId != 0 && g.InputTextState.ID == g.ActiveId;
    const bool inputAllowsEnter = allowsInput(state.active, state.textInput, state.multiline) &&
        allowsInput(g.ActiveId, currentText, currentText && (g.InputTextState.Flags & ImGuiInputTextFlags_Multiline));
    const bool enter = options.enter != DialogEnterPolicy::Disabled && options.primaryIndex >= 0 &&
        options.primaryIndex < count && buttons[options.primaryIndex].enabled &&
        !(ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) &&
        inputAllowsEnter && modalEnterAvailable();
    const bool escape = options.escapeIndex >= 0 && options.escapeIndex < count &&
        buttons[options.escapeIndex].enabled && modalEscapeAvailable();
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
    if (clicked >= 0 || escape || enter) {
        // A clicked button can open another dialog, even in this same frame.
        if (state.frame == ImGui::GetFrameCount()) consumeModalEnterEvent();
        if (modalEscapeFrame().frame == ImGui::GetFrameCount()) consumeModalEscapeEvent();
        return clicked >= 0 ? clicked : escape ? options.escapeIndex : options.primaryIndex;
    }
    return -1;
}

template <std::size_t N, class Record>
inline int dialogButtons(Record&& record, const DialogButton (&buttons)[N], DialogOptions options = {}) {
    return dialogButtons(static_cast<Record&&>(record), buttons, static_cast<int>(N), options);
}

} // namespace ui
