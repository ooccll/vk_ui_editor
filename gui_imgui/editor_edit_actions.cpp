#include "editor_context.h"
#include "editor_directory_refresh.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_log.h"
#include "editor_reference.h"
#include "editor_selection.h"
#include "editor_search.h"
#include "editor_index_jobs.h"
#include "editor_export.h"
#include "editor_persistence.h"
#include "editor_edit_actions.h"
#include "editor_playback.h"
#include "editor_test_driver.h"
#include "editor_ai_controller.h"

namespace editor {

static bool pasteNodeSnapshots(Application& app, WorkspaceState& st, int parent, const std::vector<inspector::NodeSnapshot>& snapshots);
static void requestPasteMore(WorkspaceState& st, int parent);
static void requestNodeMove(WorkspaceState& st, int nodeId, int target, inspector::NodeMovePlacement placement);
static bool canStepPreviewSelection(const WorkspaceState& st, int id, int step);
static int tempReferenceParent(const WorkspaceState& st, int id);

void copyNodeToCocos(Application& app, WorkspaceState& st, const std::vector<int>& path) {
    if (!st.editDocument->hasDocument()) { logLine(st, "请先加载一个 prefab"); return; }
    if (!st.panels.inspectorUi.commitAll(*st.editDocument)) {
        st.logging.status = "节点复制失败：请先修正无效属性"; logLine(st, st.logging.status); return;
    }
    std::vector<inspector::NodeSnapshot> snapshots;
    auto error = st.editDocument->copyNodes(selectedNodeIds(st, nodeItemIndexOf(st, path)), snapshots);
    if (error.empty()) error = app.session.nodeClipboard.storeBatch(snapshots);
    if (!error.empty()) { st.logging.status = "节点复制失败：" + error; logLine(st, st.logging.status); return; }
    std::string names;
    for (const auto& snapshot : snapshots) { if (!names.empty()) names += "\n"; names += snapshot.nodeName; }
    ImGui::SetClipboardText(names.c_str());
    st.logging.status = snapshots.size() == 1 ? "已复制节点，可粘贴到UI编辑器和节点树：" + names :
        "已复制 " + std::to_string(snapshots.size()) + " 个节点，可在本工具内批量粘贴";
    logLine(st, st.logging.status);
    logLine(st, "[Clipboard] copied node name: " + names);
}

void cutNodeToCocos(Application& app, WorkspaceState& st, const std::vector<int>& path) {
    if (aiDocumentBusy(app, st)) { return; }
    const int id = nodeItemIndexOf(st, path);
    const auto ids = selectedNodeIds(st, id);
    auto error = st.editDocument->canRemoveNodes(ids);
    if (error.empty() && !st.panels.inspectorUi.commitAll(*st.editDocument)) error = "请先修正无效属性";
    std::vector<inspector::NodeSnapshot> snapshots;
    if (error.empty()) error = st.editDocument->copyNodes(ids, snapshots);
    if (error.empty()) error = app.session.nodeClipboard.storeBatch(snapshots);
    if (!error.empty()) { st.logging.status = "节点剪切失败：" + error; logLine(st, st.logging.status); return; }
    std::string names;
    for (const auto& snapshot : snapshots) { if (!names.empty()) names += "\n"; names += snapshot.nodeName; }
    ImGui::SetClipboardText(names.c_str());
    deleteSelectedNode(app, st, id);
    // 删除入口保留具体失败信息，只有整批实际删除后才报告成功。
    if (std::all_of(ids.begin(), ids.end(), [&](int node) { return !st.editDocument->validObject(node); })) {
        st.logging.status = "已剪切 " + std::to_string(snapshots.size()) + " 个节点，可在本工具内粘贴";
        logLine(st, st.logging.status);
    }
}

static bool pasteNodeSnapshots(Application& app, WorkspaceState& st, int parent, const std::vector<inspector::NodeSnapshot>& snapshots) {
    if (aiDocumentBusy(app, st)) { return false; }
    if (!st.panels.inspectorUi.commitAll(*st.editDocument)) {
        st.editing.nodePasteError = "请先修正无效属性，再粘贴节点"; st.logging.status = st.editing.nodePasteError; logLine(st, st.logging.status); return false;
    }
    const auto result = st.editDocument->pasteNodes(parent, snapshots);
    if (!result.error.empty()) { st.editing.nodePasteError = result.error; st.logging.status = result.error; logLine(st, result.error); return false; }
    // Append-only insertion keeps the parent's existing tree path and scroll position stable.
    std::vector<int> path{0};
    if (findPathByItemIndex(st.preview.skeleton, path, parent)) {
        selectByPath(st, path, false);
        st.panels.expandTreePath = path; st.panels.expandTreePending = true;
    }
    broadcastDocumentChanges(app);
    st.editing.nodePasteError.clear();
    st.logging.status = "已粘贴 " + std::to_string(result.roots.size()) + " 个节点，保存后写回 prefab";
    logLine(st, st.logging.status);
    return true;
}

static void invalidateNodePaths(Application& app, WorkspaceState& st) {
    auto update = [](WorkspaceState& view) {
        view.selection.selPath.clear(); view.selection.selHit = -1; view.selection.treeHoverPath.clear(); view.selection.hoverCands.clear(); view.selection.hoverIdx = 0;
        view.editing.ctxPath.clear(); view.editing.ctxRequest.clear(); view.panels.expandTreePath.clear(); view.panels.expandTreePending = false;
        view.preview.previewInvalidated = true;
    };
    if (app.sessionReady) {
        for (const auto& view : app.session.workspaces) if (view->editDocument == st.editDocument) update(*view);
    } else update(st);
}

static void createChildNode(Application& app, WorkspaceState& st, int parentId, bool dragArea = false) {
    if (aiDocumentBusy(app, st)) { return; }
    if (!st.panels.inspectorUi.commitAll(*st.editDocument)) {
        st.logging.status = "创建节点失败：请先修正无效属性"; logLine(st, st.logging.status); return;
    }
    const auto result = dragArea ? st.editDocument->createDxDragArea(parentId) : st.editDocument->createNode(parentId);
    if (!result.error.empty()) { st.logging.status = "创建节点失败：" + result.error; logLine(st, st.logging.status); return; }
    if (dragArea) invalidateNodePaths(app, st);
    singleNodeSelection(st, result.nodeId);
    st.selection.nodeSelectionAfterRemoval = -1;
    st.selection.selPath.clear(); st.selection.selHit = -1; st.search.selDyn = -1;
    st.selection.treeHoverPath.clear(); st.selection.hoverCands.clear(); st.selection.hoverIdx = 0;
    st.playback.sfxPlaying = false;
    st.panels.revealTreeSelection = true; st.preview.previewInvalidated = true;
    ImGui::ClearActiveID();
    broadcastDocumentChanges(app);
    const auto name = st.editDocument->doc.arr[result.nodeId].value("_name", "");
    st.logging.status = "已创建子节点：" + name + "，保存后写回 prefab";
    logLine(st, st.logging.status);
}

void duplicateSelectedNode(Application& app, WorkspaceState& st, int nodeId) {
    if (aiDocumentBusy(app, st)) { return; }
    const auto ids = selectedNodeIds(st, nodeId);
    auto error = st.editDocument->canDuplicateNodes(ids);
    if (error.empty() && !st.panels.inspectorUi.commitAll(*st.editDocument)) error = "请先修正无效属性，再创建副本";
    if (!error.empty()) { st.logging.status = "创建副本失败：" + error; logLine(st, st.logging.status); return; }
    const std::string name = st.editDocument->doc.arr[nodeId].value("_name", "");
    const auto result = st.editDocument->duplicateNodes(ids);
    if (!result.error.empty()) { st.logging.status = "创建副本失败：" + result.error; logLine(st, st.logging.status); return; }
    // Sibling insertion changes paths; each shared view keeps its selected object ID.
    invalidateNodePaths(app, st);
    broadcastDocumentChanges(app);
    st.logging.status = "已创建节点副本：" + name + "，保存后写回 prefab";
    logLine(st, st.logging.status);
}

void deleteSelectedNode(Application& app, WorkspaceState& st, int nodeId) {
    if (aiDocumentBusy(app, st)) { return; }
    const auto ids = selectedNodeIds(st, nodeId);
    auto error = st.editDocument->canRemoveNodes(ids);
    if (error.empty() && !st.panels.inspectorUi.commitAll(*st.editDocument)) error = "请先修正无效属性，再删除节点";
    if (!error.empty()) { st.logging.status = error; logLine(st, error); return; }
    const std::string name = st.editDocument->doc.arr[nodeId].value("_name", "");
    // 为每个分页记录各自主选节点的候选位置，删除后跳过本批次中消失的兄弟。
    std::map<WorkspaceState*, std::vector<int>> fallbacks;
    auto remember = [&](WorkspaceState& view) {
        auto& candidates = fallbacks[&view];
        for (int current = view.selection.selectedNodeId; st.editDocument->validObject(current);
             current = parentNodeId(st.editDocument->doc.arr, current)) {
            const int parent = parentNodeId(st.editDocument->doc.arr, current);
            const auto siblings = childIds(st.editDocument->doc.arr, parent);
            const auto at = std::find(siblings.begin(), siblings.end(), current);
            if (at != siblings.end()) {
                for (auto it = at + 1; it != siblings.end(); ++it) candidates.push_back(*it);
                for (auto it = at; it != siblings.begin();) candidates.push_back(*--it);
            }
            if (parent >= 0) candidates.push_back(parent);
        }
    };
    if (app.sessionReady) {
        for (const auto& view : app.session.workspaces) if (view->editDocument == st.editDocument) remember(*view);
    } else remember(st);
    const auto result = st.editDocument->removeNodes(ids);
    if (!result.error.empty()) { st.logging.status = result.error; logLine(st, result.error); return; }
    auto updateView = [&](WorkspaceState& view) {
        const bool selectedRemoved = result.nodes.count(view.selection.selectedNodeId) != 0;
        for (int id : result.nodes) view.selection.selectedNodes.erase(id);
        int selected = selectedRemoved ? -1 : view.selection.selectedNodeId;
        if (selected < 0 && !view.selection.selectedNodes.empty()) selected = view.selection.selectedNodes.begin()->first;
        if (selected < 0) for (int candidate : fallbacks[&view])
            if (view.editDocument->validObject(candidate)) { selected = candidate; break; }
        if (view.editDocument->validObject(selected) && isNode(view.editDocument->doc.arr[selected])) {
            view.selection.selectedNodeId = view.selection.nodeSelectionAfterRemoval = selected;
            view.selection.selHit = -1; view.selection.selPath.clear();
        }
        if (selectedRemoved) {
            if (!view.panels.inspectorDocked) view.panels.showInspector = false;
            view.playback.sfxPlaying = false;
        }
        repairNodeSelection(view);
        for (int id : result.removedObjects) {
            view.selection.hiddenNodes.erase(id); view.selection.forcedVisibleNodes.erase(id); view.playback.sfxNodeTimes.erase(id);
        }
        view.selection.treeHoverPath.clear(); view.selection.hoverCands.clear(); view.selection.hoverIdx = 0;
        view.preview.previewInvalidated = true;
    };
    if (app.sessionReady) {
        for (const auto& view : app.session.workspaces) if (view->editDocument == st.editDocument) updateView(*view);
    } else updateView(st);
    broadcastDocumentChanges(app);
    st.logging.status = "已删除节点及子树：" + name + "（" + std::to_string(result.nodes.size()) + " 个节点），保存后写回 prefab";
    logLine(st, st.logging.status);
}

void pasteLatestNode(Application& app, WorkspaceState& st, int parent) {
    auto& clipboard = app.session.nodeClipboard;
    const auto error = clipboard.refresh();
    if (!error.empty()) { st.logging.status = error; logLine(st, error); return; }
    if (clipboard.latestBatch().empty()) { st.logging.status = "没有已复制的节点"; logLine(st, st.logging.status); return; }
    pasteNodeSnapshots(app, st, parent, clipboard.latestBatch());
}

static void requestPasteMore(WorkspaceState& st, int parent) {
    st.editing.nodePasteParent = parent; st.editing.nodePasteParentToken = st.editDocument->objectToken(parent);
    st.editing.nodePasteDocument = st.editDocument; st.editing.nodePasteSelection.clear();
    st.editing.nodePasteError.clear(); st.editing.nodePasteRequest = true; st.editing.nodePasteRefreshAt = 0;
}

void drawNodePastePopup(Application& app, WorkspaceState& st) {
    if (st.editing.nodePasteRequest) { st.editing.nodePasteRequest = false; ImGui::OpenPopup("粘贴更多节点"); }
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(860.0f * app.theme.scale, viewport->WorkSize.x * 0.9f),
        std::min(480.0f * app.theme.scale, viewport->WorkSize.y * 0.85f)), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(540.0f * app.theme.scale, viewport->WorkSize.x * 0.9f),
        std::min(320.0f * app.theme.scale, viewport->WorkSize.y * 0.85f)), viewport->WorkSize);
    bool open = true;
    ui::centerNextModal("粘贴更多节点");
    if (!ImGui::BeginPopupModal("粘贴更多节点", &open, ImGuiWindowFlags_NoSavedSettings)) return;
    ui::updateModalCenterState("粘贴更多节点");
    auto& clipboard = app.session.nodeClipboard;
    auto refresh = [&]() {
        st.editing.nodeClipboardError = clipboard.refresh(); st.editing.nodePasteRefreshAt = GetTickCount64() + 500;
        if (st.editing.nodeClipboardError.empty()) {
            std::set<std::string> live;
            for (const auto& entry : clipboard.entries()) live.insert(entry.entryId);
            for (auto it = st.editing.nodePasteSelection.begin(); it != st.editing.nodePasteSelection.end();)
                if (!live.count(*it)) it = st.editing.nodePasteSelection.erase(it); else ++it;
        }
    };
    if (GetTickCount64() >= st.editing.nodePasteRefreshAt) refresh();
    const bool targetValid = st.editDocument == st.editing.nodePasteDocument.lock() && st.editDocument->validObject(st.editing.nodePasteParent)
        && st.editDocument->objectToken(st.editing.nodePasteParent) == st.editing.nodePasteParentToken;
    ImGui::TextUnformatted("已复制节点");
    ImGui::SameLine();
    ImGui::BeginDisabled(!st.editing.nodeClipboardError.empty() || clipboard.entries().empty());
    if (ImGui::Button("清空", ImVec2(ui::dialogButtonTextWidth("清空") + ImGui::GetStyle().FramePadding.x * 2, 0))) {
        st.editing.nodeClipboardError = clipboard.clear(); st.editing.nodePasteSelection.clear();
    }
    recordUiControl(st, "node-clipboard-clear");
    ImGui::EndDisabled();
    const std::string message = !targetValid ? "粘贴目标已失效，请关闭弹窗重新选择节点" :
        !st.editing.nodeClipboardError.empty() ? st.editing.nodeClipboardError : !st.editing.nodePasteError.empty() ? st.editing.nodePasteError :
        "目标：" + nodePath(st.editDocument->doc.arr, st.editing.nodePasteParent);
    const float footer = ImGui::CalcTextSize(message.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y +
        ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2;
    if (ImGui::BeginTable("##node-copy-history", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
        ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable, ImVec2(0, std::max(60.0f * app.theme.scale, ImGui::GetContentRegionAvail().y - footer)))) {
        ImGui::TableSetupColumn("节点名称", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("来源预制", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("节点路径", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("复制时间", ImGuiTableColumnFlags_WidthFixed, 166.0f * app.theme.scale);
        ImGui::TableSetupScrollFreeze(0, 1); ImGui::TableHeadersRow();
        if (st.editing.nodeClipboardError.empty()) for (const auto& entry : clipboard.entries()) {
            ImGui::PushID(entry.entryId.c_str());
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            bool checked = st.editing.nodePasteSelection.count(entry.entryId) != 0;
            if (ui::checkbox(entry.nodeName.empty() ? "(未命名)" : entry.nodeName.c_str(), &checked, app.theme.scale)) {
                if (checked) st.editing.nodePasteSelection.insert(entry.entryId); else st.editing.nodePasteSelection.erase(entry.entryId);
            }
            recordUiControl(st, "node-paste-choice:" + entry.entryId);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", entry.nodeName.c_str());
            ImGui::TableSetColumnIndex(1);
            const bool untitledSource = entry.sourcePath.rfind("untitled:", 0) == 0;
            ImGui::TextUnformatted(untitledSource ? "未命名预制" : u8path(entry.sourcePath).stem().u8string().c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", untitledSource ? "未命名预制" : entry.sourcePath.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(entry.sourceNodePath.c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", entry.sourceNodePath.c_str());
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(entry.copiedAt.c_str());
            ImGui::PopID();
        }
        if (st.editing.nodeClipboardError.empty() && clipboard.entries().empty()) {
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("没有已复制的节点");
        }
        ImGui::EndTable();
    }
    ImGui::TextWrapped("%s", message.c_str());
    const ui::DialogButton buttons[] = {
        {"粘贴所选", "node-paste-confirm", ui::kPrimaryButton, targetValid && st.editing.nodeClipboardError.empty() && !st.editing.nodePasteSelection.empty()},
        {"取消", "node-paste-cancel"}};
    const int clicked = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons, {0, ui::DialogEnterPolicy::RespectInput, 1});
    if (clicked == 0) {
        const auto selection = st.editing.nodePasteSelection;
        refresh();
        if (st.editing.nodeClipboardError.empty()) {
            std::vector<inspector::NodeSnapshot> selected;
            for (const auto& entry : clipboard.entries()) if (selection.count(entry.entryId)) selected.push_back(entry);
            if (selected.size() != selection.size()) st.editing.nodePasteError = "所选历史已被其他窗口清除，请重新选择";
            else if (pasteNodeSnapshots(app, st, st.editing.nodePasteParent, selected)) ImGui::CloseCurrentPopup();
        }
    } else if (clicked == 1 || !open) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

static void requestNodeMove(WorkspaceState& st, int nodeId, int target, inspector::NodeMovePlacement placement) {
    st.editing.nodeMoveRequest = {{st.workspaceId, st.editDocument.get(), st.editDocument->objectToken(nodeId), nodeId},
        target, st.editDocument->objectToken(target), placement};
    for (int id : selectedNodeIds(st, nodeId)) st.editing.nodeMoveRequest.nodes[id] = st.editDocument->objectToken(id);
}

void requestNodeStep(WorkspaceState& st, int nodeId, int step) {
    if (isTempReference(st, nodeId)) { stepTempReference(st, nodeId, step); return; }
    if (st.selection.selectedNodes.size() <= 1) {
        st.reference.references.reconcile(*st.editDocument);
        const auto siblings = st.reference.references.children(*st.editDocument, parentNodeId(st.editDocument->doc.arr, nodeId));
        auto at = std::find(siblings.begin(), siblings.end(), nodeId);
        if (at != siblings.end()) {
            const int index = int(at - siblings.begin()) + step;
            if (index >= 0 && index < int(siblings.size()) && isTempReference(st, siblings[index])) {
                st.reference.references.move(*st.editDocument, siblings[index], nodeId, step < 0 ?
                    inspector::NodeMovePlacement::After : inspector::NodeMovePlacement::Before);
                st.preview.previewInvalidated = true; return;
            }
        }
    }
    if (!st.editDocument->canStepNodes(selectedNodeIds(st, nodeId), step)) return;
    requestNodeMove(st, nodeId, nodeId, inspector::NodeMovePlacement::AsChild);
    st.editing.nodeMoveRequest.step = step;
}

static bool canStepPreviewSelection(const WorkspaceState& st, int id, int step) {
    if (isTempReference(st, id)) return canStepTempReference(st, id, step);
    if (st.selection.selectedNodes.size() <= 1 && id != rootId(st.editDocument->doc.arr)) {
        const auto siblings = st.reference.references.children(*st.editDocument, parentNodeId(st.editDocument->doc.arr, id));
        const auto at = std::find(siblings.begin(), siblings.end(), id);
        if (at != siblings.end()) return step < 0 ? at != siblings.begin() : at + 1 != siblings.end();
    }
    return st.editDocument->canStepNodes(selectedNodeIds(st, id), step);
}

bool validNodeDrag(const WorkspaceState& st, const NodeDragPayload& source) {
    if (source.workspace != st.workspaceId || source.document != st.editDocument.get() || !source.token) return false;
    if (isTempReference(st, source.node)) {
        if (nodeSelectionToken(st, source.node) != source.token) return false;
    } else if (!st.editDocument->validObject(source.node) ||
               st.editDocument->objectToken(source.node) != source.token ||
               !isNode(st.editDocument->doc.arr[source.node])) return false;
    if (source.batch) {
        if (source.batch != st.selection.nodeDragBatch || st.selection.draggedNodes.empty()) return false;
        for (const auto& node : st.selection.draggedNodes)
            if (!node.second || nodeSelectionToken(st, node.first) != node.second) return false;
    }
    return true;
}

static int tempReferenceParent(const WorkspaceState& st, int id) {
    if (const auto* temp = tempReference(st, id)) return temp->parentId;
    return parentNodeId(st.editDocument->doc.arr, id);
}

void moveTempReference(WorkspaceState& st, int sourceId, int targetId, inspector::NodeMovePlacement placement) {
    if (st.reference.references.move(*st.editDocument, sourceId, targetId, placement)) {
        st.preview.previewInvalidated = true; st.panels.revealTreeSelection = true;
        if (placement == inspector::NodeMovePlacement::AsChild)
            st.panels.treeNodeOpen[nodeSelectionToken(st, targetId)] = true;
    }
}

ReferenceDrop resolveReferenceDrop(const WorkspaceState& st, const std::vector<int>& ids, int target,
                                  inspector::NodeMovePlacement placement) {
    ReferenceDrop out;
    if (placement == inspector::NodeMovePlacement::AsChild) {
        out.error = "普通节点不能作为临时参考图的子节点"; return out;
    }
    out.parent = st.reference.references.parent(*st.editDocument, target);
    if (isTempReference(st, out.parent)) { out.error = "普通节点不能挂到临时参考图下"; return out; }
    out.order = st.reference.references.children(*st.editDocument, out.parent);
    for (int id : ids) out.order.erase(std::remove(out.order.begin(), out.order.end(), id), out.order.end());
    auto at = std::find(out.order.begin(), out.order.end(), target);
    if (at == out.order.end()) { out.error = "目标已失效"; return out; }
    if (placement == inspector::NodeMovePlacement::After) ++at;
    const int index = int(at-out.order.begin());
    out.order.insert(at, ids.begin(), ids.end());
    out.target = out.parent;
    for (size_t i=index+ids.size();i<out.order.size();++i) if (!isTempReference(st, out.order[i])) {
        out.target = out.order[i]; out.placement = inspector::NodeMovePlacement::Before; break;
    }
    out.error = st.editDocument->canMoveNodes(ids, out.target, out.placement);
    return out;
}

void performNodeMove(Application& app, WorkspaceState& st) {
    if (aiDocumentBusy(app, st)) { st.editing.nodeMoveRequest = {}; return; }
    const auto request = st.editing.nodeMoveRequest; st.editing.nodeMoveRequest = {};
    if (!validNodeDrag(st, request.source) || !request.targetToken ||
        nodeSelectionToken(st, request.target) != request.targetToken) return;
    std::vector<int> ids;
    for (const auto& node : request.nodes) {
        if (!node.second || st.editDocument->objectToken(node.first) != node.second) return;
        ids.push_back(node.first);
    }
    if (!st.panels.inspectorUi.commitAll(*st.editDocument)) {
        st.logging.status = "节点移动失败：请先修正无效属性"; logLine(st, st.logging.status); return;
    }
    ReferenceDrop drop;
    const bool toReference = isTempReference(st, request.target);
    if (toReference) {
        drop = resolveReferenceDrop(st, ids, request.target, request.placement);
        if (!drop.error.empty()) { st.logging.status = drop.error; return; }
    }
    const auto result = request.step ? st.editDocument->stepNodes(ids, request.step) :
        st.editDocument->moveNodes(ids, toReference ? drop.target : request.target,
                                   toReference ? drop.placement : request.placement);
    if (!result.error.empty()) { st.logging.status = "节点移动失败：" + result.error; logLine(st, st.logging.status); return; }
    if (toReference) {
        st.reference.references.reconcile(*st.editDocument);
        auto& order = st.reference.references.orders[drop.parent]; order.clear();
        for (int id : drop.order) order.push_back({id, nodeSelectionToken(st, id)});
    }
    if (!result.changed && !toReference) return;
    invalidateNodePaths(app, st);
    repairNodeSelection(st); st.panels.revealTreeSelection = true;
    if (!request.step && request.placement == inspector::NodeMovePlacement::AsChild)
        st.panels.treeNodeOpen[request.targetToken] = true;
    ImGui::ClearActiveID();
    broadcastDocumentChanges(app);
    st.logging.status = "已移动节点：" + st.editDocument->doc.arr[request.source.node].value("_name", "") + "，保存后写回 prefab";
    logLine(st, st.logging.status);
}

// ---- 节点树和画布共用的右键菜单 ----
void nodeContextMenu(Application& app, WorkspaceState& st) {
    if (!st.editing.ctxRequest.empty()) {
        st.editing.ctxPath = st.editing.ctxRequest;
        st.editing.ctxRequest.clear();
        st.editing.nodeClipboardError = app.session.nodeClipboard.refresh();
        ImGui::OpenPopup("##node_ctx");
    }
    if (!ImGui::BeginPopup("##node_ctx")) return;
    const std::string name = nodeNameOf(st, st.editing.ctxPath);
    const int itemIndex = nodeItemIndexOf(st, st.editing.ctxPath);
    ImGui::TextColored(ImColor(palette::kTextFaint), "%s  (idx=%d)",
                       name.empty() ? "(unnamed)" : name.c_str(), itemIndex);
    if (st.selection.selectedNodes.size() > 1) ImGui::Text("已选 %d 个节点", int(st.selection.selectedNodes.size()));
    ImGui::Separator();
    const bool temp = isTempReference(st, itemIndex);
    const bool valid = temp || (st.editDocument->validObject(itemIndex) && isNode(st.editDocument->doc.arr[itemIndex]));
    if (!temp) {
        if (ImGui::MenuItem("创建节点", nullptr, false, valid)) createChildNode(app, st, itemIndex);
        recordUiControl(st, "node-create");
        if (st.editDocument->isDxProject()) {
            if (ImGui::MenuItem("创建拖动区域（DragArea）", nullptr, false, valid)) createChildNode(app, st, itemIndex, true);
            recordUiControl(st, "node-create-drag-area");
        }
        if (ImGui::MenuItem("另存节点为prefab", nullptr, false, valid)) saveNodeAsPrefab(app, st, st.editing.ctxPath);
        recordUiControl(st, "node-save-prefab");
    }
    if (ImGui::MenuItem("创建参考图节点", nullptr, false, valid)) createTempReference(app, st, itemIndex);
    recordUiControl(st, "node-create-reference");
    if (temp && ImGui::IsItemHovered()) ImGui::SetTooltip("此节点是临时节点，用来显示参考图，不会保存到prefab中");
    if (temp) {
        if (ImGui::MenuItem("上移", "Ctrl+↑", false, canStepTempReference(st, itemIndex, -1))) stepTempReference(st, itemIndex, -1);
        recordUiControl(st, "node-reference-move-up");
        if (ImGui::MenuItem("下移", "Ctrl+↓", false, canStepTempReference(st, itemIndex, 1))) stepTempReference(st, itemIndex, 1);
        recordUiControl(st, "node-reference-move-down");
        if (ImGui::MenuItem("删除临时参考图")) removeTempReference(st, itemIndex);
        recordUiControl(st, "node-delete-reference");
        ImGui::Separator();
        ImGui::EndPopup();
        return;
    }
    ImGui::Separator();
    recordUiControl(st, "node-create-separator");
    const auto ids = selectedNodeIds(st, itemIndex);
    const auto deletionError = st.editDocument->canRemoveNodes(ids);
    if (ImGui::MenuItem("复制", "Ctrl+C", false, valid)) copyNodeToCocos(app, st, st.editing.ctxPath);
    recordUiControl(st, "node-copy");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ids.size() > 1 ? "批量复制节点，可在本工具各窗口间粘贴" : "复制节点，可粘贴到UI编辑器和本工具，同时复制名称");
    if (ImGui::MenuItem("剪切", "Ctrl+X", false, valid && deletionError.empty())) cutNodeToCocos(app, st, st.editing.ctxPath);
    recordUiControl(st, "node-cut");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !deletionError.empty())
        ImGui::SetTooltip("%s", deletionError.c_str());
    const auto duplicationError = st.editDocument->canDuplicateNodes(ids);
    if (ImGui::MenuItem("创建副本", "Ctrl+D", false, duplicationError.empty())) duplicateSelectedNode(app, st, itemIndex);
    recordUiControl(st, "node-duplicate");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", duplicationError.empty() ? "在当前节点后创建同层级副本，保留原选中项" : duplicationError.c_str());
    if (ImGui::MenuItem("粘贴", "Ctrl+V", false, valid && st.editing.nodeClipboardError.empty() && !app.session.nodeClipboard.latestBatch().empty()))
        pasteLatestNode(app, st, itemIndex);
    recordUiControl(st, "node-paste");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !st.editing.nodeClipboardError.empty())
        ImGui::SetTooltip("%s", st.editing.nodeClipboardError.c_str());
    if (ImGui::MenuItem("粘贴更多", nullptr, false, valid)) requestPasteMore(st, itemIndex);
    recordUiControl(st, "node-paste-more");
    if (ImGui::MenuItem("删除", "Del", false, deletionError.empty())) deleteSelectedNode(app, st, itemIndex);
    recordUiControl(st, "node-delete");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !deletionError.empty())
        ImGui::SetTooltip("%s", deletionError.c_str());
    const bool previous = canStepPreviewSelection(st, itemIndex, -1), next = canStepPreviewSelection(st, itemIndex, 1);
    if (ImGui::MenuItem("上移", "Ctrl+↑", false, previous)) requestNodeStep(st, itemIndex, -1);
    recordUiControl(st, "node-move-up");
    if (ImGui::MenuItem("下移", "Ctrl+↓", false, next)) requestNodeStep(st, itemIndex, 1);
    recordUiControl(st, "node-move-down");
    ImGui::Separator();
    if (ImGui::MenuItem("导出png")) exportNodePng(st, st.editing.ctxPath, "raw");
    if (ImGui::MenuItem("导出png（9宫图拉伸后）"))
        exportNodePng(st, st.editing.ctxPath, "stretched_9slice");
    ImGui::Separator();
    std::error_code dirEc;
    const bool nodePngDirExists =
        std::filesystem::is_directory(u8path(nodePngOutputDir()), dirEc);
    if (ImGui::MenuItem("打开切图所在目录", nullptr, false, nodePngDirExists))
        openDirNative(nodePngOutputDir());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (nodePngDirExists) ImGui::SetTooltip("%s", nodePngOutputDir().c_str());
        else ImGui::SetTooltip("还没有导出过节点切图，目录尚未生成");
    }
    ImGui::EndPopup();
}

bool performHistoryAction(Application& app, WorkspaceState& st, bool redo) {
    if (aiDocumentBusy(app, st)) return false;
    finishMoveDrag(st);
    if (!st.editDocument->hasDocument()) return false;
    if (!st.panels.inspectorUi.commitAll(*st.editDocument)) {
        st.logging.status = std::string(redo ? "重做" : "撤销") + "失败：" + st.panels.inspectorUi.error;
        logLine(st, st.logging.status); return false;
    }
    auto& document = *st.editDocument;
    std::vector<std::pair<WorkspaceState*, std::vector<std::pair<int, uint64_t>>>> selections;
    auto remember = [&](WorkspaceState& view) {
        std::vector<std::pair<int, uint64_t>> chain;
        for (int id = view.selection.selectedNodeId, count = 0; document.validObject(id) && count++ < int(document.doc.arr.size());
             id = parentNodeId(document.doc.arr, id)) chain.push_back({id, document.objectToken(id)});
        selections.push_back({&view, std::move(chain)});
    };
    if (app.sessionReady) {
        for (const auto& view : app.session.workspaces) if (view->editDocument == st.editDocument) remember(*view);
    } else remember(st);
    if (!(redo ? document.redo() : document.undo())) return false;
    st.panels.inspectorUi.reset();
    ImGui::ClearActiveID();
    // 撤销已恢复文档，丢弃输入框延后一帧的失焦回写，避免旧文本覆盖恢复值。
    GImGui->InputTextDeactivatedState.ID = 0;
    for (const auto& selection : selections) {
        auto& view = *selection.first;
        int selected = -1;
        for (const auto& candidate : selection.second) {
            if (document.validObject(candidate.first) && isNode(document.doc.arr[candidate.first]) &&
                document.objectToken(candidate.first) == candidate.second) { selected = candidate.first; break; }
        }
        if (selected < 0 && !selection.second.empty()) selected = rootId(document.doc.arr);
        if (selected != view.selection.selectedNodeId) {
            if (!view.panels.inspectorDocked) view.panels.showInspector = false;
            view.playback.sfxPlaying = false;
        }
        view.selection.selectedNodeId = selected;
        repairNodeSelection(view);
        view.selection.nodeSelectionAfterRemoval = view.selection.selectedNodeId;
        view.selection.selHit = -1; view.selection.selPath.clear(); view.selection.treeHoverPath.clear(); view.selection.hoverCands.clear(); view.selection.hoverIdx = 0;
        for (int id : document.removedObjects) {
            view.selection.hiddenNodes.erase(id); view.selection.forcedVisibleNodes.erase(id); view.playback.sfxNodeTimes.erase(id);
        }
        view.preview.previewInvalidated = true;
    }
    broadcastDocumentChanges(app);
    st.logging.status = redo ? "已重做" : "已撤销";
    logLine(st, st.logging.status);
    return true;
}

void reportSaveFailure(WorkspaceState& st, const std::string& message) {
    st.editing.saveError = message;
    st.editing.saveErrorPopup = true;
    st.logging.status = message;
    logLine(st, message);
}

void drawSaveErrorPopup(Application& app, WorkspaceState& st) {
    if (st.editing.saveErrorPopup && !ImGui::IsPopupOpen("保存失败")) ImGui::OpenPopup("保存失败");
    ImGui::SetNextWindowSize(ImVec2(500.0f * app.theme.scale, 0.0f), ImGuiCond_Appearing);
    ui::centerNextModal("保存失败");
    if (!ImGui::BeginPopupModal("保存失败", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ui::updateModalCenterState("保存失败");
    const bool titleClose = st.hdProject && ui::modalCloseButton();
    if (st.hdProject) recordUiControl(st, "save-error-title-close");
    ImGui::TextWrapped("%s", st.editing.saveError.c_str());
    ImGui::Separator();
    const ui::DialogButton buttons[] = {{"确定", "save-error-ok", ui::kPrimaryButton}};
    const int clicked = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons, {0, ui::DialogEnterPolicy::RespectInput, 0});
    if (titleClose || clicked == 0) {
        st.editing.saveError.clear();
        st.editing.saveErrorPopup = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

bool saveEditedPrefab(Application& app, WorkspaceState& st, const PrefabSaveChoice* destination) {
    if (workspaceLoading(st)) {
        reportSaveFailure(st, "保存失败：分页仍在加载，请稍候");
        return false;
    }
    if (aiDocumentBusy(app, st)) {
        reportSaveFailure(st, "保存失败：AI 正在编辑，请先停止任务再保存");
        return false;
    }
    finishMoveDrag(st);
    if (!st.editDocument->hasDocument()) {
        reportSaveFailure(st, "保存失败：当前没有可保存的 prefab");
        return false;
    }
    if (!st.panels.inspectorUi.commitAll(*st.editDocument)) {
        reportSaveFailure(st, "保存失败：" + st.panels.inspectorUi.error); return false;
    }
    const bool firstSave = st.editDocument->isUntitled();
    std::string error;
    if (firstSave) {
        const auto choice = destination ? *destination : pickPrefabSaveDialog(app, app.platform.window, st);
        error = choice.error;
        if (error.empty() && choice.path.empty()) return false;
        if (error.empty()) {
            auto path = u8path(choice.path);
            if (path.extension().empty()) path += L".prefab";
            auto extension = path.extension().u8string();
            for (auto& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (extension != ".prefab") error = "请选择 .prefab 文件";
            const auto key = workspacePathKey(path.u8string());
            if (app.sessionReady) for (const auto& view : app.session.workspaces) {
                const auto existing = view->currentAbs.empty() ? view->pendingRestore : view->currentAbs;
                if (!existing.empty() && workspacePathKey(existing) == key) {
                    error = "目标 prefab 已在工具中打开，请选择其他文件名"; break;
                }
            }
            if (error.empty()) error = st.editDocument->saveAs(path, choice.overwrite);
        }
    } else error = st.editDocument->save();
    if (!error.empty()) {
        st.panels.inspectorUi.error = error;
        reportSaveFailure(st, "保存失败：" + error);
        return false;
    }
    st.editing.saveError.clear();
    st.editing.saveErrorPopup = false;
    st.panels.inspectorUi.error.clear();
    if (firstSave) {
        st.currentAbs = st.editDocument->doc.path.u8string();
        resolveWorkspaceOpenRoot(st, st.currentAbs);
        if (app.sessionReady) app.session.prefabGuides[workspacePathKey(st.currentAbs)] = st.canvas.guides;
        st.currentName = st.editDocument->doc.path.stem().u8string();
        std::error_code ec;
        const auto relative = fs::relative(st.editDocument->doc.path, u8path(st.prefabRoot), ec);
        st.currentRel = ec ? std::string() : relative.u8string();
        if (app.sessionReady) app.session.documents[workspacePathKey(st.currentAbs)] = st.editDocument;
        st.panels.inspectorUi.invalidateAssets(); st.preview.previewInvalidated = true;
        recordRecentlyModified(app, *st.editDocument);
        saveGuiState(app, st);
    }
    requestPrefabDirectoryRefresh(app, st.currentAbs);
    st.logging.status = "已保存 prefab：" + st.currentAbs;
    logLine(st, st.logging.status);
    return true;
}

void processDocumentAction(Application& app, WorkspaceState& st, bool& running) {
    if (aiDocumentBusy(app, st) && (st.editing.pendingAction || app.platform.closeRequested) &&
        (st.editing.pendingClose || !hasOtherDocumentViews(app, st))) cancelAiTask(app);
    if (aiDocumentBusy(app, st) && st.editing.pendingAction && (st.editing.pendingClose || !hasOtherDocumentViews(app, st))) return;
    if (st.canvas.moveDrag && (st.editing.pendingAction || app.platform.closeRequested || ImGui::GetIO().AppFocusLost ||
        st.canvas.moveDrag->document != st.editDocument || st.canvas.moveDrag->plan.nodeId != st.selection.selectedNodeId)) finishMoveDrag(st);
    if (app.platform.closeRequested) {
        st.editing.pendingAction = true; st.editing.pendingClose = true; st.editing.actionApproved = false;
        app.platform.closeRequested = false;
    }
    if (st.editing.pendingAction && !st.editing.unsavedPopup) {
        const bool valid = st.panels.inspectorUi.commitAll(*st.editDocument);
        const bool detach = !st.editing.pendingClose && hasOtherDocumentViews(app, st);
        if (!st.editing.actionApproved && (!valid || (!detach && st.editDocument->dirty()) || st.panels.inspectorUi.hasDrafts())) st.editing.unsavedPopup = true;
        else {
            const bool close = st.editing.pendingClose;
            const auto path = st.editing.pendingOpenPath;
            st.editing.pendingAction = st.editing.actionApproved = false;
            if (st.pendingTabClose && app.sessionReady) {
                st.pendingTabClose = false; app.session.approvedCloseId = st.workspaceId;
            }
            else if (close) {
                if (!app.sessionReady || !app.session.exitRequested) running = false;
                st.editing.pendingClose = false;
            }
            else if (!path.empty()) {
                for (int i = 0; i < int(st.search.results.size()); ++i) if (st.search.results[i].path == path) {
                    const bool defer = st.editing.deferOpen; st.editing.deferOpen = false;
                    selectResult(app, st, i); st.editing.deferOpen = defer;
                    return;
                }
                if (st.hdProject) app.workspaceLoader.requestPreview(app, st, path);
                else {
                    st.preview.openSummaryPending = true;
                    renderPrefab(app, st, path);
                }
            }
        }
    }
    // Loading views still process close/unsaved transactions above. Their shared
    // document may already have a revision, but no preview has been published.
    if (workspaceLoading(st) || !st.loading.previewPath.empty()) return;
    // 选中节点变化 → SFX 预览的「选中特效节点」判定变化，需重渲染以显示/隐藏该特效
    if (running && st.editDocument->hasDocument() && st.selection.selectedNodeId != st.playback.sfxLastSelected) {
        st.playback.sfxLastSelected = st.selection.selectedNodeId;
        const auto node = selectedPreviewNode(st);
        if (!st.hdProject || st.playback.sfxSelectedId >= 0 || (node && node->getEnabledComponent("cc.SFX")))
            st.preview.previewInvalidated = true;
    }
    if (running && st.editDocument->hasDocument() && st.selection.selectedNodeId != st.playback.animationNode) {
        // A DX tree selection with a static canvas only needs the new clip list.
        if (!st.hdProject || st.playback.animationEnabled) st.preview.previewInvalidated = true;
        st.playback.animationPlaying = false;
        st.playback.animationRef.clear();
        st.playback.animationEnabled = false;
        if (st.hdProject && st.preview.visualProbeIndex)
            prepareStaticAnimationMetadata(st, st.currentAbs, st.selection.selectedNodeId);
    }
    // 属性编辑触发的重绘允许走增量（脏矩形局部重绘）；其余入口（打开文件、切选项、
    // 可见性切换等）仍走全量，避免选项/可见集变化时误用增量基准。
    if (running && st.editDocument->hasDocument()) {
        if (st.hdProject && !st.currentAbs.empty() && st.preview.previewInvalidated && !st.preview.visualProbeIndex) {
            if (st.loading.status != "failed" || st.loading.resourceGeneration != pr::AssetIndex::cacheGeneration())
                app.workspaceLoader.requestPreview(app, st, st.currentAbs);
        } else refreshCurrentPreview(app, st);
    }
}

void unsavedDocumentPopup(Application& app, WorkspaceState& st) {
    if (st.editing.unsavedPopup && !ImGui::IsPopupOpen("未保存修改")) ImGui::OpenPopup("未保存修改");
    ImGui::SetNextWindowSize(ImVec2(450 * app.theme.scale, 0), ImGuiCond_Appearing);
    ui::centerNextModal("未保存修改");
    if (!ImGui::BeginPopupModal("未保存修改", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ui::updateModalCenterState("未保存修改");
    const bool titleClose = st.hdProject && ui::modalCloseButton();
    if (st.hdProject) recordUiControl(st, "confirm-title-close");
    ImGui::TextWrapped("%s", (st.currentAbs.empty() ? st.currentName : st.currentAbs).c_str());
    if (!st.panels.inspectorUi.error.empty()) ImGui::TextWrapped("%s", st.panels.inspectorUi.error.c_str());
    ImGui::Separator();
    const ui::DialogButton buttons[] = {
        {"保存", "confirm-save", ui::kPrimaryButton, !ccreatorExportBusy(app)},
        {"放弃", "confirm-discard"},
        {"取消", "confirm-cancel"},
    };
    const int footerClick = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons, {0, ui::DialogEnterPolicy::RespectInput, 2});
    const int clicked = titleClose ? 2 : footerClick;
    if (clicked == 0) {
        if (saveWorkspacePrefab(app, st)) {
            st.editing.unsavedPopup = false; st.editing.actionApproved = true; ImGui::CloseCurrentPopup();
        } else if (app.updateExitRequested) {
            app.updater.abandonInstall(); app.updateExitRequested = false;
            app.session.exitRequested = false;
            st.editing.pendingClose = st.pendingTabClose = false;
        }
    }
    if (clicked == 1) {
        discardWorkspaceChanges(app, st);
        st.editing.unsavedPopup = false; st.editing.actionApproved = true; ImGui::CloseCurrentPopup();
    }
    if (clicked == 2) {
        st.search.ensureResultVisibleFrames = 0;
        st.pendingTabClose = false;
        if (app.sessionReady) app.session.exitRequested = false;
        if (app.updateExitRequested) {
            app.updater.abandonInstall(); app.updateExitRequested = false;
        }
        st.editing.pendingAction = st.editing.unsavedPopup = st.editing.actionApproved = false; ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
}
