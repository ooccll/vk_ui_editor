#pragma once
#include "editor_types.h"
namespace editor {
RebuildState& rebuildState(Application& app);
void startRebuildIndex(Application& app, WorkspaceState& st, bool listRefresh = false, uint64_t directoryRevision = 0);
void applyIndexDescsToRows(WorkspaceState& st);
void pollRebuild(Application& app, WorkspaceState& st);
void warmFontNamesInBackground(Application& app, const std::shared_ptr<const pr::AssetIndex>& indexRef);
}
