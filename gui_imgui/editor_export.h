#pragma once
#include "editor_types.h"
namespace editor {
std::string outputDir();
void savePng(Application& app, WorkspaceState& st);
bool savePreviewPng(Application& app, WorkspaceState& st, const std::string& path, std::string& error);

std::string nodePngOutputDir();
void exportNodePng(WorkspaceState& st, const std::vector<int>& path, const std::string& mode);
SliceExportState& sliceExportState(Application& app);
void startSliceExport(Application& app, WorkspaceState& st);
void pollSliceExport(Application& app, WorkspaceState& st);
CcreatorExportState& ccreatorExportState(Application& app);
bool ccreatorExportBusy(Application& app);
void pollCcreatorExport(Application& app, WorkspaceState& st);

void saveNodeAsPrefab(Application& app, WorkspaceState& st, const std::vector<int>& nodePath);
void performNodeSaveDrop(Application& app, WorkspaceState& st);
bool saveWorkspacePrefab(Application& app, WorkspaceState& st);
bool saveAndGenerateCcreator(Application& app, WorkspaceState& st);
}
