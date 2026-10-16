#pragma once
#include "editor_types.h"
namespace editor {
void selectDynamicRow(WorkspaceState& st, int i);
void dynamicContextMenu(Application& app, WorkspaceState& st);

void copySelected(Application& app, WorkspaceState& st);
void moveResultSelection(Application& app, WorkspaceState& st, int step);

void handleListTyping(WorkspaceState& st);

float minListPanelWidth(Application& app);

void drawListPanel(Application& app, WorkspaceState& st, float height);
}
