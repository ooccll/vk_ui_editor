// Production AiSession with an isolated native skill and external MCP supplied by the runner.
#include "ai_session.h"
#include "ai_transport.h"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
using namespace prefab_ai;
int main(int argc,char** argv) {
    if(argc>1 && std::string(argv[1])=="--ai-mcp-stdio") return runMcpStdio(argv[3],argv[5]);
    try {
        const bool nativeCommand=argc>2 && std::string(argv[1])=="--command";
        const auto cwd=std::filesystem::current_path();
        AiSession session;EditorBridge bridge;std::string error;
        if(!bridge.start(error)) throw std::runtime_error(error);
        wchar_t module[32768];GetModuleFileNameW(nullptr,module,32768);
        SessionConfig config;config.provider=nativeCommand?Provider::Kscc:Provider::Codex;config.cwd=cwd.u8string();config.documentId="native-integration";
        config.bridgeExe=std::filesystem::path(module).u8string();config.pipeName=bridge.pipeName();config.token=bridge.token();
        config.initialContextProvided=true;config.effort="low";
        PromptContent prompt;
        prompt.text="$prefab-native-probe Execute this skill, then call the external native_probe_echo MCP tool. Include its exact result in your final response. This is an isolated integration test; do not edit any Prefab or unrelated file.";
        prompt.skills.push_back({"probe","prefab-native-probe","","$",(cwd/".agents"/"skills"/"prefab-native-probe"/"SKILL.md").u8string()});
        if(nativeCommand) {prompt.text=argv[2];prompt.skills.clear();}
        if(!session.start(config,prompt,error)) throw std::runtime_error(error);
        bool success=false;std::string response;
        const auto deadline=GetTickCount64()+180000;
        while(session.busy() && GetTickCount64()<deadline) {
            while(auto request=bridge.takeRequest()) {
                Json reply;
                if(request->request.value("method","")=="tools/list") reply={{"tools",Json::array({Json{{"name","prefab_get_context"},{"description","Get editor context"},{"inputSchema",{{"type","object"},{"properties",Json::object()}}}}})}};
                else reply={{"content",Json::array({Json{{"type","text"},{"text","No Prefab is open. Only run the isolated native skill and external MCP probe."}}})}};
                request->response.set_value(reply);
            }
            for(const auto& event:session.drainEvents()) {
                if(event.kind==EventKind::Text) response+=event.text;
                if(event.kind==EventKind::Done) success=event.payload.value("success",false);
                if(event.kind==EventKind::Error) std::cerr<<event.text<<'\n';
            }
            Sleep(10);
        }
        if(session.busy()) {session.cancel();throw std::runtime_error("native integration timeout");}
        for(const auto& event:session.drainEvents()) {
            if(event.kind==EventKind::Text) response+=event.text;
            if(event.kind==EventKind::Done) success=event.payload.value("success",false);
            if(event.kind==EventKind::Error) std::cerr<<event.text<<'\n';
        }
        if(nativeCommand) {if(!success || response.empty()) throw std::runtime_error("native command failed");std::cout<<"PASS native kscc command without appended arguments\n";return 0;}
        std::ifstream expected(cwd/"expected.txt");std::string marker;std::getline(expected,marker);
        if(!success || marker.empty() || response.find(marker)==std::string::npos || !std::filesystem::exists(cwd/"skill-ran.txt") || !std::filesystem::exists(cwd/"mcp-called.txt"))
            throw std::runtime_error("native skill execution or external MCP result missing");
        std::cout<<"PASS real Codex native skill script and external MCP result\n";
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
