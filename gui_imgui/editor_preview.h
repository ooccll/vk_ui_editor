#pragma once
#include "dx_hover_tips.h"
#include "editor_types.h"
namespace editor {
void applyDxScrollPreview(ScrollPreview& state, pr::PrefabTree& tree);
bool updateDxScrollPreview(Application& app, WorkspaceState& st, bool hovered, double x, double y);
bool hitsPreviewControl(const PreviewState& preview, pr::Node& node, double x, double y);
void invalidateViewTexturePreview(WorkspaceState& view);
void invalidateViewResourcePreview(WorkspaceState& view, bool keepPicker = false);
void invalidateResourcePreviews(Application& app, WorkspaceState& fallback, bool keepActivePicker = false);
void releaseTexture(WorkspaceState& st);
bool ensurePreviewPixels(WorkspaceState& st);
bool cpuPreviewSizeSupported(const pr::RenderOptions& options);
void collectPreviewRects(const pr::Node& node, const pr::Viewport& vp, const std::map<int, pr::Node*>& byIdx,
                         const pr::AssetIndex& index, std::map<int, NodeScreenRect>& nodes,
                         NodeScreenRect& bounds, bool dynamicRoot = false);
// 默认取景至少覆盖设计画布，可按可见的越界内容向外扩展（文档像素闭区间）。
NodeScreenRect previewFitBounds(const PreviewState& preview, bool includeOverflow);
GpuPreview::View displayedPreviewRect(const PreviewState& preview);
bool displaysFullCanvas(const PreviewState& preview);
bool setPreviewView(Application& app, WorkspaceState& st, const GpuPreview::View& view, std::string& error);
const std::string* labelFullTextTipAt(const WorkspaceState& st, int nodeId, float docX, float docY);
struct DxButtonHoverTip {
    std::string text;
    pr::DxHoverTipPosition position = pr::DxHoverTipPosition::MouseSide;
    pr::DxHoverTipAlignment direction = pr::DxHoverTipAlignment::Auto;
    ImVec2 sourceMin, sourceMax;
    ImVec2 offset;
};
std::optional<DxButtonHoverTip> dxButtonHoverTipAt(const WorkspaceState& st, int nodeId, float docX, float docY);
void updateHoverFrameAnimation(Application& app, WorkspaceState& st, const ImVec2* mouse,
                               const GpuPreview::View& view);
// 提交待处理的播放时间，并确保画布和导出像素都对应最新的预览状态。
bool refreshCurrentPreview(Application& app, WorkspaceState& st);
void previewPremultipliedBlend(const ImDrawList*, const ImDrawCmd* cmd);

bool renderPrefab(Application& app, WorkspaceState& st, const std::string& requestedPath, bool allowIncremental = false, bool collectLayoutSources = false, bool pinMovePlacement = false);
bool refreshPreviewForFacts(Application& app, WorkspaceState& st, bool requireLayoutSources = false);
}
