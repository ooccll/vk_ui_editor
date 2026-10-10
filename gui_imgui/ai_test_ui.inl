ordered_json aiTestReport() {
    ordered_json histories = ordered_json::object(), drafts = ordered_json::object(), connections = ordered_json::object();
    for (const auto& entry : g_ai.conversations) {
        histories[entry.first] = ordered_json::array(); drafts[entry.first] = entry.second->input; connections[entry.first] = entry.second->session.connected();
        for (const auto& item : entry.second->messages) histories[entry.first].push_back({{"id", item.id}, {"role", item.role}, {"text", item.text}, {"turnId", item.turnId}});
    }
    return {{"busy", g_ai.active != nullptr}, {"cwd", g_ai.cwd}, {"target", g_ai.targetName}, {"provider", g_ai.provider}, {"histories", histories}, {"drafts", drafts}, {"connections", connections},
        {"mode", int(g_ai.mode)}, {"permission", int(g_ai.permission)}, {"activeMode", int(g_ai.activeMode)}, {"activePermission", int(g_ai.activePermission)}, {"turnId", g_ai.turnId},
        {"approval", g_ai.approval}, {"question", g_ai.question}, {"skillDirectories", g_ai.skillDirectories}, {"imeComposing", aiImeComposing()}, {"imeEnterBlocked", aiImeEnterBlocked()},
        {"editingFinished", g_ai.commands.editingFinished()}, {"summary", g_ai.commands.summary()},
        {"context", g_ai.commands.editingFinished() ? g_ai.commands.completion() : g_ai.commands.document() ? g_ai.commands.call("prefab_get_context", ordered_json::object()) : ordered_json()}};
}
bool aiTestAction(AppState& st, const ordered_json& action, ordered_json& details, std::string& error) {
    const auto op = action.value("op", ""); if (op.rfind("ai-", 0) != 0) return false;
    if (op == "ai-config") {
        g_ai.provider = std::clamp(action.value("provider", g_ai.provider), 0, 2);
        auto& pref = g_ai.preferences[g_ai.provider];
        if (action.contains("exe")) pref.executable = action.at("exe").get<std::string>();
        if (action.contains("model")) pref.model = action.at("model").get<std::string>();
        if (action.contains("effort")) pref.effort = action.at("effort").get<std::string>();
        if (action.contains("models")) aiUpdateModels(pref, action["models"]);
        g_ai.mode = static_cast<prefab_ai::WorkMode>(std::clamp(action.value("mode", int(g_ai.mode)), 0, 2));
        g_ai.permission = static_cast<prefab_ai::Permission>(std::clamp(action.value("permission", int(g_ai.permission)), 0, 2));
        g_ai.ctrlEnter = action.value("ctrlEnter", g_ai.ctrlEnter);
        if (action.contains("skillDirectories")) { g_ai.skillDirectories = action["skillDirectories"].get<std::vector<std::string>>(); g_ai.skillsDirty = true; }
        if (action.contains("skills")) aiConversation(st).skills = action["skills"].get<std::vector<std::string>>();
        st.aiPanelSelected = action.value("visible", true);
    } else if (op == "ai-prompt") aiSetDraft(aiConversation(st), action.value("text", ""));
    else if (op == "ai-start" || op == "ai-test-begin") {
        if (op == "ai-test-begin" && aiConversation(st).input.empty()) aiConversation(st).input = "测试编辑会话";
        details["started"] = startAi(st, action.value("discover", false), op == "ai-test-begin");
    } else if (op == "ai-stop" || op == "ai-test-end") { cancelAiTask(); pollAiTasks(); }
    else if (op == "ai-test-complete") { g_ai.simulatedDone = true; g_ai.simulatedSuccess = action.value("success", true); pollAiTasks(); }
    else if (op == "ai-new-chat") aiNewConversation(st);
    else if (op == "ai-select-chat") {
        const auto key = action.value("key", "");
        auto found = g_ai.conversations.find(key);
        if (found != g_ai.conversations.end() && found->second->base == aiConversationBase(st)) g_ai.selectedConversations[found->second->base] = key;
        else error = "conversation not found";
    } else if (op == "ai-approve") details["result"] = aiApprove(action.value("allow", false));
    else if (op == "ai-answer") { g_ai.answers[action.value("id", "answer")] = action.value("text", ""); aiAnswerQuestion(); }
    else if (op == "ai-test-ime") {
        const auto phase = action.value("phase", "");
        if (phase == "start") aiHandleImeMessage(WM_IME_STARTCOMPOSITION);
        else if (phase == "end") aiHandleImeMessage(WM_IME_ENDCOMPOSITION);
        else if (phase == "blur") aiHandleImeMessage(WM_KILLFOCUS);
        else if (phase == "enter_down") aiHandleImeMessage(WM_KEYDOWN, VK_RETURN);
        else if (phase == "enter_up") aiHandleImeMessage(WM_KEYUP, VK_RETURN);
    } else if (op == "ai-test-call") {
        auto arguments = action.value("args", ordered_json::object()); const auto tool = action.value("tool", "prefab_get_context");
        if (!arguments.contains("turnId")) arguments["turnId"] = g_ai.turnId;
        if ((tool == "prefab_apply_operations" || tool == "prefab_finish_editing") && g_ai.commands.document()) {
            const auto& doc = *g_ai.commands.document();
            if (!arguments.contains("documentId")) arguments["documentId"] = doc.identity();
            if (!arguments.contains("expectedRevision")) arguments["expectedRevision"] = doc.revision;
            static int serial = 0;
            if (tool == "prefab_apply_operations" && !arguments.contains("requestId")) arguments["requestId"] = "gui-test-" + std::to_string(++serial);
            if (arguments.contains("operations")) for (auto& operation : arguments["operations"])
                for (const char* key : {"object", "node", "parent", "target", "component"})
                    if (operation.contains(key) && operation[key].is_object() && operation[key].contains("id") && !operation[key].contains("token")) operation[key]["token"] = doc.objectToken(operation[key]["id"].get<int>());
        }
        if ((tool == "prefab_capture_node_screenshot" || tool == "prefab_inspect_node_visual") && g_ai.commands.document() &&
            arguments.contains("object") && arguments["object"].is_object() && arguments["object"].contains("id") && !arguments["object"].contains("token")) {
            const int id = arguments["object"].value("id", -1);
            if (g_ai.commands.document()->validObject(id)) arguments["object"]["token"] = g_ai.commands.document()->objectToken(id);
        }
        auto result = g_ai.commands.call(tool, arguments); details["result"] = result;
        if (!aiPauseTool(tool, arguments, result)) {
            if (tool == "prefab_apply_operations" && result.value("ok", false)) aiRepairViews();
            announceAiCompletion();
        }
    } else if (op == "ai-test-text") {
        if (!g_ai.active || !aiStopAfterEditing()) aiMessage(g_ai.active ? *g_ai.active : aiConversation(st), action.value("role", "AI"), action.value("text", ""), action.value("delta", false));
    } else if (op != "ai-test-state") error = "unknown AI test action";
    details["ai"] = aiTestReport(); details["document"] = st.editDocument->doc.arr; details["dirty"] = st.editDocument->dirty();
    details["selected"] = st.selectedNodeId; details["ai_busy"] = aiDocumentBusy(st);
    auto& conversation = aiConversation(st);
    details["currentConversation"] = conversation.key; details["draft"] = conversation.input; details["inputHeight"] = conversation.inputHeight;
    details["modelMenuOpen"] = st.testControls.count("ai-model-default") != 0;
    details["model"] = g_ai.preferences[g_ai.provider].model; details["effort"] = g_ai.preferences[g_ai.provider].effort;
    details["mode"] = int(g_ai.mode); details["permission"] = int(g_ai.permission); details["skills"] = conversation.skills; details["plan"] = conversation.plan;
    return true;
}
