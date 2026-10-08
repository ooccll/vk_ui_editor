// Included by main.cpp. Document and rendering access stays on the GUI thread.
struct AiPreference {
    std::string executable, model, effort;
    std::vector<prefab_ai::Model> models;
    std::string discoveredFor;
};
struct AiConversation {
    prefab_ai::AiSession session;
    std::vector<std::pair<std::string, std::string>> messages;
    char input[32768] = {};
    bool scroll = false;
};
struct AiUiState {
    int provider = 0;
    AiPreference preferences[3];
    std::map<std::string, std::unique_ptr<AiConversation>> conversations;
    std::unique_ptr<prefab_ai::EditorBridge> bridge;
    prefab_ai::EditorCommands commands;
    AiConversation* active = nullptr;
    std::shared_ptr<inspector::EditDocument> target;
    std::string targetName, cwd, activeKey;
    int activeProvider = 0;
    uint64_t targetWorkspace = 0;
    bool discovering = false, cancelling = false, simulated = false;
    std::shared_ptr<prefab_ai::BridgeRequest> waiting, finishingReply;
    bool completionAnnounced = false, finishStopSent = false;
    ULONGLONG finishAt = 0;
} g_ai;

bool aiDocumentBusy(const AppState& st) {
    return g_ai.active && !g_ai.discovering && !g_ai.commands.editingFinished() && g_ai.target == st.editDocument;
}
void aiMessage(AiConversation& conversation, const std::string& role, const std::string& text, bool delta = false) {
    if (delta && !conversation.messages.empty() && conversation.messages.back().first == role)
        conversation.messages.back().second += text;
    else conversation.messages.emplace_back(role, text);
    if (conversation.messages.size() > 1000) conversation.messages.erase(conversation.messages.begin(), conversation.messages.begin() + 100);
    conversation.scroll = true;
}
std::string aiConversationKey(const AppState& st) {
    return st.editDocument->identity() + "|" + std::to_string(g_ai.provider) + "|" + workspacePathKey(st.prefabRoot);
}
AiConversation& aiConversation(const AppState& st) {
    auto& ptr = g_ai.conversations[aiConversationKey(st)];
    if (!ptr) ptr = std::make_unique<AiConversation>();
    return *ptr;
}
ordered_json aiPreferences() {
    ordered_json choices = ordered_json::array();
    for (const auto& p : g_ai.preferences) choices.push_back({{"executable", p.executable}, {"model", p.model}, {"effort", p.effort}});
    return {{"provider", g_ai.provider}, {"providers", choices}};
}
void loadAiPreferences(const ordered_json& value) {
    if (!value.is_object()) return;
    if (value.contains("provider") && value["provider"].is_number_integer()) g_ai.provider = std::clamp(value["provider"].get<int>(), 0, 2);
    if (!value.contains("providers") || !value["providers"].is_array()) return;
    for (size_t i = 0; i < std::min<size_t>(3, value["providers"].size()); ++i) {
        const auto& p = value["providers"][i]; if (!p.is_object()) continue;
        auto read = [&](const char* key, std::string& out) { if (p.contains(key) && p[key].is_string()) out = p[key].get<std::string>(); };
        read("executable", g_ai.preferences[i].executable); read("model", g_ai.preferences[i].model); read("effort", g_ai.preferences[i].effort);
    }
}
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
void cancelAiTask() {
    if (!g_ai.active || g_ai.cancelling) return;
    if (g_ai.commands.editingFinished()) {
        if (g_ai.simulated) g_ai.cancelling = true;
        else g_ai.active->session.finishEditing();
        g_ai.finishStopSent = true; return;
    }
    g_ai.cancelling = true;
    g_ai.active->session.cancel();
    aiMessage(*g_ai.active, "状态", "正在停止；已完成的修改保留，可撤销。");
}
ordered_json aiFailure(const std::string& message) {
    return {{"content", ordered_json::array({{{"type", "text"}, {"text", message}}})}, {"isError", true}};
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
        {"prefab_apply_operations", "修改预制"}, {"prefab_finish_editing", "结束编辑"}};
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
void announceAiCompletion() {
    if (!g_ai.active || !g_ai.commands.editingFinished() || g_ai.completionAnnounced) return;
    g_ai.completionAnnounced = true; g_ai.finishAt = GetTickCount64();
    aiMessage(*g_ai.active, "完成", "编辑已完成：" + aiLocalSummary() + "。" +
        (g_ai.target && g_ai.target->dirty() ? "当前有未保存修改，可保存或撤销。" : "当前无未保存修改。"));
}
void pollAiTasks() {
    if (!g_ai.active) return;
    if (g_ai.commands.editingFinished()) {
        announceAiCompletion();
        if (!g_ai.finishStopSent && g_ai.finishingReply &&
            (g_ai.finishingReply->responseDelivered || g_ai.finishingReply->cancelled || GetTickCount64() - g_ai.finishAt >= 3000)) {
            g_ai.active->session.finishEditing(); g_ai.finishStopSent = true; g_ai.finishingReply.reset();
        }
        if (g_ai.target) {
            const auto nextKey = g_ai.target->identity() + "|" + std::to_string(g_ai.activeProvider) + "|" + workspacePathKey(g_ai.cwd);
            if (nextKey != g_ai.activeKey) {
                auto entry = g_ai.conversations.extract(g_ai.activeKey);
                if (!entry.empty()) { g_ai.conversations.erase(nextKey); entry.key() = nextKey; g_ai.conversations.insert(std::move(entry)); g_ai.activeKey = nextKey; }
            }
        }
    }
    if (!g_ai.discovering && (!aiTargetView() || (g_session && g_session->exitRequested))) cancelAiTask();
    // One command per pump leaves the render loop a chance to display each edit.
    auto request = g_ai.waiting ? g_ai.waiting : (g_ai.bridge ? g_ai.bridge->takeRequest() : nullptr);
    if (request) {
        g_ai.waiting.reset();
        ordered_json response;
        try {
            const auto method = request->request.value("method", std::string());
            if (request->cancelled || g_ai.cancelling) response = aiFailure("任务已停止");
            else if (method == "tools/list") response = {{"tools", prefab_ai::editorToolSchemas()}};
            else if (method != "tools/call" || g_ai.discovering || (!g_ai.commands.editingFinished() && !aiTargetView())) response = aiFailure("没有可编辑的任务文档");
            else {
                const auto& params = request->request.at("params");
                const auto name = params.at("name").get<std::string>();
                const auto arguments = params.value("arguments", ordered_json::object());
                const auto before = g_ai.target->revision;
                auto result = g_ai.commands.call(name, arguments);
                if (result.contains("data") && result["data"].is_object() && result["data"].value("loading", false)) {
                    g_ai.waiting = request;
                } else {
                    if (g_ai.target->revision != before) aiRepairViews();
                    const bool ok = result.value("ok", false);
                    std::string summary = aiToolLabel(name) + (ok ? "：完成" : "：失败");
                    if (ok && name == "prefab_apply_operations" && arguments.contains("operations"))
                        summary += "（" + std::to_string(arguments["operations"].size()) + " 项操作，可撤销）";
                    if (!ok && result.contains("error")) {
                        const auto& error = result["error"];
                        summary += "\n" + (error.is_object() ? error.value("message", error.dump()) : error.dump());
                    }
                    aiMessage(*g_ai.active, "操作", summary);
                    ordered_json content = ordered_json::array();
                    if (result.contains("data") && result["data"].is_object() && result["data"].contains("content")) {
                        content = result["data"]["content"]; result["data"].erase("content");
                    }
                    content.push_back({{"type", "text"}, {"text", result.dump()}});
                    response = {{"content", content}, {"isError", !ok}};
                }
            }
        } catch (const std::exception& e) { response = aiFailure(e.what()); }
        if (!g_ai.waiting) {
            try { request->response.set_value(std::move(response)); } catch (const std::future_error&) {}
            if (g_ai.commands.editingFinished() && !g_ai.completionAnnounced) {
                announceAiCompletion(); g_ai.finishingReply = request;
            }
        }
    }
    bool finished = g_ai.simulated && g_ai.cancelling;
    for (const auto& event : g_ai.active->session.drainEvents()) {
        switch (event.kind) {
        case prefab_ai::EventKind::Text: if (!g_ai.commands.editingFinished()) aiMessage(*g_ai.active, "AI", event.text, true); break;
        case prefab_ai::EventKind::Error: if (!g_ai.commands.editingFinished()) aiMessage(*g_ai.active, "错误", event.text); break;
        case prefab_ai::EventKind::Status:
            if (g_ai.commands.editingFinished()) break;
            if (event.payload.is_object() && event.payload.contains("tool"))
                aiMessage(*g_ai.active, "状态", aiToolLabel(event.payload.value("tool", event.text)) +
                    (event.payload.value("state", "") == "running" ? "…" : "：已返回"));
            else aiMessage(*g_ai.active, "状态", event.text);
            break;
        case prefab_ai::EventKind::Models: {
            auto& pref = g_ai.preferences[g_ai.activeProvider]; pref.models.clear();
            if (event.payload.is_array()) for (const auto& item : event.payload) {
                prefab_ai::Model model; model.id = item.value("id", ""); model.label = item.value("label", model.id);
                model.defaultEffort = item.value("defaultEffort", "");
                if (item.contains("efforts") && item["efforts"].is_array()) model.efforts = item["efforts"].get<std::vector<std::string>>();
                if (!model.id.empty()) pref.models.push_back(std::move(model));
            }
            break;
        }
        case prefab_ai::EventKind::Done:
            if (!g_ai.commands.editingFinished()) {
                if (!event.text.empty()) aiMessage(*g_ai.active, "状态", event.text);
                if (!g_ai.discovering) aiMessage(*g_ai.active, "状态",
                    std::string(event.payload.value("success", false) ? "本轮已结束：" : "本轮已停止：") + aiLocalSummary() + "。");
            }
            finished = true; break;
        }
    }
    if (finished) {
        if (g_ai.waiting) { try { g_ai.waiting->response.set_value(aiFailure("任务已结束")); } catch (...) {} g_ai.waiting.reset(); }
        if (g_ai.bridge) g_ai.bridge->stop();
        g_ai.finishingReply.reset();
        g_ai.bridge.reset(); g_ai.commands.clear(); g_ai.target.reset(); g_ai.active = nullptr;
        g_ai.cancelling = g_ai.discovering = false;
        if (g_session && !g_session->workspaces.empty()) saveGuiState(*g_session->workspaces.front());
    }
}
bool startAi(AppState& st, bool discover, bool simulate = false) {
    if (g_ai.active) return false;
    auto& conversation = aiConversation(st);
    if (!discover && !st.editDocument->hasDocument()) { aiMessage(conversation, "错误", "请先打开或新建 Prefab"); return false; }
    std::error_code ec;
    const auto cwd = fs::absolute(u8path(st.prefabRoot), ec);
    if (ec || !fs::is_directory(cwd, ec)) { aiMessage(conversation, "错误", "预制列表根目录不存在"); return false; }
    if (!discover) {
        if (!conversation.input[0]) return false;
        for (const auto& view : g_session->workspaces) if (view->editDocument == st.editDocument) {
            finishMoveDrag(*view);
            if ((view->renameNodeId >= 0 && !commitNodeRename(*view)) || !view->inspectorUi.commitAll(*st.editDocument)) {
                aiMessage(conversation, "错误", "请先修正节点名称或属性草稿：" + view->inspectorUi.error);
                requestWorkspace("activate", view->workspaceId); return false;
            }
            view->inspectorUi.reset(); view->nodeMoveRequest = {};
        }
    }
    auto bridge = std::make_unique<prefab_ai::EditorBridge>();
    std::string error;
    if (!bridge->start(error)) { aiMessage(conversation, "错误", error); return false; }
    g_ai.bridge = std::move(bridge); g_ai.target = st.editDocument; g_ai.cwd = cwd.u8string();
    g_ai.targetWorkspace = st.workspaceId;
    g_ai.activeKey = aiConversationKey(st); g_ai.targetName = st.currentAbs.empty() ? st.currentName : st.currentAbs;
    g_ai.activeProvider = g_ai.provider; g_ai.discovering = discover; g_ai.cancelling = false; g_ai.simulated = simulate;
    g_ai.completionAnnounced = g_ai.finishStopSent = false; g_ai.finishAt = 0; g_ai.finishingReply.reset();
    std::vector<int> selected;
    for (const auto& node : st.selectedNodes) if (st.editDocument->objectToken(node.first) == node.second) selected.push_back(node.first);
    if (selected.empty() && st.selectedNodeId >= 0) selected.push_back(st.selectedNodeId);
    g_ai.commands.bind(st.editDocument, selected, g_ai.cwd);
    g_ai.commands.searchResources = [](const ordered_json& query) -> ordered_json {
        auto* view = aiTargetView();
        if (!view) throw std::runtime_error("目标文档已关闭");
        return view->inspectorUi.searchAssets(documentContextPath(*view), query);
    };
    g_ai.commands.captureScreenshot = [](const ordered_json&) -> ordered_json {
        auto* view = aiTargetView();
        if (!view) throw std::runtime_error("目标文档已关闭");
        if ((view->renderedRevision != view->editDocument->revision || view->previewInvalidated) && !renderPrefab(*view, view->currentAbs, true))
            throw std::runtime_error("最新修改渲染失败，不能返回旧截图");
        std::string png, error;
        if (view->lastImage.empty() || !pr::encodePngRgba(view->lastImage, png, error)) throw std::runtime_error("无法取得预览图：" + error);
        return {{"width", view->lastImage.width}, {"height", view->lastImage.height},
            {"content", ordered_json::array({{{"type", "image"}, {"mimeType", "image/png"}, {"data", aiBase64(png)}}})}};
    };
    auto& pref = g_ai.preferences[g_ai.provider];
    prefab_ai::SessionConfig config;
    config.provider = static_cast<prefab_ai::Provider>(g_ai.provider);
    config.exe = pref.executable.empty() ? prefab_ai::findProviderExecutable(config.provider) : pref.executable;
    config.cwd = g_ai.cwd; config.documentId = st.editDocument->identity(); config.model = pref.model; config.effort = pref.effort;
    wchar_t module[32768]{}; const auto length = GetModuleFileNameW(nullptr, module, 32768);
    config.bridgeExe = fs::path(std::wstring(module, length)).u8string();
    config.pipeName = g_ai.bridge->pipeName(); config.token = g_ai.bridge->token();
    std::string prompt;
    if (!discover) {
        prompt = "你正在 Prefab 编辑器中工作。用 prefab_editor 的工具读取并修改当前内存文档；优先处理所选节点，可调整当前文档中的相关节点。"
            "每次修改先读取最新 revision 和对象 token，并使用唯一 requestId。不要直接写文件、保存、执行命令或修改其他文档。"
            "操作分成合理的小批次。最后一批必须设置 finishEditing=true；如需修改后检查，检查完成后调用 prefab_finish_editing。无需修改也调用结束接口。结束后不要生成完成报告或总结，工具会显示本地结果。\n当前上下文：\n" +
            g_ai.commands.call("prefab_get_context", ordered_json::object()).dump() + "\n用户要求：\n" + conversation.input;
        aiMessage(conversation, "你", conversation.input);
    }
    g_ai.active = &conversation;
    const bool started = simulate || (discover ? conversation.session.discover(config, error) : conversation.session.start(config, prompt, error));
    if (!started) {
        aiMessage(conversation, "错误", error); g_ai.active = nullptr; g_ai.target.reset(); g_ai.commands.clear();
        g_ai.bridge->stop(); g_ai.bridge.reset(); return false;
    }
    if (!discover) conversation.input[0] = 0;
    pref.discoveredFor = config.exe + "|" + config.cwd;
    saveGuiState(st);
    return true;
}
bool aiTextField(const char* label, std::string& text) {
    std::vector<char> buffer(std::max<size_t>(4096, text.size() + 1024), 0);
    std::memcpy(buffer.data(), text.data(), text.size());
    if (!ImGui::InputText(label, buffer.data(), buffer.size())) return false;
    text = buffer.data(); return true;
}
void drawAiPanel(AppState& st) {
    auto& conversation = aiConversation(st);
    const bool busy = g_ai.active != nullptr;
    ImGui::BeginDisabled(busy);
    ImGui::SetNextItemWidth(-1);
    const char* names[] = {"kscc", "Codex", "Grok"};
    if (ImGui::Combo("##ai-provider", &g_ai.provider, names, 3)) saveGuiState(st);
    recordUiControl(st, "ai-provider");
    auto& pref = g_ai.preferences[g_ai.provider];
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##ai-model", pref.model.empty() ? "模型（CLI 默认）" : pref.model.c_str())) {
        if (ImGui::Selectable("CLI 默认（自动）", pref.model.empty())) { pref.model.clear(); pref.effort.clear(); saveGuiState(st); }
        for (const auto& model : pref.models) if (ImGui::Selectable(model.label.c_str(), model.id == pref.model)) {
            pref.model = model.id; pref.effort = model.defaultEffort; saveGuiState(st);
        }
        ImGui::EndCombo();
    }
    recordUiControl(st, "ai-model");
    for (const auto& model : pref.models) if (model.id == pref.model && !model.efforts.empty()) {
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##ai-effort", pref.effort.empty() ? "推理档位（默认）" : pref.effort.c_str())) {
            for (const auto& effort : model.efforts) if (ImGui::Selectable(effort.c_str(), pref.effort == effort)) { pref.effort = effort; saveGuiState(st); }
            ImGui::EndCombo();
        }
        recordUiControl(st, "ai-effort"); break;
    }
    if (ImGui::Button("刷新模型")) startAi(st, true);
    recordUiControl(st, "ai-refresh-models"); ImGui::SameLine();
    if (ImGui::Button("新对话")) { g_ai.conversations.erase(aiConversationKey(st)); ImGui::EndDisabled(); return; }
    recordUiControl(st, "ai-new-chat");
    if (ImGui::TreeNode("连接设置")) {
        ImGui::TextUnformatted("CLI 路径（留空自动查找）"); ImGui::SetNextItemWidth(-1);
        if (aiTextField("##ai-executable", pref.executable)) { pref.discoveredFor.clear(); saveGuiState(st); }
        recordUiControl(st, "ai-executable");
        ImGui::TextUnformatted("模型 ID（可手动输入）"); ImGui::SetNextItemWidth(-1);
        if (aiTextField("##ai-model-id", pref.model)) { pref.effort.clear(); saveGuiState(st); }
        recordUiControl(st, "ai-model-id"); ImGui::TreePop();
    }
    ImGui::EndDisabled();
    ImGui::TextWrapped("工作目录：%s", st.prefabRoot.c_str());
    ImGui::TextWrapped("目标：%s", st.currentName.empty() ? "请先打开或新建 Prefab" : st.currentName.c_str());
    if (st.selectedNodeId >= 0 && st.editDocument->validObject(st.selectedNodeId))
        ImGui::TextWrapped("所选：%s（%d 个）", st.editDocument->doc.arr[st.selectedNodeId].value("_name", "").c_str(), int(std::max<size_t>(1, st.selectedNodes.size())));
    else ImGui::TextDisabled("所选：整个 Prefab");
    if (busy) {
        ImGui::TextWrapped("%s：%s", g_ai.discovering ? "正在连接" : g_ai.commands.editingFinished() ? "编辑已完成，正在释放连接（可继续编辑）" : "正在处理", g_ai.targetName.c_str());
        if (ImGui::Button(g_ai.commands.editingFinished() ? "结束连接" : g_ai.cancelling ? "正在停止…" : "停止")) cancelAiTask();
        recordUiControl(st, "ai-stop");
        if (!g_ai.discovering && aiTargetView() && g_ai.target != st.editDocument) {
            ImGui::SameLine(); if (ImGui::Button("查看任务")) requestWorkspace("activate", aiTargetView()->workspaceId);
        }
    }
    ImGui::Separator();
    const float inputH = 86 * g_uiScale;
    const float historyH = std::max(40 * g_uiScale, ImGui::GetContentRegionAvail().y - inputH - ImGui::GetFrameHeightWithSpacing() - 8 * g_uiScale);
    ImGui::BeginChild("##ai-history", ImVec2(0, historyH));
    if (conversation.messages.empty()) ImGui::TextWrapped("描述希望修改的内容，例如：把选中的标题改成“背包”，字号设为 28。修改后由你保存。");
    for (size_t i = 0; i < conversation.messages.size(); ++i) {
        const auto& message = conversation.messages[i]; ImGui::PushID(int(i));
        ImGui::TextColored(ImColor(message.first == "错误" ? IM_COL32(245, 120, 100, 255) : palette::kTextDim), "%s", message.first.c_str());
        if (ImGui::BeginPopupContextItem("copy-message")) {
            if (ImGui::MenuItem("复制")) ImGui::SetClipboardText(message.second.c_str()); ImGui::EndPopup();
        }
        ImGui::TextWrapped("%s", message.second.c_str()); ImGui::Spacing(); ImGui::PopID();
    }
    if (conversation.scroll) { ImGui::SetScrollHereY(1); conversation.scroll = false; }
    ImGui::EndChild(); recordUiControl(st, "ai-history");
    ImGui::BeginDisabled(busy || !st.editDocument->hasDocument());
    const bool inputWasActive = ImGui::GetActiveID() == ImGui::GetID("##ai-input");
    ImGui::InputTextMultiline("##ai-input", conversation.input, sizeof(conversation.input), ImVec2(-1, inputH));
    recordUiControl(st, "ai-input");
    const bool sendKey = (inputWasActive || ImGui::IsItemActive()) && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Enter, false);
    if (ImGui::Button("发送") || sendKey) startAi(st, false);
    recordUiControl(st, "ai-send"); ImGui::SameLine(); ImGui::TextDisabled("Ctrl+Enter");
    ImGui::EndDisabled();
}
ordered_json aiTestReport() {
    ordered_json histories = ordered_json::object();
    for (const auto& entry : g_ai.conversations) {
        histories[entry.first] = ordered_json::array();
        for (const auto& item : entry.second->messages) histories[entry.first].push_back({{"role", item.first}, {"text", item.second}});
    }
    return {{"busy", g_ai.active != nullptr}, {"cwd", g_ai.cwd}, {"target", g_ai.targetName}, {"provider", g_ai.provider}, {"histories", histories},
        {"editingFinished", g_ai.commands.editingFinished()}, {"summary", g_ai.commands.summary()},
        {"context", g_ai.commands.editingFinished() ? g_ai.commands.completion() : g_ai.commands.document() ? g_ai.commands.call("prefab_get_context", ordered_json::object()) : ordered_json()}};
}
bool aiTestAction(AppState& st, const ordered_json& action, ordered_json& details, std::string& error) {
    const auto op = action.value("op", "");
    if (op.rfind("ai-", 0) != 0) return false;
    if (op == "ai-config") {
        g_ai.provider = std::clamp(action.value("provider", g_ai.provider), 0, 2);
        auto& pref = g_ai.preferences[g_ai.provider];
        if (action.contains("exe")) pref.executable = action.at("exe").get<std::string>();
        if (action.contains("model")) pref.model = action.at("model").get<std::string>();
        if (action.contains("effort")) pref.effort = action.at("effort").get<std::string>();
        st.aiPanelSelected = action.value("visible", true);
    } else if (op == "ai-prompt") std::snprintf(aiConversation(st).input, sizeof(AiConversation::input), "%s", action.value("text", "").c_str());
    else if (op == "ai-start" || op == "ai-test-begin") {
        if (op == "ai-test-begin" && !aiConversation(st).input[0]) std::strcpy(aiConversation(st).input, "测试编辑会话");
        details["started"] = startAi(st, action.value("discover", false), op == "ai-test-begin");
    } else if (op == "ai-stop" || op == "ai-test-end") { cancelAiTask(); pollAiTasks(); }
    else if (op == "ai-test-call") {
        auto arguments = action.value("args", ordered_json::object());
        const auto tool = action.value("tool", "prefab_get_context");
        if ((tool == "prefab_apply_operations" || tool == "prefab_finish_editing") && g_ai.commands.document()) {
            const auto& doc = *g_ai.commands.document();
            if (!arguments.contains("documentId")) arguments["documentId"] = doc.identity();
            if (!arguments.contains("expectedRevision")) arguments["expectedRevision"] = doc.revision;
            static int serial = 0;
            if (tool == "prefab_apply_operations" && !arguments.contains("requestId")) arguments["requestId"] = "gui-test-" + std::to_string(++serial);
            if (arguments.contains("operations")) for (auto& operation : arguments["operations"])
                for (const char* key : {"object", "node", "parent", "target", "component"})
                    if (operation.contains(key) && operation[key].is_object() && operation[key].contains("id") && !operation[key].contains("token"))
                        operation[key]["token"] = doc.objectToken(operation[key]["id"].get<int>());
        }
        details["result"] = g_ai.commands.call(tool, arguments);
        if (tool == "prefab_apply_operations" && details["result"].value("ok", false)) aiRepairViews();
        announceAiCompletion();
    } else if (op == "ai-test-text") {
        if (g_ai.active && !g_ai.commands.editingFinished()) aiMessage(*g_ai.active, "AI", action.value("text", ""));
    } else if (op != "ai-test-state") error = "unknown AI test action";
    details["ai"] = aiTestReport();
    details["document"] = st.editDocument->doc.arr;
    details["dirty"] = st.editDocument->dirty();
    details["selected"] = st.selectedNodeId;
    details["ai_busy"] = aiDocumentBusy(st);
    return true;
}
void shutdownAi() {
    cancelAiTask();
    if (g_ai.waiting) { try { g_ai.waiting->response.set_value(aiFailure("工具已关闭")); } catch (...) {} g_ai.waiting.reset(); }
    if (g_ai.bridge) g_ai.bridge->stop();
    g_ai.conversations.clear(); g_ai.active = nullptr; g_ai.target.reset(); g_ai.commands.clear(); g_ai.bridge.reset();
}
