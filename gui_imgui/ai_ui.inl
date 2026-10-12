// Included by main.cpp. Document operations remain on the GUI thread.
struct AiPreference {
    std::string executable, model, effort, discoveredFor, discoveryError;
    std::vector<prefab_ai::Model> models;
    std::unique_ptr<prefab_ai::AiSession> discovery;
};
struct AiMessage {
    uint64_t id = 0;
    std::string role, text, turnId, displayed;
    std::vector<char> buffer;
};
struct AiConversation {
    // Destroy the session/MCP children before the bridge.
    std::unique_ptr<prefab_ai::EditorBridge> bridge;
    prefab_ai::AiSession session;
    std::weak_ptr<inspector::EditDocument> document;
    std::string base, key, title = "新对话", input, plan, planDocument, connection, submitted;
    std::vector<AiMessage> messages;
    std::vector<std::string> skills;
    uint64_t nextMessage = 1;
    ImGuiID inputId = 0;
    bool reopenModelMenu = false;
    ImVec2 modelMenuPosition;
    int provider = 0;
    bool scroll = false, follow = true, unread = false, focusInput = false;
    float inputHeight = 0;
};
struct AiUiState {
    int provider = 0;
    prefab_ai::WorkMode mode = prefab_ai::WorkMode::Execute, activeMode = prefab_ai::WorkMode::Execute;
    prefab_ai::Permission permission = prefab_ai::Permission::AutoEdit, activePermission = prefab_ai::Permission::AutoEdit;
    bool ctrlEnter = false;
    AiPreference preferences[3];
    std::map<std::string, std::unique_ptr<AiConversation>> conversations;
    std::map<std::string, std::string> selectedConversations;
    std::string latestConnection[3];
    uint64_t nextConversation = 1, nextTurn = 1;
    std::vector<std::string> skillDirectories;
    prefab_ai::SkillCatalog catalog;
    std::vector<prefab_ai::SkillEntry> skills;
    bool skillsDirty = true;
    std::string skillSearch, directoryInput;
    prefab_ai::EditorCommands commands;
    AiConversation* active = nullptr;
    std::shared_ptr<inspector::EditDocument> target;
    std::string targetName, cwd, activeKey, turnId, status;
    int activeProvider = 0;
    uint64_t targetWorkspace = 0;
    bool cancelling = false, simulated = false, simulatedDone = false, simulatedSuccess = true;
    std::shared_ptr<prefab_ai::BridgeRequest> waiting, finishingReply, approvalRequest, questionRequest;
    bool completionAnnounced = false, finishStopSent = false;
    ULONGLONG finishAt = 0;
    ordered_json approval, question;
    std::map<std::string, std::string> answers;
    std::string nativeQuestionId;
} g_ai;

bool aiReadOnlyTurn() {
    return g_ai.activeMode != prefab_ai::WorkMode::Execute || g_ai.activePermission == prefab_ai::Permission::ReadOnly;
}
bool aiStopAfterEditing() {
    return !aiReadOnlyTurn() && g_ai.commands.editingFinished() && g_ai.commands.hasEdits();
}
bool aiDocumentBusy(const AppState& st) {
    return g_ai.active && !aiReadOnlyTurn() && !g_ai.commands.editingFinished() && g_ai.target == st.editDocument;
}
void aiMessage(AiConversation& conversation, const std::string& role, const std::string& text, bool delta = false) {
    if (delta && !conversation.messages.empty() && conversation.messages.back().role == role && conversation.messages.back().turnId == g_ai.turnId)
        conversation.messages.back().text += text;
    else {
        AiMessage message; message.id = conversation.nextMessage++; message.role = role; message.text = text; message.turnId = g_ai.turnId;
        conversation.messages.push_back(std::move(message));
    }
    conversation.scroll = true;
}
void aiSetDraft(AiConversation& conversation, std::string text) {
    conversation.input = std::move(text);
    if (conversation.inputId) if (auto* state = ImGui::GetInputTextState(conversation.inputId)) state->ReloadUserBufAndMoveToEnd();
}
std::string aiConversationBase(const AppState& st) {
    return st.editDocument->identity() + "|" + std::to_string(g_ai.provider) + "|" + workspacePathKey(st.prefabRoot) + "|" + g_ai.preferences[g_ai.provider].executable;
}
AiConversation& aiNewConversation(const AppState& st) {
    const auto base = aiConversationBase(st), key = base + "|chat=" + std::to_string(g_ai.nextConversation++);
    auto conversation = std::make_unique<AiConversation>(); conversation->base = base; conversation->key = key;
    conversation->document = st.editDocument; conversation->focusInput = true; conversation->provider = g_ai.provider;
    auto* result = conversation.get(); g_ai.conversations[key] = std::move(conversation); g_ai.selectedConversations[base] = key;
    return *result;
}
AiConversation& aiConversation(const AppState& st) {
    const auto base = aiConversationBase(st);
    auto found = g_ai.selectedConversations.find(base);
    if (found != g_ai.selectedConversations.end()) {
        auto item = g_ai.conversations.find(found->second);
        if (item != g_ai.conversations.end()) return *item->second;
    }
    const auto suffix = base.substr(base.find('|'));
    for (auto& item : g_ai.conversations) if (item.second->document.lock() == st.editDocument && item.second->base.substr(item.second->base.find('|')) == suffix) {
        const auto oldBase = item.second->base;
        auto selected = g_ai.selectedConversations.find(oldBase);
        const auto selectedKey = selected == g_ai.selectedConversations.end() ? item.first : selected->second;
        for (auto& existing : g_ai.conversations) if (existing.second->base == oldBase) existing.second->base = base;
        g_ai.selectedConversations[base] = selectedKey; return *g_ai.conversations.at(selectedKey);
    }
    return aiNewConversation(st);
}
ordered_json aiPreferences() {
    ordered_json choices = ordered_json::array();
    for (const auto& p : g_ai.preferences) choices.push_back({{"executable", p.executable}, {"model", p.model}, {"effort", p.effort}});
    return {{"provider", g_ai.provider}, {"providers", choices}, {"mode", int(g_ai.mode)}, {"permission", int(g_ai.permission)}, {"ctrlEnter", g_ai.ctrlEnter}, {"skillDirectories", g_ai.skillDirectories}};
}
void loadAiPreferences(const ordered_json& value) {
    if (!value.is_object()) return;
    auto number = [&](const char* key, int def) { return value.contains(key) && value[key].is_number_integer() ? std::clamp(value[key].get<int>(), 0, 2) : def; };
    g_ai.provider = number("provider", 0); g_ai.mode = static_cast<prefab_ai::WorkMode>(number("mode", 2));
    // 权限选择已从 AI 编辑器工具栏移除，始终使用当前预制自动编辑。
    // 读取旧状态时也统一迁移，避免界面显示固定文案但实际仍处于只读或确认模式。
    g_ai.permission = prefab_ai::Permission::AutoEdit;
    if (value.contains("ctrlEnter") && value["ctrlEnter"].is_boolean()) g_ai.ctrlEnter = value["ctrlEnter"].get<bool>();
    if (value.contains("skillDirectories") && value["skillDirectories"].is_array())
        for (const auto& path : value["skillDirectories"]) if (path.is_string()) g_ai.skillDirectories.push_back(path.get<std::string>());
    if (!value.contains("providers") || !value["providers"].is_array()) return;
    for (size_t i = 0; i < std::min<size_t>(3, value["providers"].size()); ++i) {
        const auto& p = value["providers"][i]; if (!p.is_object()) continue;
        auto read = [&](const char* key, std::string& out) { if (p.contains(key) && p[key].is_string()) out = p[key].get<std::string>(); };
        read("executable", g_ai.preferences[i].executable); read("model", g_ai.preferences[i].model); read("effort", g_ai.preferences[i].effort);
    }
}
#include "ai_ui_helpers.inl"

ordered_json aiFailure(const std::string& message) {
    return {{"content", ordered_json::array({{{"type", "text"}, {"text", message}}})}, {"isError", true}};
}
ordered_json aiToolResponse(ordered_json result) {
    ordered_json content = ordered_json::array();
    if (result.contains("data") && result["data"].is_object() && result["data"].contains("content")) {
        content = result["data"]["content"]; result["data"].erase("content");
    }
    const bool ok = result.value("ok", false); content.push_back({{"type", "text"}, {"text", result.dump()}});
    return {{"content", content}, {"isError", !ok}};
}
void aiReply(const std::shared_ptr<prefab_ai::BridgeRequest>& request, ordered_json response) {
    if (request) {
        request->waitingForUser = false;
        try { request->response.set_value(std::move(response)); } catch (const std::future_error&) {}
    }
}
void cancelAiTask() {
    if (!g_ai.active || g_ai.cancelling) return;
    g_ai.cancelling = true;
    aiReply(g_ai.approvalRequest, aiFailure("用户已停止任务")); g_ai.approvalRequest.reset(); g_ai.approval = {};
    aiReply(g_ai.questionRequest, aiFailure("用户已停止任务")); g_ai.questionRequest.reset(); g_ai.question = {};
    g_ai.nativeQuestionId.clear(); g_ai.answers.clear();
    if (g_ai.commands.editingFinished()) g_ai.active->session.finishEditing(); else g_ai.active->session.cancel();
    g_ai.status = "正在停止；已完成的修改保留，可撤销。";
}
void announceAiCompletion() {
    if (!g_ai.active || !aiStopAfterEditing() || g_ai.completionAnnounced) return;
    g_ai.completionAnnounced = true; g_ai.finishAt = GetTickCount64();
    aiMessage(*g_ai.active, "完成", "编辑已完成：" + aiLocalSummary() + "。" + (g_ai.target && g_ai.target->dirty() ? "当前有未保存修改，可保存或撤销。" : "当前无未保存修改。"));
}
void aiRecordTool(const std::string& name, const ordered_json& arguments, const ordered_json& result) {
    const bool ok = result.value("ok", false);
    std::string summary = aiToolLabel(name) + (ok ? "：完成" : "：失败");
    if (ok && name == "prefab_apply_operations" && arguments.contains("operations")) summary += "（" + std::to_string(arguments["operations"].size()) + " 项操作，可撤销）";
    if (!ok && result.contains("error")) summary += "\n" + result["error"].value("message", result["error"].dump());
    if (g_ai.active) aiMessage(*g_ai.active, "操作", summary);
}
void aiAfterTool(const std::string& name, const ordered_json& args, ordered_json result, const std::shared_ptr<prefab_ai::BridgeRequest>& request = nullptr) {
    if (name == "prefab_apply_operations" && result.value("ok", false)) aiRepairViews();
    aiRecordTool(name, args, result); aiReply(request, aiToolResponse(std::move(result)));
    if (aiStopAfterEditing() && !g_ai.completionAnnounced) { announceAiCompletion(); g_ai.finishingReply = request; }
}
ordered_json aiApprove(bool allow) {
    if (g_ai.approval.empty()) return {{"ok", false}, {"error", {{"code", "no_approval"}, {"message", "没有待确认修改"}}}};
    const auto args = g_ai.approval; auto request = g_ai.approvalRequest; g_ai.approvalRequest.reset(); g_ai.approval = {};
    ordered_json result;
    if (!allow || g_ai.cancelling || (request && request->cancelled)) result = {{"ok", false}, {"error", {{"code", "user_rejected"}, {"message", "用户拒绝了这批修改"}}}};
    else result = g_ai.commands.approve(args);
    aiAfterTool("prefab_apply_operations", args, result, request); return result;
}
void aiAnswerQuestion() {
    if (g_ai.question.empty() || !g_ai.active) return;
    ordered_json answers = ordered_json::object(); std::string displayed;
    for (const auto& answer : g_ai.answers) { answers[answer.first] = {{"answers", ordered_json::array({answer.second})}}; if (!displayed.empty()) displayed += "\n"; displayed += answer.second; }
    bool replied = true;
    if (!g_ai.nativeQuestionId.empty()) replied = g_ai.active->session.replyQuestion(g_ai.nativeQuestionId, answers);
    else if (!g_ai.questionRequest || !g_ai.questionRequest->cancelled) aiReply(g_ai.questionRequest, aiToolResponse({{"ok", true}, {"answer", displayed}, {"turnId", g_ai.turnId}}));
    else replied = false;
    if (replied) aiMessage(*g_ai.active, "你", displayed); else aiMessage(*g_ai.active, "错误", "问题已失效，回答未发送。");
    g_ai.questionRequest.reset(); g_ai.nativeQuestionId.clear(); g_ai.question = {}; g_ai.answers.clear();
}
bool aiPauseTool(const std::string& name, const ordered_json& args, const ordered_json& result, const std::shared_ptr<prefab_ai::BridgeRequest>& request = nullptr) {
    if (result.value("ok", false) || !result.contains("error")) return false;
    const auto code = result["error"].value("code", "");
    if (code == "approval_required") {
        g_ai.approval = args; g_ai.approvalRequest = request;
        if (request) request->waitingForUser = true;
        if (g_ai.active) g_ai.active->session.setWaitingForUser(true);
        return true;
    }
    if (code == "user_input_required") {
        ordered_json options = ordered_json::array();
        for (const auto& option : args.value("options", ordered_json::array())) options.push_back({{"label", option}, {"description", ""}});
        g_ai.question = {{"questions", ordered_json::array({{{"id", "answer"}, {"question", args.value("question", "")}, {"options", options}}})}};
        g_ai.answers.clear(); g_ai.nativeQuestionId.clear(); g_ai.questionRequest = request;
        if (request) request->waitingForUser = true;
        if (g_ai.active) g_ai.active->session.setWaitingForUser(true);
        return true;
    }
    return false;
}
void aiUpdateModels(AiPreference& pref, const ordered_json& payload) {
    if (!payload.is_array()) return;
    pref.models.clear();
    for (const auto& item : payload) {
        prefab_ai::Model model; model.id = item.value("id", ""); model.label = item.value("label", model.id); model.defaultEffort = item.value("defaultEffort", "");
        if (item.contains("efforts") && item["efforts"].is_array()) model.efforts = item["efforts"].get<std::vector<std::string>>();
        if (!model.id.empty()) pref.models.push_back(std::move(model));
    }
}
void aiDiscover(AppState& st, bool force = false) {
    auto& pref = g_ai.preferences[g_ai.provider]; if (pref.discovery && pref.discovery->busy()) return;
    prefab_ai::SessionConfig config; config.provider = static_cast<prefab_ai::Provider>(g_ai.provider);
    config.exe = pref.executable.empty() ? prefab_ai::findProviderExecutable(config.provider) : pref.executable;
    std::error_code ec; config.cwd = fs::absolute(u8path(st.prefabRoot), ec).u8string();
    const auto key = config.exe + "|" + config.cwd;
    if (!force && (std::getenv("PREFAB_AI_DISABLE_DISCOVERY") || key == pref.discoveredFor)) return;
    pref.discoveredFor = key; pref.discoveryError.clear();
    if (!pref.discovery) pref.discovery = std::make_unique<prefab_ai::AiSession>();
    pref.discovery->discover(config, pref.discoveryError);
}
ordered_json aiColorValue(const uint8_t* pixel) {
    char hex[8]; std::snprintf(hex, sizeof(hex), "#%02X%02X%02X%02X", pixel[0], pixel[1], pixel[2], pixel[3]);
    return {{"rgb", {pixel[0], pixel[1], pixel[2]}}, {"hex", hex}, {"alpha", pixel[3]}};
}
ordered_json aiImageColors(const pr::Image& image, const ordered_json* sample = nullptr) {
    ordered_json out = ordered_json::object();
    if (image.empty()) return out;
    auto point = [&](int x, int y) { x = std::clamp(x, 0, image.width - 1); y = std::clamp(y, 0, image.height - 1); return aiColorValue(image.at(x, y)); };
    out["center"] = point(image.width / 2, image.height / 2);
    if (sample && sample->is_object()) {
        const double x = std::clamp(sample->value("x", 0.5), 0.0, 1.0), y = std::clamp(sample->value("y", 0.5), 0.0, 1.0);
        out["sample"] = point(static_cast<int>(std::round(x * (image.width - 1))), static_cast<int>(std::round(y * (image.height - 1))));
    }
    uint64_t sums[4] = {}, count = 0; std::map<std::tuple<int, int, int>, uint64_t> histogram;
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const auto* p = image.at(x, y); if (!p[3]) continue;
        for (int c = 0; c < 4; ++c) sums[c] += p[c]; ++count;
        ++histogram[{p[0], p[1], p[2]}];
    }
    if (count) {
        uint8_t average[4] = {static_cast<uint8_t>(sums[0] / count), static_cast<uint8_t>(sums[1] / count), static_cast<uint8_t>(sums[2] / count), static_cast<uint8_t>(sums[3] / count)};
        out["opaquePixelCount"] = count; out["average"] = aiColorValue(average);
        auto dominant = std::max_element(histogram.begin(), histogram.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
        uint8_t main[4] = {static_cast<uint8_t>(std::get<0>(dominant->first)), static_cast<uint8_t>(std::get<1>(dominant->first)), static_cast<uint8_t>(std::get<2>(dominant->first)), 255};
        out["dominant"] = aiColorValue(main); out["dominantPixelCount"] = dominant->second;
    }
    return out;
}
int aiResolveNode(const AppState& view, const ordered_json& value) {
    if (!value.is_object() || !value.contains("id") || !value.contains("token")) throw std::runtime_error("节点引用必须包含 id 和 token");
    const int id = value.at("id").get<int>();
    if (!view.editDocument->validObject(id) || !isNode(view.editDocument->doc.arr[id]) || view.editDocument->objectToken(id) != value.at("token").get<uint64_t>()) throw std::runtime_error("节点引用已失效，请重新读取节点树");
    return id;
}
ordered_json aiNodeVisualResult(AppState& view, int id, const ordered_json& args, bool includeImage) {
    if (!view.previewTree || view.renderedRevision != view.editDocument->revision || view.previewInvalidated)
        if (!renderPrefab(view, view.currentAbs, true)) throw std::runtime_error("最新预览渲染失败");
    if (!ensurePreviewPixels(view)) throw std::runtime_error("无法取得预览图：GPU 画面读取失败");
    if (view.lastImage.empty()) throw std::runtime_error("无法取得预览图：渲染结果为空");
    const auto rectIt = view.lastNodeRects.find(id); if (rectIt == view.lastNodeRects.end()) throw std::runtime_error("节点没有可见的渲染区域");
    const auto rect = rectIt->second; auto displayed = pr::cropImage(view.lastImage, rect.x0, rect.y0, rect.x1 + 1, rect.y1 + 1);
    const double outputScale = std::clamp(args.value("scale", 1.0), 0.1, 4.0);
    if (std::abs(outputScale - 1.0) > 1e-9) displayed = pr::resizeBilinear(displayed, std::max(1, static_cast<int>(std::round(displayed.width * outputScale))), std::max(1, static_cast<int>(std::round(displayed.height * outputScale))));
    std::string png, error; if (!pr::encodePngRgba(displayed, png, error)) throw std::runtime_error("节点截图编码失败：" + error);
    ordered_json out = {{"node", { {"id", id}, {"name", view.editDocument->doc.arr[id].value("_name", "")}, {"path", nodePath(view.editDocument->doc.arr, id)} }},
                        {"bounds", {{"x", rect.x0}, {"y", rect.y0}, {"width", displayed.width}, {"height", displayed.height}}},
                        {"displayColors", aiImageColors(displayed, args.contains("sample") ? &args["sample"] : nullptr)}};
    if (includeImage) out["content"] = ordered_json::array({{{"type", "image"}, {"mimeType", "image/png"}, {"data", aiBase64(png)}}});
    auto* node = view.previewTree->byIdx.at(id); auto* sprite = node->getEnabledComponent("cc.Sprite");
    if (sprite && sprite->json().contains("_spriteFrame") && sprite->json()["_spriteFrame"].is_object()) {
        const auto uuid = sprite->json()["_spriteFrame"].value("__uuid__", ""); auto index = pr::AssetIndex::forPrefab(documentContextPath(view)); pr::AtlasCache atlas(*index); const auto* meta = index->resolveSpriteFrame(uuid);
        if (meta) { pr::Image raw; if (atlas.getSpriteImage(*meta, raw)) { std::string rawPng; if (pr::encodePngRgba(raw, rawPng, error)) { out["source"] = {{"available", true}, {"uuid", uuid}, {"frame", meta->sprite}, {"texturePath", pr::spriteTexturePath(*index, *meta)}, {"width", raw.width}, {"height", raw.height}, {"colors", aiImageColors(raw)}, {"content", ordered_json::array({{{"type", "image"}, {"mimeType", "image/png"}, {"data", aiBase64(rawPng)}}})}}; } } }
        if (!out.contains("source")) out["source"] = {{"available", false}, {"reason", meta ? "SpriteFrame 贴图无法解码" : "SpriteFrame UUID 无法解析"}};
    } else out["source"] = {{"available", false}, {"reason", "节点没有可解析的 cc.Sprite SpriteFrame"}};
    return out;
}
void pollAiTasks() {
    for (auto& pref : g_ai.preferences) if (pref.discovery) for (const auto& event : pref.discovery->drainEvents()) {
        if (event.kind == prefab_ai::EventKind::Models) aiUpdateModels(pref, event.payload);
        if (event.kind == prefab_ai::EventKind::Error) pref.discoveryError = event.text;
    }
    for (auto& entry : g_ai.conversations) if (entry.second.get() != g_ai.active && entry.second->bridge) {
        for (int n = 0; n < 8; ++n) {
            auto request = entry.second->bridge->takeRequest(); if (!request) break;
            aiReply(request, request->request.value("method", "") == "tools/list" ? ordered_json{{"tools", prefab_ai::editorToolSchemas()}} : aiFailure("当前没有活动轮次，请勿重放旧请求"));
        }
        bool hasView = false;
        if (g_session) for (const auto& view : g_session->workspaces) if (view->editDocument == entry.second->document.lock()) { hasView = true; break; }
        const auto selected = g_ai.selectedConversations.find(entry.second->base);
        const auto& latest = g_ai.latestConnection[entry.second->provider];
        if ((!hasView || (!latest.empty() && latest != entry.first) || (selected != g_ai.selectedConversations.end() && selected->second != entry.first)) && entry.second->session.connected()) entry.second->session.disconnect();
    }
    if (!g_ai.active) return;
    g_ai.active->session.setWaitingForUser(!g_ai.approval.empty() || !g_ai.question.empty());
    if (aiStopAfterEditing()) {
        announceAiCompletion();
        if (!g_ai.finishStopSent && g_ai.finishingReply && (g_ai.finishingReply->responseDelivered || g_ai.finishingReply->cancelled || GetTickCount64() - g_ai.finishAt >= 3000)) {
            g_ai.active->session.finishEditing(); g_ai.finishStopSent = true; g_ai.finishingReply.reset();
        }
    }
    if (!aiTargetView() || (g_session && g_session->exitRequested)) cancelAiTask();
    if (g_ai.approvalRequest && g_ai.approvalRequest->cancelled) { g_ai.approvalRequest.reset(); g_ai.approval = {}; }
    if (g_ai.questionRequest && g_ai.questionRequest->cancelled) { g_ai.questionRequest.reset(); g_ai.question = {}; g_ai.answers.clear(); }
    auto request = g_ai.waiting ? g_ai.waiting : (g_ai.active->bridge ? g_ai.active->bridge->takeRequest() : nullptr);
    if (request) {
        g_ai.waiting.reset();
        try {
            const auto method = request->request.value("method", std::string());
            if (request->cancelled || g_ai.cancelling) aiReply(request, aiFailure("任务已停止"));
            else if (method == "tools/list") aiReply(request, {{"tools", prefab_ai::editorToolSchemas()}});
            else if (method != "tools/call" || !g_ai.target) aiReply(request, aiFailure("没有可编辑的任务文档"));
            else {
                const auto& params = request->request.at("params"); const auto name = params.at("name").get<std::string>();
                const auto args = params.value("arguments", ordered_json::object());
                if ((!g_ai.approval.empty() && name == "prefab_apply_operations") || (!g_ai.question.empty() && name == "prefab_ask_user")) aiReply(request, aiFailure("请先等待用户完成当前确认"));
                else {
                    auto result = g_ai.commands.call(name, args);
                    if (result.contains("data") && result["data"].is_object() && result["data"].value("loading", false)) g_ai.waiting = request;
                    else if (!aiPauseTool(name, args, result, request)) aiAfterTool(name, args, std::move(result), request);
                }
            }
        } catch (const std::exception& e) { aiReply(request, aiFailure(e.what())); }
    }
    bool finished = g_ai.simulated && (g_ai.cancelling || g_ai.simulatedDone), success = g_ai.simulatedDone && g_ai.simulatedSuccess && !g_ai.cancelling;
    for (const auto& event : g_ai.active->session.drainEvents()) {
        if (!event.turnId.empty() && event.turnId != g_ai.turnId) continue;
        switch (event.kind) {
        case prefab_ai::EventKind::Text: if (!aiStopAfterEditing()) aiMessage(*g_ai.active, "AI", event.text, true); break;
        case prefab_ai::EventKind::Error: aiMessage(*g_ai.active, "错误", event.text); break;
        case prefab_ai::EventKind::Status: g_ai.status = event.payload.is_object() && event.payload.contains("tool") ? aiToolLabel(event.payload.value("tool", event.text)) + "…" : event.text; break;
        case prefab_ai::EventKind::Connection: g_ai.active->connection = event.text; g_ai.status = event.text; break;
        case prefab_ai::EventKind::Models: aiUpdateModels(g_ai.preferences[g_ai.activeProvider], event.payload); break;
        case prefab_ai::EventKind::Question:
            if (!g_ai.question.empty()) g_ai.active->session.replyQuestion(event.payload.value("requestId", ""), ordered_json::object());
            else { g_ai.question = event.payload; g_ai.nativeQuestionId = event.payload.value("requestId", ""); g_ai.answers.clear(); }
            break;
        case prefab_ai::EventKind::Done: finished = true; success = event.payload.value("success", false); break;
        }
    }
    if (finished) {
        if (!success && !g_ai.cancelling && g_ai.active->input.empty()) {
            aiSetDraft(*g_ai.active, g_ai.active->submitted);
            aiMessage(*g_ai.active, "状态", "本轮未完成，已恢复发送内容；可修改后重新发送。已完成的修改仍保留。");
        }
        if (success && g_ai.activeMode == prefab_ai::WorkMode::Plan) {
            std::string plan; for (const auto& message : g_ai.active->messages) if (message.turnId == g_ai.turnId && message.role == "AI") { if (!plan.empty()) plan += "\n"; plan += message.text; }
            if (!plan.empty()) { g_ai.active->plan = plan; g_ai.active->planDocument = g_ai.target->identity(); }
        }
        if (!g_ai.completionAnnounced && !aiReadOnlyTurn()) aiMessage(*g_ai.active, "完成", std::string(success ? "本轮已结束：" : "本轮已停止：") + aiLocalSummary() + "。");
        aiReply(g_ai.waiting, aiFailure("任务已结束")); aiReply(g_ai.approvalRequest, aiFailure("任务已结束")); aiReply(g_ai.questionRequest, aiFailure("任务已结束"));
        g_ai.waiting.reset(); g_ai.approvalRequest.reset(); g_ai.questionRequest.reset(); g_ai.finishingReply.reset();
        g_ai.approval = {}; g_ai.question = {}; g_ai.answers.clear(); g_ai.nativeQuestionId.clear();
        g_ai.commands.clear(); g_ai.target.reset(); g_ai.active = nullptr; g_ai.cancelling = false; g_ai.simulatedDone = false; g_ai.status.clear();
        if (g_session && !g_session->workspaces.empty()) saveGuiState(*g_session->workspaces.front());
    }
}
bool startAi(AppState& st, bool discover, bool simulate = false) {
    if (discover) { aiDiscover(st, true); return true; }
    if (g_ai.active) return false;
    auto& conversation = aiConversation(st);
    if (!st.editDocument->hasDocument()) { aiMessage(conversation, "错误", "请先打开或新建 Prefab"); return false; }
    if (conversation.input.find_first_not_of(" \t\r\n") == std::string::npos) return false;
    std::error_code ec; const auto cwd = fs::absolute(u8path(st.prefabRoot), ec);
    if (ec || !fs::is_directory(cwd, ec)) { aiMessage(conversation, "错误", "预制列表根目录不存在"); return false; }
    std::vector<prefab_ai::SkillEntry> skills; std::string error;
    if (!prefab_ai::SkillCatalog::load(conversation.skills, skills, error)) { aiMessage(conversation, "错误", error); return false; }
    for (const auto& view : g_session->workspaces) if (view->editDocument == st.editDocument) {
        finishMoveDrag(*view);
        if ((view->renameNodeId >= 0 && !commitNodeRename(*view)) || !view->inspectorUi.commitAll(*st.editDocument)) {
            aiMessage(conversation, "错误", "请先修正节点名称或属性草稿：" + view->inspectorUi.error); requestWorkspace("activate", view->workspaceId); return false;
        }
        view->inspectorUi.reset(); view->nodeMoveRequest = {};
    }
    if (!conversation.bridge) {
        auto bridge = std::make_unique<prefab_ai::EditorBridge>();
        if (!bridge->start(error)) { aiMessage(conversation, "错误", error); return false; }
        conversation.bridge = std::move(bridge);
    }
    // Drain old queued requests before issuing the next lease.
    for (int n = 0; n < 64; ++n) {
        auto old = conversation.bridge->takeRequest(); if (!old) break;
        aiReply(old, old->request.value("method", "") == "tools/list" ? ordered_json{{"tools", prefab_ai::editorToolSchemas()}} : aiFailure("旧轮次已结束，请读取新上下文"));
    }
    g_ai.target = st.editDocument; g_ai.cwd = cwd.u8string(); g_ai.targetWorkspace = st.workspaceId;
    g_ai.activeKey = conversation.key; g_ai.targetName = st.currentAbs.empty() ? st.currentName : st.currentAbs;
    g_ai.turnId = std::to_string(GetCurrentProcessId()) + ":" + std::to_string(g_ai.nextTurn++);
    g_ai.activeProvider = g_ai.provider; g_ai.activeMode = g_ai.mode; g_ai.activePermission = g_ai.permission;
    g_ai.cancelling = false; g_ai.simulated = simulate; g_ai.simulatedDone = false; g_ai.simulatedSuccess = true;
    g_ai.completionAnnounced = g_ai.finishStopSent = false; g_ai.finishAt = 0; g_ai.finishingReply.reset();
    std::vector<int> selected;
    for (const auto& node : st.selectedNodes) if (st.editDocument->objectToken(node.first) == node.second) selected.push_back(node.first);
    if (selected.empty() && st.selectedNodeId >= 0) selected.push_back(st.selectedNodeId);
    g_ai.commands.bind(st.editDocument, selected, g_ai.cwd); g_ai.commands.configureTurn(g_ai.turnId, g_ai.activeMode, g_ai.activePermission, skills);
    g_ai.commands.searchResources = [](const ordered_json& query) -> ordered_json {
        auto* view = aiTargetView(); if (!view) throw std::runtime_error("目标文档已关闭"); return view->inspectorUi.searchAssets(documentContextPath(*view), query);
    };
    g_ai.commands.captureScreenshot = [](const ordered_json&) -> ordered_json {
        auto* view = aiTargetView(); if (!view) throw std::runtime_error("目标文档已关闭");
        if ((view->renderedRevision != view->editDocument->revision || view->previewInvalidated) && !renderPrefab(*view, view->currentAbs, true)) throw std::runtime_error("最新修改渲染失败，不能返回旧截图");
        if (!ensurePreviewPixels(*view)) throw std::runtime_error("无法取得预览图：GPU 画面读取失败");
        if (view->lastImage.empty()) throw std::runtime_error("无法取得预览图：渲染结果为空");
        std::string png, error; if (view->lastImage.empty() || !pr::encodePngRgba(view->lastImage, png, error)) throw std::runtime_error("无法取得预览图：" + error);
        return {{"width", view->lastImage.width}, {"height", view->lastImage.height}, {"content", ordered_json::array({{{"type", "image"}, {"mimeType", "image/png"}, {"data", aiBase64(png)}}})}};
    };
    g_ai.commands.captureNodeScreenshot = [](const ordered_json& args) -> ordered_json {
        auto* view = aiTargetView(); if (!view) throw std::runtime_error("目标文档已关闭");
        const int id = aiResolveNode(*view, args.at("object"));
        return aiNodeVisualResult(*view, id, args, true);
    };
    g_ai.commands.inspectNodeVisual = [](const ordered_json& args) -> ordered_json {
        auto* view = aiTargetView(); if (!view) throw std::runtime_error("目标文档已关闭");
        const int id = aiResolveNode(*view, args.at("object"));
        return aiNodeVisualResult(*view, id, args, false);
    };
    auto& pref = g_ai.preferences[g_ai.provider]; prefab_ai::SessionConfig config;
    config.provider = static_cast<prefab_ai::Provider>(g_ai.provider); config.exe = pref.executable.empty() ? prefab_ai::findProviderExecutable(config.provider) : pref.executable;
    config.cwd = g_ai.cwd; config.documentId = st.editDocument->identity(); config.model = pref.model; config.effort = pref.effort; config.turnId = g_ai.turnId; config.readOnlyTurn = aiReadOnlyTurn();
    wchar_t module[32768]{}; const auto length = GetModuleFileNameW(nullptr, module, 32768); config.bridgeExe = fs::path(std::wstring(module, length)).u8string();
    config.pipeName = conversation.bridge->pipeName(); config.token = conversation.bridge->token();
    config.instructions = "本轮 turnId=" + g_ai.turnId + "。每次工具请求携带该 turnId，不能沿用旧轮次。模式=" + std::string(prefab_ai::workModeName(g_ai.activeMode)) + "，权限=" + std::string(prefab_ai::permissionName(g_ai.activePermission)) + "。每次修改读取最新 revision 和对象 token；用唯一 requestId。";
    config.instructions += config.readOnlyTurn ? "本轮只读，请完整回答或输出计划，不要调用写入工具或 finish_editing；正常结束回复。" : "执行模式允许编辑，但先按用户意图处理：提问、解释或查看信息时，读取上下文后完整回答，不要调用 finish_editing。只有用户要求修改时才用编辑器工具修改当前内存预制，不要直接写文件或运行命令。实际修改后的最后一批设置 finishEditing=true，或检查完成后调用 prefab_finish_editing；已有修改时不再生成完成报告，由编辑器显示本地摘要。如果本轮没有修改，则仍需完整回答问题或解释无需修改的原因，正常结束回复。";
    config.instructions += "视觉问题调用 prefab_capture_node_screenshot；精确 RGB/HEX 或贴图颜色调用 prefab_inspect_node_visual，不要凭截图目测色值。Toggle 等运行时行为检查先读取 context.boundScripts，再用 prefab_search_bound_script 查询绑定脚本；没有脚本证据时只能标为待代码确认，不要把静态字段直接判错。需要用户补充时调用 prefab_ask_user。当前技能仅可使用预制工具、绑定脚本只读搜索和技能文本读取，不提供脚本执行、外部服务或插件执行能力。上一轮技能选择已失效，仅采用下列当前技能。\n";
    for (const auto& skill : skills) config.instructions += "\n当前技能：" + skill.name + "\n技能路径：" + skill.path + "\n" + skill.instructions + "\n";
    const std::string prompt = "当前上下文：\n" + g_ai.commands.call("prefab_get_context", ordered_json::object()).dump() + "\n用户要求：\n" + conversation.input;
    g_ai.active = &conversation;
    if (!simulate && !conversation.session.start(config, prompt, error)) { aiMessage(conversation, "错误", error); g_ai.active = nullptr; g_ai.target.reset(); g_ai.commands.clear(); return false; }
    g_ai.latestConnection[g_ai.provider] = conversation.key;
    if (conversation.messages.empty()) conversation.title = conversation.input.substr(0, conversation.input.find('\n'));
    conversation.submitted = conversation.input;
    aiMessage(conversation, "你", conversation.input); aiSetDraft(conversation, ""); conversation.focusInput = true;
    conversation.follow = true; conversation.scroll = true; g_ai.status = "正在处理…"; saveGuiState(st); return true;
}
#include "ai_chat_ui.inl"
#include "ai_test_ui.inl"
void shutdownAi() {
    cancelAiTask(); aiReply(g_ai.waiting, aiFailure("工具已关闭")); g_ai.waiting.reset();
    for (auto& pref : g_ai.preferences) { if (pref.discovery) pref.discovery->cancel(); pref.discovery.reset(); }
    for (auto& entry : g_ai.conversations) if (entry.second->bridge) entry.second->bridge->stop();
    g_ai.conversations.clear(); g_ai.active = nullptr; g_ai.target.reset(); g_ai.commands.clear();
}
