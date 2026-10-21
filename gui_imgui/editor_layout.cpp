#include "editor_context.h"
#include "editor_selection.h"
#include "editor_persistence.h"
#include "editor_layout.h"
#include "editor_workspace.h"
#include "editor_list_panel.h"
#include "editor_theme.h"

namespace editor {
namespace {
bool validRatio(float ratio) { return std::isfinite(ratio) && ratio > 0.0f && ratio < 1.0f; }

float ratioFromWidth(float width, float reference) {
    return std::clamp(width / reference, 0.0001f, 0.9999f);
}
}

void calculateWorkspaceWidths(Application& app, WorkspaceState& st, float contentWidth) {
    auto& p = st.panels;
    const auto& style = ImGui::GetStyle();
    const float pad = style.WindowPadding.x;
    const float split = 6.0f + 2.0f * style.ItemSpacing.x;
    const bool list = !p.listPanelCollapsed, node = !p.nodePanelCollapsed;
    const bool inspector = node && p.inspectorDocked;
    // 收起状态不改变比例的基准；释放的面板、分隔条和内边距全部交给画布。
    // 无边框 child 不使用 WindowPadding，主窗口内边距已由 contentWidth 扣除。
    p.layoutReferenceW = std::max(1.0f, contentWidth - split * (p.inspectorDocked ? 3 : 2));
    const float scaleChange = p.appliedUiScale > 0.0f ? app.theme.scale / p.appliedUiScale : 1.0f;
    if (!validRatio(p.leftRatio)) p.leftRatio = ratioFromWidth(std::max(p.leftW * scaleChange, minListPanelWidth(app)), p.layoutReferenceW);
    if (!validRatio(p.rightRatio)) p.rightRatio = ratioFromWidth(std::max(p.rightW * scaleChange, 200.0f * app.theme.scale), p.layoutReferenceW);
    if (!validRatio(p.inspectorRatio)) p.inspectorRatio = ratioFromWidth(std::max(p.inspectorWidthBase, 240.0f) * app.theme.scale, p.layoutReferenceW);
    p.appliedUiScale = app.theme.scale;
    p.leftW = std::round(p.leftRatio * p.layoutReferenceW);
    p.rightW = std::round(p.rightRatio * p.layoutReferenceW);
    p.inspectorWidthBase = std::round(p.inspectorRatio * p.layoutReferenceW) / app.theme.scale;

    const float leftEdge = list ? pad : 0.0f;
    const float rightEdge = contentWidth + (node ? pad : 2.0f * pad);
    const float available = std::max(1.0f, rightEdge - leftEdge - split * (int(list) + int(node) + int(inspector)));
    float minimum[] = {list ? minListPanelWidth(app) : 0.0f, 260.0f * app.theme.scale,
        node ? 200.0f * app.theme.scale : 0.0f, inspector ? 240.0f * app.theme.scale : 0.0f};
    const float minTotal = minimum[0] + minimum[1] + minimum[2] + minimum[3];
    if (minTotal > available) for (float& value : minimum) value *= available / minTotal;
    float widths[] = {list ? p.leftW : 0.0f, 0.0f, node ? p.rightW : 0.0f,
        inspector ? p.inspectorWidthBase * app.theme.scale : 0.0f};
    widths[1] = available - widths[0] - widths[2] - widths[3];
    float total = 0.0f, flexible = 0.0f;
    for (int i = 0; i < 4; ++i) {
        widths[i] = std::max(minimum[i], widths[i]);
        total += widths[i];
        flexible += widths[i] - minimum[i];
    }
    // 只削减最低宽度以上的部分，不将窗口夹取结果写回用户比例。
    if (total > available && flexible > 0.0f) {
        const float keep = std::clamp(1.0f - (total - available) / flexible, 0.0f, 1.0f);
        for (int i = 0; i < 4; ++i) widths[i] = minimum[i] + (widths[i] - minimum[i]) * keep;
    }
    p.listLayoutW = widths[0]; p.canvasLayoutW = widths[1];
    p.nodeLayoutW = widths[2]; p.inspectorLayoutW = widths[3];
    p.listMinW = minimum[0]; p.canvasMinW = minimum[1];
    p.nodeMinW = minimum[2]; p.inspectorMinW = minimum[3];
}

void setPanelPreferredWidth(Application& app, WorkspaceState& st, WidthPanel panel, float width) {
    auto& p = st.panels;
    if (!std::isfinite(width) || width <= 0.0f) return;
    float& ratio = panel == WidthPanel::List ? p.leftRatio : panel == WidthPanel::Node ? p.rightRatio : p.inspectorRatio;
    ratio = p.layoutReferenceW > 0.0f ? ratioFromWidth(width, p.layoutReferenceW) : 0.0f;
    if (panel == WidthPanel::List) p.leftW = width;
    else if (panel == WidthPanel::Node) p.rightW = width;
    else p.inspectorWidthBase = width / app.theme.scale;
}

void drawPanelSplitter(Application& app, WorkspaceState& st, WidthPanel panel, float height) {
    const auto& p = st.panels;
    const float actual = panel == WidthPanel::List ? p.listLayoutW : panel == WidthPanel::Node ? p.nodeLayoutW : p.inspectorLayoutW;
    const float minimum = panel == WidthPanel::List ? p.listMinW : panel == WidthPanel::Node ? p.nodeMinW : p.inspectorMinW;
    float width = actual;
    splitterBar(panel == WidthPanel::List ? "##splitL" : panel == WidthPanel::Node ? "##splitR" : "##splitInspector",
        &width, minimum, actual + std::max(0.0f, p.canvasLayoutW - p.canvasMinW), height,
        panel == WidthPanel::List ? 1.0f : -1.0f);
    if (width != actual) {
        // 用户主动调整受限布局时，以其余可见栏的实际宽度为准，避免释放空间后它们跟着跳变。
        // 单纯缩放窗口仍只夹取实际宽度，不修改比例。
        if (!p.listPanelCollapsed && std::abs(p.leftW - p.listLayoutW) > 0.5f)
            setPanelPreferredWidth(app, st, WidthPanel::List, p.listLayoutW);
        if (!p.nodePanelCollapsed && std::abs(p.rightW - p.nodeLayoutW) > 0.5f)
            setPanelPreferredWidth(app, st, WidthPanel::Node, p.nodeLayoutW);
        if (!p.nodePanelCollapsed && p.inspectorDocked &&
            std::abs(p.inspectorWidthBase * app.theme.scale - p.inspectorLayoutW) > 0.5f)
            setPanelPreferredWidth(app, st, WidthPanel::Inspector, p.inspectorLayoutW);
        setPanelPreferredWidth(app, st, panel, width);
    }
    if (ImGui::IsItemDeactivated()) saveGuiState(app, st);
}

void inheritPanelWidths(PanelState& target, const PanelState& source) {
    target.leftW = source.leftW; target.rightW = source.rightW;
    target.inspectorWidthBase = source.inspectorWidthBase;
    target.appliedUiScale = source.appliedUiScale;
    const float split = 6.0f + 2.0f * ImGui::GetStyle().ItemSpacing.x;
    const float next = std::max(1.0f, source.layoutReferenceW +
        split * (int(source.inspectorDocked) - int(target.inspectorDocked)));
    const float factor = source.layoutReferenceW > 0.0f ? source.layoutReferenceW / next : 1.0f;
    target.leftRatio = source.leftRatio * factor; target.rightRatio = source.rightRatio * factor;
    target.inspectorRatio = source.inspectorRatio * factor;
}

void setListPanelVisible(Application& app, WorkspaceState& st, bool visible) {
    if (visible == !st.panels.listPanelCollapsed) return;
    st.panels.listPanelCollapsed = !visible;
    if (visible) {
        st.search.currentPrefabVisiblePathWhileCollapsed.clear();
        st.search.restoreResultsScroll = st.search.restoreDynamicScroll = true;
    } else {
        st.search.currentPrefabVisiblePathWhileCollapsed = st.search.currentPrefabVisible
            ? workspacePathKey(st.currentAbs) : std::string();
        st.panels.focusPanel = 2;
        st.panels.focusCanvasPending = true;
    }
    saveGuiState(app, st);
}

void setNodePanelVisible(Application& app, WorkspaceState& st, bool visible) {
    if (visible == !st.panels.nodePanelCollapsed) return;
    if (visible) {
        st.panels.restoreTreeScroll = st.panels.restoreInspectorScroll = true;
    } else {
        st.panels.inspectorUi.commitAll(*st.editDocument);
        st.panels.focusPanel = 2;
        st.panels.focusCanvasPending = true;
    }
    st.panels.nodePanelCollapsed = !visible;
    saveGuiState(app, st);
}

void setLogVisible(Application& app, WorkspaceState& st, bool visible) {
    if (visible == st.panels.logVisible) return;
    st.panels.logVisible = visible;
    if (visible) {
        st.logging.logScrollToEnd = 2;
    } else {
        st.panels.focusPanel = 2;
        st.panels.focusCanvasPending = true;
    }
    saveGuiState(app, st);
}

void setInspectorVisible(Application& app, WorkspaceState& st, bool visible) {
    if (visible == st.panels.showInspector) return;
    if (!visible) st.panels.inspectorUi.commitAll(*st.editDocument);
    else st.panels.restoreInspectorScroll = true;
    st.panels.showInspector = visible;
    if (!visible) st.panels.restoreTreeScroll = true;
    saveGuiState(app, st);
}

void setInspectorDocked(Application& app, WorkspaceState& st, bool docked) {
    if (st.panels.inspectorDocked == docked) return;
    // 新分隔条占用画布空间；其余侧栏及隐藏属性栏的偏好宽度保持不动。
    auto& p = st.panels;
    if (p.layoutReferenceW > 0.0f) {
        const float split = 6.0f + 2.0f * ImGui::GetStyle().ItemSpacing.x;
        const float next = std::max(1.0f, p.layoutReferenceW + (docked ? -split : split));
        const float factor = p.layoutReferenceW / next;
        p.leftRatio *= factor; p.rightRatio *= factor; p.inspectorRatio *= factor;
        p.layoutReferenceW = next;
    }
    st.panels.inspectorDocked = docked;
    setInspectorVisible(app, st, docked);
    saveGuiState(app, st);
}

void returnToNodeTree(Application& app, WorkspaceState& st) {
    if (st.panels.inspectorDocked) st.panels.inspectorUi.commitAll(*st.editDocument);
    else setInspectorVisible(app, st, false);
    setNodePanelVisible(app, st, true);
    st.panels.inspectorOpenRequested = false;
    st.panels.focusInspectorPending = false;
    st.panels.focusCanvasPending = false;
    // 草稿提交后释放输入控件；树在下一帧接管键盘焦点。
    ImGui::ClearActiveID();
    st.panels.focusTreePending = true;
    std::vector<int> path{0};
    if (st.selection.selectedNodeId != -1 && findPathByItemIndex(st.preview.skeleton, path, st.selection.selectedNodeId)) {
        st.panels.expandTreePath = path;
        st.panels.expandTreePending = true;
        st.panels.ensureTreeSelectionVisibleFrames = 2;
    }
}
}
