#pragma once
#include "editor_types.h"
namespace editor {
void connectCommandHost(Application& app, WorkspaceState& workspace, const std::string& userPrompt);
void pollCommandHost(Application& app);
void stopCommandHost(Application& app);
void commandHostAnswer(Application& app, const std::string& answer);
bool commandPathAllowed(Application& app, const std::string& path);
bool commandExplicitPathAllowed(Application& app, const std::string& path);
bool commandHostActive(const Application& app);
bool commandJobsPending(const Application& app);
}
