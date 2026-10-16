#pragma once
#include "editor_types.h"
namespace editor {
// 本帧画布绘制结果：节点树处理完输入后，在原绘制列表上追加悬停叠加。
struct CanvasOverlayState {
    ImDrawList* previewDrawList = nullptr;
    ImVec2 previewOrigin{}, previewClipMin{}, previewClipMax{};
    float previewZoom = 1.0f;
    std::vector<int> previewSelectionPath;
};
void drawCanvasPanel(Application& app, WorkspaceState& st, float availH, bool flushX, CanvasOverlayState& overlay);
void drawCanvasTreeHover(Application& app, WorkspaceState& st, const TreeHover& treeHover, const CanvasOverlayState& overlay);
}
