#pragma once
#include "editor_types.h"
namespace editor {
WorkspaceState* workspaceById(Application& app, uint64_t id);
std::string documentContextPath(const WorkspaceState& st);
std::string atlasProjectRoot(const WorkspaceState& st);
void finishMoveDrag(WorkspaceState& st);
bool samePrefabPath(const std::string& a, const std::string& b);
void openDirPicked(Application& app, WorkspaceState& st);
void openRecentDirectory(Application& app, WorkspaceState& st, const std::string& path);
void saveOpenedDirectory(Application& app, const WorkspaceState& st);
bool drawOpenDirectoryMenu(Application& app, WorkspaceState& st, std::string& selected);
void loadRecentOpenDirectories(Application& app, const ordered_json& config);
void setWorkspacePrefabRoot(WorkspaceState& st, const std::string& dir);
std::string otherProjectPrefabRoot(const WorkspaceState& st, const std::string& prefabPath);
void resolveWorkspaceOpenRoot(WorkspaceState& st, const std::string& prefabPath);
std::string workspacePathKey(const std::string& path);
void finishGuideDrag(Application& app, WorkspaceState& st, bool persist = true);
void bindPrefabGuides(Application& app, WorkspaceState& st, const std::string& path);
void loadPrefabGuides(Application& app, const ordered_json& config);

WorkspaceState& activeWorkspace(Application& app, WorkspaceState& fallback);

ordered_json recentModifiedJson(Application& app);
void loadRecentModified(Application& app, const ordered_json& config);
void recordRecentlyModified(Application& app, const inspector::EditDocument& document);

void drawRecentModifiedMenu(Application& app, WorkspaceState& st);
std::shared_ptr<inspector::EditDocument> acquireDocument(Application& app, const std::string& path, std::string& error);
bool hasOtherDocumentViews(Application& app, const WorkspaceState& st);
void broadcastDocumentChanges(Application& app);
void discardWorkspaceChanges(Application& app, WorkspaceState& st);
void configureWorkspaceIndex(WorkspaceState& st);
void selectWorkspaceIndexOutput(WorkspaceState& st);

ordered_json sessionStateJson(Application& app, const WorkspaceState& fallback);
void applyWorkspaceConfig(Application& app, WorkspaceState& st, const ordered_json& config);
void restoreWorkspaceCanvas(WorkspaceState& st, const ordered_json& config);
void prepareWorkspace(Application& app, WorkspaceState& st);
void createPrefabInBlankWorkspace(Application& app, WorkspaceState& st);
void initializeWorkspaces(Application& app, WorkspaceState& st, bool deferLoading = false);
void requestWorkspace(Application& app, const std::string& kind, uint64_t id, const std::string& path = "", const std::string& root = "",
                      bool activate = true, bool aiOwned = false, const std::string& aiTurnId = {});
void cleanupAiWorkspaces(Application& app, const std::string& turnId);
void releaseWorkspaceResources(Application& app, WorkspaceState& st);

void pollWorkspaceTasks(Application& app);

void drawWorkspaceTabs(Application& app, WorkspaceState& st);
void drawSessionUi(Application& app, WorkspaceState& fallback, bool& running);
ordered_json workspaceTestReport(Application& app);
}
