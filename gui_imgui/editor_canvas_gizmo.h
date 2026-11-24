#pragma once
#include "editor_types.h"
namespace editor {

void toggleMoveTool(Application& app, WorkspaceState& st);
void handleCanvasMoveKeys(Application& app, WorkspaceState& st);
bool updateMoveGizmo(Application& app, WorkspaceState& st, const ImVec2& origin, const ImVec2& clipMin,
                     const ImVec2& clipMax, bool hovered);
void drawMoveGizmo(Application& app, WorkspaceState& st, ImDrawList* dl, const ImVec2& origin);
}
