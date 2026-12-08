#pragma once
#include <memory>
#include <string>

namespace editor {
struct Application;
struct WorkspaceState;
struct PrefabUsageJob;
struct PrefabUsagePanel {
    bool requested = false, byLua = true, currentOnly = false;
    std::string root, current;
    char query[512] = {};
    std::shared_ptr<PrefabUsageJob> job;
    ~PrefabUsagePanel();
};
void requestPrefabUsage(Application&, const WorkspaceState&);
void drawPrefabUsage(Application&, WorkspaceState&);
}
