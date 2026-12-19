#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_persistence.h"
#include "editor_log.h"
#include "editor_reference.h"
#include "editor_ai_controller.h"
#include "editor_canvas_gizmo.h"

namespace editor {

static ImVec2 moveAnchorScreen(const WorkspaceState& st, const ImVec2& origin);

void toggleMoveTool(Application& app, WorkspaceState& st) {
    if (!st.loading.previewPath.empty()) return;
    finishMoveDrag(st);
    st.canvas.moveToolEnabled = !st.canvas.moveToolEnabled;
    st.canvas.movePlacementReady = false;
    st.canvas.moveVisible = false;
    if (st.editDocument->hasDocument()) renderPrefab(app, st, st.currentAbs);
    saveGuiState(app, st);
}

// 由 main.cpp 引入：移动手柄只属于预览画布，不进入导出图像。

static ImVec2 moveAnchorScreen(const WorkspaceState& st, const ImVec2& origin) {
    const auto found = st.preview.previewTree->byIdx.find(st.selection.selectedNodeId);
    const auto* node = found->second;
    return ImVec2(origin.x + float(node->worldAnchorX) * st.canvas.zoom,
                  origin.y + float(st.preview.imgH - node->worldAnchorY) * st.canvas.zoom);
}

static std::string prepareMove(WorkspaceState& st, gizmo::MovePlan& plan, int nodeId) {
    if (!st.preview.previewTree) return "预览尚未就绪";
    const auto found = st.preview.previewTree->byIdx.find(nodeId);
    if (found == st.preview.previewTree->byIdx.end()) return "移动目标已失效";
    auto& node = *found->second;
    if (const auto* temp = tempReference(st, nodeId))
        return plan.prepareReference(node, temp->x, temp->y);
    return plan.prepare(*st.editDocument, node, st.canvas.movePlacement,
                        st.canvas.previewCanvasWidth, st.canvas.previewCanvasHeight);
}

static std::string applyMove(WorkspaceState& st, const gizmo::MovePlan& plan, bool reference, double dx, double dy) {
    if (!reference) return plan.apply(*st.editDocument, dx, dy);
    auto* node = tempReference(st, plan.nodeId);
    if (!node) return "移动目标已失效";
    double x, y;
    const auto error = plan.position(dx, dy, x, y);
    if (error.empty() && (node->x != x || node->y != y)) {
        node->x = float(x); node->y = float(y); st.preview.previewInvalidated = true;
    }
    return error;
}

static std::string nudgeNode(Application& app, WorkspaceState& st, int dx, int dy, uint64_t historyGroup) {
    const int id = st.selection.selectedNodeId;
    if (!st.panels.inspectorUi.commitAll(*st.editDocument)) return st.panels.inspectorUi.error;
    // 手柄隐藏时也要固定当前取景，否则自动居中可能抵消节点的位移。
    if (!st.canvas.movePlacementReady || st.preview.previewInvalidated || st.preview.renderedRevision != st.editDocument->revision) {
        if (!renderPrefab(app, st, st.currentAbs, true, false, true)) return "预览刷新失败";
    }
    gizmo::MovePlan plan;
    const auto error = prepareMove(st, plan, id);
    if (!error.empty()) return error;
    // 一步是一个画布像素。父节点缩放或旋转后，局部 Position 可能需要小数。
    plan.snapToLocalPixels = false;
    if (isTempReference(st, id)) return applyMove(st, plan, true, dx, dy);
    inspector::EditDocument::HistoryTransaction transaction(*st.editDocument, historyGroup);
    return applyMove(st, plan, false, dx, dy);
}

void handleCanvasMoveKeys(Application& app, WorkspaceState& st) {
    if (!st.preview.hasImage || aiDocumentBusy(app, st)) return;
    const int id = st.selection.selectedNodeId;
    if (isTempReference(st, id) && !previewNodeVisible(st, id)) return;

    auto& move = st.canvas.keyboardMove;
    const int frame = ImGui::GetFrameCount();
    const uint64_t token = nodeSelectionToken(st, id);
    // 只重复在当前节点、画布焦点下开始的按键。切页、改选或转入输入框会中断连续移动。
    const auto previousKeys = move.frame == frame - 1 && move.nodeToken == token ? move.heldKeys : 0u;
    move.frame = frame;
    move.nodeToken = token;
    move.heldKeys = 0;
    const ImGuiID owner = st.panels.canvasKeyOwner;
    const ImGuiIO& io = ImGui::GetIO();
    const auto presses = [&](ImGuiKey key, unsigned mask) {
        if (!ImGui::IsKeyDown(key, owner)) return 0;
        if (!(previousKeys & mask) && !ImGui::IsKeyPressed(key, ImGuiInputFlags_None, owner)) return 0;
        move.heldKeys |= mask;
        return ImGui::GetKeyPressedAmount(key, io.KeyRepeatDelay, io.KeyRepeatRate);
    };
    const int dx = presses(ImGuiKey_RightArrow, 1) - presses(ImGuiKey_LeftArrow, 2);
    const int dy = presses(ImGuiKey_UpArrow, 4) - presses(ImGuiKey_DownArrow, 8);
    if (move.heldKeys && !(previousKeys & move.heldKeys))
        move.historyGroup = inspector::EditDocument::newHistoryGroup();
    if (!dx && !dy) return;
    const int step = io.KeyShift ? 10 : 1;
    const auto error = nudgeNode(app, st, dx * step, dy * step, move.historyGroup);
    if (!error.empty()) {
        move.heldKeys = 0;
        st.logging.status = "移动失败：" + error;
        logLine(st, st.logging.status);
    }
}

bool updateMoveGizmo(Application& app, WorkspaceState& st, const ImVec2& origin, const ImVec2& clipMin,
                     const ImVec2& clipMax, bool hovered) {
    st.canvas.moveVisible = false; st.canvas.moveHover = 0;
    if (aiDocumentBusy(app, st)) { finishMoveDrag(st); return false; }
    if (st.selection.selectedNodes.size() > 1 || !st.canvas.moveToolEnabled || !st.canvas.movePlacementReady || !st.preview.previewTree || !st.preview.hasImage ||
        !st.preview.previewTree->byIdx.count(st.selection.selectedNodeId) ||
        (isTempReference(st, st.selection.selectedNodeId) && !previewNodeVisible(st, st.selection.selectedNodeId))) {
        finishMoveDrag(st); return false;
    }
    st.canvas.moveAnchor = moveAnchorScreen(st, origin);
    if (!std::isfinite(st.canvas.moveAnchor.x) || !std::isfinite(st.canvas.moveAnchor.y)) {
        finishMoveDrag(st); return false;
    }
    st.canvas.moveVisible = true;
    gizmo::MovePlan plan;
    auto prepare = [&]() { return prepareMove(st, plan, st.selection.selectedNodeId); };
    st.canvas.moveError = prepare();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float x = (mouse.x - st.canvas.moveAnchor.x) / app.theme.scale;
    const float y = (mouse.y - st.canvas.moveAnchor.y) / app.theme.scale;
    const bool inside = mouse.x >= clipMin.x && mouse.x <= clipMax.x &&
                        mouse.y >= clipMin.y && mouse.y <= clipMax.y;
    if (hovered && inside && !st.canvas.guideDragAxis && !ImGui::GetDragDropPayload() &&
        !ImGui::IsMouseDown(ImGuiMouseButton_Middle) && !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
        ImGui::GetIO().MouseWheel == 0) {
        if (std::fabs(x) <= 8 && std::fabs(y) <= 8) st.canvas.moveHover = 3;
        else if (x >= 8 && x <= 102 && std::fabs(y) <= 9) st.canvas.moveHover = 1;
        else if (y <= -8 && y >= -102 && std::fabs(x) <= 9) st.canvas.moveHover = 2;
    }
    if (st.canvas.moveHover && !st.canvas.moveDrag) {
        ImGui::SetMouseCursor(!st.canvas.moveError.empty() ? ImGuiMouseCursor_NotAllowed :
            st.canvas.moveHover == 1 ? ImGuiMouseCursor_ResizeEW :
            st.canvas.moveHover == 2 ? ImGuiMouseCursor_ResizeNS : ImGuiMouseCursor_ResizeAll);
        ImGui::SetTooltip("%s", !st.canvas.moveError.empty() ? st.canvas.moveError.c_str() :
            st.canvas.moveHover == 1 ? "沿 X 轴移动节点" : st.canvas.moveHover == 2 ? "沿 Y 轴移动节点" : "自由移动节点 X/Y");
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (st.canvas.moveError.empty() && !st.panels.inspectorUi.commitAll(*st.editDocument))
                st.canvas.moveError = st.panels.inspectorUi.error;
            if (st.canvas.moveError.empty()) {
                // 有效属性草稿可能刚改变布局；在捕获拖动基线前刷新。
                if (st.preview.previewInvalidated || st.preview.renderedRevision != st.editDocument->revision) renderPrefab(app, st, st.currentAbs, true);
                st.canvas.moveError = prepare();
            }
            if (st.canvas.moveError.empty()) {
                auto drag = std::make_unique<CanvasState::MoveDrag>();
                drag->document = st.editDocument;
                drag->plan = std::move(plan); drag->startMouse = mouse;
                drag->zoom = st.canvas.zoom; drag->handle = st.canvas.moveHover;
                drag->reference = isTempReference(st, st.selection.selectedNodeId);
                if (!drag->reference) drag->transaction = std::make_unique<inspector::EditDocument::HistoryTransaction>(*drag->document);
                st.canvas.moveDrag = std::move(drag);
                ImGui::ClearActiveID(); ImGui::SetWindowFocus(); st.panels.focusPanel = 2;
            } else { st.logging.status = "移动失败：" + st.canvas.moveError; logLine(st, st.logging.status); }
        }
    }
    const bool interaction = st.canvas.moveHover != 0 || bool(st.canvas.moveDrag);
    if (interaction) {
        st.selection.hoverCands.clear(); st.canvas.dynHoverCands.clear(); st.automation.lastHoverName.clear();
        st.canvas.guideHoverAxis = 0; st.canvas.guideHoverIndex = -1;
    }
    if (st.canvas.moveDrag) {
        auto& drag = *st.canvas.moveDrag;
        double dx = (mouse.x - drag.startMouse.x) / drag.zoom;
        double dy = -(mouse.y - drag.startMouse.y) / drag.zoom;
        if (drag.handle == 1) dy = 0;
        if (drag.handle == 2) dx = 0;
        const auto error = applyMove(st, drag.plan, drag.reference, dx, dy);
        if (!error.empty()) {
            st.canvas.moveError = error; st.logging.status = "移动失败：" + error; logLine(st, st.logging.status);
            finishMoveDrag(st);
        } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) finishMoveDrag(st);
    }
    return interaction;
}

void drawMoveGizmo(Application& app, WorkspaceState& st, ImDrawList* dl, const ImVec2& origin) {
    if (!st.canvas.moveVisible) return;
    st.canvas.moveAnchor = moveAnchorScreen(st, origin);
    const ImVec2 a = st.canvas.moveAnchor;
    const float s = app.theme.scale, length = 100 * s, head = 14 * s, halfHead = 7 * s, center = 7 * s;
    const int active = st.canvas.moveDrag ? st.canvas.moveDrag->handle : st.canvas.moveHover;
    auto color = [&](int handle, ImU32 normal) {
        return !st.canvas.moveError.empty() ? IM_COL32(120, 120, 125, 255) :
            active == handle ? IM_COL32(255, 215, 70, 255) : normal;
    };
    const ImU32 red = color(1, IM_COL32(240, 55, 55, 255));
    const ImU32 green = color(2, IM_COL32(55, 220, 70, 255));
    const ImU32 blue = color(3, IM_COL32(65, 115, 255, 255));
    dl->AddLine(a, ImVec2(a.x + length - head, a.y), red, 2 * s);
    dl->AddTriangleFilled(ImVec2(a.x + length, a.y), ImVec2(a.x + length - head, a.y - halfHead),
                         ImVec2(a.x + length - head, a.y + halfHead), red);
    dl->AddLine(a, ImVec2(a.x, a.y - length + head), green, 2 * s);
    dl->AddTriangleFilled(ImVec2(a.x, a.y - length), ImVec2(a.x - halfHead, a.y - length + head),
                         ImVec2(a.x + halfHead, a.y - length + head), green);
    dl->AddRectFilled(ImVec2(a.x - center, a.y - center), ImVec2(a.x + center, a.y + center), blue);
    dl->AddRect(ImVec2(a.x - center, a.y - center), ImVec2(a.x + center, a.y + center), IM_COL32(200, 215, 255, 255));
    // 脚本化验证使用与鼠标命中相同的区域，坐标随每帧布局更新。
    st.automation.testControls["move-x"] = ImVec4(a.x + 8*s, a.y - 9*s, a.x + 102*s, a.y + 9*s);
    st.automation.testControls["move-y"] = ImVec4(a.x - 9*s, a.y - 102*s, a.x + 9*s, a.y - 8*s);
    st.automation.testControls["move-xy"] = ImVec4(a.x - 8*s, a.y - 8*s, a.x + 8*s, a.y + 8*s);
}
}
