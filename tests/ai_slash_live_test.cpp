// Opt-in: run from an isolated tests/out directory with .agents/skills/prefab-slash-probe/SKILL.md.
#include "ai_session.h"
#include "ai_transport.h"
#include <windows.h>
#include <filesystem>
#include <iostream>
#include <thread>
using namespace prefab_ai;
static std::string get(const Json& j,const char* key) {return j.value(key,std::string());}
int main(int argc,char** argv) {try {
    if(argc>5 && std::string(argv[1])=="--ai-mcp-stdio") return runMcpStdio(argv[3],argv[5]);
    if(argc!=3)return 2;
    wchar_t module[32768]{};GetModuleFileNameW(nullptr,module,32768);
    EditorBridge bridge;std::string error;if(!bridge.start(error))throw std::runtime_error(error);
    SessionConfig c;c.provider=std::string(argv[1])=="kscc"?Provider::Kscc:std::string(argv[1])=="codex"?Provider::Codex:Provider::Grok;
    c.cwd=std::filesystem::current_path().u8string();c.bridgeExe=std::filesystem::path(module).u8string();c.pipeName=bridge.pipeName();c.token=bridge.token();c.documentId="slash-isolated";
    AiSession session;std::vector<Completion> catalog;std::string reply;bool success=false;
    auto collect=[&](bool requireSuccess=true) {
        reply.clear();success=false;const auto deadline=GetTickCount64()+150000;
        do {
            while(auto r=bridge.takeRequest()) {
                Json result;
                if(get(r->request,"method")=="tools/list") result={{"tools",Json::array({Json{{"name","prefab_get_context"},{"description","Read isolated test context"},
                    {"inputSchema",{{"type","object"},{"properties",Json::object()}}},{"annotations",{{"readOnlyHint",true}}}}})}};
                else result={{"content",Json::array({Json{{"type","text"},{"text",Json{{"documentId","slash-isolated"},{"mode",modeName(c.mode)},{"permission",c.mode==InteractionMode::Plan?"readOnly":"autoEdit"},{"hasDocument",false}}.dump()}}})}};
                r->response.set_value(result);
            }
            for(const auto& e:session.drainEvents()) {
                if(e.kind==EventKind::Text)reply+=e.text;
                if(e.kind==EventKind::Error)std::cerr<<e.text<<std::endl;
                if(e.kind==EventKind::Done)success=e.payload.value("success",false);
                if(e.kind==EventKind::Completions && e.payload.contains("items")) {catalog.clear();for(const auto& i:e.payload["items"])catalog.push_back(completionFromJson(i));}
            }
            if(!session.busy())break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while(GetTickCount64()<deadline);
        if(session.busy()) {session.cancel();throw std::runtime_error("live test timed out");}
        for(const auto& e:session.drainEvents()) {if(e.kind==EventKind::Done)success=e.payload.value("success",false);if(e.kind==EventKind::Text)reply+=e.text;}
        if(requireSuccess && !success)throw std::runtime_error("live CLI request failed");
    };
    if(!session.discover(c,error))throw std::runtime_error(error);collect();
    Completion skill;bool found=false;
    for(const auto& item:catalog)if(item.name=="prefab-slash-probe" && item.isSkill()) {skill=item;found=true;break;}
    if(!found)throw std::runtime_error("native probe Skill not discovered/classified");
    for(const auto mode:{InteractionMode::Plan,InteractionMode::Execute,InteractionMode::Plan}) {
        if(mode==InteractionMode::Execute) {if(!session.disconnect())throw std::runtime_error("disconnect failed");collect(false);}
        c.mode=mode;c.turnId=std::string(modeName(mode))+std::to_string(GetTickCount64());
        PromptContent prompt;
        if(!resolveSkills("/skill:prefab-slash-probe Reply only with the skill's marker and your current mode. Do not edit anything or run commands.",catalog,{skill},c.provider==Provider::Codex,prompt.text,prompt.skills,error))throw std::runtime_error(error);
        if(!session.start(c,prompt,error))throw std::runtime_error(error);collect();
        const auto expected=mode==InteractionMode::Plan?"PLAN":"EXECUTE";
        if(reply.find(argv[2])==std::string::npos || reply.find(expected)==std::string::npos) {std::cerr<<"Unexpected reply: "<<reply<<std::endl;throw std::runtime_error("skill marker or native mode missing");}
        std::cout<<"PASS "<<providerName(c.provider)<<" "<<expected<<" native Skill marker"<<std::endl;
    }
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<std::endl;return 1;}}
