#pragma once
#include "editor_types.h"
namespace editor {
void invalidateResourcePreviews(Application& app, WorkspaceState& fallback, bool keepActivePicker = false);
void releaseTexture(WorkspaceState& st);
bool ensurePreviewPixels(WorkspaceState& st);
bool cpuPreviewSizeSupported(const pr::RenderOptions& options);
void previewPremultipliedBlend(const ImDrawList*, const ImDrawCmd* cmd);

bool renderPrefab(Application& app, WorkspaceState& st, const std::string& requestedPath, bool allowIncremental = false, bool collectLayoutSources = false);
bool refreshPreviewForFacts(Application& app, WorkspaceState& st, bool requireLayoutSources = false);
}
