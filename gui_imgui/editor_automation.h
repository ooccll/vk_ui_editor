#pragma once
#include "editor_types.h"
#include <optional>
namespace editor {
struct ApplicationOptions;
std::optional<int> runProcessMode(const std::vector<std::string>& args);
// GUI 自动化入口只执行任务并返回退出码；应用层统一等待任务并释放资源。
#ifdef EDITOR_ENABLE_GUI_TESTS
int runStartupProbe(Application& app, SessionState& session, WorkspaceState& st, const ApplicationOptions& options);
int runSelftest(Application& app, SessionState& session, WorkspaceState& st, const ApplicationOptions& options);
int runScreenshot(Application& app, SessionState& session, WorkspaceState& st, HWND hwnd, ULONGLONG guiStartedAt, const ApplicationOptions& options);
#else
inline int runStartupProbe(Application&, SessionState&, WorkspaceState&, const ApplicationOptions&) { return 2; }
inline int runSelftest(Application&, SessionState&, WorkspaceState&, const ApplicationOptions&) { return 2; }
inline int runScreenshot(Application&, SessionState&, WorkspaceState&, HWND, ULONGLONG, const ApplicationOptions&) { return 2; }
#endif
}
