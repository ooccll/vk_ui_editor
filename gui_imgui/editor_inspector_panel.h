#pragma once
#include "editor_types.h"
namespace editor {
void releaseInspectorPreview(WorkspaceState& st);

void drawInspectorContents(Application& app, WorkspaceState& st);
void drawInspectorHeader(Application& app, WorkspaceState& st);
void drawLegacyInspectorPanel(Application& app, WorkspaceState& st, float height);
}
