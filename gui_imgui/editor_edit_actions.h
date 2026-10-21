#pragma once
#include "editor_types.h"
namespace editor {
void copyNodeToCocos(Application& app, WorkspaceState& st, const std::vector<int>& path);
void cutNodeToCocos(Application& app, WorkspaceState& st, const std::vector<int>& path);

void duplicateSelectedNode(Application& app, WorkspaceState& st, int nodeId);
void deleteSelectedNode(Application& app, WorkspaceState& st, int nodeId);
void pasteLatestNode(Application& app, WorkspaceState& st, int parent);

void drawNodePastePopup(Application& app, WorkspaceState& st);

void requestNodeStep(WorkspaceState& st, int nodeId, int step);

bool validNodeDrag(const WorkspaceState& st, const NodeDragPayload& source);

void moveTempReference(WorkspaceState& st, int sourceId, int targetId, inspector::NodeMovePlacement placement);
ReferenceDrop resolveReferenceDrop(const WorkspaceState& st, const std::vector<int>& ids, int target,
                                  inspector::NodeMovePlacement placement);
void performNodeMove(Application& app, WorkspaceState& st);
void nodeContextMenu(Application& app, WorkspaceState& st);
bool performHistoryAction(Application& app, WorkspaceState& st, bool redo);
void reportSaveFailure(WorkspaceState& st, const std::string& message);
void drawSaveErrorPopup(Application& app, WorkspaceState& st);
bool saveEditedPrefab(Application& app, WorkspaceState& st, const PrefabSaveChoice* destination = nullptr);
void processDocumentAction(Application& app, WorkspaceState& st, bool& running);
void unsavedDocumentPopup(Application& app, WorkspaceState& st);
}
