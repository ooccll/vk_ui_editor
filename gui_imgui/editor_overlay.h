#pragma once
#include "editor_types.h"
namespace editor {

void drawOverlayNode(const ordered_json& e, int depth, const WorkspaceState& st, ImDrawList* dl,
                     const ImVec2& org, float zoom, OverlayStats& stats);
void drawDynamicLabels(const WorkspaceState& st, ImDrawList* dl, const ImVec2& org, float zoom,
                       int& labelCount);
void addDashedRect(ImDrawList* dl, const ImVec2& a, const ImVec2& b, ImU32 col, float thickness,
                   float dash = 4.0f, float gap = 2.0f);
}
