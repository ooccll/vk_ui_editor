#include "editor_context.h"
#include "editor_log.h"
#include "editor_reference.h"
#include "editor_selection.h"
#include "editor_inspector_panel.h"
#include "editor_theme.h"
#include "editor_persistence.h"
#include "editor_edit_actions.h"
#include "editor_export.h"
#include "editor_tree_panel.h"
#include "editor_test_driver.h"
#include "editor_search_panel.h"
#include "editor_layout.h"
#include "editor_ai_controller.h"

namespace editor {

static int editableTextResizeCb(ImGuiInputTextCallbackData* data);
static void clearNodeRename(WorkspaceState& st);
static void drawNodeDragDrop(Application& app, WorkspaceState& st, int idx, const std::string& name, const ImVec2& start, const ImVec2& end, ImGuiID id);
static void collectNodeSearchMatches(WorkspaceState& st, const ordered_json& entry, const std::string& query);
static void drawNode(Application& app, WorkspaceState& st, const ordered_json& entry, std::vector<int>& path, bool parentVisible,
              std::vector<int>& toggleRequest, TreeHover& treeHover);
static void drawNodeSearchResults(Application& app, WorkspaceState& st, const ordered_json& entry, std::vector<int>& path,
                           bool parentVisible, std::vector<int>& toggleRequest, TreeHover& treeHover);
static void drawNodeTreeContents(Application& app, WorkspaceState& st, TreeHover& treeHover);
static void drawNodeSearch(Application& app, WorkspaceState& st, float width);

static int editableTextResizeCb(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* buffer = static_cast<std::string*>(data->UserData);
        buffer->resize(static_cast<size_t>(data->BufSize));
        data->Buf = buffer->data();
    }
    return 0;
}

bool nodeRenameTargetValid(const WorkspaceState& st) {
    return st.panels.renameNodeId >= 0 && st.panels.renameDocument.lock() == st.editDocument &&
        st.editDocument->validObject(st.panels.renameNodeId) &&
        isNode(st.editDocument->doc.arr[st.panels.renameNodeId]) &&
        st.editDocument->objectToken(st.panels.renameNodeId) == st.panels.renameNodeToken;
}

static void clearNodeRename(WorkspaceState& st) {
    st.panels.renameDocument.reset();
    st.panels.renameNodeId = -1;
    st.panels.renameNodeToken = 0;
    st.panels.renameInputId = 0;
    st.panels.renameOriginal.clear();
    st.panels.renameBuffer.clear();
    st.panels.renameFocusPending = false;
}

void cancelNodeRename(WorkspaceState& st) {
    clearNodeRename(st);
    ImGui::ClearActiveID();
}

bool beginNodeRename(Application& app, WorkspaceState& st) {
    if (aiDocumentBusy(app, st)) { return false; }
    if (st.panels.renameNodeId >= 0 || !st.panels.treeFocused ||
        !st.editDocument->validObject(st.selection.selectedNodeId) ||
        !isNode(st.editDocument->doc.arr[st.selection.selectedNodeId])) return false;
    const int id = st.selection.selectedNodeId;
    const auto& object = st.editDocument->doc.arr[id];
    st.panels.renameDocument = st.editDocument;
    st.panels.renameNodeId = id;
    st.panels.renameNodeToken = st.editDocument->objectToken(id);
    st.panels.renameOriginal = object.contains("_name") && object["_name"].is_string()
        ? object["_name"].get<std::string>() : std::string();
    st.panels.renameBuffer = st.panels.renameOriginal;
    st.panels.renameBuffer.push_back('\0');
    st.panels.renameFocusPending = true;
    st.selection.pendingSelectionClick = -1;
    return true;
}

bool commitNodeRename(Application& app, WorkspaceState& st) {
    if (aiDocumentBusy(app, st)) { return false; }
    if (!nodeRenameTargetValid(st)) {
        cancelNodeRename(st);
        return false;
    }
    const std::string value = st.panels.renameBuffer.empty() ? std::string() : std::string(st.panels.renameBuffer.c_str());
    const std::string error = st.editDocument->set(st.panels.renameNodeId, "/_name", value);
    if (!error.empty()) {
        st.logging.status = "改名失败：" + error;
        logLine(st, st.logging.status);
        return false;
    }
    st.logging.status = value.empty() ? "节点名称已清空" : "节点已改名为：" + value;
    logLine(st, st.logging.status);
    const bool renameActive = ImGui::GetActiveID() == st.panels.renameInputId;
    clearNodeRename(st);
    // 失焦提交时，新的按钮可能已经持有 ActiveID；保留它才能在松开时完成点击。
    if (renameActive) ImGui::ClearActiveID();
    return true;
}

void cancelInvalidNodeDrag(WorkspaceState& st) {
    if ((!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseReleased(ImGuiMouseButton_Left)) ||
        ImGui::GetIO().AppFocusLost || ImGui::IsMouseDragging(ImGuiMouseButton_Left) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) st.selection.pendingSelectionClick = -1;
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        (ImGui::GetIO().AppFocusLost || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        st.panels.nodeDragCancelledUntilRelease = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) st.panels.nodeDragCancelledUntilRelease = false;
    const auto* payload = ImGui::GetDragDropPayload();
    if (!payload || !payload->IsDataType(kNodeDragType)) return;
    if (payload->DataSize != sizeof(NodeDragPayload) ||
        !validNodeDrag(st, *static_cast<const NodeDragPayload*>(payload->Data)) || st.panels.nodePanelCollapsed || (st.panels.showInspector && !st.panels.inspectorDocked) ||
        ImGui::GetIO().AppFocusLost || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (ImGui::GetActiveID() == payload->SourceId) ImGui::ClearActiveID();
        ImGui::ClearDragDrop();
        st.panels.nodeDragCancelledUntilRelease = true; st.panels.nodeDragHoverToken = 0;
    }
}

void updateNodeDragCursor(Application& app, const WorkspaceState& st) {
    const auto* payload = ImGui::GetDragDropPayload();
    const bool active = payload && payload->IsDataType(kNodeDragType) &&
        payload->DataSize == sizeof(NodeDragPayload) && ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        !ImGui::GetIO().AppFocusLost && !st.panels.nodeDragCancelledUntilRelease &&
        validNodeDrag(st, *static_cast<const NodeDragPayload*>(payload->Data));
    app.platform.nodeDragCursor.update(active, app.theme.scale);
}

static void drawNodeDragDrop(Application& app, WorkspaceState& st, int idx, const std::string& name, const ImVec2& start, const ImVec2& end, ImGuiID id) {
    if (st.hdProject) return;
    using Placement = inspector::NodeMovePlacement;
    const uint64_t token = nodeSelectionToken(st, idx);
    const bool realNode = !isTempReference(st, idx) && token &&
        st.editDocument->validObject(idx) && isNode(st.editDocument->doc.arr[idx]);
    const bool canDrag = realNode || isTempReference(st, idx);
    if (canDrag && !st.panels.nodeDragCancelledUntilRelease &&
        ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip |
            ImGuiDragDropFlags_SourceNoHoldToOpenOthers | ImGuiDragDropFlags_PayloadAutoExpire)) {
        if (!ImGui::GetDragDropPayload()) {
            st.selection.draggedNodes.clear();
            for (int node : selectedNodeIds(st, idx)) st.selection.draggedNodes[node] = nodeSelectionToken(st, node);
            ++st.selection.nodeDragBatch;
        }
        st.selection.pendingSelectionClick = -1;
        const NodeDragPayload source{st.workspaceId, st.editDocument.get(), token, idx, st.selection.nodeDragBatch};
        ImGui::SetDragDropPayload(kNodeDragType, &source, sizeof(source), ImGuiCond_Once);
        // ImGui 的默认拖拽提示不限制在视口内，右侧节点树需主动把提示放到可见区域。
        const std::string tipText = st.search.nodeDropDirectory.empty() ?
            std::string("拖到引用输入框：设置引用\n树内上沿 / 下沿：调整顺序\n树内中间：作为子节点") +
                (realNode ? "\n拖到预制目录：另存拖起的节点" : "") :
            "另存拖起的节点及子树到：\n" + st.search.nodeDropDirectory;
        const char* tip = tipText.c_str();
        const float wrap = 220 * app.theme.scale;
        const auto nameSize = ImGui::CalcTextSize(name.c_str(), nullptr, false, wrap);
        const auto tipSize = ImGui::CalcTextSize(tip, nullptr, false, wrap);
        const auto& style = ImGui::GetStyle();
        const ImVec2 size(std::max(nameSize.x, tipSize.x) + 2 * style.WindowPadding.x,
            nameSize.y + tipSize.y + style.ItemSpacing.y + 2 * style.WindowPadding.y +
                (st.selection.draggedNodes.size() > 1 ? ImGui::GetTextLineHeightWithSpacing() : 0));
        const auto* viewport = ImGui::GetWindowViewport();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const ImVec2 limit(viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y);
        ImVec2 position(mouse.x + 16 * app.theme.scale, mouse.y + 8 * app.theme.scale);
        if (position.x + size.x > limit.x) position.x = mouse.x - size.x - 16 * app.theme.scale;
        position.x = std::max(viewport->WorkPos.x, position.x);
        position.y = std::max(viewport->WorkPos.y, std::min(position.y, limit.y - size.y));
        ImGui::SetNextWindowPos(position);
        if (ImGui::BeginTooltip()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            ImGui::TextUnformatted(name.c_str());
            if (st.selection.draggedNodes.size() > 1) ImGui::Text("已选 %d 个节点", int(st.selection.draggedNodes.size()));
            ImGui::TextUnformatted(tip);
            ImGui::PopTextWrapPos(); ImGui::EndTooltip();
        }
        ImGui::EndDragDropSource();
    }
    const auto* payload = ImGui::GetDragDropPayload();
    if ((!realNode && !isTempReference(st, idx)) || !payload || !payload->IsDataType(kNodeDragType) || payload->DataSize != sizeof(NodeDragPayload) ||
        !ImGui::BeginDragDropTargetCustom(ImRect(start, end), id)) return;
    const auto source = *static_cast<const NodeDragPayload*>(payload->Data);
    const float relativeY = (ImGui::GetIO().MousePos.y - start.y) / std::max(1.0f, end.y - start.y);
    const auto placement = relativeY < 0.25f ? Placement::Before : relativeY > 0.75f ? Placement::After : Placement::AsChild;
    std::vector<int> dragged;
    for (const auto& node : st.selection.draggedNodes) dragged.push_back(node.first);
    const bool sourceIsTemp = isTempReference(st, source.node);
    const bool canMove = sourceIsTemp ? st.reference.references.canMove(*st.editDocument, source.node, idx, placement).empty() :
        isTempReference(st, idx) ? resolveReferenceDrop(st, dragged, idx, placement).error.empty() :
        st.editDocument->canMoveNodes(dragged, idx, placement).empty();
    if (validNodeDrag(st, source) && canMove) {
        const auto* accepted = ImGui::AcceptDragDropPayload(kNodeDragType,
            ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
        const auto color = ImGui::GetColorU32(ImGuiCol_DragDropTarget);
        if (placement == Placement::AsChild) {
            ImGui::GetWindowDrawList()->AddRect(start, end, color, 0, 0, 2 * app.theme.scale);
            st.panels.nodeDragHoverSeen = true;
            if (st.panels.nodeDragHoverToken != token) {
                st.panels.nodeDragHoverToken = token; st.panels.nodeDragHoverStarted = ImGui::GetTime();
            } else if (!st.panels.nodeSearchBuf[0] && ImGui::GetTime() - st.panels.nodeDragHoverStarted >= 0.5) st.panels.treeNodeOpen[token] = true;
        } else {
            const float y = placement == Placement::Before ? start.y : end.y;
            ImGui::GetWindowDrawList()->AddLine(ImVec2(start.x, y), ImVec2(end.x, y), color, 2 * app.theme.scale);
        }
        if (accepted && accepted->IsDelivery()) {
            if (sourceIsTemp) moveTempReference(st, source.node, idx, placement);
            else st.editing.nodeMoveRequest = {source, idx, token, placement, st.selection.draggedNodes};
        }
    } else ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
    ImGui::EndDragDropTarget();
}

bool nodePassesSearch(const WorkspaceState& st, const ordered_json& entry) {
    return !st.panels.nodeSearchBuf[0] || st.panels.nodeSearchVisible.count(entry.value("itemIndex", -1)) != 0;
}

static void collectNodeSearchMatches(WorkspaceState& st, const ordered_json& entry, const std::string& query) {
    if (!entry.is_object()) return;
    if (pr::asciiLower(entry.value("name", "(unnamed)")).find(query) != std::string::npos)
        st.panels.nodeSearchVisible.insert(entry.value("itemIndex", -1));
    const auto& children = pr::member(entry, "children");
    if (children.is_array()) for (const auto& child : children)
        collectNodeSearchMatches(st, child, query);
}

void refreshNodeSearch(WorkspaceState& st) {
    st.panels.nodeSearchVisible.clear();
    if (st.panels.nodeSearchBuf[0]) collectNodeSearchMatches(st, st.preview.skeleton, pr::asciiLower(st.panels.nodeSearchBuf));
}

void prepareNodeReferenceReveal(Application& app, WorkspaceState& st) {
    auto& p = st.panels;
    auto& reveal = p.referenceReveal;
    if (reveal.node < 0) return;
    if (reveal.document.lock() != st.editDocument || !st.editDocument->validObject(reveal.node) ||
        st.editDocument->objectToken(reveal.node) != reveal.token || !isNode(st.editDocument->doc.arr[reveal.node]) ||
        (reveal.flashStarted >= 0 && ImGui::GetTime() - reveal.flashStarted >= 1.0)) {
        reveal = {}; return;
    }
    if (reveal.flashStarted >= 0) return;
    // 每帧重新解析路径，重建骨架或移动节点后仍按对象身份定位。
    reveal.path = {0};
    if (!findPathByItemIndex(st.preview.skeleton, reveal.path, reveal.node)) {
        reveal = {}; return;
    }
    if (!reveal.requested) return;
    reveal.requested = false;
    if (p.nodePanelCollapsed || !p.inspectorDocked) {
        st.canvas.preserveViewOnResize = true;
        p.inspectorUi.restoreNodeReferenceFocus();
    }
    setNodePanelVisible(app, st, true);
    setInspectorDocked(app, st, true);
    p.nodeSearchBuf[0] = '\0';
    refreshNodeSearch(st);
    p.treeVisiblePaths.clear();
    // 新的引用定位优先于旧选择留下的滚动请求，但不修改选择本身。
    p.expandTreePending = p.revealTreeSelection = p.scrollTreeSelection = false;
    p.expandTreePath.clear(); p.ensureTreeSelectionVisibleFrames = 0;
}

static void drawNodeReferenceReveal(WorkspaceState& st, int node, const ImVec2& start, const ImVec2& end, float nameStart) {
    auto& reveal = st.panels.referenceReveal;
    if (reveal.node != node) return;
    auto* window = ImGui::GetCurrentWindow();
    const auto& viewport = window->InnerRect;
    if (reveal.flashStarted < 0) {
        const bool vertical = start.y >= viewport.Min.y && end.y <= viewport.Max.y;
        // 横向滚动也要露出名字的开头，避免深层节点只有空白行进入视口。
        const bool horizontal = nameStart >= viewport.Min.x && nameStart < viewport.Max.x - 20;
        if (!vertical) ImGui::SetScrollFromPosY((start.y + end.y) * 0.5f - window->Pos.y, 0.5f);
        if (!horizontal) ImGui::SetScrollFromPosX(nameStart - window->Pos.x - ImGui::GetTreeNodeToLabelSpacing(), 0.0f);
        if (!vertical || !horizontal) return;
        reveal.flashStarted = ImGui::GetTime();
    }
    reveal.flashAlpha = float(std::max(0.0, 1.0 - (ImGui::GetTime() - reveal.flashStarted)));
    // 独立的提示层保留原有选中底色；不借用 TreeNode 的 Selected 标志。
    const ImVec2 min(viewport.Min.x, start.y), max(viewport.Max.x, end.y);
    window->DrawList->AddRectFilled(min, max, ImGui::GetColorU32(ImVec4(1.0f, 0.72f, 0.20f, 0.30f * reveal.flashAlpha)), 3.0f);
    window->DrawList->AddRect(min, max, ImGui::GetColorU32(ImVec4(1.0f, 0.72f, 0.20f, reveal.flashAlpha)), 3.0f);
}

static void drawNode(Application& app, WorkspaceState& st, const ordered_json& entry, std::vector<int>& path, bool parentVisible,
              std::vector<int>& toggleRequest, TreeHover& treeHover) {
    if (!nodePassesSearch(st, entry)) return;
    // 包含滚动区域外的行，但不包含折叠分支中的子节点。
    st.panels.treeVisiblePaths.push_back(path);
    const std::string name = pr::strOr(pr::member(entry, "name"), "(unnamed)");
    const ordered_json& children = pr::member(entry, "children");
    const bool searching = st.panels.nodeSearchBuf[0] != '\0';
    const bool leaf = searching || !children.is_array() || children.empty();
    const int idx = pr::intOr(pr::member(entry, "itemIndex"), -1);
    const bool active = pr::truthy(pr::member(entry, "active"));
    const bool selfVisible = nodeVisibleWith(st.selection.hiddenNodes, st.selection.forcedVisibleNodes, idx, active);
    const bool visible = parentVisible && selfVisible;

    // 行 ID 不再跟随兄弟位置；展开状态另按对象身份保存，跨父级时也能恢复。
    const uint64_t token = nodeSelectionToken(st, idx);

    const auto& reveal = st.panels.referenceReveal;
    const bool referenceAncestor = reveal.node >= 0 && reveal.flashStarted < 0 &&
        path.size() < reveal.path.size() && isPrefixPath(path, reveal.path);
    const bool forceOpen = !leaf && (referenceAncestor || (st.panels.expandTreePending &&
                           path.size() < st.panels.expandTreePath.size() &&
                           isPrefixPath(path, st.panels.expandTreePath)));
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
    if (leaf) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    const bool isSelectedRow = st.selection.selectedNodes.count(idx) != 0;
    const bool isPrimaryRow = idx == st.selection.selectedNodeId;
    if (isSelectedRow) flags |= ImGuiTreeNodeFlags_Selected;

    ImGui::PushID(idx);
    if (ImGui::SmallButton(visible ? "●" : "○")) {
        selectByPath(st, path);
        toggleRequest = path;
    }
    {
        const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        st.automation.testControls["visibility:" + std::to_string(idx)] = ImVec4(a.x, a.y, b.x, b.y);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("显示或隐藏节点\n仅预览图生效，不修改预制文件");
    ImGui::SameLine();
    if (!visible) ImGui::PushStyleColor(ImGuiCol_Text, palette::kTextFaint);
    // 必须紧贴 TreeNodeEx 调用：中间的 SmallButton（可见性圆点）会经 ItemAdd() 清掉这个待生效标志
    // 搜索结果平铺显示，清空后按正常状态恢复层级展开。
    const bool savedOpen = st.panels.treeNodeOpen.count(token) && st.panels.treeNodeOpen[token];
    ImGui::SetNextItemOpen(!searching && (forceOpen || savedOpen), ImGuiCond_Always);
    const bool renaming = nodeRenameTargetValid(st) && st.panels.renameNodeId == idx && st.panels.renameNodeToken == token;
    if (renaming) {
        flags |= ImGuiTreeNodeFlags_AllowOverlap;
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
        // 树行只是输入框的背景，不能先抢走点击和焦点；保留原有布局与展开状态。
        ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
    }
    const bool open = ImGui::TreeNodeEx("node", flags, "%s", renaming ? " " : name.c_str());
    if (renaming) {
        ImGui::PopItemFlag();
        ImGui::PopStyleColor();
    }
    if (!leaf) st.panels.treeNodeOpen[token] = open;
    const bool treeNodeHovered = ImGui::IsItemHovered();
    if (treeNodeHovered && isTempReference(st, idx))
        ImGui::SetTooltip("此节点是临时节点，用来显示参考图，不会保存到prefab中");
    const bool treeNodeToggled = ImGui::IsItemToggledOpen();
    const bool treeNodeClicked = ImGui::IsItemClicked();
    const bool treeNodeRightClicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    if (treeNodeHovered) {
        const ordered_json& bounds = pr::member(entry, "bounds");
        if (pr::member(bounds, "left").is_number() && pr::member(bounds, "top").is_number() &&
            pr::member(bounds, "width").is_number() && pr::member(bounds, "height").is_number()) {
            const float l = static_cast<float>(pr::numOr(pr::member(bounds, "left"), 0.0));
            const float t = static_cast<float>(pr::numOr(pr::member(bounds, "top"), 0.0));
            treeHover.path = path;
            treeHover.bounds = ImVec4(l, t,
                l + static_cast<float>(pr::numOr(pr::member(bounds, "width"), 0.0)),
                t + static_cast<float>(pr::numOr(pr::member(bounds, "height"), 0.0)));
        }
    }
    const ImVec2 nodeStart = ImGui::GetItemRectMin();
    const ImVec2 nodeEnd = ImGui::GetItemRectMax();
    const ImGuiID nodeId = ImGui::GetItemID();
    st.automation.testControls["node-row:" + std::to_string(idx)] = ImVec4(nodeStart.x, nodeStart.y, nodeEnd.x, nodeEnd.y);
    const float nameStart = nodeStart.x + ImGui::GetTreeNodeToLabelSpacing();
    drawNodeReferenceReveal(st, idx, nodeStart, nodeEnd, nameStart);
    st.automation.testControls["node:" + std::to_string(idx)] = ImVec4(nameStart, nodeStart.y,
        nameStart + ImGui::CalcTextSize(name.c_str()).x, ImGui::GetItemRectMax().y);
    st.automation.testControls["node-arrow:" + std::to_string(idx)] = ImVec4(nodeStart.x, nodeStart.y,
        nameStart, ImGui::GetItemRectMax().y);
    const ImVec2 rowCursor = ImGui::GetCursorScreenPos();
    bool renameSubmitted = false, renameCancelled = false, renameDeactivated = false;
    if (renaming) {
        const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        const float width = std::max(80.0f * app.theme.scale,
            right - nameStart - ImGui::GetStyle().FramePadding.x);
        ImGui::SetCursorScreenPos(ImVec2(nameStart, nodeStart.y));
        ImGui::SetNextItemWidth(width);
        if (st.panels.renameFocusPending) {
            ImGui::SetKeyboardFocusHere();
            st.panels.renameFocusPending = false;
        }
        renameSubmitted = ImGui::InputText("##node-rename", st.panels.renameBuffer.data(), st.panels.renameBuffer.size(),
            ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_EnterReturnsTrue |
                ImGuiInputTextFlags_AutoSelectAll,
            editableTextResizeCb, &st.panels.renameBuffer);
        st.panels.renameInputId = ImGui::GetItemID();
        renameCancelled = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        renameDeactivated = ImGui::IsItemDeactivated();
        ImGui::SetCursorScreenPos(rowCursor);
    }
    if (renameCancelled) cancelNodeRename(st);
    else if (renameSubmitted || renameDeactivated) commitNodeRename(app, st);
    if (!visible) ImGui::PopStyleColor();
    if (isSelectedRow) st.automation.treeSelectedRowSeen = true;   // 测试用：树里确实出现并选中了该行
    if (isPrimaryRow && st.panels.scrollTreeSelection) { ImGui::SetScrollHereY(0.5f); st.panels.scrollTreeSelection = false; }
    if (isPrimaryRow && st.panels.ensureTreeSelectionVisibleFrames) {
        const auto& bounds = ImGui::GetCurrentWindow()->InnerRect;
        if (nodeStart.y < bounds.Min.y) ImGui::SetScrollHereY(0.0f);
        else if (nodeEnd.y > bounds.Max.y) ImGui::SetScrollHereY(1.0f);
        --st.panels.ensureTreeSelectionVisibleFrames;
    }
    if (treeNodeToggled && st.panels.expandTreePending &&
        isPrefixPath(path, st.panels.expandTreePath)) {
        // 手动收起优先于待处理的“展开到选择”请求。
        st.panels.expandTreePending = false;
        st.panels.expandTreePath.clear();
    }
    if (!renaming && treeNodeClicked && !treeNodeToggled && ImGui::GetIO().MousePos.x >= nameStart) {
        const auto& io = ImGui::GetIO();
        st.selection.pendingSelectionClick = idx; st.selection.pendingSelectionToken = token;
        st.selection.pendingSelectionCtrl = io.KeyCtrl; st.selection.pendingSelectionShift = io.KeyShift;
        st.selection.pendingSelectionDouble = !io.KeyCtrl && !io.KeyShift && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
            io.MousePos.x <= nodeEnd.x;
    }
    if (!renaming && st.selection.pendingSelectionClick == idx && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        const bool select = !ImGui::GetDragDropPayload() && !st.panels.nodeDragCancelledUntilRelease &&
            token == st.selection.pendingSelectionToken && treeNodeHovered && !treeNodeToggled &&
            ImGui::GetIO().MousePos.x >= nameStart;
        st.selection.pendingSelectionClick = -1;
        if (select) {
            treeSelectNode(st, idx, st.selection.pendingSelectionCtrl, st.selection.pendingSelectionShift);
            if (st.selection.pendingSelectionDouble) st.panels.inspectorOpenRequested = true;
        }
    }
    if (!renaming && treeNodeRightClicked) {
        if (st.selection.selectedNodes.count(idx)) selectPrimaryNode(st, idx);
        else selectByPath(st, path, false);
        st.editing.ctxRequest = path;
    }
    // InputText 已覆盖 LastItemData，不能把它当成树节点的拖拽源（包括本帧刚提交/取消时）。
    if (!renaming) drawNodeDragDrop(app, st, idx, name, nodeStart, nodeEnd, nodeId);
    if (open && !leaf) {
        for (int i = 0; i < static_cast<int>(children.size()); i++) {
            path.push_back(i);
            drawNode(app, st, children[i], path, visible, toggleRequest, treeHover);
            path.pop_back();
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

// 搜索时跳过未命中的父行，但遍历它的孩子；路径及继承可见性仍按原树计算。

static void drawNodeSearchResults(Application& app, WorkspaceState& st, const ordered_json& entry, std::vector<int>& path,
                           bool parentVisible, std::vector<int>& toggleRequest, TreeHover& treeHover) {
    drawNode(app, st, entry, path, parentVisible, toggleRequest, treeHover);
    const int idx = pr::intOr(pr::member(entry, "itemIndex"), -1);
    const bool visible = parentVisible && nodeVisibleWith(st.selection.hiddenNodes, st.selection.forcedVisibleNodes, idx,
        pr::truthy(pr::member(entry, "active")));
    const auto& children = pr::member(entry, "children");
    if (children.is_array()) for (int i = 0; i < int(children.size()); ++i) {
        path.push_back(i);
        drawNodeSearchResults(app, st, children[i], path, visible, toggleRequest, treeHover);
        path.pop_back();
    }
}

static void syncTreeStateDocument(WorkspaceState& st) {
    if (st.panels.treeStateDocument.lock() != st.editDocument) {
        st.panels.treeStateDocument = st.editDocument;
        st.panels.treeNodeOpen.clear();
    }
}

static void setNodeBranchesOpen(WorkspaceState& st, const ordered_json& entry, bool open) {
    const auto& children = pr::member(entry, "children");
    if (!children.is_array() || children.empty()) return;
    const auto token = nodeSelectionToken(st, pr::intOr(pr::member(entry, "itemIndex"), -1));
    if (token) st.panels.treeNodeOpen[token] = open;
    // 折叠分支内的节点也必须更新，避免再次打开父级时恢复旧的展开状态。
    for (const auto& child : children) setNodeBranchesOpen(st, child, open);
}

static void setAllNodeBranchesOpen(Application& app, WorkspaceState& st, bool open) {
    if (st.panels.renameNodeId >= 0 && !commitNodeRename(app, st)) return;
    syncTreeStateDocument(st);
    setNodeBranchesOpen(st, st.preview.skeleton, open);
    // 用户批量操作优先于本次选择留下的定位请求；后续新的选择仍可正常展开祖先。
    st.panels.expandTreePending = st.panels.revealTreeSelection = st.panels.scrollTreeSelection = false;
    st.panels.expandTreePath.clear();
    st.panels.ensureTreeSelectionVisibleFrames = 0;
    st.panels.treeVisiblePaths.clear();
}

static void drawNodeTreeContents(Application& app, WorkspaceState& st, TreeHover& treeHover) {
    if (st.panels.restoreTreeScroll) {
        ImGui::SetNextWindowScroll(ImVec2(st.automation.treeScrollX, st.panels.treeScrollY));
        st.panels.restoreTreeScroll = false;
    }
    ImGui::BeginChild("##tree", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    if (st.panels.focusTreePending) {
        ImGui::SetWindowFocus();
        st.panels.focusTreePending = false;
    }
    st.panels.treeFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    st.panels.treeKeyOwner = ImGui::GetCurrentWindow()->ID;
    const auto& context = *ImGui::GetCurrentContext();
    // 在绘制重命名输入框之前记录，避免回车提交后同一帧又打开属性页。
    st.panels.treeKeyboardBlocked = st.panels.renameNodeId >= 0 || ImGui::GetIO().WantTextInput ||
        (context.ActiveId != 0 && context.InputTextState.ID == context.ActiveId);
    if (st.panels.treeFocused) {
        st.panels.focusPanel = 3;
    }
    if (st.panels.treeFocused && !st.panels.treeKeyboardBlocked &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && !ImGui::GetDragDropPayload()) {
        ImGui::SetKeyOwner(ImGuiKey_UpArrow, st.panels.treeKeyOwner, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_DownArrow, st.panels.treeKeyOwner, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_Enter, st.panels.treeKeyOwner, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, st.panels.treeKeyOwner, ImGuiInputFlags_LockThisFrame);
    }
    syncTreeStateDocument(st);
    st.panels.nodeDragHoverSeen = false;
    st.automation.treeScrollX = ImGui::GetScrollX(); st.panels.treeScrollY = ImGui::GetScrollY();
    st.automation.treeScrollMaxX = ImGui::GetScrollMaxX();
    const auto& viewport = ImGui::GetCurrentWindow()->InnerRect;
    st.automation.testControls["node-tree-viewport"] = ImVec4(viewport.Min.x, viewport.Min.y, viewport.Max.x, viewport.Max.y);
    if (st.preview.skeleton.is_object()) {
        std::vector<int> rootPath{0}, toggleRequest;
        if (st.panels.nodeSearchBuf[0]) drawNodeSearchResults(app, st, st.preview.skeleton, rootPath, true, toggleRequest, treeHover);
        else drawNode(app, st, st.preview.skeleton, rootPath, true, toggleRequest, treeHover);
        if (st.panels.nodeSearchBuf[0] && st.panels.nodeSearchVisible.empty())
            ImGui::TextColored(ImColor(palette::kTextFaint), "未找到匹配节点");
        if (st.panels.nodeSearchBuf[0] && !st.panels.nodeSearchVisible.count(st.selection.selectedNodeId)) {
            st.panels.ensureTreeSelectionVisibleFrames = 0;
            st.panels.scrollTreeSelection = false;
        }
        // 隐藏面板时不消费待处理的祖先展开请求，展开后再处理最新选择。
        st.panels.expandTreePending = false;
        st.panels.expandTreePath.clear();
        if (!toggleRequest.empty()) {
            toggleNodeVisibility(st, toggleRequest);
            st.preview.previewInvalidated = true;
        }
    } else ImGui::TextColored(ImColor(palette::kTextFaint), "（渲染后显示）");
    nodeContextMenu(app, st);
    if (!st.panels.nodeDragHoverSeen) st.panels.nodeDragHoverToken = 0;
    const auto* drag = ImGui::GetDragDropPayload();
    if (drag && drag->IsDataType(kNodeDragType) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
        const auto& bounds = ImGui::GetCurrentWindow()->InnerRect;
        const float margin = 24 * app.theme.scale, mouseY = ImGui::GetIO().MousePos.y;
        float direction = mouseY < bounds.Min.y + margin ? -1.0f : mouseY > bounds.Max.y - margin ? 1.0f : 0.0f;
        if (direction) ImGui::SetScrollY(ImGui::GetScrollY() + direction * 300 * app.theme.scale * ImGui::GetIO().DeltaTime);
    }
    st.panels.treeScrollY = ImGui::GetScrollY();
    ImGui::EndChild();
    recordUiControl(st, "node-tree");
}

static void drawNodeSearch(Application& app, WorkspaceState& st, float width) {
    const auto& style = ImGui::GetStyle();
    const float inset = 4.0f * app.theme.scale;
    const float clearSize = std::max(16.0f * app.theme.scale, ImGui::GetFrameHeight() - 2 * inset);
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + width, min.y + ImGui::GetFrameHeight());
    // 绘制完整边框，文字输入区域预留右侧 × 的空间，长文字及光标不会进入按钮区域。
    ImGui::RenderFrame(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), true, style.FrameRounding);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::SetNextItemWidth(std::max(1.0f, width - clearSize - 2 * inset));
    // 文档切换使用新输入 ID，避免 ImGui 把旧输入框失焦时的文字回写到已清空的缓冲区。
    ImGui::PushID(st.editDocument.get());
    bool changed = ImGui::InputTextWithHint("##node-search", "搜索节点", st.panels.nodeSearchBuf, sizeof(st.panels.nodeSearchBuf));
    st.panels.nodeSearchInputId = ImGui::GetItemID();
    ImGui::PopID();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    st.automation.testControls["node-search"] = ImVec4(min.x, min.y, max.x, max.y);
    // 保留整个输入框占宽，按钮覆盖其内部右端。
    ImGui::SameLine(0, 0);
    ImGui::Dummy(ImVec2(clearSize + 2 * inset, ImGui::GetFrameHeight()));
    if (st.panels.nodeSearchBuf[0] && drawSearchClearButton(app, st, "##node-search-clear", "node-search-clear",
            min, max, "清除搜索，显示全部节点")) {
        st.panels.nodeSearchBuf[0] = '\0';
        changed = true;
    }
    if (changed) {
        st.panels.treeVisiblePaths.clear();
        st.panels.expandTreePending = st.panels.scrollTreeSelection = false;
        st.panels.expandTreePath.clear(); st.panels.ensureTreeSelectionVisibleFrames = 0;
        std::vector<int> path{0};
        if (!st.panels.nodeSearchBuf[0] && st.selection.selectedNodeId >= 0 &&
            findPathByItemIndex(st.preview.skeleton, path, st.selection.selectedNodeId)) {
            // 清空筛选后展开当前选择的祖先；保留两帧定位，等待完整树的滚动范围更新。
            st.panels.expandTreePath = std::move(path);
            st.panels.expandTreePending = true;
            st.panels.ensureTreeSelectionVisibleFrames = 2;
        } else {
            st.panels.treeScrollY = 0; st.panels.restoreTreeScroll = true;
        }
    }
    refreshNodeSearch(st);
}

static bool drawTreeExpansionButton(Application& app, bool expand, bool searching) {
    const float size = ImGui::GetFrameHeight();
    const bool clicked = ImGui::Button(expand ? "##node-expand-all" : "##node-collapse-all", ImVec2(size, size));
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    auto* draw = ImGui::GetWindowDrawList();
    for (int i = 0; i < 2; ++i) {
        const float y = min.y + size * ((expand ? 0.30f : 0.48f) + 0.22f * i);
        const ImVec2 tip(min.x + size * 0.50f, y + size * (expand ? 0.18f : -0.18f));
        draw->AddLine(ImVec2(min.x + size * 0.26f, y), tip, color, 1.6f * app.theme.scale);
        draw->AddLine(tip, ImVec2(min.x + size * 0.74f, y), color, 1.6f * app.theme.scale);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        const char* label = expand ? "全部展开" : "全部收起";
        if (searching) ImGui::SetTooltip("%s\n清除搜索后使用", label);
        else ImGui::SetTooltip("%s", label);
    }
    return clicked;
}

static void drawResetPreviewVisibilityButton(Application& app, WorkspaceState& st) {
    const float size = ImGui::GetFrameHeight();
    const bool disabled = !st.editDocument->hasDocument() ||
        (st.selection.hiddenNodes.empty() && st.selection.forcedVisibleNodes.empty());
    ImGui::BeginDisabled(disabled);
    if (ImGui::Button("##node-reset-visibility", ImVec2(size, size))) {
        st.selection.hiddenNodes.clear();
        st.selection.forcedVisibleNodes.clear();
        st.preview.previewInvalidated = true;
    }
    recordUiControl(st, "node-reset-visibility");
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 center(min.x + size * 0.5f, min.y + size * 0.5f);
    const float radius = size * 0.27f;
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    auto* draw = ImGui::GetWindowDrawList();
    // 开口圆弧与箭头使用矢量绘制，和相邻按钮一样随 UI 比例缩放。
    draw->PathArcTo(center, radius, -IM_PI * 0.75f, IM_PI * 0.90f, 24);
    draw->PathStroke(color, 0, 1.6f * app.theme.scale);
    const ImVec2 tip(center.x - radius * 0.7071f, center.y - radius * 0.7071f);
    draw->AddLine(tip, ImVec2(tip.x + size * 0.17f, tip.y), color, 1.6f * app.theme.scale);
    draw->AddLine(tip, ImVec2(tip.x, tip.y + size * 0.17f), color, 1.6f * app.theme.scale);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("还原预览显隐为节点激活状态");
    ImGui::EndDisabled();
}

void drawNodePanel(Application& app, WorkspaceState& st, float height, TreeHover& treeHover) {
    if (!st.panels.inspectorDocked && st.panels.showInspector) {
        drawLegacyInspectorPanel(app, st, height);
        return;
    }
    if (st.panels.nodePanelCollapsed) {
        st.panels.inspectorUi.flush(*st.editDocument);
        return;
    }
    // 固定本帧布局，标题按钮和双击在完成绘制后再切换，避免点击穿透。
    const bool inspectorVisible = st.panels.inspectorDocked;
    const auto& style = ImGui::GetStyle();
    drawPanelSplitter(app, st, WidthPanel::Node, height);
    recordUiControl(st, "node-panel-splitter");
    ImGui::BeginChild("##nodepanel", ImVec2(st.panels.nodeLayoutW, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) st.panels.focusPanel = 3;
    const ImVec2 origin = ImGui::GetCursorPos();
    const float headerWidth = ImGui::GetContentRegionAvail().x;
    const float frame = ImGui::GetFrameHeight(), gap = style.ItemSpacing.x;
    const float propertyWidth = frame;
    ImGui::AlignTextToFramePadding();
    const std::string treeTitle = st.selection.selectedNodes.size() > 1 ?
        "节点树 (" + std::to_string(st.selection.selectedNodes.size()) + ")" : "节点树";
    ImGui::TextColored(ImColor(palette::kTextDim), "%s", treeTitle.c_str());
    recordUiControl(st, "panel-title");
    const float titleWidth = ImGui::CalcTextSize(treeTitle.c_str()).x;
    const float actionsWidth = propertyWidth + frame + gap;
    const bool wrapActions = headerWidth < titleWidth + 100.0f * app.theme.scale + actionsWidth + 2 * gap;
    ImGui::SameLine();
    drawNodeSearch(app, st, std::max(1.0f, headerWidth - titleWidth - gap - (wrapActions ? 0 : actionsWidth + gap)));
    if (wrapActions)
        ImGui::SetCursorPos(ImVec2(origin.x + headerWidth - actionsWidth, origin.y + frame + style.ItemSpacing.y));
    else ImGui::SameLine(origin.x + headerWidth - actionsWidth);
    if (inspectorVisible) {
        ImGui::PushStyleColor(ImGuiCol_Button, ui::kPrimaryButton[0]);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::kPrimaryButton[1]);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ui::kPrimaryButton[2]);
    }
    const bool toggleInspector = ImGui::Button("##inspector-toggle", ImVec2(frame, frame));
    if (inspectorVisible) ImGui::PopStyleColor(3);
    recordUiControl(st, "inspector-toggle");
    // 分栏图标：右侧实心区域代表属性栏，直接绘制以适配各档 DPI。
    const ImVec2 buttonMin = ImGui::GetItemRectMin();
    const ImVec2 iconMin(buttonMin.x + frame * 0.21f, buttonMin.y + frame * 0.25f);
    const ImVec2 iconMax(buttonMin.x + frame * 0.79f, buttonMin.y + frame * 0.75f);
    const float divider = iconMin.x + (iconMax.x - iconMin.x) * 0.58f;
    auto* iconDrawList = ImGui::GetWindowDrawList();
    const ImU32 iconColor = ImGui::GetColorU32(ImGuiCol_Text);
    iconDrawList->AddRect(iconMin, iconMax, iconColor, app.theme.scale, 0, app.theme.scale);
    iconDrawList->AddRectFilled(ImVec2(divider, iconMin.y), iconMax, iconColor);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(inspectorVisible ? "关闭并排属性栏" : "并排显示节点属性");
    ImGui::SameLine();
    const bool collapse = ImGui::ArrowButton("##toggle-nodepanel", ImGuiDir_Right);
    recordUiControl(st, "node-panel-toggle");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("收起节点面板");
    const bool searching = st.panels.nodeSearchBuf[0] != '\0';
    ImGui::BeginDisabled(searching || !st.preview.skeleton.is_object());
    if (drawTreeExpansionButton(app, true, searching)) setAllNodeBranchesOpen(app, st, true);
    recordUiControl(st, "node-expand-all");
    ImGui::SameLine();
    if (drawTreeExpansionButton(app, false, searching)) setAllNodeBranchesOpen(app, st, false);
    recordUiControl(st, "node-collapse-all");
    ImGui::EndDisabled();
    ImGui::SameLine();
    drawResetPreviewVisibilityButton(app, st);
    if (!inspectorVisible && (st.editDocument->dirty() || st.panels.inspectorUi.hasDrafts())) {
        ImGui::SameLine();
        ImGui::BeginDisabled(ccreatorExportBusy(app));
        if (ImGui::Button("保存")) st.editing.saveRequested = true;
        recordUiControl(st, "save");
        ImGui::EndDisabled();
    }
    ImGui::Separator();
    drawNodeTreeContents(app, st, treeHover);
    ImGui::EndChild();
    recordUiControl(st, "node-panel");

    if (inspectorVisible) {
        drawPanelSplitter(app, st, WidthPanel::Inspector, height);
        recordUiControl(st, "inspector-splitter");
        ImGui::BeginChild("##inspector-panel", ImVec2(st.panels.inspectorLayoutW, height), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        st.panels.inspectorFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
        if (st.panels.inspectorFocused) st.panels.focusPanel = 3;
        drawInspectorHeader(app, st);
        drawInspectorContents(app, st);
        ImGui::EndChild();
        recordUiControl(st, "inspector-panel");
    }
    st.panels.inspectorUi.flush(*st.editDocument);
    if (st.panels.inspectorUi.takePickerSearchHistoryDirty()) saveGuiState(app, st);
    if (toggleInspector) setInspectorDocked(app, st, !inspectorVisible);
    if (collapse) setNodePanelVisible(app, st, false);
}
}
