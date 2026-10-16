#pragma once
#include "editor_types.h"
namespace editor {

bool drawSearchClearButton(Application& app, WorkspaceState& st, const char* id, const char* control,
                           ImVec2 qMin, ImVec2 qMax, const char* tooltip);
void drawSearchBar(Application& app, WorkspaceState& st);
}
