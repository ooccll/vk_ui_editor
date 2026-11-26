#pragma once
#include "editor_types.h"
namespace editor {
void logLine(WorkspaceState& st, const std::string& s);
void updatePreviewLog(WorkspaceState& st, const pr::RenderStats& stats, uint64_t elapsedMs,
                      bool animationOnly = false, const std::vector<pr::Diagnostic>& layoutDiagnostics = {});
void buildLogText(WorkspaceState& st);
int logTextResizeCb(ImGuiInputTextCallbackData* data);
}
