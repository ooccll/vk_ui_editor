#pragma once
#include "editor_types.h"
namespace editor {
enum class WidthPanel { List, Node, Inspector };
void calculateWorkspaceWidths(Application& app, WorkspaceState& st, float contentWidth);
void drawPanelSplitter(Application& app, WorkspaceState& st, WidthPanel panel, float height);
void setPanelPreferredWidth(Application& app, WorkspaceState& st, WidthPanel panel, float width);
void inheritPanelWidths(PanelState& target, const PanelState& source);
void setListPanelVisible(Application& app, WorkspaceState& st, bool visible);
void setNodePanelVisible(Application& app, WorkspaceState& st, bool visible);
void setLogVisible(Application& app, WorkspaceState& st, bool visible);
void setInspectorVisible(Application& app, WorkspaceState& st, bool visible);
void setInspectorDocked(Application& app, WorkspaceState& st, bool docked);
void returnToNodeTree(Application& app, WorkspaceState& st);
}
