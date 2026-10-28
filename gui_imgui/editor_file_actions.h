#pragma once
#include "editor_types.h"
namespace editor {
void requestListFileAction(WorkspaceState& st, const std::string& kind, const std::string& path);
void requestSelectedListFileAction(WorkspaceState& st, const std::string& kind);
void drawListFileMenu(WorkspaceState& st, const std::string& path, bool directory, bool separator);
bool drawListFileRename(WorkspaceState& st, const std::string& path, ImVec2 position, float width);
void processListFileActions(Application& app, WorkspaceState& st);
}
