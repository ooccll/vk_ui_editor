#pragma once
#include "editor_types.h"
namespace editor {
#ifdef EDITOR_ENABLE_GUI_TESTS
void injectShotMouse(const std::string& spec, int phase = 1);
void injectShotShift(bool down);
void injectShotCtrl(bool down);
void injectShotWheel(float ticks);
void injectShotKey(const std::string& spec, bool down = true);
void recordUiControl(WorkspaceState& st, const std::string& name);

ordered_json nodeTreeTestState(Application& app, const WorkspaceState& st);
void applyInspectorTestAction(Application& app, WorkspaceState& fallback, const ordered_json& action);
void writeInspectorTestReport(Application& app, const WorkspaceState& fallback, const std::string& path, bool running);
#else
inline void injectShotMouse(const std::string&, int = 1) {}
inline void injectShotShift(bool) {}
inline void injectShotCtrl(bool) {}
inline void injectShotWheel(float) {}
inline void injectShotKey(const std::string&, bool = true) {}
inline void recordUiControl(WorkspaceState&, const std::string&) {}
inline ordered_json nodeTreeTestState(Application&, const WorkspaceState&) { return ordered_json::object(); }
inline void applyInspectorTestAction(Application&, WorkspaceState&, const ordered_json&) {}
inline void writeInspectorTestReport(Application&, const WorkspaceState&, const std::string&, bool) {}
#endif
}
