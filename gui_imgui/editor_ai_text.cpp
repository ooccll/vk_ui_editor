#include "editor_context.h"
#include "editor_ai_text.h"

namespace editor {
namespace {
bool before(AiTextPosition a, AiTextPosition b) {
    return a.message < b.message || (a.message == b.message && a.byte < b.byte);
}
bool visible(const AiMessage& message) {
    return message.role != "AI" || message.text.find_first_not_of(" \t\r\n") != std::string::npos;
}
bool hasRole(const AiMessage& message) {
    return message.role != "你" && message.role != "AI" && message.role != "操作";
}
std::vector<AiMessage*> textMessages(AiConversation& conversation) {
    std::vector<AiMessage*> result;
    for (auto& message : conversation.messages)
        if (visible(message) && !message.textLayout.lines.empty()) result.push_back(&message);
    return result;
}
size_t nextByte(const std::string& text, size_t byte) {
    if (byte >= text.size()) return text.size();
    unsigned int c;
    return byte + std::max(1, ImTextCharFromUtf8(&c, text.data() + byte, text.data() + text.size()));
}
size_t previousByte(const std::string& text, size_t byte) {
    return size_t(ImTextFindPreviousUtf8Codepoint(text.data(), text.data() + byte) - text.data());
}
int wordClass(const std::string& text, size_t byte) {
    if (byte >= text.size()) return 0;
    unsigned int c; ImTextCharFromUtf8(&c, text.data() + byte, text.data() + text.size());
    if (c == '\r' || c == '\n' || ImCharIsBlankW(c)) return 0;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 128) return 1;
    return 2;
}
void selectWord(const std::string& text, size_t byte, size_t& start, size_t& end) {
    start = byte == text.size() && byte ? previousByte(text, byte) : byte;
    end = nextByte(text, start);
    const int kind = wordClass(text, start);
    if (kind == 2) return;
    while (start && text[start - 1] != '\n' && wordClass(text, previousByte(text, start)) == kind) start = previousByte(text, start);
    while (end < text.size() && text[end] != '\n' && wordClass(text, end) == kind) end = nextByte(text, end);
}
void layout(AiMessage& message, float width) {
    auto& cache = message.textLayout;
    const auto* font = ImGui::GetFont(); const float size = ImGui::GetFontSize();
    if (cache.width == width && cache.font == font && cache.fontSize == size && !cache.lines.empty()) return;
    cache.width = width; cache.font = font; cache.fontSize = size; cache.lines.clear();
    const auto& text = message.displayed;
    const char* begin = text.data(), *end = begin + text.size(), *p = begin;
    do {
        const char* stop = ImFontCalcWordWrapPositionEx(ImGui::GetFont(), size, p, end, width, ImDrawTextFlags_WrapKeepBlanks);
        // The wrapping helper guarantees progress, but retain that invariant for empty/narrow rows too.
        if (stop == p && p < end && *p != '\n') stop = begin + nextByte(text, size_t(p - begin));
        AiTextLine line; line.bytes.push_back(size_t(p - begin)); line.x.push_back(0);
        while (p < stop) {
            unsigned int c; const int bytes = ImTextCharFromUtf8(&c, p, stop);
            if (bytes <= 0) break;
            p += bytes;
            const float advance = c == '\r' ? 0 : ImGui::GetFontBaked()->GetCharAdvance((ImWchar)c) * (size / ImGui::GetFontBaked()->Size);
            line.bytes.push_back(size_t(p - begin)); line.x.push_back(line.x.back() + advance);
        }
        cache.lines.push_back(std::move(line));
        if (p < end && *p == '\n') { ++p; if (p == end) { AiTextLine blank; blank.bytes.push_back(text.size()); blank.x.push_back(0); cache.lines.push_back(std::move(blank)); } }
    } while (p < end);
}
size_t hitLine(const AiTextLine& line, float x) {
    const auto it = std::lower_bound(line.x.begin(), line.x.end(), x);
    size_t index = size_t(it - line.x.begin());
    if (index == line.x.size()) --index;
    else if (index && x < (line.x[index - 1] + line.x[index]) * .5f) --index;
    return line.bytes[index];
}
AiTextPosition hitMessage(const AiMessage& message, ImVec2 mouse) {
    const auto& cache = message.textLayout;
    const int row = std::clamp(int(std::floor((mouse.y - cache.origin.y) / ImGui::GetTextLineHeight())), 0, int(cache.lines.size()) - 1);
    return {message.id, hitLine(cache.lines[row], mouse.x - cache.origin.x)};
}
int positionLine(const AiMessage& message, size_t byte) {
    const auto& rows = message.textLayout.lines;
    for (size_t i = 0; i + 1 < rows.size(); ++i)
        if (byte < rows[i + 1].bytes.front()) return int(i);
    return int(rows.size()) - 1;
}
float positionX(const AiTextLine& line, size_t byte) {
    const auto it = std::lower_bound(line.bytes.begin(), line.bytes.end(), byte);
    return line.x[std::min(size_t(it - line.bytes.begin()), line.x.size() - 1)];
}
void moveCursor(AiConversation& conversation, ImGuiKey key, bool control, bool shift) {
    auto rows = textMessages(conversation); if (rows.empty()) return;
    auto& selection = conversation.textSelection;
    auto position = selection.cursor;
    size_t index = 0;
    while (index + 1 < rows.size() && rows[index]->id < position.message) ++index;
    position.message = rows[index]->id;
    position.byte = std::min(position.byte, rows[index]->displayed.size());
    if (!shift && (key == ImGuiKey_LeftArrow || key == ImGuiKey_RightArrow) &&
        (before(selection.anchor, selection.cursor) || before(selection.cursor, selection.anchor))) {
        const bool left = key == ImGuiKey_LeftArrow;
        position = before(selection.anchor, selection.cursor) == left ? selection.anchor : selection.cursor;
    } else if (key == ImGuiKey_Home || key == ImGuiKey_End) {
        const bool home = key == ImGuiKey_Home;
        if (control) { index = home ? 0 : rows.size() - 1; position = {rows[index]->id, home ? 0 : rows[index]->displayed.size()}; }
        else {
            const auto& line = rows[index]->textLayout.lines[positionLine(*rows[index], position.byte)];
            position.byte = home ? line.bytes.front() : line.bytes.back();
        }
    } else if (key == ImGuiKey_LeftArrow) {
        const auto& text = rows[index]->displayed;
        if (position.byte) {
            position.byte = previousByte(text, position.byte);
            if (control) { size_t end; selectWord(text, position.byte, position.byte, end); }
        } else if (index) { --index; position = {rows[index]->id, rows[index]->displayed.size()}; }
    } else if (key == ImGuiKey_RightArrow) {
        const auto& text = rows[index]->displayed;
        if (position.byte < text.size()) {
            if (control) { size_t start; selectWord(text, position.byte, start, position.byte); }
            else position.byte = nextByte(text, position.byte);
        } else if (index + 1 < rows.size()) { ++index; position = {rows[index]->id, 0}; }
    } else {
        int row = positionLine(*rows[index], position.byte);
        if (selection.preferredX < 0) selection.preferredX = positionX(rows[index]->textLayout.lines[row], position.byte);
        row += key == ImGuiKey_UpArrow ? -1 : 1;
        if (row < 0) { if (index) { --index; row = int(rows[index]->textLayout.lines.size()) - 1; } else row = 0; }
        if (row >= int(rows[index]->textLayout.lines.size())) {
            if (index + 1 < rows.size()) { ++index; row = 0; } else row = int(rows[index]->textLayout.lines.size()) - 1;
        }
        position = {rows[index]->id, hitLine(rows[index]->textLayout.lines[row], selection.preferredX)};
    }
    if (key != ImGuiKey_UpArrow && key != ImGuiKey_DownArrow) selection.preferredX = -1;
    selection.cursor = position; if (!shift) selection.anchor = position;
    selection.scrollCursor = true;
}
}

bool aiHistoryTextFocused(const Application& app, const WorkspaceState& st) {
    if (!st.panels.aiPanelSelected) return false;
    for (const auto& entry : app.ai.conversations) {
        const auto& selection = entry.second->textSelection;
        if (selection.workspace == st.workspaceId && selection.frame >= ImGui::GetFrameCount() - 1 &&
            selection.owner && ImGui::GetActiveID() == selection.owner) return true;
    }
    return false;
}

void aiHistoryTextBegin(AiConversation& conversation, uint64_t workspace) {
    auto& selection = conversation.textSelection;
    const auto owner = ImGui::GetID("##history-text-selection");
    if (selection.owner != owner || selection.frame != ImGui::GetFrameCount() - 1) {
        if (selection.owner && ImGui::GetActiveID() == selection.owner) ImGui::ClearActiveID();
        selection = {}; selection.owner = owner;
    }
    selection.frame = ImGui::GetFrameCount(); selection.workspace = workspace; selection.clickedText = false;
    ImGui::KeepAliveID(owner);
    if (ImGui::GetActiveID() == owner) {
        // Only a text click later in this frame may retain focus after clicking elsewhere.
        if (ImGui::GetIO().AppFocusLost || (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::GetCurrentWindow()->InnerClipRect.Contains(ImGui::GetIO().MousePos)) ||
            (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))) {
            ImGui::ClearActiveID(); selection.dragging = false;
        } else ImGui::SetActiveIdUsingAllKeyboardKeys();
    }
    const bool focused = ImGui::GetActiveID() == owner ||
        (selection.contextMenu && ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId));
    selection.contextMenu = false;
    conversation.deferredText = false;
    for (auto& message : conversation.messages) {
        const auto roleText = hasRole(message) ? message.role + "\n" + message.text : std::string();
        const auto& text = hasRole(message) ? roleText : message.text;
        if (message.textLayout.lines.empty() || (!focused && message.displayed != text)) {
            message.displayed = text; message.textLayout.width = -1;
        } else if (focused && visible(message) && message.displayed != text) conversation.deferredText = true;
    }
}

std::string aiHistorySelectedText(const AiConversation& conversation) {
    auto start = conversation.textSelection.anchor, end = conversation.textSelection.cursor;
    if (before(end, start)) std::swap(start, end);
    std::string text; bool first = true; const AiMessage* previous = nullptr;
    for (const auto& message : conversation.messages) {
        if (!visible(message) || message.textLayout.lines.empty() || message.id < start.message || message.id > end.message) continue;
        const auto beginByte = message.id == start.message ? std::min(start.byte, message.displayed.size()) : 0;
        const auto endByte = message.id == end.message ? std::min(end.byte, message.displayed.size()) : message.displayed.size();
        if (!first) text += previous->role == "操作" && message.role == "操作" ? "\n" : "\n\n";
        text.append(message.displayed, beginByte, endByte - beginByte);
        previous = &message; first = false;
    }
    return text;
}

void aiHistoryTextDraw(AiConversation& conversation, AiMessage& message, float width) {
    auto* window = ImGui::GetCurrentWindow();
    const auto padding = ImGui::GetStyle().FramePadding;
    layout(message, std::max(1.0f, std::floor(width) - padding.x - ImGui::GetStyle().ScrollbarSize));
    auto& cache = message.textLayout; auto& selection = conversation.textSelection;
    const float lineHeight = ImGui::GetTextLineHeight();
    const auto origin = ImGui::GetCursorScreenPos();
    const ImRect rect(origin, ImVec2(origin.x + width, origin.y + std::ceil(cache.lines.size() * lineHeight + padding.y * 2)));
    cache.origin = ImVec2(origin.x + padding.x, origin.y + padding.y);
    ImGui::ItemSize(rect); const bool shown = ImGui::ItemAdd(rect, ImGui::GetID("##message"));
    const auto& io = ImGui::GetIO();
    const bool hovered = shown && ImGui::IsMouseHoveringRect(rect.Min, rect.Max) &&
        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            ImGui::SetActiveID(selection.owner, window); ImGui::FocusWindow(window);
            ImGui::SetActiveIdUsingAllKeyboardKeys();
            selection.cursor = hitMessage(message, io.MousePos);
            if (!io.KeyShift || !selection.anchor.message) selection.anchor = selection.cursor;
            if (io.MouseClickedCount[0] == 2) {
                selectWord(message.displayed, selection.cursor.byte, selection.anchor.byte, selection.cursor.byte);
            } else if (io.MouseClickedCount[0] >= 3) {
                const auto byte = selection.cursor.byte;
                const auto previous = byte ? message.displayed.rfind('\n', byte - 1) : std::string::npos;
                const auto next = message.displayed.find('\n', byte);
                selection.anchor.byte = previous == std::string::npos ? 0 : previous + 1;
                selection.cursor.byte = next == std::string::npos ? message.displayed.size() : next + 1;
            }
            selection.clickedText = true; selection.dragging = true; selection.preferredX = -1;
            conversation.follow = false;
        }
    }
    if (!shown) return;
    auto* draw = window->DrawList; const auto& style = ImGui::GetStyle();
    draw->AddRectFilled(rect.Min, rect.Max, ImGui::GetColorU32(ImGuiCol_FrameBg), style.FrameRounding);
    if (style.FrameBorderSize > 0) draw->AddRect(rect.Min, rect.Max, ImGui::GetColorU32(ImGuiCol_Border), style.FrameRounding, 0, style.FrameBorderSize);
    draw->PushClipRect(rect.Min, rect.Max, true);
    auto start = selection.anchor, end = selection.cursor; if (before(end, start)) std::swap(start, end);
    const bool focused = ImGui::GetActiveID() == selection.owner || selection.contextMenu;
    for (size_t row = 0; row < cache.lines.size(); ++row) {
        const auto& line = cache.lines[row];
        const ImVec2 p(cache.origin.x, cache.origin.y + row * lineHeight);
        if (p.y + lineHeight < window->ClipRect.Min.y || p.y > window->ClipRect.Max.y) continue;
        if (focused && before(start, end) && message.id >= start.message && message.id <= end.message) {
            const size_t from = message.id == start.message ? start.byte : 0;
            const size_t to = message.id == end.message ? end.byte : message.displayed.size();
            if (from <= line.bytes.back() && to > line.bytes.front()) {
                const float x1 = positionX(line, std::max(from, line.bytes.front()));
                float x2 = positionX(line, std::min(to, line.bytes.back()));
                if (to > line.bytes.back()) x2 += ImGui::GetFontSize() * .3f;
                draw->AddRectFilled(ImVec2(p.x + x1, p.y), ImVec2(p.x + x2, p.y + lineHeight), ImGui::GetColorU32(ImGuiCol_TextSelectedBg));
            }
        }
        const ImU32 color = hasRole(message) && row == 0 ? ImU32(ImColor(message.role == "错误" ? IM_COL32(245, 120, 100, 255) : palette::kTextDim)) : ImGui::GetColorU32(ImGuiCol_Text);
        draw->AddText(p, color, message.displayed.data() + line.bytes.front(), message.displayed.data() + line.bytes.back());
    }
    draw->PopClipRect();
}

void aiHistoryTextEnd(AiConversation& conversation) {
    auto& selection = conversation.textSelection;
    if (ImGui::GetActiveID() != selection.owner) { selection.dragging = false; return; }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !selection.clickedText) {
        selection.dragging = false; ImGui::ClearActiveID(); return;
    }
    const auto& io = ImGui::GetIO(); auto rows = textMessages(conversation);
    if (rows.empty()) return;
    const auto clip = ImGui::GetCurrentWindow()->InnerClipRect;
    // Do not collapse a double/triple-click selection on its initial press or release.
    if (selection.dragging && !selection.clickedText && io.MouseDragMaxDistanceSqr[0] > 0 &&
        (io.MouseDown[0] || ImGui::IsMouseReleased(ImGuiMouseButton_Left))) {
        ImVec2 mouse = io.MousePos; mouse.y = std::clamp(mouse.y, clip.Min.y, clip.Max.y - 1);
        AiMessage* nearest = nullptr; float distance = FLT_MAX;
        for (auto* message : rows) {
            const auto& cache = message->textLayout;
            const float top = cache.origin.y, bottom = top + cache.lines.size() * ImGui::GetTextLineHeight();
            const float d = std::max({top - mouse.y, mouse.y - bottom, 0.0f});
            if (d < distance) { distance = d; nearest = message; }
        }
        if (nearest) selection.cursor = hitMessage(*nearest, mouse);
        if (io.MouseDown[0]) {
            const float margin = ImGui::GetTextLineHeight();
            const float delta = io.MousePos.y < clip.Min.y + margin ? io.MousePos.y - clip.Min.y - margin :
                io.MousePos.y > clip.Max.y - margin ? io.MousePos.y - clip.Max.y + margin : 0;
            if (delta) ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + delta * 12 * io.DeltaTime, 0.0f, ImGui::GetScrollMaxY()));
        }
    }
    if (!io.MouseDown[0]) selection.dragging = false;
    if (io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
        selection.anchor = {rows.front()->id, 0}; selection.cursor = {rows.back()->id, rows.back()->displayed.size()};
        selection.preferredX = -1;
    }
    if (io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_C, false)) {
        const auto text = aiHistorySelectedText(conversation); if (!text.empty()) ImGui::SetClipboardText(text.c_str());
    }
    for (auto key : {ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_Home, ImGuiKey_End})
        if (!io.KeyAlt && ImGui::IsKeyPressed(key)) moveCursor(conversation, key, io.KeyCtrl, io.KeyShift);
    if (selection.scrollCursor) {
        for (auto* message : rows) if (message->id == selection.cursor.message) {
            const float y = message->textLayout.origin.y + positionLine(*message, selection.cursor.byte) * ImGui::GetTextLineHeight();
            if (y < clip.Min.y) ImGui::SetScrollY(ImGui::GetScrollY() + y - clip.Min.y);
            else if (y + ImGui::GetTextLineHeight() > clip.Max.y) ImGui::SetScrollY(ImGui::GetScrollY() + y + ImGui::GetTextLineHeight() - clip.Max.y);
        }
        selection.scrollCursor = false;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) { selection.anchor = selection.cursor = {}; ImGui::ClearActiveID(); }
}
}
