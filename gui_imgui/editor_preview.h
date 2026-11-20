#pragma once
#include "editor_types.h"
namespace editor {
void invalidateViewResourcePreview(WorkspaceState& view, bool keepPicker = false);
void invalidateResourcePreviews(Application& app, WorkspaceState& fallback, bool keepActivePicker = false);
void releaseTexture(WorkspaceState& st);
bool ensurePreviewPixels(WorkspaceState& st);
bool cpuPreviewSizeSupported(const pr::RenderOptions& options);
void collectPreviewRects(const pr::Node& node, const pr::Viewport& vp, const std::map<int, pr::Node*>& byIdx,
                         const pr::AssetIndex& index, std::map<int, NodeScreenRect>& nodes,
                         NodeScreenRect& bounds, bool dynamicRoot = false);
// 当前已发布画面的可绘制内容范围（文档像素闭区间）。没有可见内容时返回空。
std::optional<NodeScreenRect> fitContentBounds(const PreviewState& preview, bool clipToCanvas);
GpuPreview::View displayedPreviewRect(const PreviewState& preview);
bool displaysFullCanvas(const PreviewState& preview);
bool setPreviewView(Application& app, WorkspaceState& st, const GpuPreview::View& view, std::string& error);
// 提交待处理的播放时间，并确保画布和导出像素都对应最新的预览状态。
bool refreshCurrentPreview(Application& app, WorkspaceState& st);
void previewPremultipliedBlend(const ImDrawList*, const ImDrawCmd* cmd);

bool renderPrefab(Application& app, WorkspaceState& st, const std::string& requestedPath, bool allowIncremental = false, bool collectLayoutSources = false);
bool refreshPreviewForFacts(Application& app, WorkspaceState& st, bool requireLayoutSources = false);
}
