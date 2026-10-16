#pragma once
#include "editor_types.h"
namespace editor {
struct ApplicationOptions;
WorkspaceState& initializeSession(Application& app, SessionState& session, const ApplicationOptions& options);
void prepareInteractiveWorkspace(Application& app, WorkspaceState& st, const ApplicationOptions& options);
}
