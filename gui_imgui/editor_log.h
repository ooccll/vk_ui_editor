#pragma once
#include "editor_types.h"
namespace editor {
void logLine(WorkspaceState& st, const std::string& s);
void buildLogText(WorkspaceState& st);
int logTextResizeCb(ImGuiInputTextCallbackData* data);
}
