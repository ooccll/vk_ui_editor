#include "ai_session.h"
#include "ai_transport.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace prefab_ai;
static void require(bool ok,const std::string& why) {if(!ok) throw std::runtime_error(why);}
static void output(const Json& j) {std::cout<<j.dump()<<std::endl;}
static std::string text(const Json& j,const char* key) {auto i=j.is_object()?j.find(key):j.end();return i!=j.end()&&i->is_string()?i->get<std::string>():"";}
static int fixture(Provider provider,bool resumed) {
    std::string line, turn="fixture-turn";
    Json currentMcp, pendingPrompt;
    int turns=0;
    auto codexEnd=[&](const std::string& status) {output({{"method","turn/completed"},{"params",{{"turn",{{"id",turn},{"status",status}}}}}});};
    while(std::getline(std::cin,line)) {
        auto j=Json::parse(line,nullptr,false);if(j.is_discarded()) continue;
        if(provider==Provider::Kscc) {
            if(text(j,"type")=="control_request") {
                auto subtype=text(j["request"],"subtype");
                if(subtype=="initialize") {
                    Json models=Json::array({Json{{"value","fixture"},{"displayName","Fixture"},{"supportedEffortLevels",{"low","high"}}}});
                    output(Json{{"type","control_response"},{"response",Json{{"subtype","success"},{"request_id",j["request_id"]},{"response",{{"models",models}}}}}});
                }
                if(subtype=="interrupt") output({{"type","result"},{"subtype","success"},{"session_id","fixture-session"}});
            }
            if(text(j,"type")=="user") {
                output({{"type","system"},{"subtype","init"},{"session_id","fixture-session"}});
                if(j.dump().find("[crash]")!=std::string::npos) return 3;
                if(j.dump().find("[hang]")!=std::string::npos) continue;
                if(j.dump().find("[fail]")!=std::string::npos) {output({{"type","result"},{"subtype","error_during_execution"},{"is_error",true},{"result","fixture failure"}});continue;}
                std::string reply=j.dump().find("[pid]")!=std::string::npos?std::to_string(GetCurrentProcessId()):resumed?"RESUMED":"HELLO";
                output({{"type","stream_event"},{"event",{{"type","content_block_delta"},{"delta",{{"type","text_delta"},{"text",reply}}}}}});
                output({{"type","assistant"},{"message",{{"content",Json::array({{{"type","text"},{"text",reply}}})}}}});
                output({{"type","result"},{"subtype","success"},{"session_id","fixture-session"}});resumed=true;
            }
            continue;
        }
        const auto method=text(j,"method");
        if(method=="session/cancel") {output({{"id",pendingPrompt},{"result",{{"stopReason","cancelled"}}}});continue;}
        if(!j.contains("id")) continue;
        auto id=j["id"];Json result=Json::object();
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
        else if(method=="mcpServerStatus/list") result={{"data",Json::array({Json{{"name","prefab_editor"},{"tools",Json{{"prefab_get_context",Json::object()}}}}})}};
        else if(method=="_x.ai/mcp/list") {
            const char* external=std::getenv("PREFAB_AI_FIXTURE_EXTERNAL");
            Json server=currentMcp;server["name"]=external?"external_server":"prefab_editor";
            result={{"result",{{"servers",Json::array({server})},{"sessionMcpResolved",true}}}};
        }
        else if(method=="thread/start" || method=="thread/resume") {resumed=method=="thread/resume";result={{"thread",{{"id","fixture-session"}}}};}
        else if(method=="session/new" || method=="session/load") {resumed=method=="session/load";currentMcp=j["params"]["mcpServers"][0];result={{"sessionId","fixture-session"}};}
        else if(method=="turn/interrupt") {output({{"id",id},{"result",Json::object()}});codexEnd("interrupted");continue;}
        else if(method=="session/set_config_option" && j.dump().find("reconnect-only")!=std::string::npos) {output({{"id",id},{"error",{{"code",-32601},{"message","fixture requires reconnect"}}}});continue;}
        else if(method=="turn/start" || method=="session/prompt") {
            if(const char* marker=std::getenv("PREFAB_AI_FIXTURE_PROMPT_MARKER")) std::ofstream(std::filesystem::u8path(marker)).put('1');
            if(j.dump().find("[crash]")!=std::string::npos) return 3;
            if(j.dump().find("[fail]")!=std::string::npos) {output({{"id",id},{"error",{{"code",-32000},{"message","fixture failure"}}}});continue;}
            std::string reply=j.dump().find("[pid]")!=std::string::npos?std::to_string(GetCurrentProcessId()):resumed?"RESUMED":"HELLO";
            resumed=true;pendingPrompt=id;turn="fixture-turn-"+std::to_string(++turns);
            if(provider==Provider::Codex) {
                output({{"id",id},{"result",{{"turn",{{"id",turn}}}}}});
                if(j.dump().find("[hang]")!=std::string::npos) continue;
                if(j.dump().find("[question]")!=std::string::npos) {
                    output({{"id","fixture-question"},{"method","item/tool/requestUserInput"},{"params",{{"questions",Json::array({{{"id","choice"},{"header","Choice"},{"question","Choose one"},{"options",Json::array({{{"label","A"},{"description","First"}}})}}})}}}});continue;
                }
                output({{"method","item/agentMessage/delta"},{"params",{{"itemId","item"},{"delta",reply},{"turnId",turn}}}});
                output({{"method","item/completed"},{"params",{{"turnId",turn},{"item",{{"id","item"},{"type","agentMessage"},{"text",reply}}}}}});
                codexEnd(j.dump().find("[bad-terminal]")!=std::string::npos?"unknown":"completed");continue;
            }
            if(j.dump().find("[hang]")!=std::string::npos) continue;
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
        if(argc>1 && std::string(argv[1])=="-p") return fixture(Provider::Kscc,resumed);
        if(argc>1 && std::string(argv[1])=="app-server") return fixture(Provider::Codex,false);
        for(int i=1;i<argc;++i) if(std::string(argv[i])=="agent") return fixture(Provider::Grok,false);
        wchar_t module[32768];GetModuleFileNameW(nullptr,module,32768);
        const auto self=std::filesystem::path(module).u8string(),cwd=std::filesystem::current_path().u8string();
        if(argc>2 && std::string(argv[1])=="--models") {
            AiSession session;SessionConfig c;c.provider=std::string(argv[2])=="kscc"?Provider::Kscc:std::string(argv[2])=="codex"?Provider::Codex:Provider::Grok;c.cwd=cwd;std::string error;
            require(session.discover(c,error),error);auto events=collect(session,60000);for(const auto& e:events) if(e.kind==EventKind::Models) output(e.payload);require(successful(events),"model discovery failed");return 0;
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
        if(argc>1) return 2;
        int checks=0;
        for(auto provider:{Provider::Kscc,Provider::Codex,Provider::Grok}) {
            std::cout<<"CHECK "<<providerName(provider)<<std::endl;
            AiSession session;std::string error;SessionConfig c;c.provider=provider;c.exe=self;c.cwd=cwd;c.documentId="doc-a";c.bridgeExe=self;c.pipeName="fixture";c.token="fixture-token";
            require(session.discover(c,error),error);auto e=collect(session);require(successful(e),"discovery failed");bool models=false;for(auto& event:e) if(event.kind==EventKind::Models)models=!event.payload.empty();require(models,"models missing");checks+=2;
            require(session.start(c,"edit",error),error);e=collect(session);require(successful(e),"turn failed");require(response(e)=="HELLO","duplicate/missing streaming response");checks+=2;
            std::string pid;
            for(int round=0;round<3;++round) {
                c.turnId="reuse-"+std::to_string(round);c.readOnlyTurn=true;
                require(session.start(c,"[pid]",error),error);e=collect(session);
                require(successful(e) && session.connected(),"persistent connection missing");
                if(round==0) pid=response(e); else require(response(e)==pid,"CLI process restarted between turns");
                for(const auto& event:e) require(event.turnId==c.turnId,"event turn isolation lost");
            }
            c.readOnlyTurn=false;checks+=3;
            auto disconnectAt=GetTickCount64();require(session.disconnect(),"idle disconnect rejected");
            require(GetTickCount64()-disconnectAt<250,"idle disconnect blocked caller");collect(session);require(!session.connected(),"idle disconnect left process alive");
            require(session.start(c,"continue",error),error);e=collect(session);require(successful(e)&&response(e)=="RESUMED","disconnect discarded resume ID");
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
            require(session.start(c,"[hang]",error),error);require(!session.start(c,"concurrent",error),"concurrent task accepted");Sleep(150);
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
            AiSession session;std::string error;SessionConfig c;c.provider=Provider::Grok;c.exe=self;c.cwd=cwd;c.documentId="guard-test";c.bridgeExe=self;c.pipeName="fixture";c.token="fixture-token";
            auto marker=std::filesystem::temp_directory_path()/L"prefab-ai-guard-prompt.marker";std::error_code ec;std::filesystem::remove(marker,ec);
            SetEnvironmentVariableW(L"PREFAB_AI_FIXTURE_EXTERNAL",L"1");SetEnvironmentVariableW(L"PREFAB_AI_FIXTURE_PROMPT_MARKER",marker.c_str());
            require(session.start(c,"must not reach model",error),error);auto e=collect(session);
            SetEnvironmentVariableW(L"PREFAB_AI_FIXTURE_EXTERNAL",nullptr);SetEnvironmentVariableW(L"PREFAB_AI_FIXTURE_PROMPT_MARKER",nullptr);
            require(!successful(e),"external Grok MCP was accepted");require(!std::filesystem::exists(marker),"Grok prompt sent before MCP isolation verified");checks+=2;
        }
        std::cout<<"PASS "<<checks<<" provider protocol checks"<<std::endl;return 0;
    } catch(const std::exception& e) {std::cerr<<"FAIL "<<e.what()<<std::endl;return 1;}
}
