#pragma once
#include "editor_types.h"
namespace editor {
void invalidateViewResourcePreview(WorkspaceState& view, bool keepPicker = false);
void invalidateResourcePreviews(Application& app, WorkspaceState& fallback, bool keepActivePicker = false);
void releaseTexture(WorkspaceState& st);
bool ensurePreviewPixels(WorkspaceState& st);
bool cpuPreviewSizeSupported(const pr::RenderOptions& options);
void collectPreviewRects(const pr::Node& node, const pr::Viewport& vp, const std::map<int, pr::Node*>& byIdx,
                         std::map<int, NodeScreenRect>& nodes, NodeScreenRect& bounds, bool dynamicRoot = false);
GpuPreview::View displayedPreviewRect(const PreviewState& preview);
bool displaysFullCanvas(const PreviewState& preview);
bool setPreviewView(Application& app, WorkspaceState& st, const GpuPreview::View& view, std::string& error);
void previewPremultipliedBlend(const ImDrawList*, const ImDrawCmd* cmd);

bool renderPrefab(Application& app, WorkspaceState& st, const std::string& requestedPath, bool allowIncremental = false, bool collectLayoutSources = false);
bool refreshPreviewForFacts(Application& app, WorkspaceState& st, bool requireLayoutSources = false);
}
