AppState* aiTargetView() {
    if (!g_session) return nullptr;
    AppState* ready = nullptr;
    AppState* pending = nullptr;
    for (const auto& view : g_session->workspaces) if (view->editDocument == g_ai.target) {
        if (view->workspaceReady) {
            if (view->workspaceId == g_ai.targetWorkspace) return view.get();
            if (!ready || view->workspaceId == g_session->activeId) ready = view.get();
        } else if (!pending) pending = view.get();
    }
    if (ready) return ready;
    if (pending) prepareWorkspace(*pending);
    return pending && pending->workspaceReady && pending->editDocument == g_ai.target ? pending : nullptr;
}
std::string aiBase64(const std::string& bytes) {
    static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded; encoded.reserve((bytes.size() + 2) / 3 * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        unsigned n = static_cast<unsigned char>(bytes[i]) << 16;
        if (i + 1 < bytes.size()) n |= static_cast<unsigned char>(bytes[i + 1]) << 8;
        if (i + 2 < bytes.size()) n |= static_cast<unsigned char>(bytes[i + 2]);
        encoded += alphabet[n >> 18]; encoded += alphabet[(n >> 12) & 63];
        encoded += i + 1 < bytes.size() ? alphabet[(n >> 6) & 63] : '=';
        encoded += i + 2 < bytes.size() ? alphabet[n & 63] : '=';
    }
    return encoded;
}
std::string aiToolLabel(std::string tool) {
    const auto prefix = tool.find("prefab_");
    if (prefix != std::string::npos) tool = tool.substr(prefix);
    const auto nested = tool.find("prefab_", 7);
    if (nested != std::string::npos) tool = tool.substr(nested);
    static const std::map<std::string, std::string> labels = {
        {"prefab_get_context", "读取当前预制"}, {"prefab_get_tree", "查看节点树"},
        {"prefab_get_properties", "读取节点与组件属性"}, {"prefab_get_component_catalog", "查看可用组件"},
        {"prefab_search_resources", "查找现有资源"}, {"prefab_capture_screenshot", "查看最新预览图"},
        {"prefab_capture_node_screenshot", "查看节点截图"}, {"prefab_inspect_node_visual", "分析节点颜色"},
        {"prefab_apply_operations", "修改预制"}, {"prefab_finish_editing", "结束编辑"},
        {"prefab_ask_user", "等待补充信息"}, {"prefab_read_skill_resource", "读取技能资料"}, {"prefab_search_bound_script", "查询绑定脚本"}};
    const auto found = labels.find(tool);
    return found == labels.end() ? tool : found->second;
}
void aiRepairViews() {
    if (!g_session || !g_ai.target) return;
    for (const auto& view : g_session->workspaces) if (view->editDocument == g_ai.target) {
        const auto oldPrimary = view->selectedNodes.find(view->selectedNodeId);
        const bool primaryReplaced = oldPrimary != view->selectedNodes.end() &&
            oldPrimary->second != g_ai.target->objectToken(view->selectedNodeId);
        if (primaryReplaced) view->selectedNodeId = -1;
        repairNodeSelection(*view);
        if (!g_ai.target->validObject(view->selectedNodeId)) singleNodeSelection(*view, rootId(g_ai.target->doc.arr));
        view->selPath.clear(); view->selHit = -1; view->hoverCands.clear(); view->hoverIdx = 0;
        view->treeHoverPath.clear(); view->ctxPath.clear(); view->ctxRequest.clear();
        view->expandTreePath.clear(); view->expandTreePending = false;
        view->nodeMoveRequest = {}; view->sfxPlaying = false; view->previewInvalidated = true;
        for (int id : g_ai.target->removedObjects) {
            view->hiddenNodes.erase(id); view->forcedVisibleNodes.erase(id); view->sfxNodeTimes.erase(id);
        }
        view->inspectorUi.forgetRemovedObjects(g_ai.target->removedObjects);
    }
    broadcastDocumentChanges();
}
std::string aiLocalSummary() {
    const auto summary = g_ai.commands.summary();
    std::string text;
    const std::pair<const char*, const char*> categories[] = {
        {"propertiesChanged", "属性修改"}, {"nodesAdded", "新增节点"}, {"nodesRemoved", "删除节点"},
        {"nodesMoved", "移动节点"}, {"componentsAdded", "新增组件"}, {"componentsRemoved", "删除组件"}, {"arrayEdits", "数组调整"}};
    for (const auto& category : categories) {
        const auto count = summary.value(category.first, uint64_t(0));
        if (count) { if (!text.empty()) text += "，"; text += std::string(category.second) + " " + std::to_string(count) + " 项"; }
    }
    return text.empty() ? "本轮未产生修改" : text;
}
