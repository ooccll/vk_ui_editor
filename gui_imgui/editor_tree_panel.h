#pragma once
#include "editor_types.h"
namespace editor {

bool nodeRenameTargetValid(const WorkspaceState& st);

void cancelNodeRename(WorkspaceState& st);
bool beginNodeRename(Application& app, WorkspaceState& st);
bool commitNodeRename(Application& app, WorkspaceState& st);
void cancelInvalidNodeDrag(WorkspaceState& st);
void updateNodeDragCursor(Application& app, const WorkspaceState& st);

bool nodePassesSearch(const WorkspaceState& st, const ordered_json& entry);

void refreshNodeSearch(WorkspaceState& st);
void prepareNodeReferenceReveal(Application& app, WorkspaceState& st);

void drawNodePanel(Application& app, WorkspaceState& st, float height, TreeHover& treeHover);
}
