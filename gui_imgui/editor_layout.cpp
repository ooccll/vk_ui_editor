#include "editor_context.h"
#include "editor_selection.h"
#include "editor_persistence.h"
#include "editor_layout.h"
#include "editor_workspace.h"

namespace editor {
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
    st.panels.inspectorDocked = docked;
    setInspectorVisible(app, st, docked);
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
