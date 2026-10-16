#pragma once
#include "editor_types.h"
namespace editor {
std::string guiStatePath(const WorkspaceState& st);

void loadGuiState(Application& app, WorkspaceState& st, bool preferencesOnly = false);
void saveGuiState(Application& app, const WorkspaceState& st);
ordered_json buildPreviewStateJson(const WorkspaceState& st);
void applyPreviewState(WorkspaceState& st, const ordered_json& s);
}
