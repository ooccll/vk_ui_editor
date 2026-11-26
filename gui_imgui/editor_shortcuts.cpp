#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_selection.h"
#include "editor_theme.h"
#include "editor_export.h"
#include "editor_persistence.h"
#include "editor_edit_actions.h"
#include "editor_list_panel.h"
#include "editor_tree_panel.h"
#include "editor_shortcuts.h"
#include "editor_canvas_gizmo.h"
#include "editor_layout.h"
#include "editor_ai_text.h"
#include "editor_platform.h"
#include "editor_file_actions.h"

namespace editor {
void handleShortcuts(Application& app, WorkspaceState& st) {
    if (st.canvas.moveDrag) return;
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) return;
    // F5 不产生文字，输入框获得焦点时也可启动游戏；长按不重复触发。
    if (!st.hdProject && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.KeySuper &&
        ImGui::IsKeyPressed(ImGuiKey_F5, false)) runGame(st);
    // 文件操作在文字输入时同样有效；保存会先提交当前属性草稿。
    if (!st.hdProject && io.KeyCtrl && !io.KeyAlt && !io.KeyShift) {
        if (ImGui::IsKeyPressed(ImGuiKey_N, false)) requestWorkspace(app, "new-prefab", st.workspaceId);
    }
    // Ctrl+Alt+S 保留为兼容别名，与 Ctrl+S 共用保存并生成入口。
    if (io.KeyCtrl && !io.KeyShift && !io.KeySuper &&
        ImGui::IsKeyPressed(ImGuiKey_S, false) && st.editDocument->hasDocument() &&
        !st.editDocument->isReadOnly() && !ccreatorExportBusy(app)) st.editing.saveRequested = true;
    // 界面整体缩放（字号 + 控件尺寸一起变）：Ctrl+`+` 放大 / Ctrl+`-` 缩小 / Ctrl+`0` 复位。
    // 需要 Ctrl，不会与打字冲突，故放在下面「输入框获得焦点就让位」之前——
    // 字太小想放大时，往往正是刚点过输入框的时候。
    // `ImGuiKey_Equal` 就是 `+`/`=` 那个物理键（Ctrl+Shift+`=` 也是它），小键盘的 `+`/`-` 一并接受。
    if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Equal, false) ||
                       ImGui::IsKeyPressed(ImGuiKey_KeypadAdd, false))) {
        nudgeUiScale(app, +1);
        reportUiScale(app, st);
    } else if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Minus, false) ||
                              ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract, false))) {
        nudgeUiScale(app, -1);
        reportUiScale(app, st);
    } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_0, false)) {
        nudgeUiScale(app, 0);
        reportUiScale(app, st);
    }
    // 显示间距开关：Alt+H。放在「输入框获得焦点就让位」之前——Alt 组合不产生文字，
    // 而日志框（只读多行输入框）获得焦点时也会 WantTextInput，若放到之后这个快捷键会时灵时不灵。
    if (io.KeyAlt && !io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_H, false)) {
        st.canvas.showSpacing = !st.canvas.showSpacing;
        saveGuiState(app, st);
    }
    // 文件导航只接受列表或搜索框的实际焦点；搜索输入时仅放行上下键。
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool textInputActive = aiHistoryTextFocused(app, st) || io.WantTextInput ||
        (g.ActiveId != 0 && g.InputTextState.ID == g.ActiveId);
    const bool searchFocused = st.search.searchInputId != 0 &&
        (g.ActiveId == st.search.searchInputId ||
         (g.ActiveId == 0 && g.NavId == st.search.searchInputId && st.search.resultListFocused));
    const bool resultFocused = st.search.resultListFocused && st.search.listFocusTarget == 1 &&
        st.panels.focusPanel == 1 && !textInputActive;
    if (!st.panels.listPanelCollapsed && !st.panels.treeFocused && (searchFocused || resultFocused)) {
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false)) moveResultSelection(app, st, -1);
        else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false)) moveResultSelection(app, st, +1);
    }
    // 输入框（**含只读输入框**）正在被编辑/选择时不抢按键。
    // 只看 io.WantTextInput 不够：ImGui 1.92 起只读输入框不置该标志（imgui_widgets.cpp 里
    // ime_data->WantTextInput 的赋值带 `!is_readonly`），于是「日志框里选中文字按 Ctrl+C」会落到
    // 下面的 copySelected 变成复制节点名（并覆盖只读框自己已复制好的选中文字）。这里按
    // InputTextState 兜底——它和 ImGui 内部的 IsItemActiveAsInputText() 同一口径，只对 InputText 为真，
    // 不影响普通控件的焦点。检视器里那些只读文本框（引用预览等）同样靠这条让位。
    if (textInputActive) return;
    if (resultFocused && !st.panels.listPanelCollapsed && !st.panels.treeFocused &&
        st.search.fileAction.kind.empty() && !ImGui::IsAnyItemActive() && !ImGui::GetDragDropPayload() &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Left) && !ImGui::IsMouseDragging(ImGuiMouseButton_Right) &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Middle) && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.KeySuper) {
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) { requestSelectedListFileAction(st, "delete"); return; }
        if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) { requestSelectedListFileAction(st, "rename"); return; }
    }
    if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.KeySuper &&
        ImGui::IsKeyPressed(ImGuiKey_W, false)) toggleMoveTool(app, st);
    if (io.KeyCtrl && !io.KeyAlt && !io.KeyShift) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) st.editing.historyRequested = -1;
        else if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) st.editing.historyRequested = 1;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_H, false)) {
        st.canvas.guides->visible = !st.canvas.guides->visible;
        saveGuiState(app, st);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) copySelected(app, st);
    if (io.KeyCtrl && !io.KeyAlt && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_X, false) &&
        (st.panels.focusPanel == 2 || st.panels.focusPanel == 3) && st.editDocument->validObject(st.selection.selectedNodeId)) {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.preview.skeleton, path, st.selection.selectedNodeId)) cutNodeToCocos(app, st, path);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false) && (st.panels.focusPanel == 2 || st.panels.focusPanel == 3))
        pasteLatestNode(app, st, st.selection.selectedNodeId);
    if (io.KeyCtrl && !io.KeyAlt && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_D, false) &&
        (st.panels.focusPanel == 2 || st.panels.focusPanel == 3)) duplicateSelectedNode(app, st, st.selection.selectedNodeId);
    if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Delete, false) &&
        (st.panels.focusPanel == 2 || st.panels.focusPanel == 3)) deleteSelectedNode(app, st, st.selection.selectedNodeId);
    if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.KeySuper &&
        !st.panels.navigationTextInputBlocked && st.panels.renameNodeId < 0 && !ImGui::IsAnyItemActive() &&
        !ImGui::GetDragDropPayload() && st.canvas.guideDragAxis == 0 &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Middle) &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
        if ((st.panels.canvasFocused || st.panels.inspectorFocused) && ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) {
            returnToNodeTree(app, st);
            return;
        }
        if (st.panels.canvasFocused && st.editDocument->validObject(st.selection.selectedNodeId) &&
            isNode(st.editDocument->doc.arr[st.selection.selectedNodeId]) &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
            st.panels.inspectorOpenRequested = true;
    }
    const bool canvasNavigationReady = st.panels.canvasFocused && !st.panels.navigationTextInputBlocked &&
        !ImGui::IsAnyItemActive() && st.canvas.guideDragAxis == 0 &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Middle) &&
        !ImGui::IsMouseDragging(ImGuiMouseButton_Right);
    if (canvasNavigationReady && st.selection.selectedNodeId != -1 && st.selection.selectedNodes.size() <= 1 &&
        !io.KeyCtrl && !io.KeyAlt && !io.KeySuper &&
        st.panels.renameNodeId < 0 && !ImGui::GetDragDropPayload()) {
        handleCanvasMoveKeys(app, st);
    } else if (((st.panels.treeFocused && !st.panels.treeKeyboardBlocked) || canvasNavigationReady) &&
        st.panels.renameNodeId < 0 && !io.KeyAlt && (!io.KeyShift || st.panels.treeFocused) && !io.KeySuper && !ImGui::GetDragDropPayload()) {
        const ImGuiID owner = st.panels.canvasFocused ? st.panels.canvasKeyOwner : st.panels.treeKeyOwner;
        int step = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, ImGuiInputFlags_None, owner)) step = -1;
        else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, ImGuiInputFlags_None, owner)) step = 1;
        if (step) {
            if (io.KeyCtrl && !io.KeyShift) requestNodeStep(st, st.selection.selectedNodeId, step);
            else stepTreeSelection(st, step, io.KeyShift, io.KeyCtrl);
        }
    }
    if (st.panels.treeFocused && !st.panels.treeKeyboardBlocked && st.panels.renameNodeId < 0) {
        if (!io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.KeySuper &&
            ImGui::IsKeyPressed(ImGuiKey_F2, false)) beginNodeRename(app, st);
        if (!io.KeyAlt && !io.KeyShift && !io.KeySuper && !ImGui::GetDragDropPayload()) {
            if (!io.KeyCtrl && st.editDocument->validObject(st.selection.selectedNodeId) &&
                isNode(st.editDocument->doc.arr[st.selection.selectedNodeId]) &&
                (ImGui::IsKeyPressed(ImGuiKey_Enter, ImGuiInputFlags_None, st.panels.treeKeyOwner) ||
                 ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, ImGuiInputFlags_None, st.panels.treeKeyOwner)))
                st.panels.inspectorOpenRequested = true;
        }
    }
}
}
