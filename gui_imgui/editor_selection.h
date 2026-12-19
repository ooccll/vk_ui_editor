#pragma once
#include "editor_types.h"
namespace editor {
bool nodeVisibleWith(const std::set<int>& hidden, const std::set<int>& forced, int idx, bool active);
void collectHits(const ordered_json& entry, std::vector<int>& path, int& order,
                 std::vector<SelectionState::HitNode>& out, const WorkspaceState& st, bool parentVisible);

void singleNodeSelection(WorkspaceState& st, int id);
pr::Node* selectedPreviewNode(const WorkspaceState& st);
void repairNodeSelection(WorkspaceState& st);
std::vector<int> selectedNodeIds(const WorkspaceState& st, int fallback);
void selectHit(WorkspaceState& st, int index, bool revealTree = true, bool commitEdits = true);
void selectByPath(WorkspaceState& st, const std::vector<int>& path, bool revealTree = true, bool commitEdits = true);
void selectPrimaryNode(WorkspaceState& st, int id, bool reveal = false);
void treeSelectNode(WorkspaceState& st, int id, bool ctrl, bool shift);
void clearSelection(WorkspaceState& st);
bool isBlankCanvasHit(const WorkspaceState& st);

void toggleNodeVisibility(WorkspaceState& st, const std::vector<int>& path);
bool isPrefixPath(const std::vector<int>& prefix, const std::vector<int>& full);
const ordered_json* nodeEntryByPath(const WorkspaceState& st, const std::vector<int>& path);
int nodeItemIndexOf(const WorkspaceState& st, const std::vector<int>& path);
std::string nodeNameOf(const WorkspaceState& st, const std::vector<int>& path);
bool findPathByItemIndex(const ordered_json& entry, std::vector<int>& path, int want);

void stepTreeSelection(WorkspaceState& st, int step, bool shift = false, bool ctrl = false);

int pickHoverIndex(WorkspaceState& st, const std::vector<int>& cands, bool listChanged);

void collectHitsAt(const WorkspaceState& st, float dx, float dy, std::vector<int>& cands,
                   int& preferred);
}
