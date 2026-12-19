#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_playback.h"
#include "editor_selection.h"
#include "editor_search.h"
#include "editor_index_jobs.h"
#include "editor_measurement.h"
#include "editor_export.h"
#include "editor_persistence.h"
#include "editor_edit_actions.h"
#include "editor_test_driver.h"
#include "editor_ai_controller.h"
#include "editor_capabilities.h"
#include "editor_directory_refresh.h"
#include "editor_file_actions.h"
#include "editor_layout.h"
#include "app_version.h"
#include "imgui_internal.h"

namespace editor {

static ordered_json aiTestReport(Application& app);
static std::map<std::string, std::future<ordered_json>> aiTestReplies;
static std::map<std::string, ordered_json> aiCommandResults;
static bool aiTestAction(Application& app, WorkspaceState& st, const ordered_json& action, ordered_json& details, std::string& error);

static bool testImageHashLimited(const WorkspaceState& st) {
    return st.preview.imgW>0&&st.preview.imgH>0&&uint64_t(st.preview.imgW)*st.preview.imgH*4>256ull*1024*1024;
}
static std::string testImageHash(WorkspaceState& st) {
    if(testImageHashLimited(st))return {};
    ensurePreviewPixels(st);
    return pr::sha256Hex(std::string(reinterpret_cast<const char*>(st.preview.lastImage.pixels.data()),st.preview.lastImage.pixels.size()));
}
static ordered_json testGpuView(const WorkspaceState& st) {
    if(!st.preview.gpuFrame||!st.preview.gpuPreview||!st.preview.gpuPreview->texture())return nullptr;
    const auto view=st.preview.gpuPreview->viewRect();
    D3D11_TEXTURE2D_DESC description{};st.preview.gpuPreview->texture()->GetDesc(&description);
    return {{"rectangle",{view.x,view.y,view.width,view.height}},{"pixelScale",view.pixelScale},
        {"textureSize",{description.Width,description.Height}}};
}

// 开发用：把一次鼠标事件注入 ImGui 输入队列（供 --hover/--click/--rclick 脚本化验证界面交互）
// spec: "hover:x,y" / "click:x,y" / "rclick:x,y"（屏幕物理像素坐标）。
// `phase`：0=只给位置、1=按下、2=抬起。调用处把位置给最后两帧、「按下」给倒数第二帧、「抬起」
// 给最后一帧——ImGui 的 `MouseReleased` 是「上一帧按下 && 本帧抬起」算出来的，同一帧里按下+抬起
// 会被当成「没按下过」（Selectable / 右键菜单都在抬起那帧才触发）。
void injectShotMouse(const std::string& spec, int phase ) {
    const size_t colon = spec.find(':');
    if (colon == std::string::npos) return;
    const std::string kind = spec.substr(0, colon);
    const std::string xy = spec.substr(colon + 1);
    const size_t comma = xy.find(',');
    if (comma == std::string::npos) return;
    const float x = static_cast<float>(std::atof(xy.substr(0, comma).c_str()));
    const float y = static_cast<float>(std::atof(xy.substr(comma + 1).c_str()));
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    if (phase == 0) return;
    if (kind == "click" || kind == "rclick") {
        const ImGuiMouseButton btn =
            (kind == "rclick") ? ImGuiMouseButton_Right : ImGuiMouseButton_Left;
        io.AddMouseButtonEvent(btn, phase == 1);
    }
}

// 开发用：Shift 的按下/抬起（供 --shift-wheel）。
// ImGui 在 NewFrame 里按 `io.KeyShift` 决定「纵向滚轮算不算横向滚轮」（`io.MouseWheelRequestAxisSwap`），
// 所以 Shift 必须先于滚轮事件落定：调用处从第 0 帧起按住，滚完再松开。
void injectShotShift(bool down) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Shift, down);
    io.AddKeyEvent(ImGuiKey_LeftShift, down);
}

// 开发用：Ctrl 的按下/抬起（供 --ctrl-wheel）。
void injectShotCtrl(bool down) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, down);
    io.AddKeyEvent(ImGuiKey_LeftCtrl, down);
}

// 开发用：注入一格滚轮（纵向）。Shift 按住时 ImGui 会把它换算成横向滚动，
// 因此这一格滚的是鼠标所在窗口的横向滚动条（节点树用它复现「滚完点不中节点」）。
void injectShotWheel(float ticks) {
    ImGui::GetIO().AddMouseWheelEvent(0.0f, ticks);
}

// 开发用：把一次按键事件注入 ImGui 输入队列（供 --key 脚本化验证快捷键，无界面也能跑）。
// `down=false` 是抬起：`IsKeyPressed` 只在「上一帧没按、这一帧按下」时为真，因此同一按键
// 连按必须成对注入（`--key a;b` 由调用处自动排成 按下/抬起 交替）。
void injectShotKey(const std::string& spec, bool down ) {
    ImGuiIO& io = ImGui::GetIO();
    ImGuiKey key = ImGuiKey_None;
    if (spec == "ctrl+c") key = ImGuiKey_C;
    else if (spec == "ctrl+n") key = ImGuiKey_N;
    else if (spec == "ctrl+s") key = ImGuiKey_S;
    else if (spec == "ctrl+alt+s") key = ImGuiKey_S;
    else if (spec == "ctrl+x") key = ImGuiKey_X;
    else if (spec == "ctrl+v") key = ImGuiKey_V;
    else if (spec == "ctrl+d") key = ImGuiKey_D;
    else if (spec == "ctrl+z") key = ImGuiKey_Z;
    else if (spec == "ctrl+y") key = ImGuiKey_Y;
    else if (spec == "ctrl+h") key = ImGuiKey_H;
    else if (spec == "ctrl+plus") key = ImGuiKey_Equal;   // 主键盘 `=`/`+` 键（Ctrl+Shift+`=` 也是它）
    else if (spec == "ctrl+minus") key = ImGuiKey_Minus;
    else if (spec == "ctrl+0") key = ImGuiKey_0;
    else if (spec == "shift+1") key = ImGuiKey_1;
    else if (spec == "f2") key = ImGuiKey_F2;
    else if (spec == "f5") key = ImGuiKey_F5;
    else if (spec == "down" || spec == "ctrl+down") key = ImGuiKey_DownArrow;
    else if (spec == "up" || spec == "ctrl+up") key = ImGuiKey_UpArrow;
    else if (spec == "del") key = ImGuiKey_Delete;
    if (key == ImGuiKey_None) return;
    if (spec.rfind("ctrl+", 0) == 0) {
        io.AddKeyEvent(ImGuiMod_Ctrl, down);
        io.AddKeyEvent(ImGuiKey_LeftCtrl, down);
    }
    if (spec == "ctrl+alt+s") {
        io.AddKeyEvent(ImGuiMod_Alt, down);
        io.AddKeyEvent(ImGuiKey_LeftAlt, down);
    }
    if (spec == "shift+1") injectShotShift(down);
    io.AddKeyEvent(key, down);
}

void recordUiControl(WorkspaceState& st, const std::string& name) {
    const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    st.automation.testControls[name] = ImVec4(a.x, a.y, b.x, b.y);
}

static ordered_json aiTestReport(Application& app) {
    ordered_json contextUsage = ordered_json::object();
    ordered_json histories = ordered_json::object(), drafts = ordered_json::object(), connections = ordered_json::object();
    ordered_json attachments = ordered_json::object(), notices = ordered_json::object();
    ordered_json autoContext = ordered_json::object();
    std::map<uint64_t, size_t> images;
    auto describe = [&](const AiAttachment& attachment) {
        const auto image = attachment.image;
        if (image) images[image->identity] = image->data.size();
        return ordered_json{{"id", attachment.id}, {"name", attachment.name}, {"path", attachment.path},
            {"width", image ? image->width : 0}, {"height", image ? image->height : 0},
            {"thumbnail", image && !image->thumbnailData.empty()}, {"bytes", attachment.text ? attachment.text->size() : (image ? image->data.size() : 0)},
            {"kind", attachment.text ? "text" : "image"}, {"text", attachment.text ? *attachment.text : ""},
            {"imageId", image ? image->identity : 0}, {"hash", image ? pr::sha256Hex(std::string(image->data.begin(), image->data.end())) : ""}};
    };
    for (const auto& entry : app.ai.conversations) {
        contextUsage[entry.first] = entry.second->contextUsage.json();
        histories[entry.first] = ordered_json::array(); drafts[entry.first] = entry.second->input; connections[entry.first] = entry.second->session.connected();
        attachments[entry.first] = ordered_json::array();
        notices[entry.first] = entry.second->attachmentNotice;
        autoContext[entry.first] = {{"prefab", entry.second->includePrefabContext}, {"selection", entry.second->includeSelectionContext}};
        for (const auto& item : entry.second->draftAttachments) attachments[entry.first].push_back(describe(item));
        for (const auto& item : entry.second->submittedAttachments) describe(item);
        for (const auto& item : entry.second->messages) {
            ordered_json documents = ordered_json::array();
            for (const auto& document : item.documents) {
                auto batches = document.batches;
                for (auto& batch : batches) for (auto& change : batch["changes"])
                    change["locateError"] = aiLocateChange(app, document, change, false);
                documents.push_back({{"documentId", document.documentId}, {"name", document.name}, {"dirty", document.dirty}, {"batches", std::move(batches)}});
            }
            ordered_json recovery = ordered_json::array();
            for (const auto& attachment : item.restoreAttachments) recovery.push_back(describe(attachment));
            ordered_json messageImages = ordered_json::array();
            for (const auto& attachment : item.attachments) messageImages.push_back(describe(attachment));
            histories[entry.first].push_back({{"id", item.id}, {"role", item.role}, {"text", item.text}, {"turnId", item.turnId},
                {"documents", std::move(documents)}, {"attachments", std::move(messageImages)}, {"canRestore", item.canRestore}, {"restoreText", item.restoreText}, {"restoreAttachments", std::move(recovery)}});
        }
    }
    size_t imageBytes = 0; for (const auto& image : images) imageBytes += image.second;
    const auto now = aiProgressNow(app); const auto& progress = app.ai.progress; const auto& progressView = progress.view(now);
    ordered_json progressReport = {{"phase", prefab_ai::progressPhaseName(progress.phase)}, {"turnId", progress.turnId},
        {"totalMs", progress.elapsed(now)}, {"humanWaitMs", progress.totalWait(now)}, {"currentWaitMs", progress.currentWait(now)},
        {"lastActivityAt", progress.lastActivityAt}, {"documentId", progress.documentId}, {"path", progress.documentPath},
        {"stage", progressView.stage}, {"document", progressView.document}, {"activity", progressView.activity},
        {"stalled", progressView.stalled}, {"frozen", progress.frozen}, {"hostActive", progress.hostActive}};

    return {{"inputHistory", app.ai.inputHistory}, {"progress", std::move(progressReport)}, {"attachmentNotices", notices}, {"imageStorage", {{"images", images.size()}, {"bytes", imageBytes}, {"textureBytes", app.ai.thumbnailTextureBytes},
        {"textures", app.ai.thumbnailTextures.size()}, {"uploads", app.ai.thumbnailUploads}, {"budget", app.ai.thumbnailTextureBudget}}},
        {"imagePreview", {{"zoom", app.ai.attachmentPreviewZoom}, {"fitZoom", app.ai.attachmentPreviewFitZoom},
        {"pan", {app.ai.attachmentPreviewPan.x, app.ai.attachmentPreviewPan.y}}, {"area", {app.ai.attachmentPreviewArea.x, app.ai.attachmentPreviewArea.y}},
        {"imageId", app.ai.attachmentPreviewImage ? app.ai.attachmentPreviewImage->identity : 0}, {"error", app.ai.attachmentPreviewError},
        {"retiredTextures", app.ai.retiredAttachmentTextures.size()}}},
        {"autoContext", autoContext}, {"sentInitialContext", app.ai.lastTestInitialContext}, {"sentInstructions", app.ai.lastTestInstructions},
        {"sentPrompt", app.ai.lastTestPrompt}, {"sentImageCount", app.ai.lastTestImageCount}, {"busy", app.ai.active != nullptr}, {"cwd", app.ai.cwd}, {"target", app.ai.targetName}, {"provider", app.ai.provider}, {"histories", histories}, {"drafts", drafts}, {"attachments", attachments}, {"attachmentPreviewOpen", app.ai.attachmentPreviewConversation != nullptr}, {"attachmentPreviewLoaded", app.ai.attachmentPreviewLoaded && app.ai.attachmentPreviewSrv != nullptr}, {"attachmentPreviewSize", {app.ai.attachmentPreviewWidth, app.ai.attachmentPreviewHeight}}, {"connections", connections},
        {"contextUsage", contextUsage}, {"permission", int(app.ai.permission)}, {"activePermission", int(app.ai.activePermission)}, {"turnId", app.ai.turnId},
        {"approval", app.ai.approval}, {"question", app.ai.question}, {"imeComposing", aiImeComposing(app)}, {"imeEnterBlocked", aiImeEnterBlocked(app)},
        {"editingFinished", app.ai.commands.editingFinished()}, {"summary", app.ai.commands.summary()},
        {"performance", {{"session", app.ai.performance.session}, {"tools", app.ai.performance.rows}, {"localPhases", app.ai.performance.localPhases},
            {"toolCalls", app.ai.performance.calls}, {"cacheHits", app.ai.performance.cacheHits},
            {"cacheMisses", app.ai.performance.cacheMisses}, {"cacheBytes", app.ai.performance.cacheBytes}}},
        {"context", app.ai.commands.editingFinished() ? app.ai.commands.completion() : app.ai.commands.document() ? app.ai.commands.call("prefab_get_context", ordered_json::object()) : ordered_json()}};
}

static bool aiTestAction(Application& app, WorkspaceState& st, const ordered_json& action, ordered_json& details, std::string& error) {
    const auto op = action.value("op", ""); if (op.rfind("ai-", 0) != 0) return false;
    if (op == "ai-config") {
        app.ai.provider = std::clamp(action.value("provider", app.ai.provider), 0, 2);
        auto& pref = app.ai.preferences[app.ai.provider];
        if (action.contains("exe")) pref.executable = action.at("exe").get<std::string>();
        if (action.contains("model")) pref.model = action.at("model").get<std::string>();
        if (action.contains("effort")) pref.effort = action.at("effort").get<std::string>();
        if (action.contains("models")) aiUpdateModels(pref, action["models"]);
        app.ai.permission = static_cast<prefab_ai::Permission>(std::clamp(action.value("permission", int(app.ai.permission)), 0, 2));
        app.ai.ctrlEnter = action.value("ctrlEnter", app.ai.ctrlEnter);
        if (action.contains("completions")) {
            pref.completions.clear(); pref.completionsLoaded=true;pref.completionUpdatedAt=GetTickCount64();
            for(const auto& item:action["completions"]) pref.completions.push_back(prefab_ai::completionFromJson(item));
        }
        st.panels.aiPanelSelected = action.value("visible", true);
    } else if (op == "ai-file-choice") st.automation.aiFileChoices.push_back(action.at("paths").get<std::vector<std::string>>());
    else if (op == "ai-prompt") aiSetDraft(aiConversation(app, st), action.value("text", ""));
    else if (op == "ai-start" || op == "ai-test-begin") {
        if (op == "ai-test-begin" && aiConversation(app, st).input.empty() && aiConversation(app, st).draftAttachments.empty()) aiConversation(app, st).input = "测试编辑会话";
        details["started"] = startAi(app, st, action.value("discover", false), op == "ai-test-begin");
    } else if (op == "ai-stop" || op == "ai-test-end") { cancelAiTask(app); pollAiTasks(app); }
    else if (op == "ai-test-complete") { app.ai.simulatedDone = true; app.ai.simulatedSuccess = action.value("success", true); pollAiTasks(app); }
    else if (op == "ai-new-chat") aiNewConversation(app, st);
    else if (op == "ai-select-chat") {
        const auto key = action.value("key", "");
        auto found = app.ai.conversations.find(key);
        if (found != app.ai.conversations.end() && found->second->base == aiConversationBase(app, st)) app.ai.selectedConversations[found->second->base] = key;
        else error = "conversation not found";
    } else if (op == "ai-approve") details["result"] = aiApprove(app, action.value("allow", false));
    else if (op == "ai-answer") { app.ai.answers[action.value("id", "answer")] = action.value("text", ""); aiAnswerQuestion(app); }
    else if (op == "ai-test-ime") {
        const auto phase = action.value("phase", "");
        if (phase == "start") aiHandleImeMessage(app, WM_IME_STARTCOMPOSITION);
        else if (phase == "end") aiHandleImeMessage(app, WM_IME_ENDCOMPOSITION);
        else if (phase == "blur") aiHandleImeMessage(app, WM_KILLFOCUS);
        else if (phase == "enter_down") aiHandleImeMessage(app, WM_KEYDOWN, VK_RETURN);
        else if (phase == "enter_up") aiHandleImeMessage(app, WM_KEYUP, VK_RETURN);
    } else if (op == "ai-test-call") {
        auto arguments = action.value("args", ordered_json::object()); const auto tool = action.value("tool", "prefab_get_context");
        if (action.contains("documentTab")) for (const auto& view : app.session.workspaces)
            if (view->workspaceId == action["documentTab"].get<uint64_t>()) arguments["documentId"] = view->editDocument->identity();
        if (!arguments.contains("turnId")) arguments["turnId"] = app.ai.turnId;
        if(action.contains("jobFrom"))arguments["jobId"]=aiCommandResults.at(action["jobFrom"].get<std::string>()).at("jobId");
        if(action.contains("requestFrom"))arguments["requestId"]=aiCommandResults.at(action["requestFrom"].get<std::string>()).at("requestId");
        if(action.contains("offsetFrom")) {
            const auto& previous=aiCommandResults.at(action["offsetFrom"].get<std::string>());
            if(!previous.value("hasMore",false))throw std::runtime_error("no next query page");
            arguments["parameters"]["offset"]=previous.at("nextOffset");
        }
        if(action.contains("documentFrom")) {
            const auto& prior=aiCommandResults.at(action["documentFrom"].get<std::string>());
            arguments["documentId"]=prior.contains("result")?prior["result"]["documentId"]:prior["documentId"];
        }
        if(tool=="prefab_execute_command") {
            if(!arguments.contains("requestId"))arguments["requestId"]="gui-command-"+std::to_string(++app.testSerial);
            bool documentCommand=false;for(const auto& spec:prefab_ai::editorCapabilities())if(spec["command"]==arguments.value("command",""))documentCommand=spec["scope"]=="document";
            auto document=app.ai.commands.document();
            if(arguments.contains("documentId")){const auto found=app.ai.commands.documentBindings().find(arguments["documentId"].get<std::string>());if(found!=app.ai.commands.documentBindings().end())document=found->second.document;}
            if(documentCommand&&document){if(!arguments.contains("documentId"))arguments["documentId"]=document->identity();if(!arguments.contains("expectedRevision"))arguments["expectedRevision"]=document->revision;}
            auto fill=[&](auto&& self,ordered_json& value,const inspector::EditDocument& doc)->void {
                if(value.is_object()&&value.contains("id")&&!value.contains("token")){const int id=value["id"].get<int>();value["token"]=id<0?reference::Scene::temporaryToken(id):doc.objectToken(id);}
                else if(value.is_structured())for(auto& child:value)self(self,child,doc);
            };
            if(arguments.contains("parameters")&&document) {
                auto& p=arguments["parameters"];
                if(action.contains("sourceTab"))for(const auto& view:app.session.workspaces)if(view->workspaceId==action["sourceTab"].get<uint64_t>()) {
                    p["sourceDocumentId"]=view->editDocument->identity();if(!p.contains("sourceRevision"))p["sourceRevision"]=view->editDocument->revision;
                    fill(fill,p["nodes"],*view->editDocument);
                }
                for(auto& child:p)fill(fill,child,*document);
            }
        }
        if ((tool == "prefab_apply_operations" || tool == "prefab_finish_editing") && app.ai.commands.document()) {
            auto document = app.ai.commands.document();
            const auto found = app.ai.commands.documentBindings().find(arguments.value("documentId", document->identity()));
            if (found != app.ai.commands.documentBindings().end()) document = found->second.document;
            const auto& doc = *document;
            if (!arguments.contains("documentId")) arguments["documentId"] = doc.identity();
            if (!arguments.contains("expectedRevision")) arguments["expectedRevision"] = doc.revision;

            if (tool == "prefab_apply_operations" && !arguments.contains("requestId")) arguments["requestId"] = "gui-test-" + std::to_string(++app.testSerial);
            if (arguments.contains("operations")) for (auto& operation : arguments["operations"])
                for (const char* key : {"object", "node", "parent", "target", "component"})
                    if (operation.contains(key) && operation[key].is_object() && operation[key].contains("id") && !operation[key].contains("token")) operation[key]["token"] = doc.objectToken(operation[key]["id"].get<int>());
        }
        if ((tool == "prefab_capture_node_screenshot" || tool == "prefab_inspect_node_visual" || tool == "prefab_get_properties") && app.ai.commands.document() &&
            arguments.contains("object") && arguments["object"].is_object() && arguments["object"].contains("id") && !arguments["object"].contains("token")) {
            const int id = arguments["object"].value("id", -1);
            if (app.ai.commands.document()->validObject(id)) arguments["object"]["token"] = app.ai.commands.document()->objectToken(id);
        }
        if (action.value("omitDocumentId", false)) arguments.erase("documentId");
        if (action.value("omitExpectedRevision", false)) arguments.erase("expectedRevision");
        if (action.value("bridge", false)) {
            if (app.ai.waiting) error = "another tool request is pending";
            else {
                auto request = std::make_shared<prefab_ai::BridgeRequest>();
                request->request = {{"method", "tools/call"}, {"params", {{"name", tool}, {"arguments", arguments}}}};
                request->receivedAtTick = GetTickCount64();
                aiTestReplies[action.value("label", "tool")] = request->response.get_future();
                app.ai.waiting = request; app.ai.nextToolPollAt = 0;
                details["queued"] = true;
            }
        } else {
            const auto toolStart = std::chrono::steady_clock::now();
            auto result = callAiTool(app, tool, arguments); details["result"] = result;
            if (action.value("waitForJob", false)) {
                if (tool != "prefab_wait_job") throw std::runtime_error("waitForJob requires prefab_wait_job");
                const auto deadline = GetTickCount64() + action.value("timeoutMs", 10000u);
                while (result.value("loading", false) && GetTickCount64() < deadline) {
                    Sleep(20); result = callAiTool(app, tool, arguments);
                }
                if (result.value("loading", false)) throw std::runtime_error("background job wait timed out");
                details["result"] = result;
            }
            if(action.value("allQueryPages",false)) {
                if(tool!="prefab_execute_command"||arguments.value("command",std::string())!="node.query")throw std::runtime_error("allQueryPages requires node.query");
                details["pages"]=ordered_json::array({result});auto last=result;size_t count=1;
                while(last.value("ok",false)&&last.value("hasMore",false)&&count<512) {
                    auto next=arguments;next["parameters"]["offset"]=last.at("nextOffset");
                    next["requestId"]="gui-page-"+std::to_string(++app.testSerial);
                    auto page=callAiTool(app,tool,next);
                    if(page.value("ok",false)&&(page["revision"]!=result["revision"]||page.value("frameSerial",uint64_t(0))!=result.value("frameSerial",uint64_t(0))))throw std::runtime_error("query changed while paging");
                    details["pages"].push_back(page);last=std::move(page);++count;
                }
                if(last.value("hasMore",false))throw std::runtime_error("query paging did not finish");
            }
            if(action.contains("recordAs"))aiCommandResults[action["recordAs"].get<std::string>()]=result;
            details["toolMs"] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - toolStart).count();
            if (!aiPauseTool(app, tool, arguments, result)) {
                if ((tool == "prefab_apply_operations" || tool == "prefab_execute_command") && result.value("ok", false)&&result.value("changed",false)) aiRepairViews(app);
                announceAiCompletion(app);
            }
        }
    } else if (op == "ai-test-verify") {
        // Test orchestration only: all evidence still comes from production MCP tools.
        const auto pending=app.ai.commands.verificationStatus();
        details["checks"]=ordered_json::array();
        for(const auto& document:pending["documents"])for(const auto& need:document["pending"]) {
            auto query=ordered_json{{"turnId",app.ai.turnId},{"documentId",document["documentId"]}};
            std::string tool;
            const auto kind=need.value("kind","");
            if(kind=="properties"){tool="prefab_get_properties";query["object"]=need["object"];}
            else if(kind=="tree"){tool="prefab_get_tree";query["root"]=need["object"];query["depth"]=0;}
            else if(kind=="geometry"){tool="prefab_inspect_node_visual";query["object"]=need["object"];query["includeImage"]=false;}
            else {tool="prefab_capture_node_screenshot";query["object"]=need["object"];}
            auto result=callAiTool(app,tool,query);
            if(!result.value("ok",false)&&kind=="image") {query["includeImage"]=false;tool="prefab_inspect_node_visual";result=callAiTool(app,tool,query);}
            details["checks"].push_back({{"tool",tool},{"ok",result.value("ok",false)}});
            if(!result.value("ok",false))error=result.dump();
        }
        details["verification"]=app.ai.commands.verificationStatus();
        if(details["verification"].value("required",false))error="verification still pending: "+details["verification"].dump();
    } else if (op == "ai-test-resource-delay") {
        const auto readyAt = GetTickCount64() + action.value("ms", 150u);
        const auto search = app.ai.commands.searchResources;
        app.ai.commands.searchResources = [readyAt, search](const ordered_json& query) -> ordered_json {
            if (GetTickCount64() < readyAt) return {{"loading", true}, {"items", ordered_json::array()}};
            return search(query);
        };
    } else if (op == "ai-test-redraw") {
        st.preview.noText = action.value("noText", st.preview.noText);
        st.preview.previewInvalidated = true;
        if (!renderPrefab(app, st, st.currentAbs, true)) error = "test redraw failed";
    } else if (op == "ai-test-take-result") {
        const auto found = aiTestReplies.find(action.value("label", "tool"));
        details["ready"] = found != aiTestReplies.end() && found->second.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
        if (details["ready"] == true) { details["result"] = found->second.get(); aiTestReplies.erase(found); }
    } else if (op == "ai-test-clock") {
        app.ai.progressTestOffsetMs += std::max(0.0, action.value("advanceMs", 0.0));
    } else if (op == "ai-test-progress-event") {
        prefab_ai::SessionEvent event;
        const auto kind = action.value("kind", "status");
        event.kind = kind == "text" ? prefab_ai::EventKind::Text : kind == "connection" ? prefab_ai::EventKind::Connection : prefab_ai::EventKind::Status;
        event.turnId = action.value("turnId", app.ai.turnId); event.text = action.value("text", "");
        event.payload = action.value("payload", ordered_json::object()); aiObserveProgressEvent(app, event);
    } else if (op == "ai-test-thumbnail-budget") {
        app.ai.thumbnailTextureBudget = std::clamp<size_t>(action.value("bytes", size_t(16 * 1024 * 1024)), 65536, 16 * 1024 * 1024);
    } else if (op == "ai-test-image-error") {
        // Fault injection replaces only this historical payload; the UI must keep
        // a persistent, retryable decode error rather than displaying an old image.
        auto& conversation = aiConversation(app, st);
        for (auto& message : conversation.messages) if (message.id == action.value("messageId", uint64_t(1)) && !message.attachments.empty()) {
            auto image = std::make_shared<AiImageData>(*message.attachments.front().image);
            image->data = {0, 1, 2, 3}; image->identity += uint64_t(1) << 48;
            message.attachments.front().image = std::move(image);
        }
    } else if (op == "ai-test-restore") {
        auto& conversation = aiConversation(app, st); details["restored"] = false;
        for (const auto& message : conversation.messages) if (message.id == action.value("messageId", uint64_t(0)))
            details["restored"] = aiRestoreFailedDraft(app, conversation, message);
    } else if (op == "ai-test-locate-change") {
        bool found = false;
        for (auto& entry : app.ai.conversations) for (auto& message : entry.second->messages)
            for (const auto& document : message.documents) if (document.name.find(action.value("documentName", "")) != std::string::npos)
                for (const auto& batch : document.batches) for (const auto& change : batch["changes"])
                    if (!found && change.value("property", "") == action.value("property", "")) {
                        details["locateError"] = aiLocateChange(app, document, change, true); found = true;
                    }
        if (!found) error = "change record not found";
    } else if (op == "ai-test-usage") {
        auto& conversation = app.ai.active ? *app.ai.active : aiConversation(app, st);
        if (!action.contains("turnId") || action.value("turnId", "") == app.ai.turnId) {
            auto usage = action.value("usage", ordered_json::object());
            usage["reportedAtMs"] = prefab_ai::ContextUsage::nowMs();
            conversation.contextUsage = prefab_ai::ContextUsage::fromJson(usage);
        }
    } else if (op == "ai-test-text") {
        aiMessage(app, app.ai.active ? *app.ai.active : aiConversation(app, st), action.value("role", "AI"), action.value("text", ""), action.value("delta", false));
    } else if (op == "ai-test-clear-selection") clearSelection(st);
    else if (op != "ai-test-state" && op != "ai-wait") error = "unknown AI test action";
    details["ai"] = aiTestReport(app); details["document"] = st.editDocument->doc.arr; details["dirty"] = st.editDocument->dirty();
    details["selected"] = st.selection.selectedNodeId; details["ai_busy"] = aiDocumentBusy(app, st);
    auto& conversation = aiConversation(app, st);
    details["currentConversation"] = conversation.key; details["draft"] = conversation.input; details["inputHeight"] = conversation.inputHeight;
    details["contextUsageTooltip"] = conversation.contextUsage.tooltip();
    details["aiTextSelection"] = aiHistorySelectedText(conversation);
    details["aiTextFocused"] = aiHistoryTextFocused(app, st);
    details["aiHistoryScrollY"] = conversation.historyScrollY; details["aiHistoryScrollMaxY"] = conversation.historyScrollMaxY;
    details["aiHistoryFollow"] = conversation.follow; details["aiHistoryDeferredText"] = conversation.deferredText;
    details["aiBackToLatestVisible"] = st.automation.testControls.count("ai-back-to-latest") != 0;
    details["mode"] = prefab_ai::modeName(conversation.mode);
    details["completionIndex"] = conversation.completionIndex;
    details["completionScrollY"] = conversation.completionScrollY;
    details["completionScrollMaxY"] = conversation.completionScrollMaxY;
    details["completionItems"] = ordered_json::array();
    for(const auto& item:conversation.completionItems) details["completionItems"].push_back({{"id",item.id},{"name",item.name},{"skill",item.isSkill()},{"local",item.kind==prefab_ai::CompletionKind::Local}});
    details["modelMenuOpen"] = st.automation.testControls.count("ai-model-default") != 0;
    details["model"] = app.ai.preferences[app.ai.provider].model; details["effort"] = app.ai.preferences[app.ai.provider].effort;
    details["permission"] = int(app.ai.permission); details["completionOpen"]=conversation.completionOpen;
    if (op == "ai-test-state" && action.contains("fontProbe")) {
        const auto text = action.at("fontProbe").get<std::string>();
        // 脚本在 NewFrame 前运行，此时没有当前窗口字体；按界面实际字号查询主字体。
        const auto& style = ImGui::GetStyle();
        auto* baked = ImGui::GetIO().Fonts->Fonts[0]->GetFontBaked(
            style.FontSizeBase * style.FontScaleMain * style.FontScaleDpi);
        auto glyphs = ordered_json::array();
        for (const char* p = text.c_str(); *p;) {
            unsigned int codepoint = 0;
            const int bytes = ImTextCharFromUtf8(&codepoint, p, nullptr);
            if (bytes <= 0) break;
            p += bytes;
            const auto* glyph = baked->FindGlyphNoFallback(static_cast<ImWchar>(codepoint));
            glyphs.push_back({{"codepoint", codepoint}, {"present", glyph != nullptr},
                              {"visible", glyph && glyph->Visible}, {"colored", glyph && glyph->Colored}});
        }
        details["fontGlyphs"] = std::move(glyphs);
    }
    return true;
}

ordered_json nodeTreeTestState(Application& app, const WorkspaceState& st) {
    ordered_json previewVisible = ordered_json::object();
    std::function<void(const ordered_json&, bool)> visit = [&](const ordered_json& entry, bool parentVisible) {
        if (!entry.is_object()) return;
        const int id = pr::intOr(pr::member(entry, "itemIndex"), -1);
        const bool visible = parentVisible && nodeVisibleWith(st.selection.hiddenNodes, st.selection.forcedVisibleNodes, id,
            pr::truthy(pr::member(entry, "active")));
        previewVisible[std::to_string(id)] = visible;
        const auto& children = pr::member(entry, "children");
        if (children.is_array()) for (const auto& child : children) visit(child, visible);
    };
    visit(st.preview.skeleton, true);
    ordered_json open = ordered_json::object();
    if (st.panels.treeStateDocument.lock() == st.editDocument) {
        for (int id = 0; id < int(st.editDocument->doc.arr.size()); ++id) {
            const auto found = st.panels.treeNodeOpen.find(st.editDocument->objectToken(id));
            if (found != st.panels.treeNodeOpen.end()) open[std::to_string(id)] = found->second;
        }
    }
    const auto* payload = ImGui::GetDragDropPayload();
    ordered_json selectedNodes = ordered_json::array();
    for (const auto& node : st.selection.selectedNodes) selectedNodes.push_back(node.first);
    ordered_json visibleNodes = ordered_json::array();
    for (const auto& path : st.panels.treeVisiblePaths) {
        const ordered_json* entry = &st.preview.skeleton;
        for (size_t i = 1; i < path.size(); ++i) {
            const auto& children = pr::member(*entry, "children");
            if (!children.is_array() || path[i] < 0 || path[i] >= int(children.size())) {
                entry = nullptr; break;
            }
            entry = &children[path[i]];
        }
        if (entry && entry->is_object()) visibleNodes.push_back(entry->value("itemIndex", -1));
    }
    return {{"previewVisible", previewVisible}, {"hiddenPreviewNodes", st.selection.hiddenNodes}, {"forcedVisiblePreviewNodes", st.selection.forcedVisibleNodes},
        {"query", st.panels.nodeSearchBuf}, {"visibleNodes", visibleNodes}, {"open", open}, {"selected", st.selection.selectedNodeId}, {"selectedNodes", selectedNodes}, {"anchor", st.selection.selectionAnchor}, {"scroll", {st.automation.treeScrollX, st.panels.treeScrollY}},
        {"focused", st.panels.treeFocused}, {"ensureVisibleFrames", st.panels.ensureTreeSelectionVisibleFrames}, {"dragActive", payload && payload->IsDataType(kNodeDragType)},
        {"referenceReveal", {{"node", st.panels.referenceReveal.node},
            {"pending", st.panels.referenceReveal.node >= 0 && st.panels.referenceReveal.flashStarted < 0},
            {"flashStarted", st.panels.referenceReveal.flashStarted}, {"alpha", st.panels.referenceReveal.flashAlpha}}},
        {"dragCursor", app.platform.nodeDragCursor.mode()}, {"dragCursorSize", app.platform.nodeDragCursor.size()},
        {"grabCursorLoaded", app.platform.nodeDragCursor.grabLoaded()}, {"dragCursorApplied", app.platform.nodeDragCursor.nativeApplied()}};
}

static bool oracleLayer(Application& app,WorkspaceState& st,int id,const std::string& kind,pr::Image& pixels,std::string& error,bool gpu=false) {

        if(!st.preview.previewTree||!st.preview.previewTree->byIdx.count(id)){error="oracle node missing";return false;}
        std::vector<std::unique_ptr<pr::Node>> chain;
        pr::Node* original=st.preview.previewTree->byIdx.at(id);
        for(auto* n=original;n;n=n->parent) {
            auto copy=std::make_unique<pr::Node>(*n);copy->children.clear();copy->dynamicChildren.clear();copy->parent=nullptr;
            if(n!=original)copy->comps.erase(std::remove_if(copy->comps.begin(),copy->comps.end(),[](const pr::Comp& c){return c.type!="cc.Mask";}),copy->comps.end());
            if(!chain.empty()){copy->children.push_back(chain.back().get());chain.back()->parent=copy.get();}
            chain.push_back(std::move(copy));
        }
        pr::RenderOptions options;options.canvasWidth=st.canvas.previewCanvasWidth;options.canvasHeight=st.canvas.previewCanvasHeight;
        options.textRasterBackend=st.preview.previewRenderOptions.textRasterBackend;
        options.sprites=kind=="image"||kind=="visual";
        options.showText=kind!="image";options.probeGlyphOnly=kind=="textInk";
        options.hiddenNodes=st.selection.hiddenNodes;options.forcedVisibleNodes=st.selection.forcedVisibleNodes;
        pr::RenderStats stats;
        if(gpu) {
            if(kind=="textInk"){error="GPU oracle only supports full rendered layers";return false;}
            auto raster=pr::createTextRaster(options.textRasterBackend,error);if(!raster)return false;
            options.textRaster=raster.get();
            GpuPreview renderer(app.platform.device,app.platform.context);
            return renderer.render(chain.back().get(),*st.preview.visualProbeIndex,*st.preview.visualProbeAtlas,options,stats,error)&&renderer.readback(pixels,error,true);
        }
        return pr::renderPreview(chain.back().get(),*st.preview.visualProbeIndex,*st.preview.visualProbeAtlas,options,pixels,stats,error);
}

void applyInspectorTestAction(Application& app, WorkspaceState& fallback, const ordered_json& action) {
    WorkspaceState& st = activeWorkspace(app, fallback);
    const auto op = action.value("op", "");
    std::string error;
    ordered_json details = ordered_json::object();
    if (op == "update-state") {
        auto& u = app.updater; u.stop(); u.enabled = true; u.simulated = true;
        u.busy = u.downloading = false; u.errorVisible = false; u.status.clear();
        if (action.contains("release")) u.available = update::Release::parse(action.at("release"));
        else u.available.reset();
        if (action.contains("latest")) u.latest = update::Release::parse(action.at("latest"));
        else u.latest = u.available;
        u.enabled = action.value("enabled", true);
        u.downloading = action.value("downloading",false);
        u.busy = action.value("busy",u.downloading);
        u.lastCheckSucceeded = action.value("checkSucceeded",false);
        u.installPending = action.value("installPending",false);
        u.received = action.value("received",uint64_t(0));
        u.errorVisible = action.value("error",false);
        u.status = action.value("status","");
        if (action.value("ready",false)) {
            u.installPending = true; app.updateExitRequested = true; app.session.exitRequested = true;
        }
    }
    else if (op == "wait-directory-refresh") {
        app.waitDirectoryRefresh = action;
        app.waitDirectoryRefresh["tab"] = action.value("tab", st.workspaceId);
        if(action.contains("additionalExternalChecks")) app.waitDirectoryRefresh["externalChecks"]=prefabDirectoryRefreshReport(app).value("externalChecks",uint64_t(0))+action["additionalExternalChecks"].get<uint64_t>();
    }
    else if (op == "directory-checkpoint") details = prefabDirectoryRefreshReport(app);
    else if (op == "list-file-action") {
        requestListFileAction(st, action.at("kind").get<std::string>(), action.at("path").get<std::string>());
        if (action.contains("name")) std::snprintf(st.search.fileAction.name.data(), st.search.fileAction.name.size(), "%s", action.at("name").get<std::string>().c_str());
        st.search.fileAction.submit = action.value("submit", false);
    }
    else if (op == "list-feedback-checkpoint") {
        const auto& flash = st.search.prefabDropFlash;
        details = {{"label", action.value("label", "")}, {"scroll", st.search.resultsScrollY},
            {"flash", {{"path", flash.path}, {"started", flash.started}, {"alpha", flash.alpha}}},
            {"ensureVisibleFrames", st.search.ensureResultVisibleFrames},
            {"expandedDirectories", st.search.expandedDirectories}, {"current", st.currentAbs},
            {"selected", st.search.selResult}, {"nodeSelection", st.selection.selectedNodeId},
            {"controls", ordered_json::object()}};
        for (const auto& control : st.automation.testControls) details["controls"][control.first] =
            {control.second.x, control.second.y, control.second.z, control.second.w};
    }
    else if (op == "list-file-checkpoint") {
        details = {{"kind", st.search.fileAction.kind}, {"path", st.search.fileAction.path},
            {"error", st.search.fileAction.error}, {"directories", st.search.directories},
            {"selectedDirectory", st.search.selectedDirectoryAbs}, {"current", st.currentAbs},
            {"documentPath", st.editDocument->doc.path.u8string()}, {"dirty", st.editDocument->dirty()},
            {"controls", ordered_json::object()}};
        for (const auto& control : st.automation.testControls) details["controls"][control.first] =
            {control.second.x, control.second.y, control.second.z, control.second.w};
    }
    else if (op == "directory-resume") SendMessageW(app.platform.window, WM_ACTIVATEAPP, TRUE, 0);
    else if (op == "external-rename" || op == "external-remove") {
        std::error_code ec;
        if (op == "external-rename") fs::rename(u8path(action.at("source").get<std::string>()), u8path(action.at("path").get<std::string>()), ec);
        else fs::remove(u8path(action.at("path").get<std::string>()), ec);
        if (ec) error = ec.message();
    }
    else if (op == "wait-workspace-ready") {
        app.waitWorkspace = action.value("tab", st.workspaceId);
        app.waitWorkspaceStarted = workspaceLoadClockMs();
        if (auto* target = workspaceById(app, app.waitWorkspace)) app.workspaceLoader.request(app, *target, true);
        else { error = "test workspace not found"; app.waitWorkspace = 0; }
    }
    else if (op == "retry-workspace-load") {
        if (auto* target = workspaceById(app, action.value("tab", st.workspaceId))) {
            app.workspaceLoader.cancel(target->workspaceId); target->loading.requested = false;
            app.workspaceLoader.request(app, *target, true);
        } else error = "test workspace not found";
    }
    else if (op == "workspace-load-invalidate") invalidateResourcePreviews(app, st);
    else if (op == "workspace-auto-index") st.search.autoIndex = action.value("enabled", true);
    else if (op == "wait-workspace-index") app.waitWorkspaceIndex = true;
    else if (aiTestAction(app, st, action, details, error)) {}
    else if (op == "reference-checkpoint") {
        details["picker"] = st.panels.inspectorUi.pickerState();
        details["label"] = action.value("label", "");
        const auto* viewport = ImGui::GetMainViewport();
        details["workBounds"] = {viewport->WorkPos.x, viewport->WorkPos.y,
            viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y};
        details["maximized"] = IsZoomed(app.platform.window) != FALSE;
        details["controls"] = ordered_json::object();
        for (const auto& entry : st.panels.inspectorUi.controlRects) {
            const auto& r = entry.second;
            details["controls"][entry.first] = {r.x, r.y, r.z, r.w};
        }
    }
    else if (op == "atlas-checkpoint") {
        details["atlas"] = atlas::testState();
        const auto* viewport = ImGui::GetMainViewport();
        details["workBounds"] = {viewport->WorkPos.x, viewport->WorkPos.y,
            viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y};
        details["maximized"] = IsZoomed(app.platform.window) != FALSE;
        details["frame"] = ImGui::GetFrameCount();
        details["label"] = action.value("label", "");
        details["controls"] = ordered_json::object();
        for (const auto& entry : st.automation.testControls)
            if (entry.first.rfind("atlas-", 0) == 0) {
                const auto& r = entry.second;
                details["controls"][entry.first] = {r.x, r.y, r.z, r.w};
            }
    }
    else if (atlas::testAction(action, error, atlasProjectRoot(st))) {}
    else if (op == "save-dialog")
        app.testPrefabSaveChoices.push_back({action.value("path", ""), action.value("error", ""), action.value("overwrite", false)});
    else if (op == "new-prefab") requestWorkspace(app, "new-prefab", st.workspaceId);
    else if (op == "new-tab" || op == "activate-tab" || op == "close-tab")
        requestWorkspace(app, op == "new-tab" ? "new" : op == "activate-tab" ? "activate" : "close",
            action.value("tab", st.workspaceId), action.value("path", ""), action.value("root", ""));
    else if (op == "reorder-tabs" && app.sessionReady) {
        app.session.pendingOrder = action.at("tabs").get<std::vector<uint64_t>>(); app.session.forceTabOrder = true;
    }
    else if (op == "rebuild-index") startRebuildIndex(app, st);
    else if (op == "export-slices") startSliceExport(app, st);
    else if (op == "open-dynamic") {
        const int index = action.value("index", 0);
        if (index < 0 || index >= int(st.search.dynRows.size())) error = "test dynamic widget not found";
        else requestWorkspace(app, "new", st.workspaceId, st.search.dynRows[index].path);
    }
    else if (op == "save-session") saveGuiState(app, st);
    else if (op == "external-write-text") writeFileBin(u8path(action.value("path", st.currentAbs)), action.at("text").get<std::string>(), error);
    else if (op == "external-write")
        writeFileBin(u8path(action.value("path", st.currentAbs)), action.at("document").dump(2), error);
    else if (op == "external-copy") {
        std::error_code ec;
        fs::copy_file(u8path(action.at("source").get<std::string>()), u8path(action.at("path").get<std::string>()),
                      fs::copy_options::overwrite_existing, ec);
        if (ec) error = ec.message();
    }
    else if (op == "directory") {
        setWorkspacePrefabRoot(st, action.value("path", st.prefabRoot)); ++st.search.directoryGeneration;
        if (!st.search.indexExplicit) st.search.indexPath.clear();
        configureWorkspaceIndex(st); st.search.indexLoaded = st.search.descByRelBuilt = false; st.search.descByRel.clear();
        st.search.expandedDirectories.clear(); st.search.directoryExpansionInitialized = false;
        st.search.searchBuf[0] = '\0'; st.search.selStructure.clear(); st.search.selFunction.clear(); refreshList(st);
    }
    else if (op == "undo" || op == "redo") st.editing.historyRequested = op == "undo" ? -1 : 1;
    else if (op == "set") error = st.editDocument->set(action.value("id", -1), action.value("path", ""), action.at("value"));
    else if (op == "add" || op == "remove")
        error = st.editDocument->resizeArray(action.value("id", -1), action.value("path", ""),
            op == "remove" ? action.value("index", 0) : -1, action.value("type", ""));
    else if (op == "drop-files") {
        const std::string target = action.value("target", "preview-view");
        auto found = st.automation.testControls.find(target);
        if (found == st.automation.testControls.end()) error = "drop target not found: " + target;
        else {
            const auto& rect = found->second;
            // DROPFILES.pt 按客户区坐标填写（真机拖放时 DragQueryPoint 也返回客户区坐标），
            // 控件矩形本身就是客户区坐标，直接放进去即可。这里**不要** ScreenToClient：
            // 那会替生产代码把坐标错误「抵消」掉，测试就再也测不出落点坐标系的问题。
            POINT point{LONG(rect.x+(rect.z-rect.x)*action.value("x",.5f)),
                        LONG(rect.y+(rect.w-rect.y)*action.value("y",.5f))};
            std::wstring paths;
            for (const auto& value : action.at("paths")) { paths += u8path(value.get<std::string>()).wstring(); paths.push_back(L'\0'); }
            paths.push_back(L'\0');
            auto block = GlobalAlloc(GHND, sizeof(DROPFILES)+paths.size()*sizeof(wchar_t));
            auto* data = static_cast<DROPFILES*>(GlobalLock(block));
            if (!data) { if (block) GlobalFree(block); error = "allocate drop failed"; }
            else {
                data->pFiles = sizeof(DROPFILES); data->pt = point; data->fWide = TRUE;
                std::memcpy(reinterpret_cast<char*>(data)+sizeof(DROPFILES), paths.data(), paths.size()*sizeof(wchar_t));
                GlobalUnlock(block);
                SendMessageW(app.platform.window, WM_DROPFILES, reinterpret_cast<WPARAM>(block), 0);
                details["queued"] = app.referenceDrops.size();
            }
        }
    }
    else if (op == "reference-file-choice") st.automation.referenceFileChoices.push_back(action.value("path", ""));
    else if (op == "inspect") {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.preview.skeleton, path, action.value("id", -1))) { selectByPath(st, path); st.panels.showInspector = true; }
        else error = "test node not found";
    } else if (op == "open") {
        st.editing.pendingOpenPath = action.value("path", ""); st.editing.pendingAction = true;
        st.editing.pendingClose = st.editing.actionApproved = false;
    } else if (op == "close") app.platform.closeRequested = true;
    else if (op == "panel") setPanelPreferredWidth(app, st, WidthPanel::Node, action.value("width", st.panels.rightW));
    else if (op == "inspector-panel") setPanelPreferredWidth(app, st, WidthPanel::Inspector, action.value("width", st.panels.inspectorWidthBase * app.theme.scale));
    else if (op == "list-panel") setPanelPreferredWidth(app, st, WidthPanel::List, action.value("width", st.panels.leftW));
    else if (op == "list-scroll") {
        st.search.resultsScrollY = action.value("results", st.search.resultsScrollY);
        st.search.dynamicScrollY = action.value("dynamic", st.search.dynamicScrollY);
        st.search.restoreResultsScroll = st.search.restoreDynamicScroll = true;
    }
    else if (op == "viewport-size") {
        RECT windowRect{}, clientRect{};
        GetWindowRect(app.platform.window, &windowRect); GetClientRect(app.platform.window, &clientRect);
        const int width = std::max(320, action.value("width", 1280));
        const int height = std::max(240, action.value("height", 720));
        SetWindowPos(app.platform.window, nullptr, 0, 0,
            width + windowRect.right - windowRect.left - clientRect.right,
            height + windowRect.bottom - windowRect.top - clientRect.bottom,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    else if (op == "minimize-window") {
        ShowWindow(app.platform.window, SW_SHOWMINNOACTIVE);
        if (!IsIconic(app.platform.window)) error = "window did not minimize";
    }
    else if (op == "maximize-window") {
        ShowWindow(app.platform.window, SW_MAXIMIZE);
        if (!IsZoomed(app.platform.window)) error = "window did not maximize";
    }
    else if (op == "restore-window") {
        ShowWindow(app.platform.window, SW_RESTORE);
        if (IsZoomed(app.platform.window) || IsIconic(app.platform.window)) error = "window did not restore";
    }
    else if (op == "window-size") ImGui::SetWindowSize(action.value("name", "").c_str(),
        ImVec2(action.value("width", 0.0f), action.value("height", 0.0f)));
    else if (op == "window-position") ImGui::SetWindowPos(action.value("name", "").c_str(),
        ImVec2(action.value("x", 0.0f), action.value("y", 0.0f)));
    else if (op == "wait") Sleep(std::min(action.value("ms", 0u), 5000u));
    else if (op == "frame-delta") ImGui::GetIO().DeltaTime = std::max(0.001f, action.value("seconds", 0.001f));
    else if (op == "font-sample-checkpoint") {
        const auto& panel = app.dxFontCatalog;
        details["ready"] = bool(panel.sampleTexture);
        details["errorText"] = panel.sampleError;
        details["missing"] = panel.missingGlyphs;
        details["text"] = panel.sampleText;
    }
    else if (op == "scroll-checkpoint") {
        details["enabled"] = st.preview.scroll.enabled;
        details["bars"] = ordered_json::array();
        for (const auto& bar : st.preview.scroll.bars) {
            const auto& handle = *st.preview.previewTree->byIdx.at(bar.handle);
            details["bars"].push_back({{"offset",bar.offset},{"limit",bar.limit},
                {"size",bar.vertical ? handle.height : handle.width}});
        }
        details["zoom"] = st.canvas.zoom;
    }
    else if (op == "tree-checkpoint") {
        const auto imageHash=testImageHash(st);
        details["tree"] = nodeTreeTestState(app, st);
        details["skeleton"] = st.preview.skeleton;
        details["document"] = st.editDocument->doc.arr;
        details["dirty"] = st.editDocument->dirty();
        details["revision"] = st.editDocument->revision;
        details["renderedRevision"] = st.preview.renderedRevision;
        details["textInputActive"] = ImGui::GetActiveID() != 0 && ImGui::GetActiveID() == GImGui->InputTextState.ID;
        details["imageHash"] = imageHash;details["imageHashLimited"]=testImageHashLimited(st);
    }
    else if (op == "preview-save") {
        if (!ensurePreviewPixels(st)) error="preview readback failed";
        else pr::writePngRgba(action.value("path",""),st.preview.lastImage,error);
    }
    else if (op == "layout-checkpoint") {
        details["propertyLabels"] = st.panels.inspectorUi.propertyLabels;
        details["referenceWidth"] = st.panels.layoutReferenceW;
        details["widths"] = {st.panels.listLayoutW, st.panels.canvasLayoutW, st.panels.nodeLayoutW, st.panels.inspectorLayoutW};
        details["ratios"] = {st.panels.leftRatio, st.panels.rightRatio, st.panels.inspectorRatio};
        details["canvasSize"] = {st.canvas.lastCanvasSize.x, st.canvas.lastCanvasSize.y};
        details["controls"] = ordered_json::object();
        for (const auto& entry : st.automation.testControls) {
            const auto& r = entry.second;
            details["controls"][entry.first] = {r.x, r.y, r.z, r.w};
        }
    }
    else if (op == "bounds-pixel-oracle") {
        // Independent full-canvas rendering of the target and its ancestor mask chain.
        // No probeNodeLayer / semantic boundary implementation is used here.
        pr::Image pixels;
        if(!oracleLayer(app,st,action.at("node"),action.value("kind",std::string("image")),pixels,error,action.value("renderer","")=="gpu"))return;
        int l=0,t=0,r=0,b=0;details["available"]=pr::alphaBounds(pixels,32,l,t,r,b);
        if(details["available"]==true)details["bounds"]={{"left",l},{"top",t},{"right",r+1},{"bottom",b+1},{"width",r+1-l},{"height",b+1-t}};
        uint64_t count=0;for(size_t i=3;i<pixels.pixels.size();i+=4)if(pixels.pixels[i]>=32)++count;
        details["pixelCount"]=count;
    }
    else if (op == "spatial-pixel-oracle") {
        pr::Image a,b;
        if(!oracleLayer(app,st,action.at("a"),action.value("aKind",std::string("image")),a,error)||
           !oracleLayer(app,st,action.at("b"),action.value("bKind",std::string("image")),b,error))return;
        uint64_t aCount=0,bCount=0,intersection=0;
        for(size_t i=3;i<a.pixels.size();i+=4) {const bool x=a.pixels[i]>=32,y=b.pixels[i]>=32;aCount+=x;bCount+=y;intersection+=x&&y;}
        details["pixels"]={{"reference",aCount},{"candidate",bCount},{"intersection",intersection},{"outside",bCount-intersection}};
    }
    else if (op == "preview-checkpoint") {
        details["renderedRevision"]=st.preview.renderedRevision;
        details["frameSerial"]=st.preview.frameSerial;
        details["labelFullTextTip"]=st.automation.labelFullTextTip;
        details["buttonHoverTip"]=st.automation.buttonHoverTip;
        details["synchronousRenders"]=st.loading.synchronousRenders;
        details["previewInvalidated"]=st.preview.previewInvalidated;
        details["layoutSourcesCaptured"]=st.preview.layoutSources.captured;
        details["layoutSourceWrites"]=st.preview.layoutSources.trace.writes.size();
        details["boundFactsNodes"]=st.preview.boundFacts.size();
        details["pixelMaskBytes"]=st.preview.pixelMasks.used;
        details["pixelMaskCount"]=st.preview.pixelMasks.entries.size();
        details["visualProbeCount"]=st.preview.visualProbeCount;
        const auto imageHash=testImageHash(st);
        details["renderer"]=st.preview.gpuFrame?"gpu":"cpu";
        details["textBackend"]=st.preview.previewRenderOptions.textRasterBackend;
        details["skiaLoaded"]=GetModuleHandleW(L"libSkiaSharp.dll")!=nullptr;
        details["gpuFallback"]=st.preview.gpuFallbackReason;
        details["gpuCacheBytes"]=st.preview.gpuPreview?st.preview.gpuPreview->cacheBytes():0;
        details["imageHash"] = imageHash;details["imageHashLimited"]=testImageHashLimited(st);
        details["gpuView"]=testGpuView(st);
        details["time"] = st.playback.sfxNodeTimes[st.playback.sfxSelectedId];
        details["animationTime"] = st.playback.animationNode >= 0 ? st.playback.animationNodeTimes[st.playback.animationNode] : 0.0f;
        details["animationPlaying"] = st.playback.animationPlaying;
        details["animationRef"] = st.playback.animationRef;
        details["animationClipCount"] = st.playback.animationClips.size();
        details["animationRows"] = ordered_json::array();
        for (const auto& clip : st.playback.animationClips)
            details["animationRows"].push_back({{"ref", clip.ref}, {"name", clip.name},
                {"available", clip.available}, {"error", clip.error}});
        details["hasFrame"] = !st.playback.sfxFrame.empty();
    }
    else if (op == "scroll") st.automation.inspectorScrollRequest = action.value("y", 0.0f);
    else if (op == "tree-scroll") {
        st.automation.treeScrollX = action.value("x", 0.0f); st.panels.treeScrollY = action.value("y", 0.0f);
        st.panels.restoreTreeScroll = true;
    }
    else if (op == "view") {
        st.canvas.zoom = action.value("zoom", st.canvas.zoom);
        st.canvas.pan.x = action.value("x", st.canvas.pan.x); st.canvas.pan.y = action.value("y", st.canvas.pan.y);
    } else if (op == "save") { if (!saveEditedPrefab(app, st)) error = st.panels.inspectorUi.error; }
    else if (op == "svn-no-launch") app.svn.testNoLaunch = true;
    else if (op == "svn-update") requestSvnUpdate(app, st);
    else if (op == "svn-commit") requestSvnCommit(app, st);
    else if (op == "svn-submit") requestSvn(app, st, action.value("all", false));
    else if (op == "svn-stop") stopSvn(app);
    else if (op == "svn-pause") app.svn.testPauseAt = action.value("stage", "");
    else if (op == "svn-progress-text") {
        std::lock_guard<std::mutex> lock(app.svn.progress->mutex); app.svn.progress->text = action.value("text", "");
        if (action.value("result", false)) app.svn.result.message = action.value("text", "");
    }
    else if (op == "svn-layout") {
        for (const auto* name : {"svn-dialog", "svn-stop", "svn-close"}) {
            const auto it = st.automation.testControls.find(name);
            if (it != st.automation.testControls.end()) {
                const auto& r = it->second; details[name] = {r.x, r.y, r.z, r.w};
            }
        }
    }
    else if (op == "wait-svn-stage") {
        const auto stage = action.value("stage", "result");
        const auto until = GetTickCount64() + 60000;
        bool ready = false;
        while (app.svn.active && GetTickCount64() < until) {
            ready = stage == "generating" ? app.svn.generating : app.svn.pending.valid() &&
                app.svn.pending.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
            if (ready) break;
            pollWorkspaceTasks(app); app.workspaceLoader.poll(app); pollSvn(app); Sleep(10);
        }
        if (!ready) error = "SVN test stage wait timed out";
    }
    else if (op == "wait-svn") {
        const auto until = GetTickCount64() + 60000;
        while (app.svn.active && GetTickCount64() < until) {
            pollWorkspaceTasks(app); app.workspaceLoader.poll(app); pollSvn(app); Sleep(10);
        }
        if (app.svn.active) error = "SVN test wait timed out";
    }
    else if (op == "save-ccreator") saveAndGenerateCcreator(app, st);
    else if (op == "wait-ccreator") {
        auto& job = ccreatorExportState(app);
        if (job.pending.valid() && job.pending.wait_for(std::chrono::seconds(10)) != std::future_status::ready) error = "ccreator test wait timed out";
        else pollWorkspaceTasks(app);
    }
    else if (op == "export") {
        pr::SliceExportOptions options;
        options.prefabPath = documentContextPath(st); options.document = st.editDocument->snapshot();
        options.outputDir = action.value("path", ""); options.textRasterBackend = "freetype";
        details["result"] = pr::exportPrefabSlices(options);
        if (!details["result"].value("ok", false)) error = details["result"].value("error", "export failed");
    }
    else if (op == "search") {
        std::snprintf(st.search.searchBuf, sizeof(st.search.searchBuf), "%s", action.value("query", "").c_str()); runSearch(app, st);
    } else if (op == "text") ImGui::GetIO().AddInputCharactersUTF8(action.value("value", "").c_str());
    else if (op == "key") {
        const auto key = action.value("key", "enter"); const bool down = action.value("down", true);
        if (key == "ctrl+a") { ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, down); ImGui::GetIO().AddKeyEvent(ImGuiKey_A, down); }
        else if (key == "ctrl") ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, down);
        else if (key == "alt") ImGui::GetIO().AddKeyEvent(ImGuiMod_Alt, down);
        else if (key == "super") ImGui::GetIO().AddKeyEvent(ImGuiMod_Super, down);
        else if (key == "c") ImGui::GetIO().AddKeyEvent(ImGuiKey_C, down);
        else if (key == "v") ImGui::GetIO().AddKeyEvent(ImGuiKey_V, down);
        else if (key == "shift+1") injectShotKey(key, down);
        else if (key == "ctrl+n" || key == "ctrl+s" || key == "ctrl+alt+s" || key == "ctrl+c" || key == "ctrl+x" || key == "ctrl+v" || key == "ctrl+d" || key == "ctrl+z" || key == "ctrl+y" || key == "ctrl+up" || key == "ctrl+down" || key == "ctrl+plus" || key == "ctrl+minus" || key == "ctrl+0") injectShotKey(key, down);
        else {
            static const std::map<std::string, ImGuiKey> keys = {{"escape", ImGuiKey_Escape}, {"enter", ImGuiKey_Enter},
                {"keypad-enter", ImGuiKey_KeypadEnter},
                {"up", ImGuiKey_UpArrow}, {"down", ImGuiKey_DownArrow}, {"left", ImGuiKey_LeftArrow}, {"right", ImGuiKey_RightArrow},
                {"home", ImGuiKey_Home}, {"end", ImGuiKey_End},
                {"backspace", ImGuiKey_Backspace}, {"tab", ImGuiKey_Tab}, {"t", ImGuiKey_T}, {"w", ImGuiKey_W},
                {"h", ImGuiKey_H}, {"z", ImGuiKey_Z}, {"y", ImGuiKey_Y}, {"f2", ImGuiKey_F2}, {"f5", ImGuiKey_F5},
                {"del", ImGuiKey_Delete}, {"shift", ImGuiMod_Shift}};
            const auto it = keys.find(key);
            if (it == keys.end()) error = "unknown test key: " + key;
            else ImGui::GetIO().AddKeyEvent(it->second, down);
        }
    } else if (op == "wheel") {
        ImGui::GetIO().AddMouseWheelEvent(action.value("horizontal", 0.0f), action.value("ticks", 0.0f));
    } else if (op == "input-trickle") {
        ImGui::GetIO().ConfigInputTrickleEventQueue = action.value("enabled", true);
    } else if (op == "pointer") {
        ImGui::GetIO().AddMousePosEvent(action.at("x").get<float>(), action.at("y").get<float>());
        if (action.contains("down")) ImGui::GetIO().AddMouseButtonEvent(action.value("button", 0), action.at("down").get<bool>());
    } else if (op == "focus-event") {
        ImGui::GetIO().AddFocusEvent(action.at("focused").get<bool>());
    } else if (op == "move-checkpoint") {
        details["document"] = st.editDocument->doc.arr;
        details["dirty"] = st.editDocument->dirty();
        details["active"] = bool(st.canvas.moveDrag);
        details["anchor"] = {st.canvas.moveAnchor.x, st.canvas.moveAnchor.y};
    } else if (op == "click" || op == "release" || op == "hover") {
        const auto target = action.value("target", "");
        ImVec4 rect{}; bool found = false;
        const auto a = st.automation.testControls.find(target), b = st.panels.inspectorUi.controlRects.find(target);
        if (a != st.automation.testControls.end()) { rect = a->second; found = true; }
        else if (b != st.panels.inspectorUi.controlRects.end()) { rect = b->second; found = true; }
        if (target == "canvas-node" && st.preview.previewTree && st.automation.testControls.count("preview-view")) {
            const auto it = st.preview.previewTree->byIdx.find(action.value("id", -1));
            if (it != st.preview.previewTree->byIdx.end()) {
                const auto& node = *it->second;
                const auto view = st.automation.testControls.at("preview-view");
                const float zoom = st.canvas.zoom;
                const float x = (view.x + view.z)/2 + st.canvas.pan.x + (node.absLeft-st.preview.imgW/2.)*zoom;
                const float y = (view.y + view.w)/2 + st.canvas.pan.y +
                    (st.preview.imgH/2.-node.absBottom-node.absHeight)*zoom;
                rect = {x,y,float(x+node.absWidth*zoom),float(y+node.absHeight*zoom)};
                found = true;
            }
        }
        if (found) {
            ImGui::GetIO().AddMousePosEvent(rect.x + (rect.z - rect.x) * action.value("x", 0.5f),
                                          rect.y + (rect.w - rect.y) * action.value("y", 0.5f));
            if (op != "hover") ImGui::GetIO().AddMouseButtonEvent(action.value("button", 0), op == "click");
        } else error = "test control not found: " + target;
    } else error = "unknown test operation";
    details["op"] = op; details["error"] = error;
    st.automation.testEvents.push_back(std::move(details));
    if (app.sessionReady) app.session.events.push_back(st.automation.testEvents.back());
}

void writeInspectorTestReport(Application& app, const WorkspaceState& fallback, const std::string& path, bool running) {
    // 非 const：测距报告会按需探测视觉边界（见 lookupVisualBounds）。
    WorkspaceState& st = activeWorkspace(app, const_cast<WorkspaceState&>(fallback));
    if (path.empty()) return;
    ordered_json controls = ordered_json::object();
    auto add = [&](const std::map<std::string, ImVec4>& rects) {
        for (const auto& kv : rects) controls[kv.first] = {kv.second.x, kv.second.y, kv.second.z, kv.second.w};
    };
    add(st.automation.testControls); if (st.panels.showInspector && !st.panels.nodePanelCollapsed) add(st.panels.inspectorUi.controlRects);
    const auto hash = testImageHash(st);
    ordered_json report = {{"document", st.editDocument->doc.arr}, {"dirty", st.editDocument->dirty()},
        {"listFiles", {{"kind", st.search.fileAction.kind}, {"error", st.search.fileAction.error},
            {"directories", st.search.directories}, {"selectedDirectory", st.search.selectedDirectoryAbs},
            {"documentPath", st.editDocument->doc.path.u8string()}}},
        {"canUndo", st.editDocument->canUndo()}, {"canRedo", st.editDocument->canRedo()}, {"drafts", st.panels.inspectorUi.hasDrafts()},
        {"inspector", st.panels.showInspector}, {"inspectorDocked", st.panels.inspectorDocked}, {"selected", st.selection.selectedNodeId}, {"current", st.currentAbs},
        {"error", st.panels.inspectorUi.error}, {"events", st.automation.testEvents}, {"controls", controls}, {"running", running},
        {"ccreator", {{"busy", ccreatorExportBusy(app)}, {"starts", ccreatorExportState(app).starts}, {"result", ccreatorExportState(app).lastResult}}},
        {"svn", {{"active", app.svn.active}, {"ok", app.svn.result.ok}, {"cancelled", app.svn.result.cancelled}, {"message", app.svn.result.message},
            {"launchRequests", app.svn.testLaunchRequests},
            {"updateRequests", app.svn.testUpdateRequests}, {"updatePaths", app.svn.testUpdatePaths},
            {"commitRequests", app.svn.testCommitRequests}, {"commitPaths", app.svn.testCommitPaths},
            {"commitTooltip", app.svn.testCommitTooltip}, {"directoryActionsEnabled", canRequestDirectorySvn(app)},
            {"prefabCount", app.svn.prefabs.size()}, {"groupCount", app.svn.result.groups.size()}, {"log", app.svn.result.log}}},
        {"atlas", atlas::testState()},
        {"status", st.logging.status}, {"log", st.logging.log}, {"unsavedPopup", st.editing.unsavedPopup},
        {"saveErrorPopup", st.editing.saveErrorPopup}, {"saveError", st.editing.saveError},
        {"zoom", st.canvas.zoom}, {"pan", {st.canvas.pan.x, st.canvas.pan.y}},
        {"renderer",st.preview.gpuFrame?"gpu":"cpu"},{"gpuFallback",st.preview.gpuFallbackReason},
        {"gpuCacheBytes",st.preview.gpuPreview?st.preview.gpuPreview->cacheBytes():0},
        {"imageHash", hash}, {"imageHashLimited",testImageHashLimited(st)}, {"gpuView",testGpuView(st)},
        {"imageSize", {st.preview.imgW, st.preview.imgH}},
        {"previewHoverDoc", {st.automation.lastHoverDocX, st.automation.lastHoverDocY}},
        {"previewHoverName", st.automation.lastHoverName}, {"previewState", buildPreviewStateJson(st)},
        {"measurement", buildMeasurementReport(st)},
        {"treeScroll", {st.automation.treeScrollX, st.panels.treeScrollY}}, {"skeleton", st.preview.skeleton},
        {"nodePanelCollapsed", st.panels.nodePanelCollapsed}, {"nodePanelWidth", st.panels.rightW},
        {"inspectorPanelWidth", st.panels.inspectorLayoutW}, {"inspectorWidth", st.panels.inspectorWidthBase * app.theme.scale},
        {"listPanelCollapsed", st.panels.listPanelCollapsed}, {"listPanelWidth", st.panels.leftW},
        {"layoutReferenceWidth", st.panels.layoutReferenceW},
        {"layoutWidths", {st.panels.listLayoutW, st.panels.canvasLayoutW, st.panels.nodeLayoutW, st.panels.inspectorLayoutW}},
        {"panelRatios", {st.panels.leftRatio, st.panels.rightRatio, st.panels.inspectorRatio}},
        {"logVisible", st.panels.logVisible}, {"logPanelHeight", st.panels.logLayoutH},
        {"listView", st.search.directoryView ? "directory" : "flat"},
        {"expandedDirectories", st.search.expandedDirectories},
        {"directoryRevealPending", st.search.directoryRevealFrames > 0},
        {"directorySelection", st.search.selDirectory},
        {"resultPathIndexBuilds", st.search.resultPathIndexBuilds}, {"resultIdentityScans", st.search.resultIdentityScans},
        {"listScroll", {st.search.resultsScrollY, st.search.dynamicScrollY}}, {"listSelection", st.search.selResult},
        {"dynamicSelection", st.search.selDyn},
        {"listScrollPending", st.search.scrollResults}, {"listTopPending", st.search.scrollResultsToTop},
        {"listEnsureVisiblePending", st.search.ensureResultVisibleFrames},
        {"prefabDropFlash", {{"path", st.search.prefabDropFlash.path},
            {"started", st.search.prefabDropFlash.started}, {"alpha", st.search.prefabDropFlash.alpha}}},
        {"canvasSize", {st.canvas.lastCanvasSize.x, st.canvas.lastCanvasSize.y}}, {"inspectorScroll", st.panels.inspectorScrollY},
        {"drafts", st.panels.inspectorUi.hasDrafts()}, {"focusPanel", st.panels.focusPanel},
        {"showRuler", st.canvas.showRuler}, {"guidesVisible", st.canvas.guides->visible},
        {"showSpacing", st.canvas.showSpacing},
        {"moveGizmo", {{"enabled", st.canvas.moveToolEnabled}, {"visible", st.canvas.moveVisible},
            {"active", bool(st.canvas.moveDrag)}, {"hover", st.canvas.moveHover}, {"error", st.canvas.moveError},
            {"anchor", {st.canvas.moveAnchor.x, st.canvas.moveAnchor.y}},
            {"placement", {st.canvas.movePlacement.x, st.canvas.movePlacement.y}}}},
        {"horizontalGuides", st.canvas.guides->horizontal}, {"verticalGuides", st.canvas.guides->vertical},
        {"guideDragAxis", st.canvas.guideDragAxis}, {"guideDragPosition", st.canvas.guideDragPosition},
        {"guideHoverAxis", st.canvas.guideHoverAxis}, {"guideHoverIndex", st.canvas.guideHoverIndex},
        {"treeRevealPending", st.panels.expandTreePending}, {"treeScrollPending", false}};
    report["update"] = {{"available",app.updater.available.has_value()},{"busy",app.updater.busy},
        {"downloading",app.updater.downloading},{"installPending",app.updater.installPending},
        {"checkSucceeded",app.updater.lastCheckSucceeded},{"downloadStarts",app.updater.downloadStarts},
        {"displayNotes",app.updater.available ? app.updater.available->notesSince(VK_EDITOR_VERSION) : std::string()},
        {"historyNotes",app.updater.latest ? app.updater.latest->allNotes() : std::string()},
        {"exitRequested",app.session.exitRequested},{"status",app.updater.status}};
    report["labelFullTextTip"] = st.automation.labelFullTextTip;
    report["buttonHoverTip"] = st.automation.buttonHoverTip;
    report["dxResourceAudit"] = {{"status", app.resourceAudit.status},
        {"running", app.resourceAudit.process != nullptr}, {"report", app.resourceAudit.report.u8string()}};
    if (app.resourceScan.paths.isHd) {
        const auto& state = app.resourceScan.status;
        ordered_json choices = ordered_json::array();
        if (st.preview.visualProbeIndex)
            for (const auto& choice : st.preview.visualProbeIndex->dxChoices()) choices.push_back(choice.uuid);
        report["dxResourceScanFilter"] = {{"enabled", state.configured}, {"active", state.active},
            {"error", state.error}, {"choiceUuids", std::move(choices)}};
    }
    report["inspectorLanguage"] = inspector::inspectorLanguageCode(app.session.inspectorLanguage);
    report["nodeTree"] = nodeTreeTestState(app, st);
    ordered_json temporaryReferences = ordered_json::array();
    for (const auto& kv : st.reference.references.nodes) {
        const auto& node = kv.second;
        temporaryReferences.push_back({{"id", node.id}, {"parent", node.parentId}, {"path", node.path},
            {"x", node.x}, {"y", node.y}, {"width", node.width}, {"height", node.height},
            {"opacity", node.opacity}, {"visible", node.visible}, {"parentToken", node.parentToken}});
    }
    report["temporaryReferences"] = std::move(temporaryReferences);
    report["ai"] = aiTestReport(app);
    report["propertyLabels"] = st.panels.showInspector && !st.panels.nodePanelCollapsed
        ? ordered_json(st.panels.inspectorUi.propertyLabels) : ordered_json::object();
    const auto preview = st.panels.inspectorUi.previewInfo();
    report["pickerPreview"] = {{"active", preview.active}, {"loading", preview.loading},
        {"label", preview.label}, {"error", preview.error}, {"width", preview.width},
        {"height", preview.height}, {"serial", preview.serial}, {"fontPreview", preview.fontPreview},
        {"font", {{"type", preview.font.type}, {"family", preview.font.family}, {"text", preview.font.text},
            {"missing", preview.font.missing}, {"nativeSize", preview.font.nativeSize},
            {"glyphCount", preview.font.glyphCount}, {"hasGlyphs", preview.font.hasGlyphs}}}};
    report["referenceLog"] = st.panels.inspectorUi.referenceLog();
    // SFX 预览状态（供自动化断言：选中/播放/时间/时长）
    {
        float sfxT = 0.0f;
        const auto it = st.playback.sfxNodeTimes.find(st.playback.sfxSelectedId);
        if (it != st.playback.sfxNodeTimes.end()) sfxT = it->second;
        report["sfx"] = {{"selectedId", st.playback.sfxSelectedId}, {"playing", st.playback.sfxPlaying},
                         {"time", sfxT}, {"duration", st.playback.sfxDuration}, {"loop", st.playback.sfxLoop},
                         {"enabled", st.playback.sfxEnabled}, {"root", st.playback.sfxRoot},
                         {"requested", st.playback.sfxRequested}, {"backend", "client"},
                         {"engineReady", st.playback.sfxService && st.playback.sfxService->engineReady()}, {"prepared", st.playback.sfxPrepared},
                         {"generation", st.playback.sfxGeneration}, {"requestMs", st.playback.sfxLastRequestMs},
                         {"state", st.playback.sfxService ? pr::sfxPreviewStateName(st.playback.sfxService->state()) : "idle"},
                         {"launches", st.playback.sfxService ? st.playback.sfxService->launches() : 0},
                         {"error", st.playback.sfxBackendError}, {"hasFrame", !st.playback.sfxFrame.empty()}};
    }
    report["picker"] = st.panels.inspectorUi.pickerState();
    report["componentClipboard"] = st.panels.inspectorUi.componentClipboardState();
    if (app.sessionReady) {
        const auto error = app.session.nodeClipboard.refresh();
        auto entries = ordered_json::array();
        for (const auto& entry : app.session.nodeClipboard.entries()) entries.push_back({{"id", entry.entryId},
            {"name", entry.nodeName}, {"source", entry.sourcePath}, {"node", entry.sourceNode},
            {"path", entry.sourceNodePath}, {"time", entry.copiedAt}, {"selected", st.editing.nodePasteSelection.count(entry.entryId) != 0}});
        ordered_json batchNames = ordered_json::array();
        for (const auto& node : app.session.nodeClipboard.latestBatch()) batchNames.push_back(node.nodeName);
        report["nodeClipboard"] = {{"latestBatch", batchNames}, {"entries", entries}, {"error", error}, {"message", st.editing.nodePasteError},
            {"latest", app.session.nodeClipboard.latest() ? app.session.nodeClipboard.latest()->nodeName : ""},
            {"parent", st.editing.nodePasteParent}};
    }
    // A clipboard manager may be reading the freshly published text at the end of a shot.
    const char* clipboardText = ImGui::GetClipboardText();
    for (int attempt = 0; !clipboardText && attempt < 10 && IsClipboardFormatAvailable(CF_UNICODETEXT); ++attempt) {
        Sleep(10);
        clipboardText = ImGui::GetClipboardText();
    }
    report["clipboard"] = clipboardText == nullptr ? "" : clipboardText;
    if (app.sessionReady) {
        report["sfxTimings"] = app.session.sfxTimings;
        report["firstFrameMs"] = app.session.firstFrameMs;
        report["sfxEngines"] = ordered_json::array();
        for (const auto& pair : app.session.sfxEngines)
            report["sfxEngines"].push_back({{"root",pair.first},{"launches",pair.second.service->launches()},
                {"ready",pair.second.service->engineReady()}, {"state",pr::sfxPreviewStateName(pair.second.service->state())}});
    }
    ImVec4 referenceRect;
    report["sfxReferenceRect"] = selectedSfxReferenceRect(st, referenceRect)
        ? ordered_json::array({referenceRect.x, referenceRect.y, referenceRect.z, referenceRect.w}) : ordered_json();
    report["pssPicker"] = ordered_json::parse(st.panels.inspectorUi.pssPicker().state().dump());
    report["workspaces"] = workspaceTestReport(app);
    report["recentModified"] = recentModifiedJson(app);
    report["workspaceLoads"] = app.workspaceLoadTimings;
    report["workspaceSwitches"] = app.workspaceSwitchTimings;
    report["workspaceFrames"] = app.workspaceFrameTimings;
    report["workspaceLoadBytes"] = app.workspaceLoader.retainedBytes();
    if (app.sessionReady) { report["activeWorkspace"] = app.session.activeId; report["events"] = app.session.events; }
    std::string err;
    if (!writeFileBin(u8path(path), report.dump(2), err)) std::fprintf(stderr, "report: %s\n", err.c_str());
}
}
