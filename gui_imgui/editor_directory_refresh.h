#pragma once
#include "editor_types.h"

namespace editor {
struct PrefabRefreshService;
void pollPrefabDirectoryRefresh(Application& app);
void requestPrefabDirectoryRefresh(Application& app, const std::string& path = {});
void invalidatePrefabFileOperations(Application& app);
void prefabRefreshIndexUpdated(Application& app, const std::string& output);
void prefabRefreshIndexFailed(Application& app, const std::string& output);
void shutdownPrefabDirectoryRefresh(Application& app);
void cancelPrefabDirectoryRefresh(Application& app);
bool prefabDirectoryRefreshIdle(Application& app);
ordered_json prefabDirectoryRefreshReport(Application& app);
}
