#include "editor_context.h"
#include "editor_command_host.h"
#include "editor_capabilities.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_selection.h"
#include "editor_persistence.h"
#include "editor_tree_panel.h"
#include "editor_reference.h"
#include "editor_ai_controller.h"
#include "editor_ai_panel.h"
#include <fstream>
#include <limits>
#include <unordered_map>
#include "editor_log.h"

namespace editor {

static bool aiReadOnlyTurn(Application& app);
static void aiRevealPendingInteraction(AiConversation& conversation);
static std::string aiBase64(const std::string& bytes);
static std::string aiToolLabel(std::string tool);
static std::string aiLocalSummary(Application& app);
static ordered_json aiFailure(const std::string& message);
static ordered_json aiToolResponse(ordered_json result);
static void aiReply(const std::shared_ptr<prefab_ai::BridgeRequest>& request, ordered_json response);
static void aiRecordTool(Application& app, const std::string& name, const ordered_json& arguments, const ordered_json& result);
static void aiAfterTool(Application& app, const std::string& name, const ordered_json& args, ordered_json result, const std::shared_ptr<prefab_ai::BridgeRequest>& request = nullptr);
static ordered_json aiColorValue(const uint8_t* pixel);
static ordered_json aiImageColors(const pr::Image& image, const ordered_json* sample = nullptr);
static uint64_t aiTokenValue(const ordered_json& value);
static int aiResolveNode(const WorkspaceState& view, const ordered_json& value);
static ordered_json aiNodeVisualResult(Application& app, WorkspaceState& view, int id, const ordered_json& args, bool includeImage);

namespace {
constexpr size_t kAiInputHistoryLimit = 100;
constexpr int kAiImageMaxDimension = 2048;
constexpr size_t kAiImagePayloadBudget = 4 * 1024 * 1024;
constexpr int kAiNativeRegionMaxDimension = 2048;
constexpr size_t kAiVisualCacheBudget = 16 * 1024 * 1024;

double aiClockMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct AiPhaseTimer {
    Application& app;
    const char* phase;
    double start = aiClockMs();
    ~AiPhaseTimer() {
        auto& phases = app.ai.performance.localPhases;
        phases[phase] = phases.value(phase, 0.0) + aiClockMs() - start;
    }
};

struct AiImagePayload {
    pr::Image image;
    std::string png;
    bool resized = false;
};

struct AiImageRegion {
    int x = 0, y = 0, width = 0, height = 0;
    bool specified = false;
};
}

double aiProgressNow(Application& app) {
    double now = aiClockMs();
#ifdef EDITOR_ENABLE_GUI_TESTS
    now += app.ai.progressTestOffsetMs;
#endif
    return now;
}

void aiObserveProgressEvent(Application& app, const prefab_ai::SessionEvent& event) {
    auto& progress = app.ai.progress;
    if (!app.ai.active || !progress.accepts(event.turnId)) return;
    const auto now = aiProgressNow(app);
    if (event.kind == prefab_ai::EventKind::Text) progress.text(event.text, now);
    else if (event.kind == prefab_ai::EventKind::Question) progress.humanWait(true, false, now);
    else if (event.kind == prefab_ai::EventKind::Status && event.payload.is_object()) {
        if (event.payload.contains("phase")) progress.sessionPhase(event.payload.value("phase", ""), now);
        if (event.payload.contains("tool") || event.payload.contains("state")) {
            const auto tool = event.payload.value("tool", progress.tool);
            progress.advisoryTool(tool, event.payload.value("state", ""), aiToolLabel(tool), now);
        }
    } else if (event.kind == prefab_ai::EventKind::Connection && event.payload.is_object()) {
        if (event.payload.value("state", "") == "connecting")
            progress.sessionPhase(event.payload.value("phase", "connecting"), now);
    } else if (event.kind == prefab_ai::EventKind::Error && !progress.protectedPhase() && !progress.hostActive)
        progress.activity("收到错误信息", now);
}

static void aiProgressDocument(Application& app, const std::string& name, const ordered_json& args) {
    auto& ai = app.ai; std::string path, id;
    if (name == "prefab_open_document" && args.contains("path") && args["path"].is_string() &&
        ai.searchedPrefabPaths.count(workspacePathKey(args["path"].get<std::string>()))) path = args["path"].get<std::string>();
    else if (name == "prefab_wait_document" && args.contains("requestId") && args["requestId"].is_string()) {
        const auto found = ai.progressLoads.find(args["requestId"].get<std::string>());
        if (found != ai.progressLoads.end()) path = found->second;
    }
    if (path.empty()) {
        if (args.contains("documentId") && !args["documentId"].is_string()) return;
        id = args.value("documentId", ai.target ? ai.target->identity() : "");
        const auto found = ai.commands.documentBindings().find(id);
        if (found == ai.commands.documentBindings().end() || !found->second.document) return;
        const auto& document = *found->second.document;
        path = document.isUntitled() ? "" : document.doc.path.u8string();
    }
    auto label = path.empty() ? std::string("未命名预制") : u8path(path).lexically_relative(u8path(ai.cwd)).u8string();
    if (label.empty()) label = u8path(path).filename().u8string();
    ai.progress.document(id, label, path);
}

static bool aiReadOnlyTurn(Application& app) {
    return app.ai.activePermission == prefab_ai::Permission::ReadOnly;
}

bool aiEditingCompleted(Application& app) {
    return !aiReadOnlyTurn(app) && app.ai.commands.editingFinished() && app.ai.commands.hasEdits();
}

bool aiDocumentBusy(Application& app, const WorkspaceState& st) {
    if(app.ai.commandDepth>0)return false;
    if (!app.ai.active || aiReadOnlyTurn(app) || app.ai.commands.editingFinished()) return false;
    if (app.ai.target == st.editDocument) return true;
    return app.ai.commands.documentBindings().find(st.editDocument ? st.editDocument->identity() : "") != app.ai.commands.documentBindings().end();
}

void aiMessage(Application& app, AiConversation& conversation, const std::string& role, const std::string& text, bool delta ) {
    if (delta && !conversation.messages.empty() && conversation.messages.back().role == role && conversation.messages.back().turnId == app.ai.turnId)
        conversation.messages.back().text += text;
    else {
        AiMessage message; message.id = conversation.nextMessage++; message.role = role; message.text = text; message.turnId = app.ai.turnId;
        conversation.messages.push_back(std::move(message));
    }
    conversation.scroll = true;
}

static void aiRevealPendingInteraction(AiConversation& conversation) {
    // Questions and approvals block the active turn. Reveal them even when the
    // user had scrolled up, then let normal wheel input take over again.
    conversation.follow = true;
    conversation.scroll = true;
    conversation.unread = false;
}

void aiSetDraft(AiConversation& conversation, std::string text) {
    conversation.commandCaret = {};
    conversation.inputHistoryPosition = -1;
    conversation.input = std::move(text);
    if (conversation.inputId) if (auto* state = ImGui::GetInputTextState(conversation.inputId)) state->ReloadUserBufAndMoveToEnd();
}

bool aiRestoreFailedDraft(Application& app, AiConversation& conversation, const AiMessage& message) {
    if (!message.canRestore || !conversation.input.empty() || !conversation.draftAttachments.empty()) return false;
    aiSetDraft(conversation, message.restoreText);
    conversation.draftAttachments = message.restoreAttachments;
    conversation.focusInput = true;
    return true;
}

std::string aiLocateChange(Application& app, const AiDocumentChanges& result, const ordered_json& change, bool navigate) {
    const auto document = result.document.lock();
    if (!document) return "文档已关闭";
    WorkspaceState* target = nullptr;
    for (const auto& view : app.session.workspaces) if (view->editDocument == document && view->workspaceReady) {
        target = view.get(); if (view->workspaceId == app.session.activeId) break;
    }
    if (!target) return "文档已关闭或尚未加载";
    const int object = change.value("id", -1), node = change.value("nodeId", -1);
    if (!document->validObject(object) || document->objectToken(object) != change.value("token", uint64_t(0))) return "对象已删除或替换";
    if (!document->validObject(node) || document->objectToken(node) != change.value("nodeToken", uint64_t(0))) return "所属节点已删除或无法定位";
    if (navigate) {
        singleNodeSelection(*target, node);
        target->panels.nodeSearchBuf[0] = '\0';
        target->panels.revealTreeSelection = target->panels.scrollTreeSelection = true;
        target->panels.ensureTreeSelectionVisibleFrames = 2;
        target->preview.previewInvalidated = true;
        requestWorkspace(app, "activate", target->workspaceId);
    }
    return {};
}

std::string aiConversationBase(Application& app, const WorkspaceState& st) {
    return st.editDocument->identity() + "|" + std::to_string(app.ai.provider) + "|" + workspacePathKey(st.prefabRoot) + "|" + app.ai.preferences[app.ai.provider].executable;
}

AiConversation& aiNewConversation(Application& app, const WorkspaceState& st) {
    const auto base = aiConversationBase(app, st), key = base + "|chat=" + std::to_string(app.ai.nextConversation++);
    auto conversation = std::make_unique<AiConversation>(); conversation->base = base; conversation->key = key;
    conversation->document = st.editDocument; conversation->focusInput = true; conversation->provider = app.ai.provider;
    auto* result = conversation.get(); app.ai.conversations[key] = std::move(conversation); app.ai.selectedConversations[base] = key;
    return *result;
}
void aiRunLocalCommand(Application& app, WorkspaceState& st, AiConversation& conversation, const std::string& name) {
    conversation.completionOpen=false; conversation.focusInput=true;
    if(name=="model") {conversation.openModelMenu=true;return;}
    if(name=="new") {aiNewConversation(app,st);return;}
    conversation.mode=name=="plan"?prefab_ai::InteractionMode::Plan:prefab_ai::InteractionMode::Execute;
    aiMessage(app,conversation,"状态",std::string(conversation.mode==prefab_ai::InteractionMode::Plan?"已进入计划模式：只查询和规划。":"已切回执行模式。")+
        (app.ai.active==&conversation?"当前轮次保持原模式，下轮生效。":""));
}

AiConversation& aiConversation(Application& app, const WorkspaceState& st) {
    const auto base = aiConversationBase(app, st);
    auto found = app.ai.selectedConversations.find(base);
    if (found != app.ai.selectedConversations.end()) {
        auto item = app.ai.conversations.find(found->second);
        if (item != app.ai.conversations.end()) return *item->second;
    }
    const auto suffix = base.substr(base.find('|'));
    for (auto& item : app.ai.conversations) if (item.second->document.lock() == st.editDocument && item.second->base.substr(item.second->base.find('|')) == suffix) {
        const auto oldBase = item.second->base;
        auto selected = app.ai.selectedConversations.find(oldBase);
        const auto selectedKey = selected == app.ai.selectedConversations.end() ? item.first : selected->second;
        for (auto& existing : app.ai.conversations) if (existing.second->base == oldBase) existing.second->base = base;
        app.ai.selectedConversations[base] = selectedKey; return *app.ai.conversations.at(selectedKey);
    }
    return aiNewConversation(app, st);
}

ordered_json aiPreferences(Application& app) {
    ordered_json choices = ordered_json::array();
    for (const auto& p : app.ai.preferences) choices.push_back({{"executable", p.executable}, {"model", p.model}, {"effort", p.effort}});
    return {{"provider", app.ai.provider}, {"providers", choices}, {"permission", int(app.ai.permission)}, {"ctrlEnter", app.ai.ctrlEnter}, {"inputHistory", app.ai.inputHistory}};
}

static void aiResetInputHistoryNavigation(AiUiState& ai) {
    for (auto& entry : ai.conversations) entry.second->inputHistoryPosition = -1;
}

static void aiRememberInput(AiUiState& ai, const std::string& text) {
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) return;
    ai.inputHistory.push_back(text);
    if (ai.inputHistory.size() > kAiInputHistoryLimit)
        ai.inputHistory.erase(ai.inputHistory.begin(), ai.inputHistory.end() - kAiInputHistoryLimit);
    aiResetInputHistoryNavigation(ai);
}

void loadAiPreferences(Application& app, const ordered_json& value) {
    if (!value.is_object()) return;
    app.ai.inputHistory.clear();
    aiResetInputHistoryNavigation(app.ai);
    if (value.contains("inputHistory") && value["inputHistory"].is_array()) {
        const auto& history = value["inputHistory"];
        for (auto it = history.rbegin(); it != history.rend() && app.ai.inputHistory.size() < kAiInputHistoryLimit; ++it)
            if (it->is_string()) {
                const auto text = it->get<std::string>();
                if (text.find_first_not_of(" \t\r\n") != std::string::npos) app.ai.inputHistory.push_back(text);
            }
        std::reverse(app.ai.inputHistory.begin(), app.ai.inputHistory.end());
    }
    auto number = [&](const char* key, int def) { return value.contains(key) && value[key].is_number_integer() ? std::clamp(value[key].get<int>(), 0, 2) : def; };
    app.ai.provider = number("provider", 0);
    // 权限选择已从 AI 编辑器工具栏移除，始终使用当前预制自动编辑。
    // 读取旧状态时也统一迁移，避免界面显示固定文案但实际仍处于只读或确认模式。
    app.ai.permission = prefab_ai::Permission::AutoEdit;
    if (value.contains("ctrlEnter") && value["ctrlEnter"].is_boolean()) app.ai.ctrlEnter = value["ctrlEnter"].get<bool>();
    if (!value.contains("providers") || !value["providers"].is_array()) return;
    for (size_t i = 0; i < std::min<size_t>(3, value["providers"].size()); ++i) {
        const auto& p = value["providers"][i]; if (!p.is_object()) continue;
        auto read = [&](const char* key, std::string& out) { if (p.contains(key) && p[key].is_string()) out = p[key].get<std::string>(); };
        read("executable", app.ai.preferences[i].executable); read("model", app.ai.preferences[i].model); read("effort", app.ai.preferences[i].effort);
    }
}

WorkspaceState* aiTargetView(Application& app) {
    if (!app.sessionReady) return nullptr;
    WorkspaceState* ready = nullptr;
    WorkspaceState* pending = nullptr;
    for (const auto& view : app.session.workspaces) if (view->editDocument == app.ai.target) {
        if (view->workspaceReady) {
            if (view->workspaceId == app.ai.targetWorkspace) return view.get();
            if (!ready || view->workspaceId == app.session.activeId) ready = view.get();
        } else if (!pending) pending = view.get();
    }
    if (ready) return ready;
    if (pending) prepareWorkspace(app, *pending);
    return pending && pending->workspaceReady && pending->editDocument == app.ai.target ? pending : nullptr;
}

static WorkspaceState* aiViewForDocument(Application& app, const std::string& documentId) {
    if (!app.sessionReady || documentId.empty()) return nullptr;
    for (const auto& view : app.session.workspaces)
        if (view->editDocument && view->editDocument->identity() == documentId) return view.get();
    return nullptr;
}

static WorkspaceState* aiViewForArgs(Application& app, const ordered_json& args) {
    if (args.is_object() && args.contains("documentId") && args["documentId"].is_string()) {
        if (auto* view = aiViewForDocument(app, args["documentId"].get<std::string>())) return view;
    }
    return aiTargetView(app);
}

static bool aiHasTargetView(Application& app) {
    if (!app.sessionReady) return false;
    if(app.ai.commands.workspaceTask()&&commandHostActive(app)&&!app.session.workspaces.empty())return true;
    for (const auto& binding : app.ai.commands.documentBindings())
        if (binding.second.document && aiViewForDocument(app, binding.first)) return true;
    return app.ai.target && aiTargetView(app);
}

static bool aiPathWithin(const fs::path& root, const fs::path& target) {
    const auto normalizedRoot = root.lexically_normal();
    const auto normalizedTarget = target.lexically_normal();
    auto a = normalizedRoot.begin(), b = normalizedTarget.begin();
    for (; a != normalizedRoot.end(); ++a, ++b)
        if (b == normalizedTarget.end() || _wcsicmp(a->c_str(), b->c_str()) != 0) return false;
    return b != normalizedTarget.end();
}

static std::string aiBase64Bytes(const std::string& bytes) {
    static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; out.reserve((bytes.size() + 2) / 3 * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        unsigned n = static_cast<unsigned char>(bytes[i]) << 16;
        if (i + 1 < bytes.size()) n |= static_cast<unsigned char>(bytes[i + 1]) << 8;
        if (i + 2 < bytes.size()) n |= static_cast<unsigned char>(bytes[i + 2]);
        out += alphabet[n >> 18]; out += alphabet[(n >> 12) & 63];
        out += i + 1 < bytes.size() ? alphabet[(n >> 6) & 63] : '=';
        out += i + 2 < bytes.size() ? alphabet[n & 63] : '=';
    }
    return out;
}

static std::string aiBase64(const std::string& bytes) {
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

static std::string aiToolLabel(std::string tool) {
    const auto prefix = tool.find("prefab_");
    if (prefix != std::string::npos) tool = tool.substr(prefix);
    const auto nested = tool.find("prefab_", 7);
    if (nested != std::string::npos) tool = tool.substr(nested);
    static const std::map<std::string, std::string> labels = {
        {"prefab_list_documents", "列出预制分页"}, {"prefab_open_document", "打开其它预制"}, {"prefab_wait_document", "等待预制加载"},
        {"prefab_get_context", "读取当前预制"}, {"prefab_get_tree", "查看节点树"},
        {"prefab_get_properties", "读取节点与组件属性"}, {"prefab_get_component_catalog", "查看可用组件"},
        {"prefab_search_resources", "查找现有资源"}, {"prefab_capture_screenshot", "查看最新预览图"},
        {"prefab_capture_node_screenshot", "查看节点截图"}, {"prefab_inspect_node_visual", "分析节点颜色"},
        {"prefab_apply_operations", "修改预制"}, {"prefab_finish_editing", "结束编辑"},
        {"prefab_ask_user", "等待补充信息"}, {"prefab_search_bound_script", "查询绑定脚本"}};
    const auto found = labels.find(tool);
    return found == labels.end() ? tool : found->second;
}

void aiRepairViews(Application& app) {
    if (!app.sessionReady || !app.ai.active) return;
    std::set<std::shared_ptr<inspector::EditDocument>> targets;
    for (const auto& item : app.ai.commands.documentBindings()) if (item.second.document) targets.insert(item.second.document);
    if (app.ai.target) targets.insert(app.ai.target);
    for (const auto& view : app.session.workspaces) if (targets.count(view->editDocument)) {
        const auto& document = *view->editDocument;
        const auto oldPrimary = view->selection.selectedNodes.find(view->selection.selectedNodeId);
        const bool primaryReplaced = oldPrimary != view->selection.selectedNodes.end() &&
            oldPrimary->second != document.objectToken(view->selection.selectedNodeId);
        if (primaryReplaced) view->selection.selectedNodeId = -1;
        repairNodeSelection(*view);
        if (!document.validObject(view->selection.selectedNodeId)) singleNodeSelection(*view, rootId(document.doc.arr));
        view->selection.selPath.clear(); view->selection.selHit = -1; view->selection.hoverCands.clear(); view->selection.hoverIdx = 0;
        view->selection.treeHoverPath.clear(); view->editing.ctxPath.clear(); view->editing.ctxRequest.clear();
        view->panels.expandTreePath.clear(); view->panels.expandTreePending = false;
        view->editing.nodeMoveRequest = {}; view->playback.sfxPlaying = false; view->preview.previewInvalidated = true;
        for (int id : document.removedObjects) {
            view->selection.hiddenNodes.erase(id); view->selection.forcedVisibleNodes.erase(id); view->playback.sfxNodeTimes.erase(id);
        }
        view->panels.inspectorUi.forgetRemovedObjects(document.removedObjects);
    }
    broadcastDocumentChanges(app);
}

static std::string aiLocalSummary(Application& app) {
    const auto summary = app.ai.commands.summary();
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

static void aiCompletionMessage(Application& app, const std::string& prefix) {
    if (!app.ai.active) return;
    const auto verification=app.ai.commands.verificationStatus();
    const bool pending=verification.value("required",false);
    aiMessage(app, *app.ai.active, "完成", (pending ? (app.ai.commands.hasEdits()?"已修改，未完成验收：":"任务未完成：") : prefix) + aiLocalSummary(app) + "。");
    auto& message = app.ai.active->messages.back();
    for (const auto& binding : app.ai.commands.documentBindings()) {
        if (!binding.second.document) continue;
        const auto& doc = *binding.second.document;
        AiDocumentChanges result;
        result.document = binding.second.document; result.documentId = binding.first;
        result.name = doc.isUntitled() ? "未命名预制" : doc.doc.path.u8string();
        result.label = doc.isUntitled() ? result.name : doc.doc.path.lexically_relative(u8path(binding.second.cwd)).u8string();
        if (result.label.empty()) result.label = doc.doc.path.filename().u8string();
        result.dirty = doc.dirty();
        size_t count = 0;
        for (const auto& batch : app.ai.commands.changes()) if (batch.value("documentId", "") == binding.first) {
            result.batches.push_back(batch); count += batch["changes"].size();
        }
        message.text += "\n" + result.label + "：" + (count ? std::to_string(result.batches.size()) + " 批修改" : "本轮无修改") +
            (result.dirty ? "；结束时有未保存修改" : "；结束时无未保存修改");
        const auto state=app.ai.commands.verificationStatus(binding.first);
        if(!state["referenceReview"]["groups"].empty()||!state["referenceReview"]["pendingRegistrations"].empty())message.text += state["referenceReview"].value("required",true)
            ? "；参考图复核未完成" : "；已完成局部复核，AI 判断符合";
        if(count)message.text += state.value("required",false) ? "；未完成验收" : "；已读取最新验收依据";
        for(const auto& entry:state["documents"])for(const auto& limit:entry["limitations"])message.text += "；"+limit.get<std::string>();
        message.documents.push_back(std::move(result));
    }
}

static ordered_json aiImageBlock(const std::string& png) {
    return {{"type", "image"}, {"mimeType", "image/png"}, {"data", aiBase64(png)}};
}

static AiImagePayload aiPrepareOverview(Application& app, const pr::Image& source) {
    AiPhaseTimer phase{app, "imageEncodingMs"};
    if (source.empty()) throw std::runtime_error("图片数据为空");
    const int sourceMax = std::max(source.width, source.height);
    double scale = sourceMax > kAiImageMaxDimension
        ? static_cast<double>(kAiImageMaxDimension) / sourceMax : 1.0;
    int lastWidth = 0, lastHeight = 0;
    for (int attempt = 0; attempt < 16; ++attempt) {
        const int width = std::max(1, static_cast<int>(std::round(source.width * scale)));
        const int height = std::max(1, static_cast<int>(std::round(source.height * scale)));
        if (width == lastWidth && height == lastHeight) { scale *= 0.75; continue; }
        lastWidth = width; lastHeight = height;
        AiImagePayload payload;
        payload.resized = width != source.width || height != source.height;
        payload.image = payload.resized ? pr::resizeBilinear(source, width, height) : source;
        std::string error;
        if (!pr::encodePngRgba(payload.image, payload.png, error))
            throw std::runtime_error("图片编码失败：" + error);
        if (payload.image.width <= kAiImageMaxDimension && payload.image.height <= kAiImageMaxDimension &&
            payload.png.size() <= kAiImagePayloadBudget) return payload;
        scale *= 0.75;
    }
    throw std::runtime_error("图片过大，无法生成 AI 可读取的总览图");
}

static int aiRegionInteger(const ordered_json& region, const char* key, int minimum) {
    if (!region.contains(key) || !region[key].is_number_integer())
        throw std::runtime_error("参考图区域必须包含整数 " + std::string(key));
    const auto value = region[key].get<int64_t>();
    if (value < minimum || value > std::numeric_limits<int>::max())
        throw std::runtime_error("参考图区域 " + std::string(key) + " 超出范围");
    return static_cast<int>(value);
}

static AiImageRegion aiReferenceRegion(const ordered_json& args, const pr::Image& source) {
    if (!args.contains("region")) return {0, 0, source.width, source.height, false};
    const auto& region = args.at("region");
    if (!region.is_object()) throw std::runtime_error("参考图 region 必须是对象");
    AiImageRegion result;
    result.specified = true;
    result.x = aiRegionInteger(region, "x", 0);
    result.y = aiRegionInteger(region, "y", 0);
    result.width = aiRegionInteger(region, "width", 1);
    result.height = aiRegionInteger(region, "height", 1);
    if (result.x >= source.width || result.y >= source.height ||
        result.width > source.width - result.x || result.height > source.height - result.y)
        throw std::runtime_error("参考图 region 超出原图范围");
    if (result.width > kAiNativeRegionMaxDimension || result.height > kAiNativeRegionMaxDimension)
        throw std::runtime_error("参考图原尺寸局部过大，请缩小 region 后重试（单边最多 2048 像素）");
    return result;
}

static AiImagePayload aiPrepareNativeRegion(Application& app, const pr::Image& source, const AiImageRegion& region) {
    AiPhaseTimer phase{app, "imageEncodingMs"};
    AiImagePayload payload;
    payload.image = pr::cropImage(source, region.x, region.y, region.x + region.width, region.y + region.height);
    std::string error;
    if (!pr::encodePngRgba(payload.image, payload.png, error))
        throw std::runtime_error("参考图局部编码失败：" + error);
    if (payload.png.size() > kAiImagePayloadBudget)
        throw std::runtime_error("参考图原尺寸局部编码后超过 4 MiB，请缩小 region 后重试");
    return payload;
}

static void aiStripEmbeddedImages(ordered_json& value) {
    if (value.is_array()) {
        for (auto& child : value) aiStripEmbeddedImages(child);
        return;
    }
    if (!value.is_object()) return;
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (it.key() == "content" && it.value().is_array()) {
            bool hasImage = false;
            for (const auto& item : it.value())
                if (item.is_object() && item.value("type", "") == "image" && item.contains("data")) { hasImage = true; break; }
            if (hasImage) {
                ordered_json summary = ordered_json::array();
                for (const auto& item : it.value()) {
                    if (item.is_object() && item.value("type", "") == "image")
                        summary.push_back({{"type", "image"}, {"mimeType", item.value("mimeType", "image/png")}, {"omitted", true}});
                    else summary.push_back(item);
                }
                it.value() = std::move(summary);
                continue;
            }
        }
        aiStripEmbeddedImages(it.value());
    }
}

static ordered_json aiFailure(const std::string& message) {
    return {{"content", ordered_json::array({{{"type", "text"}, {"text", message}}})}, {"isError", true}};
}

static ordered_json aiToolResponse(ordered_json result) {
    ordered_json content = ordered_json::array();
    if(result.contains("content")&&result["content"].is_array()) {
        content=result["content"];result.erase("content");
    }
    if (result.contains("data") && result["data"].is_object() && result["data"].contains("content")) {
        content = result["data"]["content"]; result["data"].erase("content");
    }
    if (content.empty() && result.contains("data") && result["data"].is_object() &&
        result["data"].contains("source") && result["data"]["source"].is_object() &&
        result["data"]["source"].contains("content")) {
        content = result["data"]["source"]["content"];
        result["data"]["source"].erase("content");
    }
    if(result.value("command",std::string())!="node.query")aiStripEmbeddedImages(result);
    const bool ok = result.value("ok", false); content.push_back({{"type", "text"}, {"text", result.dump()}});
    return {{"content", content}, {"isError", !ok}};
}

static void aiCollectDeliveries(Application& app) {
    auto& perf = app.ai.performance;
    for (auto it = perf.deliveries.begin(); it != perf.deliveries.end();) {
        const auto delivered = it->request->deliveredAtTick.load();
        if (delivered && it->row < perf.rows.size())
            perf.rows[it->row]["deliveryMs"] = delivered >= it->readyAt ? delivered - it->readyAt : 0;
        if (delivered || it->request->cancelled || GetTickCount64() - it->readyAt > 60000) it = perf.deliveries.erase(it);
        else ++it;
    }
}

ordered_json callAiTool(Application& app, const std::string& name, const ordered_json& args,
                       const std::shared_ptr<prefab_ai::BridgeRequest>& request) {
    auto& perf = app.ai.performance;
    const auto start = aiClockMs();
    const auto hits = perf.cacheHits;
    const bool retry = request && request->performanceIndex != size_t(-1);
    size_t index = retry ? request->performanceIndex : perf.rows.size();
    if (!retry) {
        ++perf.calls;
        if (index < 512) perf.rows.push_back({{"tool", name}, {"atMs", start - perf.startedAt},
            {"attempts", 0}, {"editorMs", 0.0}, {"cacheHits", 0}, {"waitPolls", 0}, {"queueMs", 0},
            {"gapBeforeMs", start - (perf.lastToolReturnedAt ? perf.lastToolReturnedAt : perf.startedAt)}});
        if (request) {
            request->performanceIndex = index;
            request->firstDispatchTick = GetTickCount64();
            if (index < perf.rows.size() && request->receivedAtTick)
                perf.rows[index]["queueMs"] = request->firstDispatchTick - request->receivedAtTick;
        }
    }
    const bool currentTurn = app.ai.active && args.is_object() &&
        ((name == "prefab_get_context" && !args.contains("turnId")) ||
         (args.contains("turnId") && args["turnId"].is_string() && args["turnId"] == app.ai.turnId));
    bool observed = false;
    if (currentTurn) {
        const auto key = request ? std::to_string(reinterpret_cast<uintptr_t>(request.get())) : "local:" + std::to_string(perf.calls);
        observed = app.ai.progress.beginTool(key, name, aiToolLabel(name), aiProgressNow(app));
        if (observed) aiProgressDocument(app, name, args);
    }
    auto result = app.ai.commands.call(name, args);
    if (observed) {
        if ((name == "prefab_open_document" || name == "prefab_wait_document") && result.value("ok", false) &&
            result.contains("path") && result["path"].is_string() && !result["path"].get<std::string>().empty()) {
            const auto path = result["path"].get<std::string>();
            auto label = u8path(path).lexically_relative(u8path(app.ai.cwd)).u8string();
            if (label.empty()) label = u8path(path).filename().u8string();
            app.ai.progress.document(result.value("documentId", ""), label, path);
        }
        if (name == "prefab_open_document" && result.value("ok", false) && result.contains("requestId") && result["requestId"].is_string())
            app.ai.progressLoads[result["requestId"].get<std::string>()] = app.ai.progress.documentPath;
        const bool resourcePending = result.contains("data") && result["data"].is_object() && result["data"].value("loading", false);
        const bool documentPending = name == "prefab_wait_document" && result.value("loading", false);
        if (resourcePending || documentPending) {
            std::string state = resourcePending ? "正在等待资源目录" : "正在等待预制加载";
            if (documentPending && result.contains("status") && result["status"].is_string()) state += " · " + result["status"].get<std::string>();
            app.ai.progress.loading(state, aiProgressNow(app));
        } else app.ai.progress.endTool(aiToolLabel(name), result.value("ok", false), aiProgressNow(app));
    }
    const double editorMs = aiClockMs() - start;
    perf.editorMs += editorMs;
    if (index < perf.rows.size()) {
        auto& row = perf.rows[index];
        row["attempts"] = row["attempts"].get<int>() + 1;
        row["editorMs"] = row["editorMs"].get<double>() + editorMs;
        row["cacheHits"] = row["cacheHits"].get<uint64_t>() + perf.cacheHits - hits;
        const bool loading = (result.contains("data") && result["data"].is_object() && result["data"].value("loading", false)) || result.value("loading", false);
        if (loading) row["waitPolls"] = row["waitPolls"].get<int>() + 1;
        row["pending"] = loading; row["ok"] = result.value("ok", false);
        row["totalMs"] = request ? std::max(row["editorMs"].get<double>(), double(GetTickCount64() - request->firstDispatchTick)) : editorMs;
        // Size and image counts describe the actual tool result, never log its content.
        size_t imageBytes = 0, images = 0;
        auto countImages = [&](auto&& self, const ordered_json& value) -> void {
            if (value.is_object() && value.contains("type") && value["type"].is_string() && value["type"] == "image" && value.contains("data") && value["data"].is_string()) {
                ++images; imageBytes += value["data"].get_ref<const std::string&>().size(); return;
            }
            if (value.is_structured()) for (const auto& child : value) self(self, child);
        };
        countImages(countImages, result);
        if(name=="prefab_execute_command")row["command"]=args.value("command",std::string());
        if(args.value("command",std::string())=="node.query") {
            row["queryResponseBytes"]=result.value("responseBytes",size_t(0));
            row["queryReturnedCount"]=result.value("returnedCount",size_t(0));
            row["queryPageLimitedBy"]=result.value("pageLimitedBy",std::string());
            row["queryDetail"]=args.value("parameters",ordered_json::object()).value("detail",std::string("full"));
        }
        row["responseBytes"] = result.dump().size(); row["imageCount"] = images; row["imageBase64Bytes"] = imageBytes;
        if (!request && !loading) perf.lastToolReturnedAt = aiClockMs();
    }
    return result;
}

static ordered_json aiCachedVisual(Application& app, WorkspaceState& view, const std::string& tool,
                                    const ordered_json& args, const std::function<ordered_json()>& render) {
    {
        AiPhaseTimer phase{app, "renderMs"};
        if (!refreshCurrentPreview(app, view)) throw std::runtime_error("最新预览渲染失败");
    }
    auto& perf = app.ai.performance;
    auto parameters = args; parameters.erase("turnId"); parameters.erase("documentId");
    const auto key = std::to_string(view.workspaceId) + ":" + tool + ":" + parameters.dump();
    const auto generation = pr::AssetIndex::cacheGeneration();
    auto found = perf.visuals.find(key);
    if (found != perf.visuals.end()) {
        const auto& cached = found->second;
        if (!view.preview.previewInvalidated && cached.document.lock() == view.editDocument &&
            cached.revision == view.editDocument->revision && cached.frameSerial == view.preview.frameSerial &&
            cached.resourceGeneration == generation) { ++perf.cacheHits; return cached.result; }
        perf.cacheBytes -= cached.bytes; perf.visuals.erase(found);
    }
    ++perf.cacheMisses;
    auto result = render();
    const auto bytes = result.dump().size();
    if (bytes <= kAiVisualCacheBudget) {
        if (perf.cacheBytes + bytes > kAiVisualCacheBudget) { perf.visuals.clear(); perf.cacheBytes = 0; }
        perf.visuals[key] = {view.editDocument, view.editDocument->revision, view.preview.frameSerial,
                             pr::AssetIndex::cacheGeneration(), result, bytes};
        perf.cacheBytes += bytes;
    }
    return result;
}

static void aiReply(const std::shared_ptr<prefab_ai::BridgeRequest>& request, ordered_json response) {
    if (request) {
        request->waitingForUser = false;
        try { request->response.set_value(std::move(response)); } catch (const std::future_error&) {}
    }
}

void cancelAiTask(Application& app) {
    stopCommandHost(app);
    if (!app.ai.active || app.ai.cancelling) return;
    app.ai.cancelling = true; app.ai.progress.stopping(aiProgressNow(app));
    aiReply(app.ai.approvalRequest, aiFailure("用户已停止任务")); app.ai.approvalRequest.reset(); app.ai.approval = {};
    aiReply(app.ai.questionRequest, aiFailure("用户已停止任务")); app.ai.questionRequest.reset(); app.ai.question = {};
    app.ai.nativeQuestionId.clear(); app.ai.answers.clear();
    app.ai.active->session.cancel();
    app.ai.status = "正在停止；已完成的修改保留，可撤销。";
}

void announceAiCompletion(Application& app) {
    if (!app.ai.active || !aiEditingCompleted(app) || app.ai.completionAnnounced) return;
    app.ai.progress.finishing(aiProgressNow(app));
    app.ai.completionAnnounced = true;
    aiCompletionMessage(app, "编辑已完成：");
}

static int aiPropertyNode(const inspector::EditDocument& document, int id) {
    const auto& objects = document.doc.arr;
    auto validNode = [&](int node) { return document.validObject(node) && isNode(objects[node]); };
    if (validNode(id)) return id;
    const int direct = nodeOfComponent(objects, id);
    if (validNode(direct)) return direct;
    if (inspector::objectType(objects[id]) == "cc.Prefab") {
        const int root = refId(objects[id].value("data", ordered_json()));
        return validNode(root) ? root : -1;
    }

    const bool internal = inspector::isValueObjectType(inspector::objectType(objects[id]));
    std::set<int> seen;
    auto contains = [&](auto&& self, const ordered_json& value) -> bool {
        const int referenced = refId(value);
        if (referenced == id) return true;
        if (document.validObject(referenced) && inspector::isValueObjectType(inspector::objectType(objects[referenced])) &&
            seen.insert(referenced).second && self(self, objects[referenced])) return true;
        if (value.is_structured()) for (const auto& child : value) if (self(self, child)) return true;
        return false;
    };
    for (int node = 0; node < static_cast<int>(objects.size()); ++node) if (validNode(node)) {
        // PrefabInfo.root is the whole prefab root; _prefab identifies its actual node.
        if (refId(objects[node].value("_prefab", ordered_json())) == id) return node;
        for (int component : compIds(objects, node)) {
            if (component == id) return node;
            // Lua tables, constants and event handlers may be nested inside components.
            if (internal && document.validObject(component)) {
                seen.clear();
                if (contains(contains, objects[component])) return node;
            }
        }
    }
    return -1;
}

static std::string aiToolNodeName(Application& app, const std::string& tool, const ordered_json& args, const ordered_json& result) {
    const bool tree = tool == "prefab_get_tree";
    const bool properties = tool == "prefab_get_properties";
    const bool visual = tool == "prefab_capture_node_screenshot" || tool == "prefab_inspect_node_visual";
    if ((!tree && !properties && !visual) || (tree && !args.contains("root"))) return {};

    // Successful reads already identify the actual target, including reference images.
    if (result.value("ok", false)) {
        const ordered_json* node = nullptr;
        if (tree && result.contains("nodes") && result["nodes"].is_array() && !result["nodes"].empty()) node = &result["nodes"][0];
        else if (visual && result.contains("data") && result["data"].is_object() && result["data"].contains("node")) node = &result["data"]["node"];
        else if (properties && result.contains("object") && result["object"].is_object() && result["object"].contains("path")) node = &result["object"];
        if (node && node->is_object() && node->contains("name") && (*node)["name"].is_string()) return (*node)["name"].get<std::string>();
    }

    // Components and failed reads need a validated reference in the request's document.
    try {
        const auto documentId = args.value("documentId", result.value("documentId", app.ai.target ? app.ai.target->identity() : ""));
        const auto& bindings = app.ai.commands.documentBindings();
        const auto binding = bindings.find(documentId);
        if (binding == bindings.end() || !binding->second.document) return {};
        const auto& document = *binding->second.document;
        const auto& ref = args.at(tree ? "root" : "object");
        if (!ref.is_object() || !ref.contains("id") || !ref["id"].is_number_integer() || !ref.contains("token")) return {};
        const auto rawId = ref["id"].get<int64_t>();
        if (rawId < std::numeric_limits<int>::min() || rawId > std::numeric_limits<int>::max()) return {};
        int id = static_cast<int>(rawId);
        const auto token = aiTokenValue(ref["token"]);
        if (!token) return {};
        if (id < 0) {
            if (app.ai.commands.referenceNodes) for (const auto& node : app.ai.commands.referenceNodes(documentId))
                if (node.value("id", 0) == id && node.contains("token") && aiTokenValue(node["token"]) == token) return node.value("name", "");
            return {};
        }
        if (!document.validObject(id) || document.objectToken(id) != token) return {};
        if (!isNode(document.doc.arr[id])) {
            if (!properties) return {};
            id = aiPropertyNode(document, id);
        }
        if (document.validObject(id) && isNode(document.doc.arr[id])) return document.doc.arr[id].value("_name", "");
    } catch (const std::exception&) {
        // A display label must never turn an invalid tool request into a UI error.
    }
    return {};
}

static void aiRecordTool(Application& app, const std::string& name, const ordered_json& arguments, const ordered_json& result) {
    const bool ok = result.value("ok", false);
    const auto node = aiToolNodeName(app, name, arguments, result);
    std::string label = aiToolLabel(name);
    if(name=="prefab_execute_command")for(const auto& entry:prefab_ai::editorCapabilities())if(entry["command"]==arguments.value("command","")){label=entry["title"].get<std::string>();break;}
    if (!node.empty()) {
        if (name == "prefab_get_properties") {
            std::string type;
            if (result.contains("object") && result["object"].is_object() &&
                result["object"].contains("type") && result["object"]["type"].is_string()) type = result["object"]["type"].get<std::string>();
            if (type.rfind("cc.", 0) == 0) type = type.substr(3);
            label = "读取[" + node + "]的" + type + "属性";
        }
        else if (name == "prefab_inspect_node_visual") label = "分析[" + node + "]颜色";
        else if (name == "prefab_capture_node_screenshot") label = "查看[" + node + "]截图";
        else if (name == "prefab_get_tree") label = "查看[" + node + "]节点树";
    }
    std::string summary = label + (ok ? (result.value("loading",false)?"：已启动，等待结果":"：完成") : "：失败");
    if (ok && name == "prefab_apply_operations" && arguments.contains("operations")) summary += "（" + std::to_string(arguments["operations"].size()) + " 项操作，可撤销）";
    if (!ok && result.contains("error")) summary += "\n" + result["error"].value("message", result["error"].dump());
    if (app.ai.active) aiMessage(app, *app.ai.active, "操作", summary);
}

static void aiAfterTool(Application& app, const std::string& name, const ordered_json& args, ordered_json result, const std::shared_ptr<prefab_ai::BridgeRequest>& request ) {
    app.ai.progress.endTool(aiToolLabel(name), result.value("ok", false), aiProgressNow(app));
    if ((name == "prefab_apply_operations" || name == "prefab_execute_command") && result.value("ok", false) && result.value("changed",false)) aiRepairViews(app);
    aiRecordTool(app, name, args, result);
    if (request && request->performanceIndex < app.ai.performance.rows.size()) {
        auto& row = app.ai.performance.rows[request->performanceIndex];
        row["ok"] = result.value("ok", false);
        row["pending"] = result.value("loading", false);
    }
    const auto packagingStart = aiClockMs();
    auto response = aiToolResponse(std::move(result));
    if (request && request->performanceIndex < app.ai.performance.rows.size()) {
        app.ai.performance.rows[request->performanceIndex]["responseBuildMs"] = aiClockMs() - packagingStart;
        app.ai.performance.deliveries.push_back({request, request->performanceIndex, GetTickCount64()});
    }
    aiReply(request, std::move(response));
    app.ai.performance.lastToolReturnedAt = aiClockMs();
    if (aiEditingCompleted(app) && !app.ai.completionAnnounced) announceAiCompletion(app);
}

ordered_json aiApprove(Application& app, bool allow) {
    if (app.ai.approval.empty()) return {{"ok", false}, {"error", {{"code", "no_approval"}, {"message", "没有待确认修改"}}}};
    const auto args = app.ai.approval; auto request = app.ai.approvalRequest; app.ai.approvalRequest.reset(); app.ai.approval = {};
    app.ai.progress.humanWait(!app.ai.question.empty(), false, aiProgressNow(app), allow ? "已确认修改" : "已拒绝修改");
    if (allow && app.ai.progress.beginTool("approval", "prefab_apply_operations", "修改预制", aiProgressNow(app))) aiProgressDocument(app, "prefab_apply_operations", args);
    ordered_json result;
    if (!allow || app.ai.cancelling || (request && request->cancelled)) result = {{"ok", false}, {"error", {{"code", "user_rejected"}, {"message", "用户拒绝了这批修改"}}}};
    else result = app.ai.commands.approve(args);
    aiAfterTool(app, "prefab_apply_operations", args, result, request); return result;
}

void aiAnswerQuestion(Application& app) {
    if (app.ai.question.empty() || !app.ai.active) return;
    ordered_json answers = ordered_json::object(); std::string displayed;
    for (const auto& answer : app.ai.answers) { answers[answer.first] = {{"answers", ordered_json::array({answer.second})}}; if (!displayed.empty()) displayed += "\n"; displayed += answer.second; }
    bool replied = true;
    if (!app.ai.nativeQuestionId.empty()) replied = app.ai.active->session.replyQuestion(app.ai.nativeQuestionId, answers);
    else if (!app.ai.questionRequest || !app.ai.questionRequest->cancelled) aiReply(app.ai.questionRequest, aiToolResponse({{"ok", true}, {"answer", displayed}, {"turnId", app.ai.turnId}}));
    else replied = false;
    if (replied) { commandHostAnswer(app,displayed); aiMessage(app, *app.ai.active, "你", displayed); } else aiMessage(app, *app.ai.active, "错误", "问题已失效，回答未发送。");
    app.ai.questionRequest.reset(); app.ai.nativeQuestionId.clear(); app.ai.question = {}; app.ai.answers.clear();
    app.ai.progress.humanWait(false, !app.ai.approval.empty(), aiProgressNow(app), replied ? "已收到回答" : "问题已失效");
}

bool aiPauseTool(Application& app, const std::string& name, const ordered_json& args, const ordered_json& result, const std::shared_ptr<prefab_ai::BridgeRequest>& request ) {
    if (result.value("ok", false) || !result.contains("error")) return false;
    const auto code = result["error"].value("code", "");
    if (code == "approval_required") {
        app.ai.approval = args; app.ai.approvalRequest = request;
        app.ai.progress.humanWait(!app.ai.question.empty(), true, aiProgressNow(app));
        if (request) request->waitingForUser = true;
        if (app.ai.active) { app.ai.active->session.setWaitingForUser(true); aiRevealPendingInteraction(*app.ai.active); }
        return true;
    }
    if (code == "user_input_required") {
        ordered_json options = ordered_json::array();
        for (const auto& option : result.value("options",args.value("options", ordered_json::array()))) options.push_back({{"label", option}, {"description", ""}});
        app.ai.question = {{"questions", ordered_json::array({{{"id", "answer"}, {"question", result.value("question",args.value("question", ""))}, {"options", options}}})}};
        app.ai.answers.clear(); app.ai.nativeQuestionId.clear(); app.ai.questionRequest = request;
        app.ai.progress.humanWait(true, !app.ai.approval.empty(), aiProgressNow(app));
        if (request) request->waitingForUser = true;
        if (app.ai.active) { app.ai.active->session.setWaitingForUser(true); aiRevealPendingInteraction(*app.ai.active); }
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

static void aiUpdateCompletions(AiPreference& pref,const ordered_json& payload) {
    if(payload.value("catalogKey",pref.discoveredFor)!=pref.discoveredFor) return;
    if(payload.value("invalidate",false)) {pref.discoveredFor.clear();return;}
    pref.completions.clear(); pref.completionError=payload.value("error","");
    pref.completionsLoaded=true; pref.completionUpdatedAt=GetTickCount64();
    if(payload.contains("items") && payload["items"].is_array()) for(const auto& item:payload["items"])
        pref.completions.push_back(prefab_ai::completionFromJson(item));
}

void aiDiscover(Application& app, WorkspaceState& st, bool force ) {
    auto& pref = app.ai.preferences[app.ai.provider];
    prefab_ai::SessionConfig config; config.provider = static_cast<prefab_ai::Provider>(app.ai.provider);
    config.exe = pref.executable.empty() ? prefab_ai::findProviderExecutable(config.provider) : pref.executable;
    std::error_code ec; config.cwd = fs::absolute(u8path(st.prefabRoot), ec).u8string();
    const auto key = config.exe + "|" + config.cwd;
    if(pref.discovery && pref.discovery->busy()) {
        if(key!=pref.discoveredFor) {pref.discovery->cancel();pref.discoveredFor.clear();pref.completions.clear();pref.completionsLoaded=false;pref.completionError.clear();}
        return;
    }
    if (!force && (std::getenv("PREFAB_AI_DISABLE_DISCOVERY") || key == pref.discoveredFor)) return;
    pref.discoveredFor = key; pref.discoveryError.clear(); pref.completions.clear(); pref.completionError.clear(); pref.completionsLoaded=false;
    if (!pref.discovery) pref.discovery = std::make_unique<prefab_ai::AiSession>();
    pref.discovery->discover(config, pref.discoveryError);
}

static ordered_json aiColorValue(const uint8_t* pixel) {
    char hex[8]; std::snprintf(hex, sizeof(hex), "#%02X%02X%02X%02X", pixel[0], pixel[1], pixel[2], pixel[3]);
    return {{"rgb", {pixel[0], pixel[1], pixel[2]}}, {"hex", hex}, {"alpha", pixel[3]}};
}

static ordered_json aiImageColors(const pr::Image& image, const ordered_json* sample ) {
    ordered_json out = ordered_json::object();
    if (image.empty()) return out;
    auto point = [&](int x, int y) { x = std::clamp(x, 0, image.width - 1); y = std::clamp(y, 0, image.height - 1); return aiColorValue(image.at(x, y)); };
    out["center"] = point(image.width / 2, image.height / 2);
    if (sample && sample->is_object()) {
        const double x = std::clamp(sample->value("x", 0.5), 0.0, 1.0), y = std::clamp(sample->value("y", 0.5), 0.0, 1.0);
        out["sample"] = point(static_cast<int>(std::round(x * (image.width - 1))), static_cast<int>(std::round(y * (image.height - 1))));
    }
    uint64_t sums[4] = {}, count = 0; std::unordered_map<uint32_t, uint64_t> histogram;
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const auto* p = image.at(x, y); if (!p[3]) continue;
        for (int c = 0; c < 4; ++c) sums[c] += p[c]; ++count;
        ++histogram[(uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2]];
    }
    if (count) {
        uint8_t average[4] = {static_cast<uint8_t>(sums[0] / count), static_cast<uint8_t>(sums[1] / count), static_cast<uint8_t>(sums[2] / count), static_cast<uint8_t>(sums[3] / count)};
        out["opaquePixelCount"] = count; out["average"] = aiColorValue(average);
        // Preserve the old ordered-map tie rule: choose the lexicographically smallest RGB.
        auto dominant = std::max_element(histogram.begin(), histogram.end(), [](const auto& a, const auto& b) {
            return a.second < b.second || (a.second == b.second && a.first > b.first);
        });
        uint8_t main[4] = {static_cast<uint8_t>(dominant->first >> 16), static_cast<uint8_t>(dominant->first >> 8), static_cast<uint8_t>(dominant->first), 255};
        out["dominant"] = aiColorValue(main); out["dominantPixelCount"] = dominant->second;
    }
    return out;
}

static ordered_json aiTimedColors(Application& app, const pr::Image& image, const ordered_json* sample = nullptr) {
    AiPhaseTimer phase{app, "colorAnalysisMs"};
    return aiImageColors(image, sample);
}

static uint64_t aiTokenValue(const ordered_json& value) {
    if (value.is_number_unsigned()) return value.get<uint64_t>();
    if (value.is_number_integer()) return static_cast<uint64_t>(value.get<int64_t>());
    // AI 客户端可能把 token 变成 double 或字符串，按精确可表示范围接受。
    if (value.is_number_float()) {
        const auto number = value.get<double>();
        return number >= 0 && number <= 9007199254740991.0 ? static_cast<uint64_t>(number) : 0;
    }
    if (value.is_string()) {
        const auto text = value.get<std::string>();
        try {
            size_t used = 0;
            const auto parsed = std::stoull(text, &used, 10);
            return used == text.size() ? parsed : 0;
        } catch (const std::exception&) { return 0; }
    }
    return 0;
}

std::vector<int> aiSelectedNodes(const WorkspaceState& st) {
    std::vector<int> selected;
    if (!st.editDocument || !st.editDocument->hasDocument()) return selected;
    for (const auto& node : st.selection.selectedNodes)
        if (node.second && nodeSelectionToken(st, node.first) == node.second) selected.push_back(node.first);
    if (selected.empty() && st.selection.selectedNodeId != -1 && nodeSelectionToken(st, st.selection.selectedNodeId))
        selected.push_back(st.selection.selectedNodeId);
    return selected;
}

static ordered_json aiReferenceNodes(const WorkspaceState& view) {
    ordered_json list = ordered_json::array();
    for (const auto& pair : view.reference.references.nodes) {
        const auto& node = pair.second;
        list.push_back({{"id", node.id}, {"token", reference::Scene::temporaryToken(node.id)},
            {"parent", node.parentId}, {"parentToken", node.parentToken}, {"name", node.name}, {"path", node.path},
            {"kind", "referenceImage"}, {"imageWidth", node.image ? node.image->width : 0},
            {"imageHeight", node.image ? node.image->height : 0},
            {"x", node.x}, {"y", node.y}, {"width", node.width}, {"height", node.height},
            {"opacity", node.opacity}, {"visible", node.visible}});
    }
    return list;
}

static int aiResolveNode(const WorkspaceState& view, const ordered_json& value) {
    if (!value.is_object() || !value.contains("id") || !value.contains("token")) throw std::runtime_error("节点引用必须包含 id 和 token");
    const int id = value.at("id").get<int>();
    const auto token = aiTokenValue(value.at("token"));
    if (id < 0) {
        if (!isTempReference(view, id) || reference::Scene::temporaryToken(id) != token)
            throw std::runtime_error("参考图节点引用已失效，请重新读取节点树");
        return id;
    }
    if (!view.editDocument->validObject(id) || !isNode(view.editDocument->doc.arr[id]) || view.editDocument->objectToken(id) != token) throw std::runtime_error("节点引用已失效，请重新读取节点树");
    return id;
}

// Only host-rendered, revision-bound facts may satisfy an edit's evidence requirements.
static ordered_json aiVisualEvidence(Application& app, WorkspaceState& view, int scope, bool image,
                                    double left=0, double top=0, double right=0, double bottom=0) {
    auto& doc=*view.editDocument;
    ordered_json result={{"documentId",doc.identity()},{"revision",doc.revision},
        {"renderedRevision",view.preview.renderedRevision},{"frameSerial",view.preview.frameSerial},
        {"geometry",ordered_json::array()},{"imageNodes",ordered_json::array()},{"unrendered",ordered_json::array()},{"clipped",false}};
    if(!view.preview.previewTree || view.preview.renderedRevision!=doc.revision || view.preview.previewInvalidated)return result;
    std::set<int> candidates;
    if(doc.validObject(scope))candidates.insert(scope);
    const auto verification=app.ai.commands.verificationStatus(doc.identity());
    for(const auto& state:verification["documents"])for(const auto& need:state["pending"]) {
        const int id=need["object"].value("id",-1);
        if(need["kind"]=="geometry"||need["kind"]=="image")candidates.insert(id);
    }
    for(int id:candidates) {
        auto found=view.preview.previewTree->byIdx.find(id);
        if(found==view.preview.previewTree->byIdx.end() || !doc.validObject(id))continue;
        auto* node=found->second;
        bool inside=scope==std::numeric_limits<int>::min();std::set<pr::Node*> seen;
        for(auto* n=node;n && seen.insert(n).second;n=n->parent)if(n->idx==scope)inside=true;
        if(!inside)continue;
        result["geometry"].push_back({{"id",id},{"token",doc.objectToken(id)},
            {"position",{{"x",node->posX},{"y",node->posY},{"z",node->posZ}}},
            {"size",{{"width",node->width},{"height",node->height}}},
            {"worldBounds",{{"left",node->absLeft},{"bottom",node->absBottom},{"width",node->absWidth},{"height",node->absHeight}}}});
        const auto rect=view.preview.lastNodeRects.find(id);
        if(rect==view.preview.lastNodeRects.end() || rect->second.x1<0 || rect->second.y1<0 || rect->second.x0>=view.preview.lastImage.width || rect->second.y0>=view.preview.lastImage.height) {
            result["unrendered"].push_back({{"id",id},{"token",doc.objectToken(id)}});
        } else if(image && std::max(0,rect->second.x0)>=left && std::max(0,rect->second.y0)>=top &&
            std::min(view.preview.lastImage.width,rect->second.x1+1)<=right && std::min(view.preview.lastImage.height,rect->second.y1+1)<=bottom) {
            result["imageNodes"].push_back({{"id",id},{"token",doc.objectToken(id)}});
            if(rect->second.x0<0 || rect->second.y0<0 || rect->second.x1>=view.preview.lastImage.width || rect->second.y1>=view.preview.lastImage.height)result["clipped"]=true;
        }
    }
    return result;
}

static ordered_json aiNodeVisualResult(Application& app, WorkspaceState& view, int id, const ordered_json& args, bool includeImage) {
    const auto* refNode = tempReference(view, id);
    if (refNode && !refNode->visible) throw std::runtime_error("参考图节点当前不可见，无法截图");
    { AiPhaseTimer phase{app, "readbackMs"};
        if (!ensurePreviewPixels(view)) throw std::runtime_error("无法取得预览图：GPU 画面读取失败"); }
    if (view.preview.lastImage.empty()) throw std::runtime_error("无法取得预览图：渲染结果为空");
    const auto rectIt = view.preview.lastNodeRects.find(id);
    if (rectIt == view.preview.lastNodeRects.end()) {
        if(!refNode && !includeImage && !args.value("includeImage",true)) {
            auto evidence=aiVisualEvidence(app,view,id,false);
            if(!evidence["geometry"].empty())return {{"node",{{"id",id},{"path",nodePath(view.editDocument->doc.arr,id)}}},{"evidence",evidence},
                {"visibility","noRenderedRegion"},{"note","此节点没有可截图区域，仅返回最新布局几何；未验证画面"}};
        }
        throw std::runtime_error("节点没有可见的渲染区域");
    }
    const auto rect = rectIt->second; auto displayed = pr::cropImage(view.preview.lastImage, rect.x0, rect.y0, rect.x1 + 1, rect.y1 + 1);
    const double outputScale = std::clamp(args.value("scale", 1.0), 0.1, 4.0);
    if (std::abs(outputScale - 1.0) > 1e-9) displayed = pr::resizeBilinear(displayed, std::max(1, static_cast<int>(std::round(displayed.width * outputScale))), std::max(1, static_cast<int>(std::round(displayed.height * outputScale))));
    ordered_json nodeInfo = refNode
        ? ordered_json{{"id", id}, {"token", reference::Scene::temporaryToken(id)}, {"name", refNode->name},
                       {"path", refNode->path}, {"kind", "referenceImage"}, {"readOnly", true},
                       {"parent", refNode->parentId}, {"parentToken", refNode->parentToken},
                       {"imageWidth", refNode->image ? refNode->image->width : 0},
                       {"imageHeight", refNode->image ? refNode->image->height : 0},
                       {"x", refNode->x}, {"y", refNode->y}, {"width", refNode->width},
                       {"height", refNode->height}, {"opacity", refNode->opacity}, {"visible", refNode->visible}}
        : ordered_json{{"id", id}, {"name", view.editDocument->doc.arr[id].value("_name", "")}, {"path", nodePath(view.editDocument->doc.arr, id)}};
    ordered_json out = {{"node", std::move(nodeInfo)},
                        {"bounds", {{"x", rect.x0}, {"y", rect.y0}, {"width", displayed.width}, {"height", displayed.height}}},
                        {"displayColors", aiTimedColors(app, displayed, args.contains("sample") ? &args["sample"] : nullptr)}};
    out["evidence"] = aiVisualEvidence(app,view,id,includeImage,
        std::max(0,rect.x0),std::max(0,rect.y0),std::min(view.preview.lastImage.width,rect.x1+1),std::min(view.preview.lastImage.height,rect.y1+1));
    for(const auto& g:out["evidence"]["geometry"])if(g["id"]==id) {
        out["node"]["position"]=g["position"]; out["node"]["size"]=g["size"]; out["node"]["worldBounds"]=g["worldBounds"];
    }
    if (includeImage) {
        const auto displayPayload = aiPrepareOverview(app, displayed);
        out["content"] = ordered_json::array({aiImageBlock(displayPayload.png)});
        out["displayImage"] = {{"originalWidth", displayed.width}, {"originalHeight", displayed.height},
                                {"sentWidth", displayPayload.image.width}, {"sentHeight", displayPayload.image.height},
                                {"sentBytes", displayPayload.png.size()}, {"resized", displayPayload.resized}};
    }
    if (refNode) {
        if (refNode->image && !refNode->image->empty()) {
            const auto& source = *refNode->image;
            auto& perf = app.ai.performance;
            if (perf.colorSource.lock() != refNode->image) {
                perf.sourceColors = aiTimedColors(app, source); perf.colorSource = refNode->image;
            }
            ordered_json sourceInfo = {{"available", true}, {"kind", "referenceImage"}, {"path", refNode->path},
                {"width", source.width}, {"height", source.height}, {"originalWidth", source.width},
                {"originalHeight", source.height}, {"colors", perf.sourceColors}};
            if (!includeImage && args.value("includeImage", true)) {
                const auto region = aiReferenceRegion(args, source);
                const auto payload = region.specified ? aiPrepareNativeRegion(app, source, region) : aiPrepareOverview(app, source);
                sourceInfo["mode"] = region.specified ? "nativeRegion" : (payload.resized ? "overview" : "nativeFull");
                sourceInfo["sentWidth"] = payload.image.width; sourceInfo["sentHeight"] = payload.image.height;
                sourceInfo["sentBytes"] = payload.png.size(); sourceInfo["resized"] = payload.resized;
                if (region.specified) {
                    sourceInfo["region"] = {{"x", region.x}, {"y", region.y}, {"width", region.width}, {"height", region.height}};
                    sourceInfo["regionColors"] = aiTimedColors(app, payload.image);
                }
                out["content"] = ordered_json::array({aiImageBlock(payload.png)});
            } else {
                if (args.contains("region")) throw std::runtime_error("region 局部读取需要 includeImage=true");
                sourceInfo["mode"] = "metadataOnly";
            }
            out["source"] = std::move(sourceInfo);
        } else out["source"] = {{"available", false}, {"reason", "参考图数据为空"}};
        return out;
    }
    auto treeIt = view.preview.previewTree->byIdx.find(id);
    auto* node = treeIt == view.preview.previewTree->byIdx.end() ? nullptr : treeIt->second;
    auto* sprite = node ? node->getEnabledComponent("cc.Sprite") : nullptr;
    if (sprite && sprite->json().contains("_spriteFrame") && sprite->json()["_spriteFrame"].is_object()) {
        const auto uuid = sprite->json()["_spriteFrame"].value("__uuid__", ""); auto index = pr::AssetIndex::forPrefab(documentContextPath(view)); pr::AtlasCache atlas(*index); const auto* meta = index->resolveSpriteFrame(uuid);
        if (meta) { pr::Image raw; if (atlas.getSpriteImage(*meta, raw)) {
            auto sourceInfo = ordered_json{{"available", true}, {"uuid", uuid}, {"frame", meta->sprite},
                {"texturePath", pr::spriteTexturePath(*index, *meta)}, {"width", raw.width}, {"height", raw.height},
                {"originalWidth", raw.width}, {"originalHeight", raw.height}, {"colors", aiTimedColors(app, raw)}};
            if (!includeImage && args.value("includeImage", true)) {
                const auto payload = aiPrepareOverview(app, raw);
                sourceInfo["mode"] = payload.resized ? "overview" : "nativeFull";
                sourceInfo["sentWidth"] = payload.image.width; sourceInfo["sentHeight"] = payload.image.height;
                sourceInfo["sentBytes"] = payload.png.size(); sourceInfo["resized"] = payload.resized;
                out["content"] = ordered_json::array({aiImageBlock(payload.png)});
            } else sourceInfo["mode"] = "metadataOnly";
            out["source"] = std::move(sourceInfo);
        } }
        if (!out.contains("source")) out["source"] = {{"available", false}, {"reason", meta ? "SpriteFrame 贴图无法解码" : "SpriteFrame UUID 无法解析"}};
    } else out["source"] = {{"available", false}, {"reason", "节点没有可解析的 cc.Sprite SpriteFrame"}};
    return out;
}

#include "editor_reference_review.inl"

// Commit pending manual edits before granting an AI write turn.
static bool prepareAiDocument(Application& app, WorkspaceState& st, std::string& error) {
    for (const auto& view : app.session.workspaces) if (view->editDocument == st.editDocument) {
        finishMoveDrag(*view);
        if ((view->panels.renameNodeId >= 0 && !commitNodeRename(app, *view)) ||
            !view->panels.inspectorUi.commitAll(*st.editDocument)) {
            error = "请先修正节点名称或属性草稿：" + view->panels.inspectorUi.error;
            requestWorkspace(app, "activate", view->workspaceId);
            return false;
        }
        view->panels.inspectorUi.reset(); view->editing.nodeMoveRequest = {};
    }
    return true;
}

static void configureAiTurn(Application& app, WorkspaceState& st, const std::string& cwd,
                            const std::string& conversationKey, const std::string& prompt,
                            prefab_ai::Permission permission, bool connected, bool simulate, bool external) {
    app.ai.target = st.editDocument; app.ai.cwd = cwd; app.ai.targetWorkspace = st.workspaceId;
    app.ai.activeKey = conversationKey; app.ai.targetName = st.currentAbs.empty() ? st.currentName : st.currentAbs;
    app.ai.turnId = std::to_string(GetCurrentProcessId()) + ":" + std::to_string(app.ai.nextTurn++);
    app.ai.searchedPrefabPaths.clear();
    app.ai.performance = AiToolPerformance{};
    app.ai.performance.startedAt = aiClockMs();
    app.ai.progress.start(app.ai.turnId, aiProgressNow(app), connected);
    app.ai.progressLoads.clear();
    const auto initialPath = st.currentAbs;
    auto initialLabel = initialPath.empty() ? st.currentName : u8path(initialPath).lexically_relative(u8path(app.ai.cwd)).u8string();
    if (initialLabel.empty()) initialLabel = initialPath.empty() ? "未命名预制" : u8path(initialPath).filename().u8string();
    app.ai.progress.document(st.editDocument->identity(), initialLabel, initialPath);
    app.ai.nextToolPollAt = 0;
    app.ai.activeProvider = app.ai.provider; app.ai.activePermission = permission;
    app.ai.cancelling = false; app.ai.simulated = simulate; app.ai.simulatedDone = false; app.ai.simulatedSuccess = true;
    app.ai.cliDone=app.ai.cliSuccess=false;
    app.ai.completionAnnounced = false;
    app.ai.commands.referenceNodes = [&app](const std::string& documentId) -> ordered_json {
        // 与节点工具使用同一视图，避免多分页显示同一文档时拿到另一份参考图池。
        WorkspaceState* view = aiTargetView(app);
        if (!view || !view->editDocument || view->editDocument->identity() != documentId)
            view = aiViewForDocument(app, documentId);
        return view ? aiReferenceNodes(*view) : ordered_json::array();
    };
    app.ai.commands.bind(st.editDocument, aiSelectedNodes(st), app.ai.cwd); app.ai.commands.configureTurn(app.ai.turnId, app.ai.activePermission);
    connectCommandHost(app, st, prompt);
    app.ai.commands.setDocumentCallbacks(
        [&app](const ordered_json&) -> ordered_json {
            ordered_json docs = ordered_json::array();
            for (const auto& view : app.session.workspaces) if (view && view->editDocument) {
                docs.push_back({{"documentId", view->editDocument->identity()}, {"workspaceId", view->workspaceId},
                    {"path", view->currentAbs}, {"name", view->currentName}, {"ready", view->workspaceReady},
                    {"loading", workspaceLoading(*view)}, {"modified", view->editDocument->dirty()},
                    {"loadingStatus", view->loading.status}, {"loadingError", view->loading.error},
                    {"active", view->workspaceId == app.session.activeId}, {"aiOwned", view->aiOwned},
                    {"aiUserVisited", view->aiUserVisited}, {"locked", aiDocumentBusy(app, *view)}});
            }
            return {{"ok", true}, {"documents", docs}};
        },
        [&app, root = app.ai.cwd, external](const ordered_json& args) -> ordered_json {
            const auto raw = u8path(args.at("path").get<std::string>());
            const auto rootPath = fs::absolute(u8path(root)).lexically_normal();
            const auto requested = (raw.is_absolute() ? raw : rootPath / raw).lexically_normal();
            std::error_code pathError;
            const bool prefabPath = external ? _wcsicmp(requested.extension().c_str(), L".prefab") == 0
                                             : requested.extension() == ".prefab";
            if (!prefabPath || !commandPathAllowed(app,requested.u8string()))
                return {{"ok", false}, {"error", {{"code", "path_denied"}, {"message", "只能打开本轮项目或用户指定路径内的 .prefab"}}}};
            if (!external && !app.ai.searchedPrefabPaths.count(workspacePathKey(requested.u8string())) && !commandExplicitPathAllowed(app,requested.u8string()))
                return {{"ok", false}, {"error", {{"code", "path_not_searched"},
                    {"message", "必须先调用 prefab_search_resources，并使用 type=cc.Prefab 返回的 items[].path 原样打开；不能根据文件名猜目录"}}}};
            if (!fs::is_regular_file(requested, pathError))
                return {{"ok", false}, {"error", {{"code", "path_not_found"}, {"message", "预制文件不存在：" + requested.u8string()}}}};
            const auto path = requested.u8string();
            const auto requestId = std::string("open:") + workspacePathKey(path);
            if (external && IsIconic(app.platform.window)) ShowWindow(app.platform.window, SW_RESTORE);
            for (const auto& queued : app.session.requests)
                if (queued.kind == "new" && (queued.aiOwned || external) && queued.aiTurnId == app.ai.turnId &&
                    workspacePathKey(queued.path) == workspacePathKey(path))
                    return {{"ok", true}, {"requestId", requestId}, {"ready", false}, {"loading", true}, {"path", path}};
            for (const auto& view : app.session.workspaces) if (view && samePrefabPath(view->currentAbs.empty() ? view->pendingRestore : view->currentAbs, path)) {
                if (view->loading.status == "failed") {
                    const auto message = view->loading.error.empty() ? "分页加载失败" : view->loading.error;
                    if (view->aiOwned && !view->aiUserVisited && view->workspaceId != app.session.activeId && !view->editDocument->dirty()) {
                        view->pendingTabClose = true; requestWorkspace(app, "close-background", view->workspaceId);
                    }
                    return {{"ok", false}, {"requestId", requestId}, {"ready", false}, {"loading", false}, {"failed", true},
                            {"path", path}, {"workspaceId", view->workspaceId}, {"error", {{"code", "load_failed"}, {"message", message}}}};
                }
                if (view->workspaceReady && view->editDocument && view->editDocument->hasDocument()) {
                    if (external) {
                        std::string error;
                        if (!aiReadOnlyTurn(app) && !prepareAiDocument(app, *view, error))
                            return {{"ok", false}, {"error", {{"code", "draft_conflict"}, {"message", error}}}};
                        if (view->workspaceId != app.session.activeId) requestWorkspace(app, "activate", view->workspaceId);
                    }
                    std::vector<int> selectedNodes;
                    if (external) selectedNodes = aiSelectedNodes(*view);
                    else if (view->selection.selectedNodeId != -1) selectedNodes.push_back(view->selection.selectedNodeId);
                    app.ai.commands.attachDocument(view->editDocument, selectedNodes, root);
                    return {{"ok", true}, {"requestId", requestId}, {"ready", true}, {"loading", false}, {"documentId", view->editDocument->identity()},
                            {"workspaceId", view->workspaceId}, {"path", path}, {"active", view->workspaceId == app.session.activeId}};
                }
                return {{"ok", true}, {"requestId", requestId}, {"ready", false}, {"loading", true}, {"workspaceId", view->workspaceId},
                        {"path", path}, {"active", view->workspaceId == app.session.activeId}};
            }
            auto* owner = workspaceById(app, app.session.activeId);
            if (!owner) return {{"ok", false}, {"error", {{"code", "workspace_unavailable"}, {"message", "当前没有可用工作区"}}}};
            requestWorkspace(app, "new", owner->workspaceId, path, root, external, !external, app.ai.turnId);
            return {{"ok", true}, {"requestId", requestId}, {"ready", false}, {"loading", true}, {"active", false}, {"aiOwned", !external}, {"path", path}};
        },
        [&app, root = app.ai.cwd, external](const ordered_json& args) -> ordered_json {
            const auto requestId = args.at("requestId").get<std::string>();
            const auto prefix = std::string("open:");
            const auto path = requestId.rfind(prefix, 0) == 0 ? requestId.substr(prefix.size()) : std::string();
            for (const auto& view : app.session.workspaces) if (view && !path.empty() &&
                samePrefabPath(view->currentAbs.empty() ? view->pendingRestore : view->currentAbs, path)) {
                if (view->loading.status == "failed") {
                    const auto message = view->loading.error.empty() ? "分页加载失败" : view->loading.error;
                    if (view->aiOwned && !view->aiUserVisited && view->workspaceId != app.session.activeId && !view->editDocument->dirty()) {
                        view->pendingTabClose = true; requestWorkspace(app, "close-background", view->workspaceId);
                    }
                    return {{"ok", false}, {"requestId", requestId}, {"ready", false}, {"loading", false}, {"failed", true},
                            {"workspaceId", view->workspaceId}, {"path", view->currentAbs},
                            {"error", {{"code", "load_failed"}, {"message", message}}}};
                }
                if (!view->workspaceReady || !view->editDocument || !view->editDocument->hasDocument())
                    return {{"ok", true}, {"requestId", requestId}, {"ready", false}, {"loading", true}, {"workspaceId", view->workspaceId},
                            {"path", view->currentAbs}, {"active", view->workspaceId == app.session.activeId}};
                if (external && !app.ai.commands.documentBindings().count(view->editDocument->identity())) {
                    std::string error;
                    if (!aiReadOnlyTurn(app) && !prepareAiDocument(app, *view, error))
                        return {{"ok", false}, {"error", {{"code", "draft_conflict"}, {"message", error}}}};
                }
                std::vector<int> selectedNodes;
                if (external) selectedNodes = aiSelectedNodes(*view);
                else if (view->selection.selectedNodeId != -1) selectedNodes.push_back(view->selection.selectedNodeId);
                app.ai.commands.attachDocument(view->editDocument, selectedNodes, root);
                return {{"ok", true}, {"requestId", requestId}, {"ready", true}, {"loading", false}, {"documentId", view->editDocument->identity()},
                        {"workspaceId", view->workspaceId}, {"path", view->currentAbs}, {"active", view->workspaceId == app.session.activeId}};
            }
            for (const auto& queued : app.session.requests)
                if ((queued.aiOwned || external) && queued.aiTurnId == app.ai.turnId && workspacePathKey(queued.path) == path)
                    return {{"ok", true}, {"requestId", requestId}, {"ready", false}, {"loading", true}, {"path", queued.path}};
            return {{"ok", false}, {"requestId", requestId}, {"ready", false}, {"loading", false},
                    {"error", {{"code", "request_not_found"}, {"message", "找不到对应的分页加载请求"}}}};
        });
    app.ai.commands.searchResources = [&app](const ordered_json& query) -> ordered_json {
        auto* view = aiViewForArgs(app, query); if (!view) throw std::runtime_error("目标文档已关闭");
        // Cross-document calls in one project share the primary view's live catalog.
        // Reuse the existing worker rather than scanning every AI background page.
        auto* catalogView = aiTargetView(app);
        if (!catalogView || pr::detectProjectPaths(documentContextPath(*catalogView)).projectRoot !=
            pr::detectProjectPaths(documentContextPath(*view)).projectRoot) catalogView = view;
        auto result = catalogView->panels.inspectorUi.searchAssets(documentContextPath(*view), query);
        if (query.value("type", std::string()) == "cc.Prefab" && !result.value("loading", false) && result.contains("items") && result["items"].is_array()) {
            for (const auto& item : result["items"]) if (item.is_object() && item.value("type", "") == "cc.Prefab" && item.contains("path") && item["path"].is_string()) {
                const auto raw = u8path(item["path"].get<std::string>());
                const auto rootPath = fs::absolute(u8path(app.ai.cwd)).lexically_normal();
                const auto absolute = (raw.is_absolute() ? raw : rootPath / raw).lexically_normal();
                app.ai.searchedPrefabPaths.insert(workspacePathKey(absolute.u8string()));
            }
        }
        return result;
    };
    app.ai.commands.referenceReviewStamp = [&app](const std::string& document){return aiReviewStamp(app,document);};
    app.ai.commands.referenceReview = [&app](const ordered_json& args){return aiReviewHost(app,args);};
    app.ai.commands.captureScreenshot = [&app](const ordered_json& args) -> ordered_json {
        auto* view = aiViewForArgs(app, args); if (!view) throw std::runtime_error("目标文档已关闭");
        return aiCachedVisual(app, *view, "screenshot", args, [&]() -> ordered_json {
            { AiPhaseTimer phase{app, "readbackMs"};
                if (!ensurePreviewPixels(*view)) throw std::runtime_error("无法取得预览图：GPU 画面读取失败"); }
            if (view->preview.lastImage.empty()) throw std::runtime_error("无法取得预览图：渲染结果为空");
            const auto payload = aiPrepareOverview(app, view->preview.lastImage);
            return {{"width", view->preview.lastImage.width}, {"height", view->preview.lastImage.height},
                    {"sentWidth", payload.image.width}, {"sentHeight", payload.image.height},
                    {"sentBytes", payload.png.size()}, {"resized", payload.resized},
                    {"evidence",aiVisualEvidence(app,*view,std::numeric_limits<int>::min(),true,0,0,view->preview.lastImage.width,view->preview.lastImage.height)},
                    {"content", ordered_json::array({aiImageBlock(payload.png)})}};
        });
    };
    app.ai.commands.captureNodeScreenshot = [&app](const ordered_json& args) -> ordered_json {
        auto* view = aiViewForArgs(app, args); if (!view) throw std::runtime_error("目标文档已关闭");
        const int id = aiResolveNode(*view, args.at("object"));
        return aiCachedVisual(app, *view, "nodeScreenshot", args, [&] { return aiNodeVisualResult(app, *view, id, args, true); });
    };
    app.ai.commands.inspectNodeVisual = [&app](const ordered_json& args) -> ordered_json {
        auto* view = aiViewForArgs(app, args); if (!view) throw std::runtime_error("目标文档已关闭");
        const int id = aiResolveNode(*view, args.at("object"));
        return aiCachedVisual(app, *view, "nodeVisual", args, [&] { return aiNodeVisualResult(app, *view, id, args, false); });
    };
}

bool setExternalMcpAccess(Application& app, ExternalMcpAccess access, uint32_t launcherPid, std::string& error) {
    auto& external = app.ai.external;
    if (external.access == access && !launcherPid) return true;
    if (access != ExternalMcpAccess::Disabled && !external.bridge) {
        if (launcherPid) {
            external.launcher.reset(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, launcherPid));
            if (!external.launcher || WaitForSingleObject(external.launcher.get(), 0) != WAIT_TIMEOUT) {
                external.launcher.reset();
                error = "MCP 启动进程已退出或不可访问";
                return false;
            }
        }
        auto bridge = std::make_unique<prefab_ai::EditorBridge>();
        const auto bridgeAccess = launcherPid ? prefab_ai::BridgeAccess::Launcher : prefab_ai::BridgeAccess::External;
        if (!bridge->start(error, bridgeAccess)) { external.launcher.reset(); return false; }
        external.bridge = std::move(bridge);
    }
    if (external.conversation && app.ai.active == external.conversation.get()) cancelAiTask(app);
    if (access == ExternalMcpAccess::Disabled) { external.bridge.reset(); external.launcher.reset(); }
    external.access = access;
    return true;
}

static bool externalMcpToolAllowed(const std::string& name, ExternalMcpAccess access) {
    if (name == "prefab_ask_user" || name == "prefab_cancel_job") return false;
    if (name == "prefab_apply_operations" || name == "prefab_finish_editing") return access == ExternalMcpAccess::Edit;
    return true;
}

static bool externalMcpCommandAllowed(const ordered_json& definition, ExternalMcpAccess access) {
    const auto command = definition.value("command", "");
    const auto effect = definition.value("effect", "");
    const auto category = definition.value("category", "");
    if (command == "node.query" || command == "measure.get" || command == "animation.list" ||
        command == "workspace.list" || command == "view.get" || command == "document.open" ||
        command == "asset.search") return true;
    if (access != ExternalMcpAccess::Edit) return false;
    return command == "document.save" || command == "document.save_node" || command == "document.new" ||
           command == "document.undo" || command == "document.redo" ||
           ((category == "nodes" || category == "components") && effect == "edit");
}

static ordered_json externalMcpError(const char* code, const std::string& message) {
    return aiToolResponse({{"ok", false}, {"error", {{"code", code}, {"message", message}}}});
}

static std::shared_ptr<prefab_ai::BridgeRequest> pollExternalMcp(Application& app) {
    auto& external = app.ai.external;
    if (external.launcher && WaitForSingleObject(external.launcher.get(), 0) != WAIT_TIMEOUT) {
        std::string error;
        setExternalMcpAccess(app, ExternalMcpAccess::Disabled, 0, error);
    }
    if (external.client && WaitForSingleObject(external.client.get(), 0) != WAIT_TIMEOUT) {
        external.client.reset();
        if (external.conversation && app.ai.active == external.conversation.get()) cancelAiTask(app);
    }
    if (!external.bridge || (app.ai.waiting && app.ai.active == external.conversation.get())) return {};
    auto request = external.bridge->takeRequest();
    if (!request || request->cancelled) return {};
    const auto reject = [&](const char* code, const std::string& message) {
        aiReply(request, externalMcpError(code, message));
        return std::shared_ptr<prefab_ai::BridgeRequest>();
    };
    if (external.launcher && request->clientPid != GetProcessId(external.launcher.get())) {
        aiReply(request, {{"bridge_error", "此 MCP 窗口只接受启动它的客户端"}});
        return {};
    }
    try {
        if (request->request.at("method") == "tools/list") {
            auto schemas = prefab_ai::editorToolSchemas();
            schemas.erase(std::remove_if(schemas.begin(), schemas.end(), [&](const auto& schema) {
                return !externalMcpToolAllowed(schema.value("name", ""), external.access);
            }), schemas.end());
            aiReply(request, {{"tools", std::move(schemas)}});
            return {};
        }
        const auto& params = request->request.at("params");
        const auto name = params.at("name").get<std::string>();
        const auto args = params.value("arguments", ordered_json::object());
        if (!args.is_object()) return reject("invalid_arguments", "参数必须为 JSON 对象");
        if (!externalMcpToolAllowed(name, external.access))
            return reject("access_denied", "当前外部 MCP 权限不允许调用此工具");
        if (name == "prefab_execute_command") {
            const auto command = args.value("command", "");
            const auto& definitions = prefab_ai::editorCapabilities();
            const auto found = std::find_if(definitions.begin(), definitions.end(), [&](const auto& item) {
                return item["command"] == command;
            });
            if (found == definitions.end() || !externalMcpCommandAllowed(*found, external.access))
                return reject("access_denied", "当前外部 MCP 权限不允许执行此命令");
        }
        if (app.session.exitRequested || app.svn.active || app.svn.visible)
            return reject("editor_busy", "请等待当前窗口操作结束");
        if (app.ai.active && (app.ai.active != external.conversation.get() || app.ai.cancelling ||
                              !external.client || GetProcessId(external.client.get()) != request->clientPid))
            return reject("editor_busy", "编辑器已有 AI 任务，请等待任务结束");

        if (!app.ai.active) {
            if (name != "prefab_get_context" || args.contains("turnId"))
                return reject("stale_turn", "请先调用 prefab_get_context 开始新轮次");
            auto* view = args.contains("documentId") ? aiViewForDocument(app, args.at("documentId").get<std::string>())
                : workspaceById(app, app.session.activeId);
            if (!view || !view->editDocument) return reject("unknown_document", "找不到目标预制分页");
            if (workspaceLoading(*view)) prepareWorkspace(app, *view);
            if (workspaceLoading(*view)) return reject("document_loading", "预制正在加载，请稍后重试");
            if (view->loading.status == "failed") return reject("load_failed", view->loading.error);
            const auto permission = external.access == ExternalMcpAccess::Edit ? prefab_ai::Permission::AutoEdit : prefab_ai::Permission::ReadOnly;
            std::string error;
            if (permission != prefab_ai::Permission::ReadOnly && !prepareAiDocument(app, *view, error))
                return reject("draft_conflict", error);
            external.client.reset(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, request->clientPid));
            if (!external.client || WaitForSingleObject(external.client.get(), 0) != WAIT_TIMEOUT)
                return reject("client_disconnected", "MCP 客户端已断开");
            const auto cwd = fs::absolute(u8path(view->prefabRoot)).lexically_normal().u8string();
            external.conversation = std::make_unique<AiConversation>();
            external.conversation->document = view->editDocument;
            configureAiTurn(app, *view, cwd, "", "", permission, true, false, true);
            app.ai.active = external.conversation.get();
            app.ai.status = "外部 MCP 正在使用编辑器";
        } else if (name == "prefab_get_context" && !args.contains("turnId") && args.contains("documentId")) {
            const auto id = args.at("documentId").get<std::string>();
            if (!app.ai.commands.documentBindings().count(id)) {
                auto* view = aiViewForDocument(app, id);
                if (!view || !view->editDocument->hasDocument() || workspaceLoading(*view))
                    return reject("unknown_document", "目标预制分页已关闭或尚未加载");
                std::string error;
                if (!aiReadOnlyTurn(app) && !prepareAiDocument(app, *view, error))
                    return reject("draft_conflict", error);
                app.ai.commands.attachDocument(view->editDocument, aiSelectedNodes(*view), view->prefabRoot);
            }
        }
        return request;
    } catch (const std::exception& e) { return reject("invalid_arguments", e.what()); }
}

void pollAiTasks(Application& app) {
    pollCommandHost(app);
    auto externalRequest = pollExternalMcp(app);
    for (auto& pref : app.ai.preferences) if (pref.discovery) for (const auto& event : pref.discovery->drainEvents()) {
        if (event.kind == prefab_ai::EventKind::Models) aiUpdateModels(pref, event.payload);
        if (event.kind == prefab_ai::EventKind::Completions) aiUpdateCompletions(pref,event.payload);
        if (event.kind == prefab_ai::EventKind::Error) pref.discoveryError = event.text;
    }
    for (auto& entry : app.ai.conversations) if (entry.second.get() != app.ai.active && entry.second->bridge) {
        for (int n = 0; n < 8; ++n) {
            auto request = entry.second->bridge->takeRequest(); if (!request) break;
            aiReply(request, request->request.value("method", "") == "tools/list" ? ordered_json{{"tools", prefab_ai::editorToolSchemas()}} : aiFailure("当前没有活动轮次，请勿重放旧请求"));
        }
        bool hasView = false;
        if (app.sessionReady) for (const auto& view : app.session.workspaces) if (view->editDocument == entry.second->document.lock()) { hasView = true; break; }
        const auto selected = app.ai.selectedConversations.find(entry.second->base);
        const auto& latest = app.ai.latestConnection[entry.second->provider];
        if ((!hasView || (!latest.empty() && latest != entry.first) || (selected != app.ai.selectedConversations.end() && selected->second != entry.first)) && entry.second->session.connected()) entry.second->session.disconnect();
    }
    if (!app.ai.active) return;
    const bool external = app.ai.active == app.ai.external.conversation.get();
    aiCollectDeliveries(app);
    app.ai.active->session.setWaitingForUser(!app.ai.approval.empty() || !app.ai.question.empty());
    if (aiEditingCompleted(app)) {
        announceAiCompletion(app);

    }
    if (!aiHasTargetView(app) || (app.sessionReady && app.session.exitRequested)) cancelAiTask(app);
    if (app.ai.approvalRequest && app.ai.approvalRequest->cancelled) { app.ai.approvalRequest.reset(); app.ai.approval = {}; }
    if (app.ai.questionRequest && app.ai.questionRequest->cancelled) { app.ai.questionRequest.reset(); app.ai.question = {}; app.ai.answers.clear(); }
    app.ai.progress.humanWait(!app.ai.question.empty(), !app.ai.approval.empty(), aiProgressNow(app));
    auto request = app.ai.waiting ? app.ai.waiting : external ? externalRequest
        : (app.ai.active->bridge ? app.ai.active->bridge->takeRequest() : nullptr);
    if (app.ai.waiting && GetTickCount64() < app.ai.nextToolPollAt && !request->cancelled && !app.ai.cancelling) request.reset();
    if (request) {
        app.ai.waiting.reset();
        try {
            const auto method = request->request.value("method", std::string());
            if (request->cancelled || app.ai.cancelling) {
                if (request->performanceIndex < app.ai.performance.rows.size()) {
                    auto& row = app.ai.performance.rows[request->performanceIndex];
                    row["cancelled"] = true; row["ok"] = false; row["pending"] = false;
                }
                aiReply(request, aiFailure("任务已停止"));
            }
            else if (method == "tools/list") aiReply(request, {{"tools", prefab_ai::editorToolSchemas()}});
            else if (method != "tools/call" || !app.ai.target) aiReply(request, aiFailure("没有可编辑的任务文档"));
            else {
                const auto& params = request->request.at("params"); const auto name = params.at("name").get<std::string>();
                const auto args = params.value("arguments", ordered_json::object());
                if ((!app.ai.approval.empty() && name == "prefab_apply_operations") || (!app.ai.question.empty() && name == "prefab_ask_user")) aiReply(request, aiFailure("请先等待用户完成当前确认"));
                else {
                    auto result = callAiTool(app, name, args, request);
                    if (external && name == "prefab_get_capabilities" && result.value("ok", false)) {
                        auto& commands = result.at("commands");
                        commands.erase(std::remove_if(commands.begin(), commands.end(), [&](const auto& definition) {
                            return !externalMcpCommandAllowed(definition, app.ai.external.access);
                        }), commands.end());
                    }
                    const bool resourcePending = result.contains("data") && result["data"].is_object() && result["data"].value("loading", false);
                    const bool documentPending = (name == "prefab_wait_document" || name == "prefab_wait_job") && result.value("loading", false);
                    const uint64_t waitLimit = resourcePending ? 50000 : documentPending ? uint64_t(std::clamp(args.value("timeoutMs", 10000), 0, 30000)) : 0;
                    if ((resourcePending || documentPending) && GetTickCount64() - request->firstDispatchTick < waitLimit) {
                        app.ai.waiting = request; app.ai.nextToolPollAt = GetTickCount64() + 50;
                    } else {
                        if (resourcePending) result = {{"ok", false}, {"error", {{"code", "resource_timeout"}, {"message", "资源目录加载超时，请稍后重试"}}}};
                        if (external && name == "prefab_finish_task" && result.value("ok", false))
                            app.ai.cliDone = app.ai.cliSuccess = true;
                        if (external || !aiPauseTool(app, name, args, result, request))
                            aiAfterTool(app, name, args, std::move(result), request);
                    }
                }
            }
        } catch (const std::exception& e) { app.ai.progress.endTool("工具调用", false, aiProgressNow(app)); aiReply(request, aiFailure(e.what())); }
    }
    bool finished = app.ai.cliDone || ((external || app.ai.simulated) && app.ai.cancelling) ||
        (app.ai.simulated && app.ai.simulatedDone);
    bool success = (app.ai.cliDone ? app.ai.cliSuccess : app.ai.simulatedDone && app.ai.simulatedSuccess) && !app.ai.cancelling;
    for (const auto& event : app.ai.active->session.drainEvents()) {
        if (!event.turnId.empty() && event.turnId != app.ai.turnId) continue;
        aiObserveProgressEvent(app, event);
        switch (event.kind) {
        case prefab_ai::EventKind::Text: aiMessage(app, *app.ai.active, "AI", event.text, true); break;
        case prefab_ai::EventKind::Error: aiMessage(app, *app.ai.active, "错误", event.text); break;
        case prefab_ai::EventKind::Status: app.ai.status = event.text; break;
        case prefab_ai::EventKind::Connection: app.ai.active->connection = event.text; app.ai.status = event.text; break;
        case prefab_ai::EventKind::Models: aiUpdateModels(app.ai.preferences[app.ai.activeProvider], event.payload); break;
        case prefab_ai::EventKind::Completions: aiUpdateCompletions(app.ai.preferences[app.ai.activeProvider],event.payload); break;
        case prefab_ai::EventKind::Usage: app.ai.active->contextUsage = prefab_ai::ContextUsage::fromJson(event.payload); break;
        case prefab_ai::EventKind::Question:
            if (!app.ai.question.empty()) app.ai.active->session.replyQuestion(event.payload.value("requestId", ""), ordered_json::object());
            else { app.ai.question = event.payload; app.ai.nativeQuestionId = event.payload.value("requestId", ""); app.ai.answers.clear(); aiRevealPendingInteraction(*app.ai.active); }
            break;
        case prefab_ai::EventKind::Done:
            finished = true; success = event.payload.value("success", false);
            app.ai.cliDone=true;app.ai.cliSuccess=success;
            if (event.payload.contains("performance")) app.ai.performance.session = event.payload["performance"];
            break;
        }
    }
    if(finished&&!app.ai.cancelling&&commandJobsPending(app)){finished=false;app.ai.status="正在等待后台任务的实际结果…";}
    if (finished) {
        const auto progressEnd = aiProgressNow(app);
        app.ai.progress.finish(progressEnd, success, app.ai.cancelling);
        aiCollectDeliveries(app);
        auto& perf = app.ai.performance;
        perf.session["totalMs"] = app.ai.progress.elapsed(progressEnd);
        perf.session["humanWaitMs"] = app.ai.progress.totalWait(progressEnd);
        perf.session["editorMs"] = perf.editorMs;
        perf.session["nonEditorMs"] = std::max(0.0, perf.session["totalMs"].get<double>() - perf.editorMs);
        perf.session["toolCalls"] = perf.calls;
        perf.session["cacheHits"] = perf.cacheHits;
        perf.session["localPhases"] = perf.localPhases;
        perf.session["workspaceLoads"] = ordered_json::array();
        std::set<uint64_t> ownedWorkspaces;
        for (const auto& view : app.session.workspaces)
            if (view->aiTurnId == app.ai.turnId) ownedWorkspaces.insert(view->workspaceId);
        for (const auto& phase : app.workspaceLoadTimings)
            if (ownedWorkspaces.count(phase.value("workspace", uint64_t(0)))) perf.session["workspaceLoads"].push_back(phase);
        if (auto* target = aiTargetView(app)) {
            logLine(*target, "[AI耗时] " + ordered_json{{"turnId", app.ai.turnId}, {"summary", perf.session}, {"tools", perf.rows}}.dump());
        }
        perf.visuals.clear(); perf.cacheBytes = 0; perf.colorSource.reset(); perf.sourceColors = ordered_json();
        perf.deliveries.clear();
        if (!success && !app.ai.cancelling) {
            auto& conversation = *app.ai.active;
            const bool emptyDraft = conversation.input.empty() && conversation.draftAttachments.empty();
            aiMessage(app, conversation, "状态", emptyDraft
                ? "本轮未完成，已恢复发送内容；可修改后重新发送。已完成的修改仍保留。"
                : "本轮未完成，已保留新草稿和附件。清空草稿后可恢复上次需求；已完成的修改仍保留。");
            auto& message = conversation.messages.back();
            message.canRestore = true; message.restoreText = conversation.submitted;
            message.restoreAttachments = conversation.submittedAttachments;
            if (emptyDraft) aiRestoreFailedDraft(app, conversation, message);
        }
        if (!app.ai.completionAnnounced && !aiReadOnlyTurn(app)) aiCompletionMessage(app, success ? "本轮已结束：" : "本轮已停止：");
        const auto elapsedText = "总耗时 " + prefab_ai::progressDuration(app.ai.progress.elapsed(progressEnd));
        bool appendedTime = false;
        for (auto it = app.ai.active->messages.rbegin(); it != app.ai.active->messages.rend(); ++it)
            if (it->turnId == app.ai.turnId && it->role == "完成") { it->text += "\n" + elapsedText; appendedTime = true; break; }
        if (!appendedTime) aiMessage(app, *app.ai.active, "状态", elapsedText);
        aiReply(app.ai.waiting, aiFailure("任务已结束")); aiReply(app.ai.approvalRequest, aiFailure("任务已结束")); aiReply(app.ai.questionRequest, aiFailure("任务已结束"));
        app.ai.waiting.reset(); app.ai.approvalRequest.reset(); app.ai.questionRequest.reset();
        app.ai.approval = {}; app.ai.question = {}; app.ai.answers.clear(); app.ai.nativeQuestionId.clear();
        if (external && app.ai.cancelling) {
            auto& queued = app.session.requests;
            queued.erase(std::remove_if(queued.begin(), queued.end(), [&](const auto& request) {
                return !request.aiOwned && request.aiTurnId == app.ai.turnId;
            }), queued.end());
        }
        cleanupAiWorkspaces(app, app.ai.turnId);
        app.ai.commands.clear(); app.ai.target.reset(); app.ai.active = nullptr; app.ai.cancelling = false; app.ai.simulatedDone = false; app.ai.status.clear();
        if (external) { app.ai.external.conversation.reset(); app.ai.external.client.reset(); }
        if (app.sessionReady && !app.session.workspaces.empty()) saveGuiState(app, *app.session.workspaces.front());
    }
}

bool startAi(Application& app, WorkspaceState& st, bool discover, bool simulate ) {
    if (workspaceLoading(st)) return false;
    if (discover) { aiDiscover(app, st, true); return true; }
    auto& conversation = aiConversation(app, st);
    const auto commandStart=conversation.input.find_first_not_of(" \t\r\n");
    if(commandStart!=std::string::npos && conversation.input[commandStart]=='/') {
        const auto end=conversation.input.find_first_of(" \t\r\n",commandStart);
        const auto command=conversation.input.substr(commandStart+1,end==std::string::npos?end:end-commandStart-1);
        if(prefab_ai::localCommand(command)) {
            const auto remainder=end==std::string::npos?std::string():conversation.input.substr(end+1);
            if(app.ai.active && remainder.find_first_not_of(" \t\r\n")!=std::string::npos) return false;
            if((command=="new" || command=="model") && remainder.find_first_not_of(" \t\r\n")!=std::string::npos) {
                aiMessage(app,conversation,"错误","该命令不接受参数，请单独使用 /"+command);return false;
            }
            aiSetDraft(conversation,remainder); aiRunLocalCommand(app,st,conversation,command);
            if(command=="new" || command=="model" || remainder.find_first_not_of(" \t\r\n")==std::string::npos) return true;
        }
    }
    if (app.ai.active) return false;
    if (conversation.input.find_first_not_of(" \t\r\n") == std::string::npos && conversation.draftAttachments.empty()) return false;
    std::error_code ec; const auto cwd = fs::absolute(u8path(st.prefabRoot), ec);
    if (ec || !fs::is_directory(cwd, ec)) { aiMessage(app, conversation, "错误", "预制列表根目录不存在"); return false; }
    std::string error;
    prefab_ai::PromptContent content;
    if(!prefab_ai::resolveSkills(conversation.input,app.ai.preferences[app.ai.provider].completions,conversation.selectedSkillReferences,
        app.ai.provider==int(prefab_ai::Provider::Codex),content.text,content.skills,error)) {
        aiMessage(app,conversation,"错误",error);return false;
    }
    if (!prepareAiDocument(app, st, error)) { aiMessage(app, conversation, "错误", error); return false; }
    if (!conversation.bridge) {
        auto bridge = std::make_unique<prefab_ai::EditorBridge>();
        if (!bridge->start(error)) { aiMessage(app, conversation, "错误", error); return false; }
        conversation.bridge = std::move(bridge);
    }
    // Drain old queued requests before issuing the next lease.
    for (int n = 0; n < 64; ++n) {
        auto old = conversation.bridge->takeRequest(); if (!old) break;
        aiReply(old, old->request.value("method", "") == "tools/list" ? ordered_json{{"tools", prefab_ai::editorToolSchemas()}} : aiFailure("旧轮次已结束，请读取新上下文"));
    }
    configureAiTurn(app, st, cwd.u8string(), conversation.key, conversation.input,
                    conversation.mode == prefab_ai::InteractionMode::Plan ? prefab_ai::Permission::ReadOnly : app.ai.permission,
                    conversation.session.connected(), simulate, false);
    const auto selected = aiSelectedNodes(st);
    auto& pref = app.ai.preferences[app.ai.provider]; prefab_ai::SessionConfig config;
    config.provider = static_cast<prefab_ai::Provider>(app.ai.provider); config.exe = pref.executable.empty() ? prefab_ai::findProviderExecutable(config.provider) : pref.executable;
    config.cwd = app.ai.cwd; config.documentId = st.editDocument->identity(); config.model = pref.model; config.effort = pref.effort; config.turnId = app.ai.turnId;
    // Freeze only the user's enabled automatic context for this turn. Tool
    // bindings retain the full selection so explicit reads remain available.
    ordered_json initialContext;
    if (st.editDocument->hasDocument() && (conversation.includePrefabContext ||
        (conversation.includeSelectionContext && !selected.empty()))) {
        initialContext = app.ai.commands.call("prefab_get_context", ordered_json::object());
        if (!conversation.includePrefabContext) {
            ordered_json nodesOnly = ordered_json::object();
            for (const char* key : {"ok", "documentId", "revision", "turnId", "selectedNodes"})
                if (initialContext.contains(key)) nodesOnly[key] = initialContext[key];
            initialContext = std::move(nodesOnly);
        } else if (!conversation.includeSelectionContext) initialContext.erase("selectedNodes");
    }
    config.initialContextProvided = !initialContext.is_null();
    config.mode = conversation.mode;
    wchar_t module[32768]{}; const auto length = GetModuleFileNameW(nullptr, module, 32768); config.bridgeExe = fs::path(std::wstring(module, length)).u8string();
    config.pipeName = conversation.bridge->pipeName(); config.token = conversation.bridge->token();
    config.instructions = "本轮 turnId=" + app.ai.turnId + "。每次工具请求携带该 turnId，不能沿用旧轮次。模式="+std::string(prefab_ai::modeName(config.mode))+"，权限=" + std::string(prefab_ai::permissionName(app.ai.activePermission)) + "。每次修改读取最新 revision 和对象 token；用唯一 requestId。";
    if(config.mode==prefab_ai::InteractionMode::Plan) config.instructions += "计划模式只允许查询、分析、澄清和输出计划，禁止修改预制、保存、导出或执行实现步骤。保持计划模式，只有用户显式切回执行后才能实施。";
    else config.instructions += "执行模式允许操作工具制作功能和界面；先按用户意图处理。使用 prefab_get_capabilities 查询完整命令参数，通过 prefab_execute_command 调用。跨预制复制必须使用 node.copy_to，禁止逐个重建节点、组件和属性。普通编辑只改内存；用户要求保存、生成或需要落盘的任务才调用保存/导出命令。依次完成编辑、验收、保存、导出；每次修改后按 verification.pending 读回相关属性/结构，并检查最新实际布局或外观截图，对照用户需求修正，不能以写入成功代替验收。后台任务用 prefab_wait_job 等待；全部步骤成功且验收依据齐全后调用 prefab_finish_task，不要提前设置 finishEditing=true 或封口。仅问答时直接完整回答。没有预制文档也可查询、处理图集、搜索或新建。AI模型、连接、技能和会话设置仍由用户控制。编辑本工具管理的预制时使用预制MCP，不直接写预制文件。其他任务可以使用原生工具、外部MCP、脚本和技能。";
    config.instructions += "本轮仅自动附加用户启用的上下文，直接使用已提供的信息，其他信息仅按任务需要读取；修改工具结果自带最新 revision。单纯大小、坐标和属性问题读取节点树/属性，不请求图片；只问色值时使用 prefab_inspect_node_visual(includeImage=false)。打开未分页预制必须先调用 prefab_search_resources，type=cc.Prefab；若 loading=true 就等待后重试；只可把返回 items[].path 原样传给 prefab_open_document，禁止根据文件名猜测或拼接目录。视觉对照问题调用 prefab_capture_node_screenshot；参考图节点先调用 prefab_inspect_node_visual 获取总览，若返回 mode=overview 或需要确认小控件、文字和间距，则用原图像素坐标 region={x,y,width,height} 再调用该工具读取原尺寸局部图。位置和大小必须依据 node 的 x/y/width/height、原图尺寸和 bounds 等结构化字段判断，不能从缩小总览图估算；局部区域单边最多 2048 像素，过大时拆成多个区域。精确 RGB/HEX 或贴图颜色调用 prefab_inspect_node_visual，不要凭截图目测色值。Toggle 等运行时行为检查先读取 context.boundScripts，再用 prefab_search_bound_script 查询绑定脚本；没有脚本证据时只能标为待代码确认，不要把静态字段直接判错。需要用户补充时调用 prefab_ask_user。技能由当前CLI原生加载。外部文件更新会使旧revision和对象token失效，此时重新读取上下文。\n";
    config.instructions += "定位节点和批量读取常用事实优先查询 node.query 能力：组合 select.all/any、root 子树范围，include 只选择所需的 layout/components/text/resource/positionControl；指定属性用 properties=[{component?:组件类型,keys:[属性键或别名]}]，返回对象 id/token、真实编辑路径和值。身份/声明查询不刷新预览，位置尺寸问题选择 layout，修改位置前选择 positionControl。按 total/hasMore/nextOffset 翻页并核对 revision/frameSerial；修改后读取必须换 requestId。activeInHierarchy 只表示静态层级激活，不等于运行时可见。";
    config.instructions += "位置和尺寸控制摘要 positionControl 已含 x/y/width/height，尺寸项只解释配置控制，不增加修改拦截。需要解释尺寸或坐标为何被覆盖时，通过 node.query 的 include=[layoutSources] 按需读取当前帧静态计算链；正常属性定位不请求轨迹。declared 为声明/默认值，effective 为动画前静态结果，writes/finalSource 显示实际写入，changed=false 的最后写入也可拥有最终来源。对照 previewEffective 和 postLayoutInfluences，不把未追踪的动画、Lua 或未建模组件影响当成静态布局。世界包围盒不同于局部尺寸。来源报告不替代属性或截图验收，需要最新几何证据时同时 include layout。";
    config.instructions += "边界与文字排版问题优先 node.query include=[bounds,textMetrics]，bounds.kinds 按需选择 control/image/textInk/textVisual/visual，bounds.clips 选择 unclipped/clipped。textInk 是保留原笔位的纯字形，textVisual 包含描边阴影下划线及富文本图片；clipped 应用文字自身裁剪、祖先与自身 Mask、文档画布，不含其他节点遮挡。测距用 measure.get 的 aBounds/bBounds 分别指定 kind/clip/fallback，或 pairs 批量最多100组；读取 semantic.available 再用 metrics 的具名间距、重叠、中心边缘偏差和内边距。默认指定口径不回退，未知不可解释为0；实际回退读取 fallbackUsed/fallbackReason。文字字号为局部排版单位，富文本可返回多个实际字号。比较 revision/frameSerial，修改后换 requestId；这些事实不替代属性或截图验收。";
    config.instructions += "区域定位用 node.query.spatial：reference 指定 rect={left,top,width,height} 或 node={id,token} 及独立 bounds；candidateBounds 指定候选 kind/clip，默认 control/unclipped。至少提供 relations=[inside/contains/intersects/outside] 或 metrics=[{field,min?,max?,absolute?}]；关系 OR、指标 AND，并与 root/select 合并筛选。mode=pixels 需显式选择候选像素 kind，可识别透明空洞；距离、对齐仍为 AABB，direction 为候选减参照。邻近用 distance 阈值，orderBy=distance 可按距离分页，参照默认排除。检查 complete、unavailableCount/reasons，不能把未知当作通过。像素候选默认预算200、最多1000，超限缩小 root/select，不要用调小 limit 代替缩小扫描范围。空间事实不替代属性/截图验收。";
    config.instructions += "\n自动附加设置：当前预制=" + std::string(conversation.includePrefabContext ? "开启" : "关闭") +
        "，选中节点=" + (conversation.includeSelectionContext ? "开启" : "关闭") +
        "。仅附加用户启用的上下文，未附加不代表没有预制或没有选择；仅在用户任务需要时主动调用工具获取，勿为补齐自动附件而无条件读取。\n";
    if (!initialContext.is_null()) config.instructions += "\n当前自动附加上下文：\n" + initialContext.dump();
    conversation.submittedAttachments = conversation.draftAttachments;
    for (auto& attachment : conversation.submittedAttachments) {
        std::string attachmentError;
        if (!freezeAiAttachment(attachment, attachmentError)) {
            aiMessage(app, conversation, "错误", attachmentError); conversation.submittedAttachments.clear(); return false;
        }
        if (attachment.text) {
            content.textFiles.push_back({attachment.name, *attachment.text}); continue;
        }
        const auto& bytes = attachment.image->data;
        prefab_ai::AiAttachment image;
        image.mimeType = attachment.image->mime;
        image.data = aiBase64Bytes(std::string(bytes.begin(), bytes.end()));
        content.attachments.push_back(std::move(image));
    }
    if (!validateAiAttachments(conversation.submittedAttachments, error)) {
        aiMessage(app, conversation, "错误", error); conversation.submittedAttachments.clear(); return false;
    }
#ifdef EDITOR_ENABLE_GUI_TESTS
    app.ai.lastTestPrompt = prefab_ai::promptWithTextFiles(content);
    app.ai.lastTestInstructions = config.instructions;
    app.ai.lastTestInitialContext = initialContext;
    app.ai.lastTestImageCount = content.attachments.size();
#endif
    app.ai.active = &conversation;
    if (!simulate && !conversation.session.start(config, content, error)) { aiMessage(app, conversation, "错误", error); app.ai.active = nullptr; app.ai.target.reset(); app.ai.commands.clear(); return false; }
    app.ai.latestConnection[app.ai.provider] = conversation.key;
    if (conversation.messages.empty()) conversation.title = conversation.input.empty() && !conversation.submittedAttachments.empty()
        ? conversation.submittedAttachments.front().name : conversation.input.substr(0, conversation.input.find('\n'));
    conversation.submitted = conversation.input;
    aiRememberInput(app.ai, conversation.submitted);
    aiMessage(app, conversation, "你", conversation.input);
    conversation.messages.back().attachments = conversation.submittedAttachments;
    aiSetDraft(conversation, ""); conversation.draftAttachments.clear(); conversation.attachmentNotice.clear(); conversation.focusInput = true;
    conversation.follow = true; conversation.scroll = true; app.ai.status = "正在处理…"; saveGuiState(app, st); return true;
}

ordered_json aiCommandImage(Application& app, const pr::Image& image) {
    const auto payload=aiPrepareOverview(app,image);
    return {{"width",image.width},{"height",image.height},{"sentWidth",payload.image.width},{"sentHeight",payload.image.height},{"resized",payload.resized},{"content",ordered_json::array({aiImageBlock(payload.png)})}};
}
void shutdownAi(Application& app) {
    cancelAiTask(app); aiReply(app.ai.waiting, aiFailure("工具已关闭")); app.ai.waiting.reset();
    for (auto& pref : app.ai.preferences) { if (pref.discovery) pref.discovery->cancel(); pref.discovery.reset(); }
    for (auto& entry : app.ai.conversations) if (entry.second->bridge) entry.second->bridge->stop();
    releaseAiAttachmentTextures(app);
    app.ai.conversations.clear(); app.ai.active = nullptr; app.ai.target.reset(); app.ai.commands.clear();
    app.ai.external.bridge.reset(); app.ai.external.conversation.reset();
}
}
