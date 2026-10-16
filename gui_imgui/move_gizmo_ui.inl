// 由 main.cpp 引入：移动手柄只属于预览画布，不进入导出图像。
ImVec2 moveAnchorScreen(const AppState& st, const ImVec2& origin) {
    const auto found = st.previewTree->byIdx.find(st.selectedNodeId);
    const auto* node = found->second;
    return ImVec2(origin.x + float(node->worldAnchorX) * st.zoom,
                  origin.y + float(st.imgH - node->worldAnchorY) * st.zoom);
}

bool updateMoveGizmo(AppState& st, const ImVec2& origin, const ImVec2& clipMin,
                     const ImVec2& clipMax, bool hovered) {
    st.moveVisible = false; st.moveHover = 0;
    if (aiDocumentBusy(st)) { finishMoveDrag(st); return false; }
    if (st.selectedNodes.size() > 1 || !st.moveToolEnabled || !st.movePlacementReady || !st.previewTree || !st.hasImage ||
        !st.previewTree->byIdx.count(st.selectedNodeId) ||
        (isTempReference(st, st.selectedNodeId) && !previewNodeVisible(st, st.selectedNodeId))) {
        finishMoveDrag(st); return false;
    }
    st.moveAnchor = moveAnchorScreen(st, origin);
    if (!std::isfinite(st.moveAnchor.x) || !std::isfinite(st.moveAnchor.y)) {
        finishMoveDrag(st); return false;
    }
    st.moveVisible = true;
    gizmo::MovePlan plan;
    auto prepare = [&]() {
        const auto* temp = tempReference(st, st.selectedNodeId);
        auto* node = st.previewTree->byIdx.at(st.selectedNodeId);
        return temp ? plan.prepareReference(*node, temp->x, temp->y) : plan.prepare(*st.editDocument, *node, st.movePlacement);
    };
    st.moveError = prepare();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float x = (mouse.x - st.moveAnchor.x) / g_uiScale;
    const float y = (mouse.y - st.moveAnchor.y) / g_uiScale;
    const bool inside = mouse.x >= clipMin.x && mouse.x <= clipMax.x &&
                        mouse.y >= clipMin.y && mouse.y <= clipMax.y;
    if (hovered && inside && !st.guideDragAxis && !ImGui::GetDragDropPayload() &&
        !ImGui::IsMouseDown(ImGuiMouseButton_Middle) && !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
        ImGui::GetIO().MouseWheel == 0) {
        if (std::fabs(x) <= 8 && std::fabs(y) <= 8) st.moveHover = 3;
        else if (x >= 8 && x <= 102 && std::fabs(y) <= 9) st.moveHover = 1;
        else if (y <= -8 && y >= -102 && std::fabs(x) <= 9) st.moveHover = 2;
    }
    if (st.moveHover && !st.moveDrag) {
        ImGui::SetMouseCursor(!st.moveError.empty() ? ImGuiMouseCursor_NotAllowed :
            st.moveHover == 1 ? ImGuiMouseCursor_ResizeEW :
            st.moveHover == 2 ? ImGuiMouseCursor_ResizeNS : ImGuiMouseCursor_ResizeAll);
        ImGui::SetTooltip("%s", !st.moveError.empty() ? st.moveError.c_str() :
            st.moveHover == 1 ? "沿 X 轴移动节点" : st.moveHover == 2 ? "沿 Y 轴移动节点" : "自由移动节点 X/Y");
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (st.moveError.empty() && !st.inspectorUi.commitAll(*st.editDocument))
                st.moveError = st.inspectorUi.error;
            if (st.moveError.empty()) {
                // 有效属性草稿可能刚改变布局；在捕获拖动基线前刷新。
                if (st.previewInvalidated || st.renderedRevision != st.editDocument->revision) renderPrefab(st, st.currentAbs, true);
                st.moveError = prepare();
            }
            if (st.moveError.empty()) {
                auto drag = std::make_unique<AppState::MoveDrag>();
                drag->document = st.editDocument;
                drag->plan = std::move(plan); drag->startMouse = mouse;
                drag->zoom = st.zoom; drag->handle = st.moveHover;
                drag->reference = isTempReference(st, st.selectedNodeId);
                if (!drag->reference) drag->transaction = std::make_unique<inspector::EditDocument::HistoryTransaction>(*drag->document);
                st.moveDrag = std::move(drag);
                ImGui::ClearActiveID(); ImGui::SetWindowFocus(); st.focusPanel = 2;
            } else { st.status = "移动失败：" + st.moveError; logLine(st, st.status); }
        }
    }
    const bool interaction = st.moveHover != 0 || bool(st.moveDrag);
    if (interaction) {
        st.hoverCands.clear(); st.dynHoverCands.clear(); st.lastHoverName.clear();
        st.guideHoverAxis = 0; st.guideHoverIndex = -1;
    }
    if (st.moveDrag) {
        auto& drag = *st.moveDrag;
        double dx = (mouse.x - drag.startMouse.x) / drag.zoom;
        double dy = -(mouse.y - drag.startMouse.y) / drag.zoom;
        if (drag.handle == 1) dy = 0;
        if (drag.handle == 2) dx = 0;
        std::string error;
        if (drag.reference) {
            auto* node = tempReference(st, drag.plan.nodeId);
            double x = 0, y = 0;
            if (!node) error = "移动目标已失效";
            else {
                error = drag.plan.position(dx, dy, x, y);
                if (error.empty() && (node->x != x || node->y != y)) {
                    node->x = float(x); node->y = float(y); st.previewInvalidated = true;
                }
            }
        } else error = drag.plan.apply(*drag.document, dx, dy);
        if (!error.empty()) {
            st.moveError = error; st.status = "移动失败：" + error; logLine(st, st.status);
            finishMoveDrag(st);
        } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) finishMoveDrag(st);
    }
    return interaction;
}

void drawMoveGizmo(AppState& st, ImDrawList* dl, const ImVec2& origin) {
    if (!st.moveVisible) return;
    st.moveAnchor = moveAnchorScreen(st, origin);
    const ImVec2 a = st.moveAnchor;
    const float s = g_uiScale, length = 100 * s, head = 14 * s, halfHead = 7 * s, center = 7 * s;
    const int active = st.moveDrag ? st.moveDrag->handle : st.moveHover;
    auto color = [&](int handle, ImU32 normal) {
        return !st.moveError.empty() ? IM_COL32(120, 120, 125, 255) :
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
    st.testControls["move-x"] = ImVec4(a.x + 8*s, a.y - 9*s, a.x + 102*s, a.y + 9*s);
    st.testControls["move-y"] = ImVec4(a.x - 9*s, a.y - 102*s, a.x + 9*s, a.y - 8*s);
    st.testControls["move-xy"] = ImVec4(a.x - 8*s, a.y - 8*s, a.x + 8*s, a.y + 8*s);
}
