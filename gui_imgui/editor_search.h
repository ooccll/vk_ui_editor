#pragma once
#include "editor_types.h"
namespace editor {

std::string composeSearchQuery(const WorkspaceState& st);

std::string toSlashPath(std::string s);
std::string resultRelativePath(const ResultRow& row);
int currentPrefabResult(const WorkspaceState& st);

void initializeDirectoryExpansion(WorkspaceState& st);

std::string descKeyFor(const WorkspaceState& st, const std::filesystem::path& absFile);
void buildDescByRel(WorkspaceState& st);
void refreshList(WorkspaceState& st);
std::string resolveIndexPath(const std::string& overridePath);
bool ensureIndex(WorkspaceState& st);

void runSearch(Application& app, WorkspaceState& st);
void runFindSimilar(Application& app, WorkspaceState& st);
void buildDynamicRows(WorkspaceState& st, const ordered_json& records, const std::string& prefabAbs);
void buildDynamicGeometry(WorkspaceState& st, const ordered_json& geometry, double canvasH);
void selectResult(Application& app, WorkspaceState& st, int i);
}
