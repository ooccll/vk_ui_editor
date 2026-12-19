#include "ai_session.h"
#include "ai_transport.h"
#include "prefab_ai_rules_data.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>

using namespace prefab_ai;
static const std::vector<std::string> permissionTools={"prefab_inspect_node_visual","prefab_capture_node_screenshot",
    "prefab_list_documents","prefab_open_document","prefab_wait_document","prefab_future_editor_tool"};
static void require(bool ok,const std::string& why) {if(!ok) throw std::runtime_error(why);}
static void output(const Json& j) {std::cout<<j.dump()<<std::endl;}
static std::string text(const Json& j,const char* key) {auto i=j.is_object()?j.find(key):j.end();return i!=j.end()&&i->is_string()?i->get<std::string>():"";}
static bool hasProgressPhase(const std::vector<SessionEvent>& events, const std::string& phase) {
    for (const auto& event : events) if (event.payload.is_object() && event.payload.value("phase", "") == phase) return true;
    return false;
}
static int fixture(Provider provider,bool resumed,bool plan=false) {
    std::string line, turn="fixture-turn";
    Json currentMcp, pendingPrompt;
    std::map<std::string, bool> pendingPermissions;
    int turns=0, inventoryPolls=0;
    bool usageOnStop = false, usageRequested = false;
    auto emitUsage = [&](int64_t used, const std::string& session = "fixture-session", const std::string& turnOverride = "") {
        if (provider == Provider::Kscc) {
            Json usage = {{"input_tokens", used - 7000}, {"cache_read_input_tokens", 5000}, {"cache_creation_input_tokens", 1000}, {"output_tokens", 1000}};
            Json message = {{"id", "usage-" + std::to_string(used)}, {"model", "fixture"}, {"usage", usage}};
            output({{"type", "stream_event"}, {"session_id", session}, {"event", {{"type", "message_start"}, {"message", message}}}});
            output({{"type", "assistant"}, {"session_id", session}, {"message", message}});
        } else if (provider == Provider::Codex) {
            output({{"method", "thread/tokenUsage/updated"}, {"params", {{"threadId", session}, {"turnId", turnOverride.empty() ? turn : turnOverride},
                {"tokenUsage", {{"last", {{"totalTokens", used}}}, {"total", {{"totalTokens", 999999}}}, {"modelContextWindow", 128000}}}}}});
        } else output({{"method", "session/update"}, {"params", {{"sessionId", session}, {"update", {{"sessionUpdate", "usage_update"}, {"used", used}, {"size", 128000}}}}}});
    };
    auto ksccResult = [&] {
        Json result = {{"type", "result"}, {"subtype", "success"}, {"session_id", "fixture-session"}};
        if (usageRequested) result["modelUsage"] = {{"fixture", {{"contextWindow", 128000}}}};
        output(result);
    };
    auto fixtureAttachments = [&](const Json& request) {
        if (request.dump().find("[attachments]") == std::string::npos) return;
        Json blocks = provider == Provider::Kscc ? request.at("message").at("content") :
            request.at("params").at(provider == Provider::Codex ? "input" : "prompt");
        const std::string content = blocks.is_string() ? blocks.get<std::string>() : blocks.at(0).at("text").get<std::string>();
        const auto start = content.find("[{\"name\""); const auto end = content.rfind(']',content.find("文本附件结束。"));
        require(start != std::string::npos && end != std::string::npos, "attachment text missing from actual protocol");
        const auto files = Json::parse(content.substr(start, end-start+1));
        require(files.at(0).at("name") == u8"中文 标注.json" && files.at(0).at("content") == u8"{原始标注\n不要求合法 JSON}", "attachment text changed in transport");
        if (request.dump().find("[mixed]") != std::string::npos) {
            require(blocks.size() == 2 && blocks.at(1).at("type") == "image", "image block missing");
            if (provider == Provider::Kscc) require(blocks.at(1).at("source").at("data") == "aW1hZ2U=", "kscc image changed");
            else require(blocks.at(1).at("url") == "data:image/png;base64,aW1hZ2U=", "codex image changed");
        }
    };
    auto fixtureProgress = [&](const Json& request) {
        if (request.dump().find("[progress]") == std::string::npos) return;
        for (const bool failed : {false, true}) {
            const std::string tool = failed ? "prefab_apply_operations" : "prefab_search_resources";
            if (provider == Provider::Kscc) {
                output({{"type","assistant"},{"session_id","fixture-session"},{"message",{{"content",Json::array({{{"type","tool_use"},{"name",tool}}})}}}});
                output({{"type","user"},{"session_id","fixture-session"},{"message",{{"content",Json::array({{{"type","tool_result"},{"is_error",failed}}})}}}});
            } else if (provider == Provider::Codex) {
                for (const auto* method : {"item/started", "item/completed"})
                    output({{"method",method},{"params",{{"threadId","fixture-session"},{"turnId",turn},{"item",{{"type","mcpToolCall"},{"tool",tool},{"status",failed?"failed":"completed"}}}}}});
            } else {
                for (const auto* state : {"in_progress", failed?"failed":"completed"})
                    output({{"method","session/update"},{"params",{{"sessionId","fixture-session"},{"update",{{"sessionUpdate","tool_call_update"},{"title",tool},{"status",state}}}}}});
            }
        }
    };
    auto fixtureUsage = [&](const Json& request) {
        fixtureProgress(request);
        const auto body = request.dump();
        usageRequested = body.find("[usage") != std::string::npos;
        usageOnStop = body.find("[usage-stop]") != std::string::npos;
        if (!usageRequested || usageOnStop) return;
        emitUsage(32000);
        if (body.find("[usage-shrink]") != std::string::npos) emitUsage(8000);
        if (body.find("[usage-stale]") != std::string::npos) {
            emitUsage(999000, "foreign-session");
            if (provider == Provider::Codex) emitUsage(999000, "fixture-session", "retired-turn");
        }
    };
    auto containsTurnInstructions = [](const Json& request) {
        const auto dumped = request.dump();
        if(dumped.find("Plan mode:")!=std::string::npos) return dumped.find("Editing is allowed this turn")==std::string::npos;
        const auto encodedRules=Json(std::string(kPrefabAiRules)).dump();
        return dumped.find("op=set_property") != std::string::npos && dumped.find("object, path and value") != std::string::npos &&
            dumped.find("Do not generate setProperty") != std::string::npos &&
            dumped.find("verification.pending") != std::string::npos &&
            dumped.find("node.copy_to") != std::string::npos && dumped.find("prefab_finish_task") != std::string::npos;
    };
    auto codexEnd=[&](const std::string& status) {output({{"method","turn/completed"},{"params",{{"turn",{{"id",turn},{"status",status}}}}}});};
    auto policyReply = [](const Json& request) {
        const auto prompt = request.dump();
        if (prompt.find("Call prefab_get_context before inspecting or editing.") != std::string::npos ||
            prompt.find("For questions, explanations or inspections, read context") != std::string::npos) return "FORCED_CONTEXT_READ";
        if (prompt.find("includes the user's enabled automatic context") != std::string::npos) return "CONTEXT_PROVIDED";
        return prompt.find("Fetch context only when the user's task requires it") != std::string::npos ? "CONTEXT_OMITTED" : "MISSING_CONTEXT_POLICY";
    };
    while(std::getline(std::cin,line)) {
        auto j=Json::parse(line,nullptr,false);if(j.is_discarded()) continue;
        if(provider==Provider::Kscc) {
            if(text(j,"type")=="control_response" && !pendingPermissions.empty()) {
                const auto& response=j.at("response");
                const auto key=text(response,"request_id");
                const auto found=pendingPermissions.find(key);
                require(found!=pendingPermissions.end(),"unexpected kscc permission response");
                const auto& answer=response.at("response");
                require(text(answer,"behavior")== (found->second?"allow":"deny"),"kscc tool approval incorrect");
                if(found->second) require(answer.at("updatedInput")==Json{{"probe",true}},"kscc changed tool arguments");
                pendingPermissions.erase(found);
                if(pendingPermissions.empty()) {
                    output({{"type","assistant"},{"message",{{"content",Json::array({{{"type","text"},{"text","PERMISSIONS_OK"}}})}}}});
                    output({{"type","result"},{"subtype","success"},{"session_id","fixture-session"}});
                }
                continue;
            }
            if(text(j,"type")=="control_request") {
                auto subtype=text(j["request"],"subtype");
                if(subtype=="initialize") {
                    Json models=Json::array({Json{{"value","fixture"},{"displayName","Fixture"},{"supportedEffortLevels",{"low","high"}}}});
                    output(Json{{"type","control_response"},{"response",Json{{"subtype","success"},{"request_id",j["request_id"]},{"response",{{"models",models},{"commands",Json::array({Json{{"name","fixture-skill"},{"description","Fixture skill"}}})}}}}}});
                }
                if(subtype=="set_permission_mode") {
                    plan=text(j["request"],"mode")=="plan";
                    output({{"type","control_response"},{"response",{{"subtype","success"},{"request_id",j["request_id"]},{"response",Json::object()}}}});
                }
                if(subtype=="interrupt") { if (usageOnStop) emitUsage(32000); ksccResult(); }
            }
            if(text(j,"type")=="user") {
                if(text(j.at("message"),"content")=="/clear") {
                    output({{"type","system"},{"subtype","init"},{"session_id","fixture-session"}});
                    output({{"type","system"},{"subtype","init"},{"session_id","fixture-reset"}});
                    output({{"type","assistant"},{"session_id","fixture-reset"},{"message",{{"content",Json::array({Json{{"type","text"},{"text","CLEARED"}}})}}}});
                    output({{"type","result"},{"subtype","success"},{"session_id","fixture-reset"}});continue;
                }
                if(j.dump().find("[mode-check]")!=std::string::npos) require((j.dump().find("Plan mode:")!=std::string::npos)==plan,"kscc native mode and prompt disagree");
                fixtureAttachments(j);
                if(j.dump().find("[native-command]")!=std::string::npos) require(text(j.at("message"),"content")=="/fixture-skill [native-command]","native slash command was prefixed");
                if(j.dump().find("[native-command]")==std::string::npos && !containsTurnInstructions(j)) { std::cerr<<"fixture prompt missing Prefab rules or property-edit instructions"<<std::endl; return 4; }
                output({{"type","system"},{"subtype","init"},{"session_id","fixture-session"}});
                fixtureUsage(j);
                if (usageOnStop) continue;
                if(j.dump().find("[crash]")!=std::string::npos) return 3;
                if(j.dump().find("[hang]")!=std::string::npos) continue;
                if(j.dump().find("[fail]")!=std::string::npos) {output({{"type","result"},{"subtype","error_during_execution"},{"is_error",true},{"result","fixture failure"}});continue;}
                if(j.dump().find("[permissions]")!=std::string::npos) {
                    auto names=permissionTools;names.push_back("Bash");names.push_back("mcp__prefab_editor_other__tool");names.push_back("ExitPlanMode");
                    for(size_t i=0;i<names.size();++i) {
                        const bool allowed=!plan || i<permissionTools.size();const auto key="permission-"+std::to_string(i);
                        pendingPermissions[key]=allowed;
                        output({{"type","control_request"},{"request_id",key},{"request",{{"subtype","can_use_tool"},
                            {"tool_name",i<permissionTools.size()?"mcp__prefab_editor__"+names[i]:names[i]},{"input",{{"probe",true}}}}}});
                    }
                    continue;
                }
                std::string reply=j.dump().find("[pid]")!=std::string::npos?std::to_string(GetCurrentProcessId()):resumed?"RESUMED":"HELLO";
                if(j.dump().find("[mode-check]")!=std::string::npos) reply=plan?"PLAN":"EXECUTE";
                if (j.dump().find("[context-policy]") != std::string::npos) reply = policyReply(j);
                output({{"type","stream_event"},{"event",{{"type","content_block_delta"},{"delta",{{"type","text_delta"},{"text",reply}}}}}});
                output({{"type","assistant"},{"message",{{"content",Json::array({{{"type","text"},{"text",reply}}})}}}});
                ksccResult();resumed=true;
            }
            continue;
        }
        const auto method=text(j,"method");
        if(method=="session/cancel") {if (usageOnStop) emitUsage(32000);output({{"id",pendingPrompt},{"result",{{"stopReason","cancelled"}}}});continue;}
        if(!j.contains("id")) continue;
        auto id=j["id"];Json result=Json::object();
        if(provider==Provider::Codex && method.empty() && id=="plan-approval") {
            require(text(j.at("result"),"decision")=="decline","plan approved a native edit");
            output({{"method","item/agentMessage/delta"},{"params",{{"itemId","permission"},{"turnId",turn},{"delta","PERMISSIONS_OK"}}}});
            codexEnd("completed");continue;
        }
        if(method.empty() && pendingPermissions.count(id.is_string()?id.get<std::string>():"")) {
            const auto key=id.get<std::string>();const bool allowed=pendingPermissions.at(key);
            if(key.find("hook-")==0) require(text(j.at("result"),"decision")== (allowed?"allow":"deny"),"Grok tool guard incorrect");
            else require(allowed ? j.at("result").at("outcome").value("optionId","")=="allow" : j.at("result").at("outcome").value("outcome","")=="cancelled","Grok tool approval incorrect");
            pendingPermissions.erase(key);
            if(pendingPermissions.empty()) {
                output({{"method","session/update"},{"params",{{"update",{{"sessionUpdate","agent_message_chunk"},{"content",{{"type","text"},{"text","PERMISSIONS_OK"}}}}}}}});
                output({{"id",pendingPrompt},{"result",{{"stopReason","end_turn"}}}});
            }
            continue;
        }
        if(method.empty() && id=="fixture-question") {
            if(j.contains("result") && j["result"].value("answers",Json::object())==Json{{"choice",{{"answers",{"A"}}}}}) {
                output({{"method","item/agentMessage/delta"},{"params",{{"itemId","answer"},{"delta","ANSWERED"},{"turnId",turn}}}});
                codexEnd("completed");
            } else codexEnd("interrupted");
            continue;
        }
        if(method=="initialize") {
            if(provider==Provider::Grok) result={{"protocolVersion",1},{"agentCapabilities",{{"_meta",{{"x.ai/hooks",{{"blockingEvents",{"pre_tool_use"}}}}}}}},{"_meta",{{"modelState",{{"availableModels",Json::array({{{"modelId","fixture"},{"name","Fixture"}}})}}}}}};
        } else if(method=="model/list") result={{"data",Json::array({{{"model","fixture"},{"displayName","Fixture"},{"isDefault",true},{"defaultReasoningEffort","low"},{"supportedReasoningEfforts",Json::array({{{"reasoningEffort","low"}}})}}})}};
        else if(method=="skills/list") result={{"data",Json::array({Json{{"skills",Json::array({Json{{"name","fixture-skill"},{"description","Native skill"},{"path","C:/fixture/SKILL.md"},{"enabled",true}}})}}})}};
        else if(method=="mcpServerStatus/list") result={{"data",Json::array({Json{{"name","prefab_editor"},{"tools",Json{{"prefab_get_context",Json::object()}}}},Json{{"name","external"},{"tools",Json{{"fixture_tool",Json::object()}}}}})}};
        else if(method=="_x.ai/mcp/list") {
            const char* value=std::getenv("PREFAB_AI_FIXTURE_GROK_INVENTORY");
            const std::string mode=value?value:"";
            ++inventoryPolls;
            // Match the real CLI's client-injected MCP inventory, including
            // independent resolution/readiness transitions before prompt.
            Json server={{"name","prefab_editor"},{"source","local"},{"type","stdio"},{"command",""},
                {"session",{{"enabled",inventoryPolls!=1},{"status",inventoryPolls<3?"initializing":"ready"}}}};
            Json resolved=inventoryPolls==2 || inventoryPolls>=4;
            if(inventoryPolls>=3) server["session"]["tools"]=Json::array({Json{{"name","prefab_get_context"},{"enabled",true}}});
            if(mode=="timeout") {resolved=false;server["session"]["status"]="initializing";}
            if(inventoryPolls>=4) {
                if(mode=="metadata") {server["command"]=currentMcp["command"];server["args"]=currentMcp["args"];}
                if(mode=="omitted-command") server.erase("command");
                if(mode=="command-mismatch") server["command"]="other-editor.exe";
                if(mode=="args-mismatch") {server["args"]=currentMcp["args"];server["args"][4]="old-token";}
                if(mode=="empty-args") server["args"]=Json::array();
                if(mode=="command-type") server["command"]=nullptr;
                if(mode=="args-type") server["args"]="not-an-array";
                if(mode=="arg-type") {server["args"]=currentMcp["args"];server["args"][4]=42;}
                if(mode=="disabled") server["session"]["enabled"]=false;
                if(mode=="unavailable") server["session"]["status"]="unavailable";
                if(mode=="missing-tool") server["session"]["tools"]=Json::array();
                if(mode=="disabled-tool") server["session"]["tools"][0]["enabled"]=false;
                if(mode=="tools-type") server["session"]["tools"]=Json::object();
                if(mode=="tool-enabled-type") server["session"]["tools"][0]["enabled"]="true";
                if(mode=="enabled-type") server["session"]["enabled"]="true";
                if(mode=="status-type") server["session"]["status"]=nullptr;
                if(mode=="unknown-status") server["session"]["status"]="unknown";
                if(mode=="resolved-type") resolved="true";
                if(mode=="wrong-transport") server["type"]="http";
            }
            Json servers=Json::array({server});
            if(mode=="external") servers.push_back({{"name","external_server"}});
            if(inventoryPolls>=4 && mode=="missing-server") servers=Json::array();
            if(inventoryPolls>=4 && mode=="duplicate") servers.push_back(server);
            result={{"result",{{"servers",servers},{"sessionMcpResolved",resolved}}}};
        }
        else if(method=="thread/start" || method=="thread/resume") {
            const auto& params=j.at("params");const auto& config=params.at("config");
            require(params.at("approvalPolicy")=="never" && params.at("sandbox")=="danger-full-access","Codex session is not full access without approvals");
            require(config.size()==1 && !config.contains("features.shell_tool"),"Codex native config overridden");
            require(text(params,"developerInstructions").find(kPrefabAiRules)!=std::string::npos,"built-in rules missing");
            const auto& server=config.at("mcp_servers.prefab_editor");
            require(server.at("default_tools_approval_mode")=="approve" && !server.contains("tools"),"Codex approval still depends on a partial tool list");
            resumed=method=="thread/resume";result={{"thread",{{"id","fixture-session"}}}};
        }
        else if(method=="session/new" || method=="session/load") {
            const auto& meta=j.at("params").at("_meta");
            require(meta.at("yoloMode")==!plan,"Grok initial mode approvals incorrect");
            require(!meta.contains("agentProfile") && !meta.contains("x.ai/hooks"),"Grok native profile overridden");
            require(text(meta,"rules").find(kPrefabAiRules)!=std::string::npos,"Grok built-in rules missing");
            resumed=method=="session/load";currentMcp=j["params"]["mcpServers"].empty()?Json::object():j["params"]["mcpServers"][0];result={{"sessionId","fixture-session"}};
            output({{"method","session/update"},{"params",{{"sessionId","fixture-session"},{"update",{{"sessionUpdate","available_commands_update"},{"availableCommands",Json::array({Json{{"name","fixture-skill"},{"description","Fixture ACP command"}}})}}}}}});
        }
        else if(method=="session/set_mode") {
            plan=text(j["params"],"modeId")=="plan";
            if(std::getenv("PREFAB_AI_FIXTURE_MODE_UNSUPPORTED")) {output({{"id",id},{"error",{{"code",-32601},{"message","mode unavailable"}}}});continue;}
            output({{"method","session/update"},{"params",{{"sessionId","fixture-session"},{"update",{{"sessionUpdate","current_mode_update"},{"currentModeId",plan?"plan":"default"}}}}}});
        }
        else if(method=="turn/interrupt") {if (usageOnStop) emitUsage(32000);output({{"id",id},{"result",Json::object()}});codexEnd("interrupted");continue;}
        else if(method=="session/set_config_option" && j.dump().find("reconnect-only")!=std::string::npos) {output({{"id",id},{"error",{{"code",-32601},{"message","fixture requires reconnect"}}}});continue;}
        else if(method=="turn/start" || method=="session/prompt") {
            if(provider==Provider::Codex) plan=text(j["params"]["collaborationMode"],"mode")=="plan";
            if(j.dump().find("[mode-check]")!=std::string::npos) require((j.dump().find("Plan mode:")!=std::string::npos)==plan,"native mode and prompt disagree");
            fixtureAttachments(j);
            if(j.dump().find("[native-command]")!=std::string::npos) require(text(j.at("params").at("prompt").at(0),"text")=="/fixture-skill [native-command]","ACP slash command was prefixed");
            if(j.dump().find("[skill-reference]")!=std::string::npos) {
                bool found=false;
                for(const auto& item:j.at("params").at("input")) if(text(item,"type")=="skill" && text(item,"name")=="fixture-skill" && text(item,"path")=="C:/fixture/SKILL.md") found=true;
                require(found,"native skill reference missing");
            }
            if(j.dump().find("[native-command]")==std::string::npos && !containsTurnInstructions(j)) { std::cerr<<"fixture prompt missing Prefab rules or property-edit instructions"<<std::endl; return 4; }
            if(const char* marker=std::getenv("PREFAB_AI_FIXTURE_PROMPT_MARKER")) std::ofstream(std::filesystem::u8path(marker)).put('1');
            if(provider==Provider::Grok && inventoryPolls<4) {output({{"id",id},{"error",{{"code",-32000},{"message","prompt sent before MCP ready and resolved"}}}});continue;}
            if(j.dump().find("[crash]")!=std::string::npos) return 3;
            if(j.dump().find("[fail]")!=std::string::npos) {output({{"id",id},{"error",{{"code",-32000},{"message","fixture failure"}}}});continue;}
            std::string reply=j.dump().find("[pid]")!=std::string::npos?std::to_string(GetCurrentProcessId()):resumed?"RESUMED":"HELLO";
            if(j.dump().find("[mode-check]")!=std::string::npos) reply=plan?"PLAN":"EXECUTE";
            if (j.dump().find("[context-policy]") != std::string::npos) reply = policyReply(j);
            resumed=true;pendingPrompt=id;turn="fixture-turn-"+std::to_string(++turns);
            if(provider==Provider::Codex) {
                require(j.at("params").at("approvalPolicy")=="never" &&
                    j.at("params").at("sandboxPolicy")==Json{{"type",plan?"readOnly":"dangerFullAccess"}},"Codex turn reverted to restricted permissions");
                output({{"id",id},{"result",{{"turn",{{"id",turn}}}}}});
                if(plan && j.dump().find("[permissions]")!=std::string::npos) {
                    output({{"id","plan-approval"},{"method","item/fileChange/requestApproval"},{"params",Json::object()}});continue;
                }
                fixtureUsage(j);
                if (usageOnStop) continue;
                if(j.dump().find("[hang]")!=std::string::npos) continue;
                if(j.dump().find("[question]")!=std::string::npos) {
                    output({{"id","fixture-question"},{"method","item/tool/requestUserInput"},{"params",{{"questions",Json::array({{{"id","choice"},{"header","Choice"},{"question","Choose one"},{"options",Json::array({{{"label","A"},{"description","First"}}})}}})}}}});continue;
                }
                output({{"method","item/agentMessage/delta"},{"params",{{"itemId","item"},{"delta",reply},{"turnId",turn}}}});
                output({{"method","item/completed"},{"params",{{"turnId",turn},{"item",{{"id","item"},{"type","agentMessage"},{"text",reply}}}}}});
                codexEnd(j.dump().find("[bad-terminal]")!=std::string::npos?"unknown":"completed");continue;
            }
            fixtureUsage(j);
            if (usageOnStop) continue;
            if(j.dump().find("[hang]")!=std::string::npos) continue;
            if(j.dump().find("[permissions]")!=std::string::npos) {
                auto names=permissionTools;names.push_back("bash");names.push_back("prefab_editor_other__tool");
                for(size_t i=0;i<names.size();++i) {
                    const bool allowed=!plan || i<permissionTools.size();const auto name=i<permissionTools.size()?"prefab_editor__"+names[i]:names[i];
                    for(const auto* prefix:{"permission-"}) {
                        const auto key=std::string(prefix)+std::to_string(i);pendingPermissions[key]=allowed;
                        if(std::string(prefix)=="hook-") output({{"id",key},{"method","x.ai/hooks/run"},{"params",{{"input",{{"toolName","use_tool"},{"toolInput",{{"name",name}}}}}}}});
                        else output({{"id",key},{"method","session/request_permission"},{"params",{{"toolCall",{{"title",name},{"kind",i<permissionTools.size()?"read":"execute"},{"rawInput",{{"name",name}}}}},
                            {"options",Json::array({Json{{"kind","allow_once"},{"optionId","allow"}},Json{{"kind","reject_once"},{"optionId","deny"}}})}}}});
                    }
                }
                continue;
            }
            output({{"method","session/update"},{"params",{{"sessionId","fixture-session"},{"update",{{"sessionUpdate","agent_message_chunk"},{"content",{{"type","text"},{"text",reply}}}}}}}});
            result=j.dump().find("[bad-terminal]")!=std::string::npos?Json::object():Json{{"stopReason","end_turn"}};
        }
        output({{"jsonrpc","2.0"},{"id",id},{"result",result}});
    }
    return 0;
}
static std::vector<SessionEvent> collect(AiSession& session,int timeout=10000) {
    auto until=GetTickCount64()+timeout;std::vector<SessionEvent> events;
    while(session.busy() && GetTickCount64()<until) {auto batch=session.drainEvents();events.insert(events.end(),batch.begin(),batch.end());Sleep(5);}
    require(!session.busy(),"test timeout");auto batch=session.drainEvents();events.insert(events.end(),batch.begin(),batch.end());for(const auto& e:events) if(e.kind==EventKind::Error) std::cerr<<"SESSION ERROR "<<e.text<<std::endl;return events;
}
static bool successful(const std::vector<SessionEvent>& e) {for(auto& x:e) if(x.kind==EventKind::Done) return x.payload.value("success",false);return false;}
static std::string response(const std::vector<SessionEvent>& e) {std::string r;for(auto& x:e) if(x.kind==EventKind::Text) r+=x.text;return r;}
static int real(Provider provider,const std::string& self,const std::string& cwd,const std::string& model) {
    AiSession session;EditorBridge bridge;std::string error;require(bridge.start(error),error);
    SessionConfig c;c.provider=provider;c.cwd=cwd;c.documentId="in-memory-test-prefab";c.bridgeExe=self;c.pipeName=bridge.pipeName();c.token=bridge.token();c.effort="low";c.model=model;
    require(session.discover(c,error),error);auto discovery=collect(session,60000);
    for(auto& e:discovery) {if(e.kind==EventKind::Models) std::cout<<"MODELS "<<e.payload.size()<<std::endl;if(e.kind==EventKind::Error)std::cerr<<e.text<<std::endl;}
    require(successful(discovery),"real discovery failed");
    int reads=0,edits=0;std::string name="Original";
    for(int round=0;round<2;++round) {
        if(round) {bridge.stop();require(bridge.start(error),error);c.pipeName=bridge.pipeName();c.token=bridge.token();}
        require(session.start(c,round?u8"请再次读取当前预制信息，并把节点名称改为 SecondTest；仅调用预制工具，不用终端。":u8"这是内存测试预制。请调用 prefab_get_context，然后调用 prefab_apply_operations 将节点名称改为 FirstTest。仅使用这两个工具，最后简短报告。",error),error);
        auto until=GetTickCount64()+240000;bool doneOk=false;
        while(session.busy() && GetTickCount64()<until) {
            while(auto r=bridge.takeRequest()) {
                auto method=text(r->request,"method");Json result;
                if(method=="tools/list") {
                    Json get={{"name","prefab_get_context"},{"description","Read the currently open in-memory prefab and its selected node."},{"inputSchema",Json{{"type","object"},{"properties",Json::object()}}}};
                    Json apply={{"name","prefab_apply_operations"},{"description","Rename the selected test node to the requested name."},{"inputSchema",Json{{"type","object"},{"properties",Json{{"name",Json{{"type","string"}}}}},{"required",{"name"}}}}};
                    result={{"tools",Json::array({get,apply})}};
                }
                else {
                    auto tool=text(r->request["params"],"name");
                    if(tool=="prefab_get_context") {++reads;result={{"documentId",c.documentId},{"selectedNode",0},{"name",name},{"revision",edits}};}
                    else if(tool=="prefab_apply_operations") {++edits;name=text(r->request["params"]["arguments"],"name");result={{"success",true},{"name",name},{"revision",edits}};}
                    else result={{"error","unknown tool"}};
                    result={{"content",Json::array({{{"type","text"},{"text",result.dump()}}})}};
                    std::cout<<"BRIDGE "<<tool<<std::endl;
                }
                r->response.set_value(result);
            }
            for(auto& e:session.drainEvents()) {
                if(e.kind==EventKind::Done) doneOk=e.payload.value("success",false);
                if(e.kind==EventKind::Text || e.kind==EventKind::Status || e.kind==EventKind::Error) std::cout<<"EVENT "<<int(e.kind)<<" "<<e.text<<std::endl;
            }
            Sleep(10);
        }
        if(session.busy()) {bridge.stop();session.cancel();collect(session);throw std::runtime_error("real prompt timeout");}
        for(auto& e:session.drainEvents()) {if(e.kind==EventKind::Done) doneOk=e.payload.value("success",false);if(e.kind==EventKind::Error)std::cerr<<e.text<<std::endl;}
        require(doneOk,"real turn failed");require(name==(round?"SecondTest":"FirstTest"),"model did not apply expected change");
    }
    require(reads>=2 && edits>=2,"real MCP calls missing");std::cout<<"PASS real "<<providerName(provider)<<" reads="<<reads<<" edits="<<edits<<std::endl;return 0;
}
int main(int argc,char** argv) {
    try {
        bool resumed=false;for(int i=1;i<argc;++i) if(std::string(argv[i])=="--resume") resumed=true;
        if(argc>1 && std::string(argv[1])=="--version") {std::cout<<"fixture 1.0"<<std::endl;return 0;}
        if(argc>1 && std::string(argv[1])=="--ai-mcp-stdio") return runMcpStdio(argv[3],argv[5]);
        if(argc>1 && std::string(argv[1])=="mcp") {output(Json::array());return 0;}
        if(argc>2 && std::string(argv[1])=="debug" && std::string(argv[2])=="models") {
            output({{"models",Json::array({Json{{"slug","fixture"},{"apply_patch_tool_type","freeform"},{"shell_type","unified_exec"}},
                Json{{"slug","reconnect-only"},{"apply_patch_tool_type","freeform"},{"shell_type","unified_exec"}}})}});return 0;
        }
        const auto hasArg=[&](const std::string& arg) {for(int i=1;i<argc;++i) if(argv[i]==arg) return true;return false;};
        if(argc>1 && std::string(argv[1])=="-p") {
            bool bypass=false, toolsDisabled=false,plan=false;
            for(int i=1;i+1<argc;++i) {
                if(std::string(argv[i])=="--permission-mode") bypass=std::string(argv[i+1])=="bypassPermissions";
                if(std::string(argv[i])=="--permission-mode") plan=std::string(argv[i+1])=="plan";
                if(std::string(argv[i])=="--tools") toolsDisabled=std::string(argv[i+1]).empty();
            }
            require((bypass || plan) && !toolsDisabled && !hasArg("--strict-mcp-config") && !hasArg("--allowedTools"),"kscc native tools restricted");
            require(hasArg("--append-system-prompt"), "kscc system prompt missing");
            for(int i=1;i+1<argc;++i) if(std::string(argv[i])=="--append-system-prompt") {
                const std::string rules = argv[i+1];
                require(rules.find("ToggleObject")!=std::string::npos && rules.find("prefab_locate_ui_query")!=std::string::npos,"kscc built-in rules missing");
            }
            return fixture(Provider::Kscc,resumed,plan);
        }
        if(hasArg("app-server")) {
            require(!hasArg("-c"),"Codex model catalog was overridden");
            return fixture(Provider::Codex,false);
        }
        for(int i=1;i<argc;++i) if(std::string(argv[i])=="agent") {
            require(hasArg("--no-leader"),"Grok approvals or process isolation incorrect");
            require(!std::getenv("GROK_CLAUDE_SKILLS_ENABLED"),"Grok skill inheritance was overridden");
            return fixture(Provider::Grok,false,!hasArg("--always-approve"));
        }
        wchar_t module[32768];GetModuleFileNameW(nullptr,module,32768);
        const auto self=std::filesystem::path(module).u8string(),cwd=std::filesystem::current_path().u8string();
        if(argc>2 && std::string(argv[1])=="--models") {
            AiSession session;SessionConfig c;c.provider=std::string(argv[2])=="kscc"?Provider::Kscc:std::string(argv[2])=="codex"?Provider::Codex:Provider::Grok;c.cwd=cwd;std::string error;
            require(session.discover(c,error),error);auto events=collect(session,60000);for(const auto& e:events) {if(e.kind==EventKind::Models) output(e.payload);if(e.kind==EventKind::Completions) output(Json{{"completions",e.payload}});}require(successful(events),"model discovery failed");return 0;
        }
        if(argc>2 && std::string(argv[1])=="--real") return real(std::string(argv[2])=="kscc"?Provider::Kscc:std::string(argv[2])=="codex"?Provider::Codex:Provider::Grok,self,cwd,argc>3?argv[3]:"");
        if(argc>1 && std::string(argv[1])=="--wait-clock") {
            AiSession session;std::string error;SessionConfig c;c.provider=Provider::Codex;c.exe=self;c.cwd=cwd;c.documentId="clock";c.bridgeExe=self;c.pipeName="fixture";c.token="fixture-token";
            require(session.start(c,"[hang]",error),error);
            auto until=GetTickCount64()+5000;while(!session.connected() && session.busy() && GetTickCount64()<until) Sleep(5);
            require(session.connected(),"clock fixture did not connect");session.setWaitingForUser(true);
            for(int seconds=0;seconds<125;++seconds) {Sleep(1000);require(session.busy(),"approval wait consumed inactivity deadline");}
            session.setWaitingForUser(false);Sleep(200);require(session.busy(),"resuming approval wait immediately expired deadline");
            auto at=GetTickCount64();session.cancel();collect(session);require(GetTickCount64()-at<3000,"approval cancellation unresponsive");
            std::cout<<"PASS 125 second approval watchdog pause and cancellation"<<std::endl;return 0;
        }
        if(argc>1 && std::string(argv[1])!="--mode-tests") return 2;
        require(std::string(kPrefabAiRules).find("prefab_locate_ui_query")!=std::string::npos,"UI query workflow missing in embedded rules");
        int checks=0;
        for(auto provider:{Provider::Kscc,Provider::Codex,Provider::Grok}) {
            std::cout<<"CHECK persistent mode "<<providerName(provider)<<std::endl;
            AiSession session;SessionConfig c;c.provider=provider;c.exe=self;c.cwd=cwd;c.documentId="modes";c.bridgeExe=self;c.pipeName="fixture";c.token="fixture-token";
            std::string error;
            for(auto mode:{InteractionMode::Plan,InteractionMode::Plan,InteractionMode::Execute,InteractionMode::Plan}) {
                c.mode=mode;require(session.start(c,"[mode-check]",error),error);auto events=collect(session);
                require(successful(events) && response(events)==(mode==InteractionMode::Plan?"PLAN":"EXECUTE"),"persistent native mode failed");++checks;
            }
            require(session.disconnect(),"mode disconnect failed");collect(session);
            require(session.start(c,"[mode-check]",error),error);auto events=collect(session);
            require(successful(events) && response(events)=="PLAN","plan lost on resume");++checks;
            require(session.start(c,"[permissions]",error),error);events=collect(session);
            require(successful(events) && response(events)=="PERMISSIONS_OK","plan permission guard failed");++checks;
            require(session.disconnect(),"mode change reconnect failed");collect(session);c.mode=InteractionMode::Execute;
            require(session.start(c,"[mode-check]",error),error);events=collect(session);
            require(successful(events) && response(events)=="EXECUTE","execution mode lost after plan reconnect");++checks;
            if(provider==Provider::Grok) {
                require(session.disconnect(),"failure probe disconnect");collect(session);
                SetEnvironmentVariableW(L"PREFAB_AI_FIXTURE_MODE_UNSUPPORTED",L"1");
                c.mode=InteractionMode::Plan;
                require(session.start(c,"[mode-check]",error),error);events=collect(session);
                SetEnvironmentVariableW(L"PREFAB_AI_FIXTURE_MODE_UNSUPPORTED",nullptr);
                require(!successful(events) && response(events).empty(),"unsupported plan silently executed");++checks;
            }

        }

        if(argc>1 && std::string(argv[1])=="--mode-tests") {std::cout<<"PASS "<<checks<<" mode protocol checks\n";return 0;}
        {
            // An intercepted download or a wrong-platform install must be reported
            // with the offending path instead of surfacing as Windows error 193.
            std::string error;
            const auto pagePath=std::filesystem::temp_directory_path()/"prefab-ai-session-page.exe";
            { std::ofstream out(pagePath, std::ios::binary); out<<"<!DOCTYPE html><html></html>"; }
            AiSession broken;SessionConfig bad;bad.provider=Provider::Kscc;bad.exe=pagePath.u8string();bad.cwd=cwd;
            require(!broken.discover(bad,error),"Invalid CLI image was accepted");
            require(error.find(u8"网页")!=std::string::npos && error.find("prefab-ai-session-page.exe")!=std::string::npos,
                    "Invalid CLI error does not name the reason and path");
            std::filesystem::remove(pagePath);
            AiSession missing;SessionConfig absent;absent.provider=Provider::Kscc;absent.exe="Z:\\no-such-kscc.exe";absent.cwd=cwd;
            require(!missing.discover(absent,error),"Missing CLI accepted");
            require(error.find("Z:\\no-such-kscc.exe")!=std::string::npos,"Missing CLI error does not name the path");
            checks+=3;
        }
        for(auto provider:{Provider::Kscc,Provider::Codex,Provider::Grok}) {
            std::cout<<"CHECK "<<providerName(provider)<<std::endl;
            AiSession session;std::string error;SessionConfig c;c.provider=provider;c.exe=self;c.cwd=cwd;c.documentId="doc-a";c.bridgeExe=self;c.pipeName="fixture";c.token="fixture-token";
            require(session.discover(c,error),error);auto e=collect(session);require(successful(e),"discovery failed");bool models=false;for(auto& event:e) if(event.kind==EventKind::Models)models=!event.payload.empty();require(models,"models missing");
            bool completions=false;for(const auto& event:e) if(event.kind==EventKind::Completions && !event.payload.value("items",Json::array()).empty()) completions=true;
            require(completions,"native completions missing");checks+=3;
            require(hasProgressPhase(e,"connecting"),"cold connection phase missing"); ++checks;
            require(session.start(c,"edit",error),error);e=collect(session);require(successful(e),"turn failed");require(response(e)=="HELLO","duplicate/missing streaming response");checks+=2;
            PromptContent native;
            if(provider==Provider::Codex) {native.text="$fixture-skill [skill-reference]";native.skills.push_back({"fixture","fixture-skill","","$","C:/fixture/SKILL.md"});}
            else native.text="/fixture-skill [native-command]";
            require(session.start(c,native,error),error);require(successful(collect(session)),"native invocation failed");++checks;
            PromptContent files; files.text = "[attachments]"; files.textFiles.push_back({u8"中文 标注.json", u8"{原始标注\n不要求合法 JSON}"});
            require(session.start(c, files, error), error); require(successful(collect(session)), "text attachment transport failed"); ++checks;
            files.text += "[mixed]"; files.attachments.push_back({"image/png", "aW1hZ2U=", ""});
            if (provider == Provider::Grok) require(!session.start(c, files, error), "Grok silently discarded image");
            else { require(session.start(c, files, error), error); require(successful(collect(session)), "mixed attachment transport failed"); }
            ++checks;
            require(session.start(c,"[progress]",error),error); auto progressEvents=collect(session);
            bool sent=false, started=false, completed=false, failed=false;
            for (const auto& event:progressEvents) if(event.kind==EventKind::Status && event.payload.is_object()) {
                sent |= event.payload.value("phase","")=="waiting_ai";
                if (event.payload.value("phase","")=="tool") {
                    const auto state=event.payload.value("state","");
                    started |= state=="running" || state=="in_progress";
                    completed |= state=="completed"; failed |= state=="error" || state=="failed";
                }
            }
            require(successful(progressEvents) && sent && started && completed && failed,"structured progress phases missing"); checks+=5;
            for (const auto& scenario : std::vector<std::pair<std::string, int64_t>>{{"[usage]", 32000}, {"[usage-stale]", 32000}, {"[usage-shrink]", 8000}}) {
                require(session.start(c, scenario.first, error), error);
                auto usageEvents = collect(session); require(successful(usageEvents), "usage fixture turn failed");
                ContextUsage latest; int reports = 0;
                for (const auto& event : usageEvents) if (event.kind == EventKind::Usage) {
                    latest = ContextUsage::fromJson(event.payload); ++reports;
                    require(latest.used && *latest.used <= 32000, "foreign session or stale turn usage leaked");
                }
                require(reports > 0 && latest.used == scenario.second && latest.capacity == 128000, "usage event missing or accumulated");
                checks += 2;
            }
            require(session.start(c, "[usage-stop]", error), error);
            auto usageReady = GetTickCount64() + 3000;
            while (!session.connected() && session.busy() && GetTickCount64() < usageReady) Sleep(5);
            Sleep(150); session.cancel();
            auto cancelledUsage = collect(session); ContextUsage stoppedUsage;
            for (const auto& event : cancelledUsage) if (event.kind == EventKind::Usage) stoppedUsage = ContextUsage::fromJson(event.payload);
            require(!successful(cancelledUsage) && stoppedUsage.used == 32000 && stoppedUsage.capacity == 128000, "terminal drain discarded final usage");
            ++checks;
            if(provider!=Provider::Codex) {
                require(session.start(c,"[permissions]",error),error);auto permissions=collect(session);
                require(successful(permissions) && response(permissions)=="PERMISSIONS_OK","editor tool permissions were not automatically granted");++checks;
            }
            for (const auto& event : e) if (event.kind == EventKind::Done) {
                const auto& metrics = event.payload.at("performance");
                require(metrics["workerMs"].get<double>() >= metrics["setupMs"].get<double>(), "invalid session timing");
                require(metrics.contains("firstSignalMs") && metrics["phases"].is_array(), "missing first response/setup metrics");
            }
            for (bool provided : {true, false}) {
                c.initialContextProvided = provided;
                require(session.start(c,"[context-policy]",error),error); e=collect(session);
                require(successful(e) && response(e) == (provided ? "CONTEXT_PROVIDED" : "CONTEXT_OMITTED"), "initial context policy incorrect");
                for (const auto& event : e) if (event.kind == EventKind::Done)
                    require(event.payload["performance"]["connectionReused"] == true, "warm turn unexpectedly restarted CLI");
            }
            checks += 5;
            std::string pid;
            for(int round=0;round<3;++round) {
                c.turnId="reuse-"+std::to_string(round);
                require(session.start(c,"[pid]",error),error);e=collect(session);
                require(successful(e) && session.connected(),"persistent connection missing");
                if(round==0) pid=response(e); else require(response(e)==pid,"CLI process restarted between turns");
                for(const auto& event:e) require(event.turnId==c.turnId,"event turn isolation lost");
            }
            checks+=3;
            auto disconnectAt=GetTickCount64();require(session.disconnect(),"idle disconnect rejected");
            require(GetTickCount64()-disconnectAt<250,"idle disconnect blocked caller");collect(session);require(!session.connected(),"idle disconnect left process alive");
            require(session.start(c,"continue",error),error);e=collect(session);require(successful(e)&&response(e)=="RESUMED","disconnect discarded resume ID");
            require(hasProgressPhase(e,"reconnecting"),"resume connection phase missing"); ++checks;
            require(session.start(c,"[pid]",error),error);pid=response(collect(session));checks+=3;
            HANDLE idle=OpenProcess(PROCESS_TERMINATE|SYNCHRONIZE,FALSE,DWORD(std::stoul(pid)));
            require(idle!=nullptr,"cannot terminate idle fixture");TerminateProcess(idle,3);WaitForSingleObject(idle,3000);CloseHandle(idle);
            require(!session.connected(),"idle process exit not detected");
            require(session.start(c,"[pid]",error),error);e=collect(session);require(successful(e)&&response(e)!=pid,"idle reconnect failed");pid=response(e);checks+=2;
            c.model="reconnect-only";require(session.start(c,"[pid]",error),error);e=collect(session);
            require(successful(e),"model switch failed");
            require(provider==Provider::Codex?response(e)==pid:response(e)!=pid,"model switch reconnect policy failed");
            require(session.start(c,"continue",error),error);e=collect(session);require(successful(e)&&response(e)=="RESUMED","model switch lost conversation");checks+=2;
            c.token="new-bridge-token";require(session.start(c,"continue",error),error);e=collect(session);require(successful(e)&&response(e)=="RESUMED","session did not resume");++checks;
            c.documentId="doc-b";require(session.start(c,"edit",error),error);e=collect(session);require(successful(e)&&response(e)=="HELLO","session leaked across documents");++checks;
            require(session.start(c,"[fail]",error),error);e=collect(session);require(!successful(e),"error was reported as success");++checks;
            if(provider!=Provider::Kscc) {require(session.start(c,"[bad-terminal]",error),error);e=collect(session);require(!successful(e),"unknown terminal marked successful");++checks;}
            require(session.start(c,"[hang]",error),error);require(!session.start(c,"concurrent",error),"concurrent task accepted");
            auto readyUntil=GetTickCount64()+5000;while(!session.connected() && session.busy() && GetTickCount64()<readyUntil) Sleep(5);
            require(session.connected(),"hanging turn never connected");
            require(!session.disconnect(),"busy disconnect accepted");session.setWaitingForUser(true);Sleep(25);session.cancel();e=collect(session);require(!successful(e),"cancelled turn marked successful");checks+=3;
            require(session.connected(),"cancellation destroyed a healthy connection");
            require(session.start(c,"[hang]",error),error);Sleep(150);auto completeAt=GetTickCount64();session.finishEditing();e=collect(session);
            require(successful(e) && GetTickCount64()-completeAt<5000,"editor completion blocked or became cancellation");
            for(const auto& event:e) if(event.kind==EventKind::Done) require(event.payload.value("editorFinished",false) && !event.payload.value("cancelled",true),"completion reason lost");
            require(response(e).empty(),"completion generated a report");checks+=3;
            require(session.connected(),"finishEditing destroyed a healthy connection");
            require(session.start(c,"continue",error),error);e=collect(session);require(successful(e) && response(e)=="RESUMED","completion broke next turn resume");++checks;
            require(session.start(c,"[crash]",error),error);e=collect(session);require(!successful(e) && !session.connected(),"crash not reported");
            require(session.start(c,"continue",error),error);e=collect(session);require(successful(e)&&response(e)=="RESUMED","crash recovery lost session");checks+=2;
            c.cwd=std::filesystem::u8path(self).parent_path().u8string();
            require(session.start(c,"edit",error),error);e=collect(session);require(successful(e)&&response(e)=="HELLO","session leaked across cwd");c.cwd=cwd;
            require(session.start(c,"continue",error),error);e=collect(session);require(successful(e)&&response(e)=="RESUMED","original cwd did not resume");checks+=2;
            {
                auto blank = c;
                blank.documentId.clear();
                blank.conversationId = "blank-chat";
                require(!session.start(blank, "", error), "empty prompt accepted");
                blank.pipeName.clear();
                require(!session.start(blank, "edit", error), "missing bridge accepted");
                blank.pipeName = c.pipeName;
                require(session.start(blank, "edit", error), error);
                e = collect(session);
                require(successful(e) && response(e) == "HELLO", "blank tab failed to start a fresh chat");
                blank.documentId = "new-prefab";
                require(session.disconnect(), "cannot disconnect blank chat");
                collect(session);
                require(session.start(blank, "continue", error), error);
                e = collect(session);
                require(successful(e) && response(e) == "RESUMED", "new prefab lost blank chat");
                blank.documentId.clear();
                blank.conversationId = "other-blank-chat";
                require(session.start(blank, "edit", error), error);
                e = collect(session);
                require(successful(e) && response(e) == "HELLO", "conversation leaked across blank tabs");
                checks += 5;
            }
            if(provider==Provider::Codex) {
                for(bool stop:{false,true}) {
                    c.turnId=stop?"question-cancel":"question-answer";
                    require(session.start(c,"[question]",error),error);
                    std::string questionId;auto until=GetTickCount64()+5000;
                    while(questionId.empty() && session.busy() && GetTickCount64()<until) {
                        for(const auto& event:session.drainEvents()) if(event.kind==EventKind::Question) {
                            require(event.turnId==c.turnId,"question assigned to wrong turn");questionId=event.payload.value("requestId","");
                        }
                        Sleep(5);
                    }
                    require(!questionId.empty(),"question missing");
                    require(!session.replyQuestion("stale",Json::object()),"stale answer accepted");
                    if(stop) session.cancel();
                    else require(session.replyQuestion(questionId,Json{{"choice",{{"answers",{"A"}}}}}),"answer rejected");
                    e=collect(session);require(stop?!successful(e):successful(e)&&response(e)=="ANSWERED","question result incorrect");
                    require(!session.replyQuestion(questionId,Json::object()),"late answer accepted");
                }
                checks+=4;
            }
        }
        {
            AiSession session;SessionConfig c;c.provider=Provider::Kscc;c.exe=self;c.cwd=cwd;c.documentId="reset-test";c.bridgeExe=self;c.pipeName="fixture";c.token="fixture-token";std::string error;
            require(session.start(c,"/clear",error),error);const auto events=collect(session);
            require(successful(events) && response(events)=="CLEARED","explicit native reset rejected new session identity");++checks;
        }
        for(const auto& scenario:std::vector<std::pair<std::string,std::string>>{
            {"metadata",""},{"omitted-command",""},
            {"command-mismatch",u8"不匹配"},{"args-mismatch",u8"不匹配"},{"empty-args",u8"不匹配"},
            {"command-type",u8"协议不兼容"},{"args-type",u8"协议不兼容"},{"arg-type",u8"协议不兼容"},
            {"disabled",u8"已禁用"},{"unavailable",u8"不可用"},
            {"missing-tool",u8"未提供已启用"},{"disabled-tool",u8"未提供已启用"},
            {"tools-type",u8"协议不兼容"},{"tool-enabled-type",u8"协议不兼容"},
            {"enabled-type",u8"协议不兼容"},{"status-type",u8"协议不兼容"},
            {"unknown-status",u8"协议不兼容"},{"resolved-type",u8"协议不兼容"},
            {"wrong-transport",u8"协议不兼容"},{"duplicate",u8"协议不兼容"},
            {"missing-server",u8"没有连接"},{"external",""},{"timeout",u8"连接超时"}}) {
            std::cout<<"CHECK Grok inventory "<<scenario.first<<std::endl;
            AiSession session;std::string error;SessionConfig c;c.provider=Provider::Grok;c.exe=self;c.cwd=cwd;c.documentId="guard-test";c.bridgeExe=self;c.pipeName="fixture";c.token="fixture-token";
            auto marker=std::filesystem::temp_directory_path()/("prefab-ai-guard-"+std::to_string(GetCurrentProcessId())+".marker");std::error_code ec;std::filesystem::remove(marker,ec);
            SetEnvironmentVariableA("PREFAB_AI_FIXTURE_GROK_INVENTORY",scenario.first.c_str());SetEnvironmentVariableW(L"PREFAB_AI_FIXTURE_PROMPT_MARKER",marker.c_str());
            const auto at=GetTickCount64();require(session.start(c,"check inventory",error),error);auto e=collect(session,45000);
            SetEnvironmentVariableW(L"PREFAB_AI_FIXTURE_GROK_INVENTORY",nullptr);SetEnvironmentVariableW(L"PREFAB_AI_FIXTURE_PROMPT_MARKER",nullptr);
            const bool expectedSuccess=scenario.second.empty();
            require(successful(e)==expectedSuccess,"unexpected Grok inventory result: "+scenario.first);
            require(std::filesystem::exists(marker)==expectedSuccess,"Grok prompt gate failed: "+scenario.first);
            if(!expectedSuccess) {
                bool diagnostic=false;
                for(const auto& event:e) if(event.kind==EventKind::Error && event.text.find(scenario.second)!=std::string::npos) diagnostic=true;
                require(diagnostic,"incorrect Grok inventory diagnostic: "+scenario.first);
            }
            if(scenario.first=="timeout") require(GetTickCount64()-at>=40000 && GetTickCount64()-at<44000,"MCP readiness timeout changed");
            std::filesystem::remove(marker,ec);checks+=3;
        }
        std::cout<<"PASS "<<checks<<" provider protocol checks"<<std::endl;return 0;
    } catch(const std::exception& e) {std::cerr<<"FAIL "<<e.what()<<std::endl;return 1;}
}
