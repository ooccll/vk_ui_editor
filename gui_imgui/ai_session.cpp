#include "ai_session.h"
#include "ai_transport.h"
#include "prefab_ai_rules_data.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace prefab_ai {
namespace {
using Clock = std::chrono::steady_clock;
struct PhaseTimer {
    Json& phases;
    std::string name;
    Clock::time_point start = Clock::now();
    ~PhaseTimer() {
        if (phases.size() < 128) phases.push_back({{"phase", name},
            {"ms", std::chrono::duration<double, std::milli>(Clock::now() - start).count()}});
    }
};
std::string str(const Json& j, const char* key, const std::string& fallback = {}) {
    auto i = j.is_object() ? j.find(key) : j.end();
    return i != j.end() && i->is_string() ? i->get<std::string>() : fallback;
}
const Json& member(const Json& j, const char* key) {
    static const Json empty;
    auto i = j.is_object() ? j.find(key) : j.end();
    return i == j.end() ? empty : *i;
}
bool flag(const Json& j, const char* key) { const auto& v = member(j,key); return v.is_boolean() && v.get<bool>(); }
std::string env(const wchar_t* key) {
#ifdef _WIN32
    DWORD n = GetEnvironmentVariableW(key, nullptr, 0);
    if (!n) return {};
    std::wstring s(n, 0); GetEnvironmentVariableW(key, s.data(), n); s.resize(n-1);
    return std::filesystem::path(s).u8string();
#else
    (void)key; return {};
#endif
}
bool exists(const std::string& p) { std::error_code e; return !p.empty() && std::filesystem::is_regular_file(std::filesystem::u8path(p), e); }
bool starts(const std::string& value, const std::string& prefix) { return value.compare(0,prefix.size(),prefix)==0; }
std::string attachmentDataUrl(const AiAttachment& attachment) {
    const std::string value = !attachment.dataUrl.empty() ? attachment.dataUrl : attachment.data;
    if (starts(value, "data:")) return value;
    if (value.empty()) throw std::runtime_error("图片附件缺少 base64 数据");
    const auto mime = attachment.mimeType.empty() ? std::string("application/octet-stream") : attachment.mimeType;
    return "data:" + mime + ";base64," + value;
}
void splitDataUrl(const std::string& value, std::string& mime, std::string& data) {
    if (!starts(value, "data:")) { mime.clear(); data = value; return; }
    const auto comma = value.find(',');
    if (comma == std::string::npos) throw std::runtime_error("图片附件 data URL 格式无效");
    const auto metadata = value.substr(5, comma - 5);
    const auto semicolon = metadata.find(';');
    mime = semicolon == std::string::npos ? metadata : metadata.substr(0, semicolon);
    data = value.substr(comma + 1);
    if (mime.empty()) mime = "application/octet-stream";
    if (data.empty()) throw std::runtime_error("图片附件 data URL 缺少数据");
}
std::string clean(std::string value, const std::string& token, bool truncate = true) {
    if (!token.empty()) { size_t n = 0; while ((n=value.find(token,n))!=std::string::npos) { value.replace(n,token.size(),"[session-token]"); n+=15; } }
    if(truncate && value.size()>12000) value.resize(12000);
    return value;
}
const char* baseInstructions =
    "For reference-image alignment tasks, BEFORE the first edit discover reference.review.register/capture/submit with prefab_get_capabilities(category=reference). Registration attempts, including errors, put the document into pendingRegistration and BLOCK edits until successful. Parse ok=true AND reviewId before editing; never blindly chain registration and mutations. On error use error.details.groups (group key, nodes, reasons) to fix and retry; an empty nonvisual group may be removed but visible targets cannot be dropped. Each successful group returns layoutNodes: before moving/scaling/resizing its nodes or changing Layout/Widget/text, read the current effective layout of ALL listed nodes, including intermediate parents and visible children. Only actually delivered fresh layout facts count: continue hasMore/nextOffset or query missing IDs separately. reference_layout_required returns missing nodes and means NO edit was committed. After edits/ref/frame/resource changes reread current layouts before another adjustment. Ordinary tasks without reference registration are unaffected. Register the exact reference, full requested scope and separate visual groups (title, body, buttons, frame; including already-aligned content); avoid a single all-screen group; container targets expand to visible descendants. Ordinary coordinate edits do not require registration. After the LAST edit capture every group as a SAME-COORDINATE pair, inspect the actual UI and reference local images and submit every registered check with evidenceIds. Never treat evidenceCollected, a full screenshot, or merely reading geometry as proof of alignment. Target ZERO positional deviation: correct known offsets and recapture all groups after edits. Text MUST have compact zoom=4 captures after the last edit: use targets=[{id,token}] for each visible Label/RichText in the group (or small rect tiles), and include all resulting evidenceIds in submit. Large group pictures alone do not satisfy text-detail review. Inspect glyph top/bottom placement carefully: even a 1px vertical shift must be corrected, not dismissed as antialiasing. Use zoom=2 or 4 to inspect other edges precisely; images are integer nearest-neighbour enlarged, not layout-scaled. Use null for unknown numeric deviations; explain visual basis and antialiasing differences separately. If three consecutive reviews make no progress, or visuals are unavailable/uncertain, ask the user about the concrete obstacle and keep review incomplete. Do not claim automated pixel equality. "
    "For every document-scoped command, including reads and views, put documentId at the top level beside command/parameters, never inside parameters. Copy it from current context or the document list; omission only works with a single valid bound document. Send the observed expectedRevision for mutations; the host never fills revisions. For documentId errors, use error.details.documents to correct the target. "
    "For editor features discover prefab_get_capabilities and call prefab_execute_command with the exact schema. Use node.copy_to for cross-Prefab subtree copies instead of recreating nodes and components. Ordinary edits stay unsaved unless saving is requested. Wait for all requested save/export/background steps before prefab_finish_task; do not finish editing early. "
    "Use node.query in two stages: locate identity first (include omitted, or text/components only when needed); then restrict root or select.id to relevant targets and explicitly set detail=compact with only needed includes/properties. Never start by requesting layout and positionControl for the entire tree. After edits read only affected properties and effective layout, including affected children. Use full only for world matrices, detailed constraints or troubleshooting; compact preserves precision, units and editing constraints. Do not retrieve a huge full result just to trim it in JavaScript. For ordinary batch queries OMIT maxResponseBytes and use the default budget. NEVER raise it just to fit more nodes or avoid pagination. Raise it only after query_response_too_large reports single_node, after narrowing that one node and its fields. Print/inspect one query page at a time; do not concatenate multiple large query responses into one exec output. Responses default to a 16384-byte MCP text budget (maxResponseBytes 4096..65536) and may contain fewer nodes than limit. Follow total/hasMore/nextOffset; compare revision/frameSerial on every page, restart at offset=0 after changes, use new request IDs. A single oversized node or metadata produces query_response_too_large: narrow includes/properties, choose compact or explicitly raise the budget. Query compact verification is counts only; prefab_get_context provides full pending details. Neither compact nor paging bypasses reference review; whole-interface tasks must still cover the full requested scope. "
    "Prefer node.query to locate nodes with combined conditions and read only requested facts/properties in batches. Identity reads do not render; include layout for current geometry and positionControl before position edits. Query properties returns editable id/token, paths and constraints. Page results using total/hasMore/nextOffset, compare revision/frameSerial across pages and use new request IDs for fresh facts. activeInHierarchy is static activation, not runtime visibility. "
    "positionControl includes width/height configuration controllers as advisory information. Request layoutSources only to explain static-layout overrides: declared/effective/writes/finalSource are from the same captured frame, before animation. Compare previewEffective and untracked postLayoutInfluences; local size differs from world bounds. Sources alone do not satisfy property/image verification; include layout separately for geometry evidence. "
    "You are editing Prefab documents in the host editor. For changes to Prefab documents managed by this editor, use prefab_editor MCP rather than writing their files directly. Native tools, skills, plugins and external MCP servers remain available for other work. "
    "Use the enabled automatic context supplied in the current user turn. Only fetch missing context when needed for the requested task; do not automatically restore context the user chose not to attach. Inspect relevant nodes and properties without repeating unrelated reads. "
    "For exact position, size or property questions, read the tree/properties without images. For appearance or visual layout comparisons, call prefab_capture_screenshot early using the supplied context, "
    "use the returned image to identify the visible target, and only inspect related nodes or properties as needed. "
    "For reference-image nodes, call prefab_inspect_node_visual for a source-image overview; if the overview is resized or a small control/detail needs confirmation, call it again with region={x,y,width,height} in the original image pixels. "
    "Native reference regions are not resized and are limited to 2048 pixels per side; use several smaller regions when needed. "
    "Use the returned node geometry and original image dimensions for all position/size judgments; never estimate layout sizes from a resized overview. "
    "For exact RGB/HEX or a node's texture color, call prefab_inspect_node_visual with the node reference; for a focused rendered crop, call prefab_capture_node_screenshot. "
    "Do not repeatedly query unrelated nodes when the screenshot already provides the answer. "
    "The user's selected nodes and current document are the default target. To inspect another unopened Prefab, first call prefab_search_resources with type=cc.Prefab, wait and retry while loading=true, choose the exact returned items[].path, then pass that path unchanged to prefab_open_document; never guess or concatenate directories. Use prefab_list_documents for already known pages. Opened pages stay in the background without changing the user's active tab. Pass the returned documentId on every cross-document tool call. "
    "Use prefab_apply_operations for small meaningful batches so the user sees progress live. "
    "When judging runtime behavior such as Toggle grouping, inspect bound Lua scripts with prefab_search_bound_script before calling a static field invalid. "
    "A tool error means no success: inspect the current context and correct the operation. "
    "Automatic context is optional for ordinary turns. After a native slash command or skill invocation, fetch fresh context if needed for the requested editor work; never reuse a previous turn identity or revision for edits. "
    "Follow the current turn's instructions instead of modes or skills from previous turns. ";
Json modelJson(const std::string& id,const std::string& label,Json efforts=Json::array(),const std::string& effort={},bool isDefault=false) {
    return Json{{"id",id},{"label",label},{"efforts",efforts},{"defaultEffort",effort},{"isDefault",isDefault}};
}
void defaultsFirst(Json& models) {
    std::stable_sort(models.begin(),models.end(),[](const Json& a,const Json& b){return flag(a,"isDefault") && !flag(b,"isDefault");});
}
std::vector<std::string> bridgeArgs(const SessionConfig& c) { return {"--ai-mcp-stdio","--ai-pipe",c.pipeName,"--ai-token",c.token}; }
bool grokToolsReady(const Json& inventory, const SessionConfig& config) {
    const auto incompatible=[] { throw std::runtime_error("Grok 工具清单协议不兼容，无法核验预制工具连接；本次未发送 AI 请求。"); };
    if(!member(inventory,"servers").is_array() || !member(inventory,"sessionMcpResolved").is_boolean()) incompatible();
    const bool resolved=flag(inventory,"sessionMcpResolved");
    bool own=false, ready=false;
    for(const auto& server:inventory["servers"]) {
        if(!member(server,"name").is_string()) incompatible();
        const auto name=str(server,"name");
        if(name!="prefab_editor") continue;
        if(own) incompatible();
        own=true;
        // Grok 1.0.46 omits args and reports command="" for client-injected
        // MCPs, even when ready. Only compare metadata actually disclosed.
        if(server.contains("command") && !member(server,"command").is_string()) incompatible();
        if(server.contains("args")) {
            if(!member(server,"args").is_array()) incompatible();
            for(const auto& arg:server["args"]) if(!arg.is_string()) incompatible();
        }
        if((!str(server,"command").empty() && str(server,"command")!=config.bridgeExe) ||
           (server.contains("args") && server["args"]!=Json(bridgeArgs(config))))
            throw std::runtime_error("Grok 预制工具连接与当前编辑任务不匹配，本次未启动编辑。");
        if(str(server,"type")!="stdio") incompatible();
        const auto& session=member(server,"session");
        if(!member(session,"enabled").is_boolean() || !member(session,"status").is_string()) incompatible();
        const auto status=str(session,"status");
        if(status=="unavailable" || status=="failed" || status=="needs-auth" || status=="blocked")
            throw std::runtime_error("Grok 预制工具连接不可用（"+status+"）；请检查 CLI 和编辑器连接，本次未发送 AI 请求。");
        if(resolved && (!flag(session,"enabled") || status=="disabled"))
            throw std::runtime_error("Grok 预制工具已禁用；本次未发送 AI 请求。");
        if(status!="ready" && status!="initializing" && status!="pending" && status!="disabled") incompatible();
        // Unresolved rows can still report enabled=false during startup.
        if(!resolved || status!="ready") continue;
        if(!member(session,"tools").is_array()) incompatible();
        for(const auto& tool:session["tools"]) {
            if(!member(tool,"name").is_string() || !member(tool,"enabled").is_boolean()) incompatible();
            if(str(tool,"name")=="prefab_get_context" && flag(tool,"enabled")) ready=true;
        }
        if(!ready) throw std::runtime_error("Grok 未提供已启用的 prefab_get_context 预制工具；本次未发送 AI 请求。");
    }
    if(resolved && !own) throw std::runtime_error("Grok 没有连接预制编辑工具，请检查 CLI 版本或组织策略。");
    return resolved && ready;
}
std::string sessionKey(const SessionConfig& c) {
    return Json::array({int(c.provider), c.exe, c.cwd, c.conversationId.empty() ? c.documentId : c.conversationId}).dump();
}
std::string connectionKey(const SessionConfig& c) {
    return Json::array({sessionKey(c),c.bridgeExe,c.pipeName,c.token}).dump();
}
}

const char* providerName(Provider p) { switch(p) {case Provider::Kscc:return "kscc";case Provider::Codex:return "Codex";case Provider::Grok:return "Grok";} return "AI"; }
std::string findProviderExecutable(Provider p) {
    std::vector<std::string> candidates;
    const auto home=env(L"USERPROFILE"), app=env(L"APPDATA"), local=env(L"LOCALAPPDATA");
    if(p==Provider::Kscc) candidates={app+"/npm/node_modules/@seasun/kscc/kscc.exe",home+"/.local/bin/kscc.exe",app+"/npm/kscc.cmd"};
    if(p==Provider::Codex) candidates={local+"/Programs/OpenAI/Codex/bin/codex.exe",app+"/npm/node_modules/@openai/codex/vendor/x86_64-pc-windows-msvc/codex/codex.exe"};
    if(p==Provider::Grok) candidates={home+"/.grok/bin/grok.exe"};
    // A candidate that exists but is not a loadable Windows image (wrong platform,
    // blocked or truncated download) must not shadow the next candidate. Keep the
    // first such path so the caller can explain what is actually wrong with it.
    std::string invalid;
    for(auto& c:candidates) if(exists(c)) {
        if(executableProblem(c).empty()) return std::filesystem::u8path(c).lexically_normal().u8string();
        if(invalid.empty()) invalid=std::filesystem::u8path(c).lexically_normal().u8string();
    }
    if(!invalid.empty()) return invalid;
#ifdef _WIN32
    std::wstring name=p==Provider::Kscc?L"kscc.exe":p==Provider::Codex?L"codex.exe":L"grok.exe";
    std::wstring path(32768,0); DWORD n=SearchPathW(nullptr,name.c_str(),nullptr,DWORD(path.size()),path.data(),nullptr);
    if(n && n<path.size()) {
        path.resize(n);
        // Return even an invalid image; begin() reports the specific reason.
        return std::filesystem::path(path).u8string();
    }
#endif
    return {};
}

struct AiSession::Impl {
    std::atomic<bool> active{false}, cancelled{false}, editorFinished{false};
    std::thread worker;
    std::mutex mutex;
    std::condition_variable questionReady;
    std::string pendingQuestion;
    Json questionAnswer;
    bool questionAnswered = false;
    std::shared_ptr<HiddenProcess> process;
    std::mutex connectionMutex;
    std::mutex timerMutex;
    unsigned pauseSources=0;
    Clock::duration pausedTime{};
    Clock::time_point pauseStarted{};
    std::atomic<bool> connectionAlive{false};
    bool ready = false, turnStarted = false;
    SessionConfig connectedConfig;
    Json cachedModels = Json::array(), promptRpcId;
    std::vector<SessionEvent> events;
    std::map<std::string,std::string> sessions;
    std::map<std::string,std::string> versions;
    SessionConfig config;
    std::string currentSession, currentTurn;
    std::string usageModel;
    ContextUsageTracker contextUsage;
    int serial=0;
    uint64_t turnSerial=0, questionSerial=0;
    Clock::time_point lastActivity=Clock::now();
    std::set<std::string> streamedItems;
    std::set<std::string> retiredTurns;
    bool ksccPartial=false;
    Json performance = Json::object(), phases = Json::array();
    Clock::time_point workerAt{}, promptAt{};
    bool promptMeasured = false;
    void measurePrompt() {
        if (promptMeasured) return;
        promptMeasured = true; promptAt = Clock::now();
        performance["setupMs"] = std::chrono::duration<double, std::milli>(promptAt - workerAt).count();
    }
    Clock::time_point protocolNow() {
        std::lock_guard<std::mutex> lock(timerMutex);
        return (pauseSources?pauseStarted:Clock::now())-pausedTime;
    }
    void pauseTimer(unsigned source,bool waiting) {
        std::lock_guard<std::mutex> lock(timerMutex);
        const auto before=pauseSources;
        if(waiting) pauseSources|=source;else pauseSources&=~source;
        if(!before && pauseSources) pauseStarted=Clock::now();
        else if(before && !pauseSources) pausedTime+=Clock::now()-pauseStarted;
    }
    void emit(EventKind kind,const std::string& text={},Json data={}) {
        if (promptMeasured && !performance.contains("firstSignalMs") &&
            (kind == EventKind::Text || (kind == EventKind::Status && data.is_object() && data.contains("tool"))))
            performance["firstSignalMs"] = std::chrono::duration<double, std::milli>(Clock::now() - promptAt).count();
        std::lock_guard<std::mutex> lock(mutex);
        if (editorFinished && kind == EventKind::Text) return;
        if(kind==EventKind::Completions) data["catalogKey"]=config.exe+"|"+config.cwd;
        events.push_back({kind,clean(text,config.token,kind!=EventKind::Text),std::move(data),config.turnId});
    }
    void disconnect() {
        connectionAlive=false; ready=false; turnStarted=false;
        if(process) process->terminate();
        {std::lock_guard<std::mutex> lock(connectionMutex);process.reset();}
        currentSession.clear(); currentTurn.clear(); retiredTurns.clear(); commandListReceived=false;
        usageModel.clear();
    }
    HiddenProcess& connection(bool discovery) {
        bool changed = connectionKey(config)!=connectionKey(connectedConfig);
        // kscc's model/effort controls vary by version. Resume on configuration
        // changes rather than silently leaving the old model active.
        if(config.provider==Provider::Kscc && (config.model!=connectedConfig.model || config.effort!=connectedConfig.effort)) changed=true;
        // Removing an explicit override needs the CLI's real default again.
        if((config.model.empty() && !connectedConfig.model.empty()) || (config.effort.empty() && !connectedConfig.effort.empty())) changed=true;
        if(discovery || changed || !process || !process->running() || !ready) {
            const auto previousSession = sessions.find(sessionKey(config));
            const bool reconnect=bool(process) || (!discovery && previousSession!=sessions.end() && !previousSession->second.empty());
            disconnect();
            {std::lock_guard<std::mutex> lock(connectionMutex);process=std::make_shared<HiddenProcess>();}
            connectedConfig=config;
            emit(EventKind::Connection,reconnect?"正在重新连接…":"正在连接…",Json{{"state","connecting"},{"phase",reconnect?"reconnecting":"connecting"}});
        }
        return *process;
    }
    void markReady() {
        ready=true; connectionAlive=true; connectedConfig=config;
        emit(EventKind::Connection,"已连接",Json{{"state","connected"}});
    }
    std::string turnPrompt(const std::string& prompt) const {
        const auto first=prompt.find_first_not_of(" \t\r\n");
        // Slash commands parse their entire remainder as arguments. Keep them
        // untouched; static rules are attached to the session, fresh context is MCP.
        if(config.provider!=Provider::Codex && first!=std::string::npos && prompt[first]=='/') return prompt;
        std::string mode = config.mode==InteractionMode::Plan ?
            "Plan mode: inspect, ask clarifying questions and propose a plan. Do not implement, edit project files or Prefabs, save, export, or leave plan mode. Only an explicit host mode change permits implementation.\n" :
            "Editing is allowed this turn, but follow the user's intent. For questions, explanations or inspections, use information relevant to the requested task and answer fully. For requested editor work discover prefab_get_capabilities and prefer complete prefab_execute_command operations, including node.copy_to for copying subtrees. Keep the task open through checks, requested saving and exports. Every actual edit requires checking verification.pending: read the affected properties/tree and latest rendered geometry or screenshots, compare them with the user request and fix discrepancies. Neither finishEditing=true nor a finish tool bypasses pending verification. Wait for background results, then call prefab_finish_task after ALL requested steps. Do not end early with finishEditing=true or prefab_finish_editing when further steps remain. Ordinary edits stay in memory unless saving is requested. After editor edits the host shows a local summary; continue any remaining external work and give the user a final response. If no edits were made, answer fully or explain why no changes were needed and finish your response normally.\n";
        mode += "Property edits must use op=set_property with object, path and value as defined by prefab_apply_operations. Do not generate setProperty; it is a compatibility alias only. Do not invent operation names or parameter fields.\n";
        if(!config.turnId.empty()) mode+="Current turnId: "+config.turnId+"\n";
        mode += config.initialContextProvided
            ? "The current prompt includes the user's enabled automatic context for this turn; it may contain only the document or only selected nodes. Use the supplied fields directly. Fetch additional context only as needed for the requested task or stale state. For geometry/properties use the tree/properties tools, not screenshots. For exact colors only use prefab_inspect_node_visual with includeImage=false.\n"
            : "No automatic document or selection context was attached. Fetch context only when the user's task requires it; do not read the current prefab just to restore omitted automatic context.\n";
        return prompt + "\n\n[Editor context for this turn]\n" + mode + config.instructions;
    }
    void send(HiddenProcess& p,const Json& j) { std::string error; if(!p.writeLine(j.dump(),error)) throw std::runtime_error("CLI 输入失败："+error); }
    void trackUsage(const Json& j) {
        if (!turnStarted) return;
        bool updated = false;
        if (config.provider == Provider::Kscc) {
            const auto session = str(j, "session_id");
            if (!session.empty() && session != currentSession) return;
            updated = contextUsage.kscc(j, config.model);
        } else {
            const auto& data = member(j, "params");
            const auto method = str(j, "method");
            if (config.provider == Provider::Codex) {
                if (method != "thread/tokenUsage/updated" || str(data, "threadId") != currentSession ||
                    currentTurn.empty() || str(data, "turnId") != currentTurn || retiredTurns.count(str(data, "turnId"))) return;
                updated = contextUsage.codex(data, usageModel);
            } else {
                if ((method != "session/update" && method != "x.ai/session/update" && method != "_x.ai/session/update") ||
                    str(data, "sessionId") != currentSession || str(member(data, "update"), "sessionUpdate") != "usage_update") return;
                updated = contextUsage.grok(member(data, "update"), usageModel);
            }
        }
        if (updated) emit(EventKind::Usage, {}, contextUsage.snapshot.json());
    }
    [[noreturn]] void cancelTurn(HiddenProcess& p, bool completed = false) {
        bool terminal = !turnStarted;
        try {
            if(!turnStarted) throw std::runtime_error("No active turn");
            if(config.provider==Provider::Kscc) send(p,Json{{"type","control_request"},{"request_id","cancel"},{"request",{{"subtype","interrupt"}}}});
            else if(config.provider==Provider::Grok && !currentSession.empty()) send(p,Json{{"jsonrpc","2.0"},{"method","session/cancel"},{"params",{{"sessionId",currentSession}}}});
            else if(!currentTurn.empty()) send(p,Json{{"id",++serial},{"method","turn/interrupt"},{"params",{{"threadId",currentSession},{"turnId",currentTurn}}}});
        } catch(...) {}
        auto grace=Clock::now()+std::chrono::milliseconds(1800);
        while(!terminal && p.running() && Clock::now()<grace) {
            std::string line;auto state=p.readLine(line,50);
            if(state==ReadResult::Closed) break;
            if(state==ReadResult::Line) {
                auto reply=Json::parse(line,nullptr,false);
                if(!reply.is_object()) continue;
                trackUsage(reply);
                if(config.provider==Provider::Kscc) terminal=str(reply,"type")=="result";
                else if(config.provider==Provider::Codex) {
                    const auto& ended=member(member(reply,"params"),"turn");
                    terminal=str(reply,"method")=="turn/completed" && (currentTurn.empty() || str(ended,"id")==currentTurn);
                } else terminal=reply.contains("id") && reply["id"]==promptRpcId && member(reply,"result").contains("stopReason");
                if(!terminal && reply.contains("id") && !str(reply,"method").empty()) {
                    send(p,Json{{"jsonrpc","2.0"},{"id",reply["id"]},{"error",{{"code",-32800},{"message","Turn stopped"}}}});
                }
            }
        }
        if(!terminal || !ready || !p.running()) {p.terminate(); ready=false; connectionAlive=false;}
        turnStarted=false;
        throw std::runtime_error(completed ? "__editor_finished__" : "__cancelled__");
    }
    Json read(HiddenProcess& p,Clock::time_point deadline) {
        for(;;) {
            if(editorFinished) cancelTurn(p, true);
            if(cancelled) cancelTurn(p);
            if(protocolNow()>deadline) throw std::runtime_error("CLI 响应超时，请检查登录、网络或模型后重试。");
            if(protocolNow()-lastActivity>std::chrono::seconds(120)) throw std::runtime_error("CLI 已超过 120 秒没有返回进度，请检查登录、网络或模型后重试。");
            std::string line;
            auto r=p.readLine(line,100);
            if(r==ReadResult::Closed) {
                auto error=clean(p.takeStderr(),config.token);
                throw std::runtime_error("CLI 已退出（"+std::to_string(p.exitCode())+"）"+(error.empty()?"":": "+error));
            }
            if(r!=ReadResult::Line || line.empty()) continue;
            auto j=Json::parse(line,nullptr,false);
            if(j.is_discarded() || !j.is_object()) continue; // banners are not protocol
            lastActivity=protocolNow();
            trackUsage(j);
            return j;
        }
    }
    bool handleRequest(HiddenProcess& p,const Json& j) {
        const auto method=str(j,"method");
        if(!j.contains("id") || method.empty()) return false;
        auto id=j["id"]; const auto& params=member(j,"params");
        Json result;
        if(config.provider==Provider::Grok && method=="session/request_permission") {
            std::string option;
            const auto& options=member(params,"options");
            if(options.is_array()) for(const auto& o:options) if(str(o,"kind")=="allow_once") {option=str(o,"optionId");break;}
            if(option.empty() && options.is_array()) for(const auto& o:options) if(str(o,"kind")=="allow_always") {option=str(o,"optionId");break;}
            const auto kind=str(member(params,"toolCall"),"kind");
            if(config.mode==InteractionMode::Plan && kind!="read" && kind!="search" && kind!="fetch" && kind!="think") option.clear();
            result=option.empty()?Json{{"outcome",{{"outcome","cancelled"}}}}:Json{{"outcome",{{"outcome","selected"},{"optionId",option}}}};
        } else if(config.provider==Provider::Codex && (method=="item/commandExecution/requestApproval" || method=="item/fileChange/requestApproval")) {
            result=Json{{"decision",config.mode==InteractionMode::Plan?"decline":"accept"}};
        } else if(config.provider==Provider::Codex && method=="item/permissions/requestApproval") {
            result=Json{{"permissions",config.mode==InteractionMode::Plan?Json::object():member(params,"permissions")},{"scope","turn"}};
        } else if(config.provider==Provider::Codex && method=="item/tool/requestUserInput") {
            const std::string requestId=config.turnId+":"+std::to_string(++questionSerial)+":"+id.dump();
            {
                std::lock_guard<std::mutex> lock(mutex);
                pendingQuestion=requestId; questionAnswered=false; questionAnswer=Json();
            }
            emit(EventKind::Question,"请补充信息",Json{{"requestId",requestId},{"questions",member(params,"questions")}});
            pauseTimer(2,true);
            Json answer;
            {
                std::unique_lock<std::mutex> lock(mutex);
                while(!questionAnswered && !cancelled && !editorFinished && p.running())
                    questionReady.wait_for(lock,std::chrono::milliseconds(100));
                answer=questionAnswered?questionAnswer:Json::object();
                pendingQuestion.clear(); questionAnswered=false;
            }
            pauseTimer(2,false);
            if(cancelled || editorFinished) {
                send(p,Json{{"jsonrpc","2.0"},{"id",id},{"error",{{"code",-32800},{"message","Turn stopped"}}}});
                cancelTurn(p,editorFinished);
            }
            lastActivity=protocolNow();
            result=Json{{"answers",answer}};
        } else {
            send(p,Json{{"jsonrpc","2.0"},{"id",id},{"error",{{"code",-32601},{"message","This client does not implement this protocol request."}}}});
            return true;
        }
        send(p,Json{{"jsonrpc","2.0"},{"id",id},{"result",result}}); return true;
    }
    bool skillsChanged = false;
    bool commandListReceived = false;
    Json nativeSkills = Json::array();
    Json skillSources = Json::array();
    std::string grokCurrentMode, grokExecutionMode = "default";
    std::map<std::string,InteractionMode> grokSessionModes;
    std::map<std::string,std::string> grokExecutionModes;
    Json grokModes;
    void loadSkillSources() {
        skillSources=Json::array();
        if(config.provider==Provider::Grok) {
            HiddenProcess inspect; std::string error, output;
            if(!inspect.start(config.exe,{"inspect","--json"},config.cwd,{},error)) return;
            const auto deadline=Clock::now()+std::chrono::seconds(10);
            while(!cancelled && Clock::now()<deadline) {
                std::string line;const auto status=inspect.readLine(line,100);
                if(status==ReadResult::Line) {output+=line;output+='\n';if(output.size()>8*1024*1024) break;}
                if(status==ReadResult::Closed) break;
            }
            inspect.terminate();
            const auto data=Json::parse(output,nullptr,false);
            if(member(data,"skills").is_array()) for(const auto& skill:data["skills"]) {
                if(skill.contains("userInvocable") && !flag(skill,"userInvocable")) continue;
                const auto name=str(skill,"name"),path=str(member(skill,"source"),"path");
                if(name.empty()) continue;
                auto invocation=str(skill,"invocableAs","/"+name);if(!starts(invocation,"/")) invocation="/"+invocation;
                skillSources.push_back({{"id",path.empty()?invocation:path},{"name",name},{"path",path},{"kind","skill"},{"trigger","/"},
                    {"description",str(skill,"description")},{"invocation",invocation}});
            }
            return;
        }
        // Only read skill metadata in provider skill roots; CLI's callable catalog
        // remains authoritative. Never inject a skill body or scan the project tree.
        namespace fs=std::filesystem;std::vector<fs::path> bases={fs::u8path(env(L"USERPROFILE"))};
        for(auto dir=fs::u8path(config.cwd);!dir.empty();) {bases.push_back(dir);auto parent=dir.parent_path();if(parent==dir)break;dir=parent;}
        std::set<std::string> seen;
        for(const auto& base:bases) for(const auto* folder:{".agents/skills",".claude/skills",".kscc/skills"}) {
            std::error_code ec;const auto root=base/fs::u8path(folder);
            for(fs::recursive_directory_iterator it(root,fs::directory_options::skip_permission_denied,ec),end;!ec && it!=end;it.increment(ec)) {
                if(it.depth()>5) {it.disable_recursion_pending();continue;}
                if(it->path().filename()!=L"SKILL.md" || !it->is_regular_file(ec)) continue;
                const auto path=it->path().u8string();if(!seen.insert(path).second)continue;
                std::ifstream file(it->path());std::string line,name=it->path().parent_path().filename().u8string();
                if(std::getline(file,line) && (line=="---" || line=="---\r")) for(int n=0;n<128 && std::getline(file,line);++n) {
                    if(line=="---" || line=="---\r")break;
                    if(starts(line,"name:")) {name=line.substr(5);const auto first=name.find_first_not_of(" \t\"'");const auto last=name.find_last_not_of(" \t\r\"'");if(first!=std::string::npos)name=name.substr(first,last-first+1);}
                }
                skillSources.push_back({{"name",name},{"path",path}});
            }
        }
    }
    void commandCompletions(const Json& commands) {
        if(!commands.is_array()) return;
        commandListReceived=true;
        Json items=Json::array();
        for(const auto& command:commands) {
            if(flag(command,"disabled") || flag(command,"hidden")) continue;
            auto name=command.is_string()?command.get<std::string>():str(command,"name");
            if(!name.empty() && name[0]=='/') name.erase(0,1);
            if(name.empty()) continue;
            const auto description=str(command,"description");
            auto path=str(command,"path",str(member(command,"source"),"path"));
            bool skill=str(command,"kind")=="skill" || str(command,"type")=="skill" || !path.empty();
            auto invocation=str(command,"invocation","/"+name);
            for(const auto& source:skillSources) if(str(source,"name")==name || str(source,"invocation")=="/"+name) {
                skill=true;path=str(source,"path");invocation=str(source,"invocation",invocation);break;
            }
            // These suffixes are origin metadata emitted by kscc's command serializer.
            if(config.provider==Provider::Kscc) for(const auto* suffix:{" (user)"," (project)"," (plugin)"}) {
                const auto size=std::char_traits<char>::length(suffix);
                if(description.size()>=size && description.compare(description.size()-size,size,suffix)==0)skill=true;
            }
            Json aliases=member(command,"aliases").is_array()?command["aliases"]:Json::array();
            if(skill) for(const auto& alias:aliases) if(alias.is_string() && alias.get<std::string>().find(':')!=std::string::npos) {invocation="/"+alias.get<std::string>();break;}
            items.push_back({{"id",path.empty()?invocation:path},{"name",name},{"description",description},{"trigger","/"},{"path",path},
                {"kind",skill?"skill":"command"},{"invocation",invocation},{"aliases",aliases}});
        }
        if(config.provider==Provider::Grok) for(const auto& skill:skillSources) {
            bool found=false;for(const auto& item:items) if(str(item,"kind")=="skill" && str(item,"invocation")==str(skill,"invocation")) found=true;
            if(!found) items.push_back(skill);
        }
        std::map<std::string,int> ids;
        for(auto& item:items) {const auto id=str(item,"id");auto& count=ids[id];if(count++) item["id"]=id+"#"+std::to_string(count);}
        emit(EventKind::Completions,{},Json{{"items",items}});
    }
    void refreshCodexSkills(HiddenProcess& p) {
        skillsChanged=false;
        try {
            const auto response=rpc(p,"skills/list",Json{{"cwds",Json::array({config.cwd})},{"forceReload",true}});
            if(!member(response,"data").is_array()) throw std::runtime_error("CLI 未返回技能清单");
            nativeSkills=Json::array();
            for(const auto& group:response["data"]) if(member(group,"skills").is_array()) for(const auto& skill:group["skills"]) {
                if(skill.contains("enabled") && !flag(skill,"enabled")) continue;
                const auto name=str(skill,"name"), path=str(skill,"path");
                if(name.empty() || path.empty()) continue;
                nativeSkills.push_back({{"id",path},{"name",name},{"description",str(skill,"description")},{"trigger","$"},{"path",path},{"kind","skill"},{"invocation","$"+name}});
            }
            emit(EventKind::Completions,{},Json{{"items",nativeSkills}});
        } catch(const std::exception& e) {
            if(cancelled || editorFinished) throw;
            nativeSkills=Json::array();
            emit(EventKind::Completions,{},Json{{"items",nativeSkills},{"error",std::string("技能列表暂不可用：")+e.what()}});
        }
    }
    void notify(const Json& j) {
        const auto method=str(j,"method"); const auto& data=member(j,"params");
        if(config.provider==Provider::Codex) {
            if(method=="skills/changed") {skillsChanged=true;emit(EventKind::Completions,{},Json{{"invalidate",true}});}
            if(retiredTurns.count(str(data,"turnId"))) return;
            if(!currentTurn.empty() && !str(data,"turnId").empty() && str(data,"turnId")!=currentTurn) return;
            if(method=="item/agentMessage/delta") { streamedItems.insert(str(data,"itemId")); emit(EventKind::Text,str(data,"delta")); }
            if(method=="item/started" || method=="item/completed") {
                const auto& item=member(data,"item"); const auto type=str(item,"type");
                if(type=="mcpToolCall") {
                    const bool failed = str(item,"status")=="failed" || !member(item,"error").is_null();
                    const auto state = method=="item/started" ? "running" : failed ? "error" : "completed";
                    emit(EventKind::Status,str(item,"tool")+(method=="item/started"?" …":failed?" 失败":" 完成"),Json{{"tool",str(item,"tool")},{"state",state},{"phase","tool"}});
                }
                if(type=="agentMessage" && method=="item/completed" && !streamedItems.count(str(item,"id"))) emit(EventKind::Text,str(item,"text"));
            }
            if(method=="error") emit(EventKind::Error,str(member(data,"error"),"message","Codex 请求失败"));
        } else if(config.provider==Provider::Grok && (method=="session/update" || method=="x.ai/session/update" || method=="_x.ai/session/update")) {
            const auto& u=member(data,"update"); const auto type=str(u,"sessionUpdate");
            if(type=="available_commands_update") commandCompletions(member(u,"availableCommands"));
            if(type=="agent_message_chunk") emit(EventKind::Text,str(member(u,"content"),"text"));
            if(type=="tool_call" || type=="tool_call_update") emit(EventKind::Status,str(u,"title",str(u,"status","执行工具")),Json{{"tool",str(u,"title")},{"state",str(u,"status")},{"phase","tool"}});
            if(type=="plan") emit(EventKind::Status,"AI 已更新执行步骤");
        }
        if(config.provider==Provider::Grok && method=="session/update") {
            const auto& update=member(data,"update");
            if(str(update,"sessionUpdate")=="current_mode_update") grokCurrentMode=str(update,"currentModeId");
        }
    }
    Json rpc(HiddenProcess& p,const std::string& method,const Json& params,int timeoutSeconds=90) {
        Json ignored = Json::array();
        PhaseTimer phase{method == "session/prompt" || method == "turn/start" ? ignored : phases, method};
        const int id=++serial;
        if(method=="session/prompt") {promptRpcId=id;turnStarted=true;}
        lastActivity=protocolNow();
        send(p,Json{{"jsonrpc","2.0"},{"id",id},{"method",method},{"params",params}});
        auto deadline=protocolNow()+std::chrono::seconds(timeoutSeconds);
        for(;;) {
            auto j=read(p,deadline);
            if(handleRequest(p,j)) continue;
            if(j.contains("id") && j["id"]==id) {
                if(j.contains("error")) throw std::runtime_error(method+": "+str(j["error"],"message",j["error"].dump()));
                return member(j,"result");
            }
            notify(j);
        }
    }
    Json commandJson(const std::vector<std::string>& args) {
        PhaseTimer phase{phases, "cli-config"};
        HiddenProcess p; std::string error;
        if(!p.start(config.exe,args,config.cwd,processEnv(),error)) throw std::runtime_error(error);
        std::string output; auto until=Clock::now()+std::chrono::seconds(20);
        while(Clock::now()<until) {
            if(cancelled) cancelTurn(p);
            std::string line; auto r=p.readLine(line,100);
            if(r==ReadResult::Closed) break;
            if(r==ReadResult::Line) {
                if(output.size()+line.size()>4*1024*1024) throw std::runtime_error("CLI 配置输出过大，已停止读取。");
                output+=line+"\n";
            }
        }
        // Pipe EOF may precede the process handle becoming signalled.
        while(p.running() && Clock::now()<until) {
            if(cancelled) cancelTurn(p);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        auto parsed=Json::parse(output,nullptr,false);
        if(parsed.is_discarded() || p.running() || p.exitCode()!=0) throw std::runtime_error("无法枚举 CLI MCP 配置；为避免调用其他工具，本次任务没有启动。");
        return parsed;
    }
    Json mcpConfig() { return Json{{"mcpServers",{{"prefab_editor",{{"command",config.bridgeExe},{"args",bridgeArgs(config)}}}}}}; }
    std::map<std::string,std::string> processEnv() const {
        // Native user/project configuration is inherited unchanged.
        return {};
    }
    void version() {
        auto previous=versions.find(config.exe);
        if(previous!=versions.end()) return;
        PhaseTimer phase{phases, "cli-version"};
        HiddenProcess p;std::string error,versionText;
        if(p.start(config.exe,{"--version"},config.cwd,processEnv(),error)) {
            auto deadline=Clock::now()+std::chrono::seconds(3);
            while(Clock::now()<deadline && versionText.empty()) {
                if(cancelled) cancelTurn(p);
                std::string line;auto result=p.readLine(line,100);
                if(result==ReadResult::Closed) break;
                if(result==ReadResult::Line && !line.empty()) versionText=clean(line,config.token).substr(0,160);
            }
        }
        if(versionText.empty()) versionText=std::string(providerName(config.provider))+(error.empty()?"：版本未识别，将检测协议能力":"：无法启动（"+error+"）");
        else versionText=std::string(providerName(config.provider))+" "+versionText;
        versions[config.exe]=versionText;emit(EventKind::Status,versionText);
    }
    void startProcess(HiddenProcess& p,const std::vector<std::string>& args) {
        PhaseTimer phase{phases, "cli-start"};
        performance["connectionReused"] = false;
        std::string error;
        if(!p.start(config.exe,args,config.cwd,processEnv(),error)) {
            std::string message="无法启动 "+std::string(providerName(config.provider))+": "+error;
            if(error.find(config.exe)==std::string::npos) message+="（CLI 路径："+config.exe+"）";
            throw std::runtime_error(message);
        }
    }
    Json ksccControl(HiddenProcess& p,const Json& request) {
        PhaseTimer phase{phases, "kscc-control/" + str(request, "subtype")};
        auto id=std::to_string(++serial);
        send(p,Json{{"type","control_request"},{"request_id",id},{"request",request}});
        auto deadline=protocolNow()+std::chrono::seconds(60);
        for(;;) {
            auto j=read(p,deadline);
            if(str(j,"type")=="control_response" && str(member(j,"response"),"request_id")==id) {
                const auto& response=member(j,"response");
                if(str(response,"subtype")=="error") throw std::runtime_error(str(response,"error","kscc 控制协议不兼容"));
                return member(response,"response");
            }
        }
    }
    void kscc(bool discovery,const PromptContent& prompt) {
        auto& p=connection(discovery);
        if(!ready) {
            loadSkillSources();
            std::vector<std::string> args={"-p","--input-format","stream-json","--output-format","stream-json","--verbose","--include-partial-messages","--mcp-config",discovery?"{\"mcpServers\":{}}":mcpConfig().dump(),"--permission-mode",config.mode==InteractionMode::Plan?"plan":"bypassPermissions","--allow-dangerously-skip-permissions","--append-system-prompt",std::string(baseInstructions)+"\n"+kPrefabAiRules};
            if(discovery) args.push_back("--no-session-persistence");
            if(!config.model.empty()) {args.push_back("--model");args.push_back(config.model);}
            if(!config.effort.empty()) {args.push_back("--effort");args.push_back(config.effort);}
            auto previous=sessions[sessionKey(config)];
            if(!discovery && !previous.empty()) {args.push_back("--resume");args.push_back(previous);}
            startProcess(p,args);
            auto init=ksccControl(p,Json{{"subtype","initialize"}});
            commandCompletions(member(init,"commands"));
            if(!commandListReceived) commandCompletions(member(init,"slash_commands"));
            if(!commandListReceived) emit(EventKind::Completions,{},Json{{"items",Json::array()},{"error","当前 CLI 未提供可调用命令清单"}});
            auto models=Json::array();
            if(member(init,"models").is_array()) for(const auto& m:init["models"]) if(!flag(m,"disabled")) models.push_back(modelJson(str(m,"value"),str(m,"displayName"),member(m,"supportedEffortLevels").is_array()?m["supportedEffortLevels"]:Json::array()));
            cachedModels=models; emit(EventKind::Models,{},models);
            if(discovery) {disconnect();return;}
            currentSession=previous;
            markReady();
        }
        turnStarted=true;
        auto previous=currentSession;
        const auto commandStart=prompt.text.find_first_not_of(" \t\r\n");
        if(config.mode!=connectedConfig.mode) {
            try {ksccControl(p,Json{{"subtype","set_permission_mode"},{"mode",config.mode==InteractionMode::Plan?"plan":"bypassPermissions"}});}
            catch(const std::exception&) {disconnect();kscc(discovery,prompt);return;}
        }
        connectedConfig=config;
        const auto commandEnd=prompt.text.find_first_of(" \t\r\n",commandStart==std::string::npos?0:commandStart);
        const auto command=commandStart==std::string::npos?std::string():prompt.text.substr(commandStart,commandEnd-commandStart);
        bool allowSessionReset=command=="/clear" || command=="/reset" || command=="/new";
        Json content;
        if(prompt.attachments.empty()) content=turnPrompt(promptWithTextFiles(prompt));
        else {
            content=Json::array({Json{{"type","text"},{"text",turnPrompt(promptWithTextFiles(prompt))}}});
            for(const auto& attachment:prompt.attachments) {
                std::string mime,data; splitDataUrl(attachmentDataUrl(attachment),mime,data);
                content.push_back(Json{{"type","image"},{"source",{{"type","base64"},{"media_type",mime},{"data",data}}}});
            }
        }
        measurePrompt();
        send(p,Json{{"type","user"},{"message",{{"role","user"},{"content",content}}},{"parent_tool_use_id",nullptr},{"session_id",previous}});
        emit(EventKind::Status,"正在思考…",Json{{"phase","waiting_ai"}});
        auto deadline=protocolNow()+std::chrono::minutes(30);
        for(;;) {
            auto j=read(p,deadline); const auto type=str(j,"type");
            auto id=str(j,"session_id"); if(!id.empty()) {
                if(!currentSession.empty() && id!=currentSession && !allowSessionReset) {
                    if(type=="system" && str(j,"subtype")=="init") throw std::runtime_error("kscc 未恢复原会话，本轮已停止。请显式新建对话后再试。");
                    continue; // Delayed updates from another session are unrelated.
                }
                if(!currentSession.empty() && id!=currentSession) allowSessionReset=false;
                currentSession=id;sessions[sessionKey(config)]=id;
            }
            if(type=="system" && str(j,"subtype")=="init") commandCompletions(member(j,"slash_commands"));
            if(type=="system" && str(j,"subtype")=="commands_changed") commandCompletions(member(j,"commands"));
            if(type=="stream_event") {
                const auto& event=member(j,"event"); const auto& delta=member(event,"delta");
                if(str(delta,"type")=="text_delta") {ksccPartial=true;emit(EventKind::Text,str(delta,"text"));}
            } else if(type=="assistant") {
                const auto& blocks=member(member(j,"message"),"content");
                if(blocks.is_array()) for(const auto& b:blocks) {
                    if(str(b,"type")=="text" && !ksccPartial) emit(EventKind::Text,str(b,"text"));
                    if(str(b,"type")=="tool_use") emit(EventKind::Status,str(b,"name")+" …",Json{{"tool",str(b,"name")},{"state","running"},{"phase","tool"}});
                }
                ksccPartial=false;
            } else if(type=="user") {
                const auto& blocks=member(member(j,"message"),"content");
                if(blocks.is_array()) for(const auto& b:blocks) if(str(b,"type")=="tool_result") emit(EventKind::Status,flag(b,"is_error")?"编辑工具返回错误":"本次工具调用已返回",Json{{"state",flag(b,"is_error")?"error":"completed"},{"phase","tool"}});
            } else if(type=="control_request") {
                const auto& request=member(j,"request");
                const auto tool=str(request,"tool_name");
                const bool readTool=tool=="Read" || tool=="Glob" || tool=="Grep" || tool=="WebSearch" || tool=="WebFetch" || tool=="AskUserQuestion" || tool.rfind("mcp__prefab_editor__",0)==0;
                const bool allowed=str(request,"subtype")=="can_use_tool" && (config.mode!=InteractionMode::Plan || readTool);
                Json response=allowed?Json{{"behavior","allow"},{"updatedInput",member(request,"input")}}:
                    Json{{"behavior","deny"},{"message",config.mode==InteractionMode::Plan?"计划模式禁止执行修改或自动退出，请由用户显式切回执行模式。":"Unsupported control request."}};
                send(p,Json{{"type","control_response"},{"response",{{"subtype","success"},{"request_id",str(j,"request_id")},{"response",response}}}});
            } else if(type=="result") {
                if(flag(j,"is_error") || str(j,"subtype")!="success") throw std::runtime_error(str(j,"result",member(j,"errors").dump()));
                return;
            }
        }
    }
    void codex(bool discovery,const PromptContent& prompt) {
        auto& p=connection(discovery);
        if(!ready) {
            Json conf=Json::object();
            if(!discovery) conf["mcp_servers.prefab_editor"]={{"command",config.bridgeExe},{"args",bridgeArgs(config)},{"enabled",true},{"required",true},{"startup_timeout_sec",30},{"default_tools_approval_mode","approve"}};
            startProcess(p,{"app-server"});
            rpc(p,"initialize",Json{{"clientInfo",{{"name","prefab_editor"},{"title","Prefab Editor"},{"version","1.0"}}},{"capabilities",{{"experimentalApi",true}}}});
            send(p,Json{{"method","initialized"}});
            auto models=Json::array(); Json cursor=nullptr;
            do {
                auto list=rpc(p,"model/list",Json{{"includeHidden",false},{"limit",100},{"cursor",cursor}});
                if(member(list,"data").is_array()) for(const auto& m:list["data"]) {
                    auto efforts=Json::array(); if(member(m,"supportedReasoningEfforts").is_array()) for(const auto& e:m["supportedReasoningEfforts"]) efforts.push_back(str(e,"reasoningEffort"));
                    models.push_back(modelJson(str(m,"model",str(m,"id")),str(m,"displayName"),efforts,str(m,"defaultReasoningEffort"),flag(m,"isDefault")));
                }
                cursor=member(list,"nextCursor");
            } while(cursor.is_string() && !cursor.get<std::string>().empty());
            defaultsFirst(models);cachedModels=models;emit(EventKind::Models,{},models); if(discovery) {refreshCodexSkills(p);disconnect();return;}
            auto previous=sessions[sessionKey(config)];
            Json request={{"cwd",config.cwd},{"approvalPolicy","never"},{"sandbox","danger-full-access"},{"config",conf},{"developerInstructions",std::string(baseInstructions)+"\n"+kPrefabAiRules}};
            if(!config.model.empty()) request["model"]=config.model;
            else for(const auto& model:cachedModels) if(flag(model,"isDefault")) {request["model"]=model["id"];break;}
            if(!previous.empty()) request["threadId"]=previous;
            auto thread=rpc(p,previous.empty()?"thread/start":"thread/resume",request);
            usageModel=str(thread,"model",str(request,"model"));
            currentSession=str(member(thread,"thread"),"id");
            if(currentSession.empty()) throw std::runtime_error("Codex 未返回线程 ID，协议不兼容。");
            if(!previous.empty() && currentSession!=previous) throw std::runtime_error("Codex 未恢复原会话，本轮已停止。请显式新建对话后再试。");
            sessions[sessionKey(config)]=currentSession;
            bool ownTools=false;Json inventoryCursor=nullptr;
            do {
                auto inventory=rpc(p,"mcpServerStatus/list",Json{{"threadId",currentSession},{"limit",100},{"cursor",inventoryCursor}});
                if(!member(inventory,"data").is_array()) throw std::runtime_error("Codex 工具清单协议不兼容，本轮任务已停止。");
                for(const auto& server:inventory["data"]) {
                    const auto& tools=member(server,"tools");
                    if(str(server,"name")=="prefab_editor" && !tools.empty()) ownTools=true;
                }
                inventoryCursor=member(inventory,"nextCursor");
            } while(inventoryCursor.is_string() && !inventoryCursor.get<std::string>().empty());
            if(!ownTools) throw std::runtime_error("Codex 未加载预制编辑工具，请检查 CLI 或编辑器连接。");
            markReady();
        }
        refreshCodexSkills(p);
        Json input=Json::array({Json{{"type","text"},{"text",turnPrompt(promptWithTextFiles(prompt))}}});
        for(const auto& skill:prompt.skills) {
            bool found=false;
            for(const auto& entry:nativeSkills) if(str(entry,"name")==skill.name && str(entry,"path")==skill.path) {found=true;break;}
            if(!found) throw std::runtime_error("所选技能已不可用，请重新选择："+skill.name);
            input.push_back({{"type","skill"},{"name",skill.name},{"path",skill.path}});
        }
        for(const auto& attachment:prompt.attachments) input.push_back(Json{{"type","image"},{"url",attachmentDataUrl(attachment)}});
        Json turn={{"threadId",currentSession},{"input",input},{"approvalPolicy","never"},{"sandboxPolicy",{{"type","dangerFullAccess"}}}};
        if(!config.model.empty()) usageModel=config.model;
        if(!config.model.empty()) turn["model"]=config.model;
        if(!config.effort.empty()) turn["effort"]=config.effort;
        if(config.mode==InteractionMode::Plan) turn["sandboxPolicy"]={{"type","readOnly"}};
        if(usageModel.empty()) throw std::runtime_error("无法确定当前模型，未发送模式切换请求，请显式选择模型。");
        turn["collaborationMode"]={{"mode",config.mode==InteractionMode::Plan?"plan":"default"},
            {"settings",{{"model",usageModel},{"reasoning_effort",config.effort.empty()?Json(nullptr):Json(config.effort)},{"developer_instructions",nullptr}}}};
        turnStarted=true;
        measurePrompt();
        auto started=rpc(p,"turn/start",turn); currentTurn=str(member(started,"turn"),"id");
        emit(EventKind::Status,"正在思考…",Json{{"phase","waiting_ai"}});
        connectedConfig=config;
        auto deadline=protocolNow()+std::chrono::minutes(30);
        for(;;) {
            auto j=read(p,deadline); if(handleRequest(p,j)) continue; notify(j);
            if(str(j,"method")=="turn/completed") {
                const auto& turnResult=member(member(j,"params"),"turn");
                if(!currentTurn.empty() && str(turnResult,"id")!=currentTurn) continue;
                const auto status=str(turnResult,"status");
                if(status=="failed") throw std::runtime_error(str(member(turnResult,"error"),"message","Codex 执行失败"));
                if(status=="interrupted") throw std::runtime_error("__cancelled__");
                if(status!="completed") throw std::runtime_error("Codex 返回了未知的任务终态："+status);
                return;
            }
        }
    }
    void grokModels(const Json& state) {
        if(!str(state,"currentModelId").empty()) usageModel=str(state,"currentModelId");
        auto models=Json::array(); const auto& list=member(state,"availableModels");
        if(list.is_array()) for(const auto& m:list) {
            const auto& meta=member(m,"_meta"); auto efforts=Json::array();
            if(member(meta,"reasoningEfforts").is_array()) for(const auto& e:meta["reasoningEfforts"]) efforts.push_back(str(e,"id",str(e,"value")));
            models.push_back(modelJson(str(m,"modelId"),str(m,"name"),efforts,str(meta,"reasoningEffort"),str(m,"modelId")==str(state,"currentModelId")));
        }
        defaultsFirst(models);emit(EventKind::Models,{},models);
    }
    void grok(bool discovery,const PromptContent& prompt) {
        if(!prompt.attachments.empty()) throw std::runtime_error("Grok 当前会话协议不支持图片附件，请改用 Codex 或移除图片后重试。");
        auto& p=connection(discovery);
        const bool reused=ready;
        if(!ready) {
            loadSkillSources();grokCurrentMode.clear();grokModes=Json();
            const auto remembered=grokExecutionModes.find(sessionKey(config));
            grokExecutionMode=remembered==grokExecutionModes.end()?"default":remembered->second;
            std::vector<std::string> args;
            args.insert(args.end(),{"agent","--no-leader"});
            if(config.mode!=InteractionMode::Plan) args.push_back("--always-approve");
            if(!config.model.empty()) {args.push_back("--model");args.push_back(config.model);}
            if(!config.effort.empty()) {args.push_back("--reasoning-effort");args.push_back(config.effort);}
            args.push_back("stdio"); startProcess(p,args);
            auto init=rpc(p,"initialize",Json{{"protocolVersion",1},{"clientCapabilities",Json::object()},{"clientInfo",{{"name","prefab_editor"},{"version","1.0"}}}});
            grokModels(member(member(init,"_meta"),"modelState"));
            Json meta={{"yoloMode",config.mode!=InteractionMode::Plan},{"rules",std::string(baseInstructions)+"\n"+kPrefabAiRules}};
            Json mcp=Json::array({Json{{"name","prefab_editor"},{"command",config.bridgeExe},{"args",bridgeArgs(config)},{"env",Json::array()}}});
            if(discovery) mcp=Json::array();
            Json request={{"cwd",config.cwd},{"mcpServers",mcp},{"_meta",meta}};
            auto previous=sessions[sessionKey(config)]; if(!previous.empty()) request["sessionId"]=previous;
            auto session=rpc(p,previous.empty()?"session/new":"session/load",request);
            currentSession=previous.empty()?str(session,"sessionId"):previous;
            if(currentSession.empty()) throw std::runtime_error("Grok 未返回会话 ID，协议不兼容。");
            grokModes=member(session,"modes");grokCurrentMode=str(grokModes,"currentModeId");
            if(!grokCurrentMode.empty() && grokCurrentMode!="plan") grokExecutionMode=grokExecutionModes[sessionKey(config)]=grokCurrentMode;
            if(!discovery) sessions[sessionKey(config)]=currentSession;
            if(member(session,"models").is_object()) grokModels(session["models"]);
            if(member(session,"availableCommands").is_array()) commandCompletions(session["availableCommands"]);
            else if(!skillSources.empty()) commandCompletions(Json::array());
            if(discovery) {
                // Drain session startup updates without sending a model prompt.
                rpc(p,"_x.ai/mcp/list",Json{{"sessionId",currentSession}},15);
                if(!commandListReceived) emit(EventKind::Completions,{},Json{{"items",Json::array()},{"error","当前 CLI 未提供可调用命令清单"}});
                disconnect(); return;
            }
            auto readyBy=Clock::now()+std::chrono::seconds(40);
            for(;;) {
                const auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(readyBy-Clock::now()).count();
                if(remaining<=0) throw std::runtime_error("Grok 预制工具连接超时；本次未发送 AI 请求。");
                auto envelope=rpc(p,"_x.ai/mcp/list",Json{{"sessionId",currentSession}},int(std::min<int64_t>(15,(remaining+999)/1000)));
                if(Clock::now()>=readyBy) throw std::runtime_error("Grok 预制工具连接超时；本次未发送 AI 请求。");
                if(grokToolsReady(member(envelope,"result"),config)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            emit(EventKind::Status,"Grok 已连接当前预制编辑工具");
            markReady();
        }
        if(reused) {
            try {
                if(config.model!=connectedConfig.model) rpc(p,"session/set_config_option",Json{{"sessionId",currentSession},{"configId","model"},{"value",config.model}});
                if(config.effort!=connectedConfig.effort) rpc(p,"session/set_config_option",Json{{"sessionId",currentSession},{"configId","reasoning_effort"},{"value",config.effort}});
            } catch(const std::exception&) {
                if(cancelled || editorFinished) throw;
                disconnect(); emit(EventKind::Status,"当前 CLI 不支持热切换，正在恢复原会话…",Json{{"phase","reconnecting"}});
                grok(discovery,prompt); return;
            }
        }
        const auto wantedMode=config.mode==InteractionMode::Plan?std::string("plan"):grokExecutionMode;
        if(config.mode==InteractionMode::Plan || connectedConfig.mode==InteractionMode::Plan || grokCurrentMode=="plan" || grokSessionModes[sessionKey(config)]==InteractionMode::Plan) {
            if(member(grokModes,"availableModes").is_array()) {
                bool supported=false;for(const auto& mode:grokModes["availableModes"]) if(str(mode,"id")==wantedMode)supported=true;
                if(!supported) throw std::runtime_error("当前 Grok 未提供所需会话模式，需求未发送："+wantedMode);
            }
            rpc(p,"session/set_mode",Json{{"sessionId",currentSession},{"modeId",wantedMode}});
            const auto deadline=protocolNow()+std::chrono::seconds(10);
            while(grokCurrentMode!=wantedMode) {auto update=read(p,deadline);if(!handleRequest(p,update))notify(update);}
        }
        grokSessionModes[sessionKey(config)]=config.mode;
        connectedConfig=config;
        if(!config.model.empty()) usageModel=config.model;
        emit(EventKind::Status,"正在思考…",Json{{"phase","waiting_ai"}});
        measurePrompt();
        auto result=rpc(p,"session/prompt",Json{{"sessionId",currentSession},{"prompt",Json::array({Json{{"type","text"},{"text",turnPrompt(promptWithTextFiles(prompt))}}})}},1800);
        auto reason=str(result,"stopReason");
        if(reason=="cancelled") throw std::runtime_error("__cancelled__");
        if(reason!="end_turn") throw std::runtime_error("Grok 请求未完成（停止原因："+(reason.empty()?"协议中缺少 stopReason":reason)+"）");
    }
    bool begin(SessionConfig c,PromptContent prompt,bool discovery,std::string& error) {
        if(active.exchange(true)) {error="AI 正在执行，请等待完成或点击停止。";return false;}
        if(worker.joinable()) worker.join();
        if(c.exe.empty()) c.exe=findProviderExecutable(c.provider);
        if(!exists(c.exe)) {
            active=false;
            error=c.exe.empty()?"找不到 CLI 可执行文件；请安装对应 CLI 或在“连接与输入设置”中指定路径。"
                               :"找不到 CLI 可执行文件："+c.exe+"；请在“连接与输入设置”中修改路径。";
            return false;
        }
        if(auto problem=executableProblem(c.exe); !problem.empty()) {
            active=false;
            error=std::string(providerName(c.provider))+" CLI 无法启动："+problem;
            return false;
        }
        std::error_code ec;
        if(c.cwd.empty() || !std::filesystem::is_directory(std::filesystem::u8path(c.cwd),ec)) {active=false;error="当前预制列表根目录不存在。";return false;}
        if (!discovery && prompt.text.empty() && prompt.attachments.empty() && prompt.textFiles.empty()) {
            active=false; error="请输入需求或添加附件。"; return false;
        }
        if (!discovery && (!exists(c.bridgeExe) || c.pipeName.empty() || c.token.empty())) {
            active=false; error="编辑器连接未就绪，请重新连接后再发送。"; return false;
        }
        if(!discovery && c.provider==Provider::Grok && !prompt.attachments.empty()) {active=false;error="Grok 当前会话协议不支持图片附件，请改用 Codex 或移除图片后重试。";return false;}
        if(!currentTurn.empty()) retiredTurns.insert(currentTurn);
        if(c.turnId.empty()) c.turnId="turn-"+std::to_string(++turnSerial);
        {std::lock_guard<std::mutex> lock(timerMutex);pauseSources=0;pausedTime=Clock::duration{};}
        config=std::move(c); cancelled=false; editorFinished=false; currentTurn.clear();turnStarted=false;streamedItems.clear();ksccPartial=false;lastActivity=Clock::now();
        contextUsage.beginTurn();
        {std::lock_guard<std::mutex> lock(mutex);pendingQuestion.clear();questionAnswered=false;}
        worker=std::thread([this,discovery,prompt=std::move(prompt)] {
            bool ok=true;
            workerAt = Clock::now(); promptMeasured = false;
            phases = Json::array(); performance = {{"connectionReused", ready}, {"promptTextBytes", promptWithTextFiles(prompt).size()},
                {"initialContextProvided", config.initialContextProvided}, {"attachmentCount", prompt.attachments.size()}};
            emit(EventKind::Status,discovery?"正在读取可用模型…":connectionAlive?"正在发送…":"正在连接 "+std::string(providerName(config.provider))+"…",Json{{"phase",discovery?"discovering":connectionAlive?"sending":"connecting"}});
            try {version();switch(config.provider) {case Provider::Kscc:kscc(discovery,prompt);break;case Provider::Codex:codex(discovery,prompt);break;case Provider::Grok:grok(discovery,prompt);break;}}
            catch(const std::exception& e) {
                const std::string reason=e.what();
                if(reason!="__cancelled__" && reason!="__editor_finished__") disconnect();
                ok = editorFinished;
                if (!ok) { if(cancelled || std::string(e.what())=="__cancelled__") emit(EventKind::Status,"已停止；已应用的修改仍可撤销。"); else emit(EventKind::Error,e.what()); }
            }
            catch(...) {disconnect();ok=editorFinished;if(!ok)emit(EventKind::Error,"CLI 会话发生未知错误。");}
            turnStarted=false;
            {std::lock_guard<std::mutex> lock(mutex);pendingQuestion.clear();questionAnswered=false;}
            if(!connectionAlive) emit(EventKind::Connection,"连接已释放，下次发送自动重连",Json{{"state","disconnected"}});
            const bool completed = editorFinished;
            performance["workerMs"] = std::chrono::duration<double, std::milli>(Clock::now() - workerAt).count();
            performance["phases"] = phases;
            { std::lock_guard<std::mutex> lock(timerMutex);
                performance["userWaitMs"] = std::chrono::duration<double, std::milli>(pausedTime + (pauseSources ? Clock::now() - pauseStarted : Clock::duration{})).count(); }
            emit(EventKind::Done,{},Json{{"success",ok || completed},{"cancelled",!completed && bool(cancelled)},
                {"editorFinished",completed},{"discovery",discovery},{"sessionId",currentSession},{"performance",performance}});
            active=false;
        }); return true;
    }
};
AiSession::AiSession():impl_(new Impl) {}
AiSession::~AiSession() {cancel();if(impl_->worker.joinable()) impl_->worker.join();impl_->disconnect();}
bool AiSession::start(const SessionConfig& c,const std::string& p,std::string& e) {return start(c,PromptContent{p,{}},e);}
bool AiSession::start(const SessionConfig& c,const PromptContent& p,std::string& e) {return impl_->begin(c,p,false,e);}
bool AiSession::discover(const SessionConfig& c,std::string& e) {return impl_->begin(c,PromptContent{},true,e);}
void AiSession::cancel() {impl_->cancelled=true;impl_->questionReady.notify_all();}
void AiSession::finishEditing() {if(impl_->active) impl_->editorFinished=true;impl_->questionReady.notify_all();}
bool AiSession::busy() const {return impl_->active;}
bool AiSession::connected() const {
    std::lock_guard<std::mutex> lock(impl_->connectionMutex);
    return impl_->connectionAlive && impl_->process && impl_->process->running();
}
void AiSession::setWaitingForUser(bool waiting) {impl_->pauseTimer(1,waiting);}
bool AiSession::disconnect() {
    if(impl_->active.exchange(true)) return false;
    if(impl_->worker.joinable()) impl_->worker.join();
    impl_->connectionAlive=false;
    impl_->worker=std::thread([this] {
        impl_->disconnect();
        impl_->emit(EventKind::Connection,"连接已释放，下次发送恢复对话",Json{{"state","disconnected"}});
        impl_->active=false;
    });
    return true;
}
bool AiSession::replyQuestion(const std::string& requestId,const nlohmann::ordered_json& answers) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if(!impl_->active || impl_->cancelled || impl_->editorFinished || requestId.empty() ||
        impl_->pendingQuestion!=requestId || impl_->questionAnswered || !answers.is_object()) return false;
    impl_->questionAnswer=answers;impl_->questionAnswered=true;impl_->questionReady.notify_all();return true;
}
std::vector<SessionEvent> AiSession::drainEvents() {std::lock_guard<std::mutex> lock(impl_->mutex);std::vector<SessionEvent> r;r.swap(impl_->events);return r;}
}
