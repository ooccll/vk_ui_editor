#pragma once
#include "editor_types.h"
namespace editor {
void injectShotMouse(const std::string& spec, int phase = 1);
void injectShotShift(bool down);
void injectShotCtrl(bool down);
void injectShotWheel(float ticks);
void injectShotKey(const std::string& spec, bool down = true);
void recordUiControl(WorkspaceState& st, const std::string& name);

ordered_json nodeTreeTestState(Application& app, const WorkspaceState& st);
void applyInspectorTestAction(Application& app, WorkspaceState& fallback, const ordered_json& action);
void writeInspectorTestReport(Application& app, const WorkspaceState& fallback, const std::string& path, bool running);
}
