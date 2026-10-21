#pragma once
#include "imgui.h"
#include <cstdint>
#include <string>
#include <vector>

namespace editor {
struct AiConversation;
struct AiMessage;
struct Application;
struct WorkspaceState;

struct AiTextPosition {
    uint64_t message = 0;
    size_t byte = 0; // Always a UTF-8 codepoint boundary in the displayed snapshot.
};
struct AiTextLine {
    std::vector<size_t> bytes;
    std::vector<float> x;
};
struct AiTextLayout {
    float width = -1, fontSize = 0;
    const ImFont* font = nullptr;
    std::vector<AiTextLine> lines;
    ImVec2 origin{};
};
struct AiTextSelection {
    AiTextPosition anchor, cursor;
    ImGuiID owner = 0;
    uint64_t workspace = 0;
    bool dragging = false, scrollCursor = false, clickedText = false, contextMenu = false;
    int frame = -1;
    float preferredX = -1;
};

void aiHistoryTextBegin(AiConversation& conversation, uint64_t workspace);
void aiHistoryTextDraw(AiConversation& conversation, AiMessage& message, float width);
void aiHistoryTextEnd(AiConversation& conversation);
std::string aiHistorySelectedText(const AiConversation& conversation);
bool aiHistoryTextFocused(const Application& app, const WorkspaceState& st);
}
