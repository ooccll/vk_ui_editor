#pragma once
#include "editor_types.h"
namespace editor {
void setListPanelVisible(Application& app, WorkspaceState& st, bool visible);
void setNodePanelVisible(Application& app, WorkspaceState& st, bool visible);
void setLogVisible(Application& app, WorkspaceState& st, bool visible);
void setInspectorVisible(Application& app, WorkspaceState& st, bool visible);
void setInspectorDocked(Application& app, WorkspaceState& st, bool docked);
void returnToNodeTree(Application& app, WorkspaceState& st);
}
