#pragma once
#include "editor_types.h"
namespace editor {

std::string composeSearchQuery(const WorkspaceState& st);

std::string toSlashPath(std::string s);
std::string resultRelativePath(const ResultRow& row);
int currentPrefabResult(WorkspaceState& st);

void initializeDirectoryExpansion(WorkspaceState& st);

std::string descKeyFor(const WorkspaceState& st, const std::filesystem::path& absFile);
void buildDescByRel(WorkspaceState& st);
void refreshList(WorkspaceState& st);
// Keep the current document open while returning the list to the full directory
// view and revealing a newly saved prefab when it belongs to this list root.
bool requestPrefabReveal(WorkspaceState& st, const std::string& path, bool dropFeedback = false);
bool revealPendingPrefab(WorkspaceState& st);
// Disk-only scan; leaves rows untouched on failure. Safe for a background worker.
bool scanDirectoryRows(const std::string& root, std::vector<ResultRow>& rows, std::string& error,
                       std::string* fingerprint = nullptr, std::vector<std::string>* directories = nullptr);
// Reconcile list state by path without loading or changing the current document.
void applyRefreshedRows(WorkspaceState& st, std::vector<ResultRow> rows, std::string mode, std::string info);
bool prepareAutoSearch(WorkspaceState& staging, std::string& error);
std::string resolveIndexPath(const std::string& overridePath);
bool ensureIndex(WorkspaceState& st);
const ordered_json& searchIndex(const WorkspaceState& st);
const std::unordered_map<std::string, std::string>& searchDescriptions(const WorkspaceState& st);
// Worker-only preparation of an exclusively owned staging workspace. Never renders.
bool prepareWorkspaceSearch(WorkspaceState& staging, const ordered_json& config, std::string& error);
void seedWorkspaceSearchCatalog(const WorkspaceState& st);
void invalidateWorkspaceSearchCatalog(const std::string& root = {});
uint64_t workspaceSearchCatalogGeneration();
void invalidateDirectoryCatalog(const std::string& root);
uint64_t directoryCatalogGeneration(const std::string& root);

void runSearch(Application& app, WorkspaceState& st);
void runFindSimilar(Application& app, WorkspaceState& st);
// Same query implementation as the UI, without opening the first hit in the task's document view.
bool prepareCommandSearch(WorkspaceState& st, bool similar);
void buildDynamicRows(WorkspaceState& st, const ordered_json& records, const std::string& prefabAbs);
void buildDynamicGeometry(WorkspaceState& st, const ordered_json& geometry, double canvasH);
void selectResult(Application& app, WorkspaceState& st, int i);
void selectLoadedResult(WorkspaceState& st, int i);
// 请求仅在当前结果列表中定位当前打开的 prefab，不改变文档或选中项。
bool requestCurrentPrefabReveal(WorkspaceState& st);
}
