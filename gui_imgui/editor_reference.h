#pragma once
#include "editor_types.h"
namespace editor {
TempReferenceNode* tempReference(WorkspaceState& st, int id);
const TempReferenceNode* tempReference(const WorkspaceState& st, int id);
bool isTempReference(const WorkspaceState& st, int id);
uint64_t nodeSelectionToken(const WorkspaceState& st, int id);

std::string pickImageFile(HWND owner, const std::string& initial, bool pngMask = false);
bool createTempReference(Application& app, WorkspaceState& st, int parentId);
bool createTempReferenceFromFile(WorkspaceState& st, int parentId, const std::string& path);
void removeTempReference(WorkspaceState& st, int id);
void switchTempReferenceDocument(WorkspaceState& st, const std::string& path);
bool canStepTempReference(const WorkspaceState& st, int id, int direction);
void stepTempReference(WorkspaceState& st, int id, int direction);
bool previewNodeVisible(const WorkspaceState& st, int id);
void receiveReferenceDrop(Application& app, HWND window, HDROP drop);

void processReferenceDrops(Application& app, WorkspaceState& st);
}
