// Opt-in live CLI acceptance: isolated on-disk fixture, production in-memory editor and MCP bridge.
#include "ai_session.h"
#include "ai_transport.h"
#include "editor_commands.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <iostream>
#include <stdexcept>

using namespace prefab_ai;
namespace {
void require(bool ok, const std::string& reason) { if (!ok) throw std::runtime_error(reason); }
std::string redact(std::string text, const std::vector<std::string>& secrets) {
    for (const auto& secret : secrets) if (!secret.empty()) {
        size_t at = 0;
        while ((at = text.find(secret, at)) != std::string::npos) { text.replace(at, secret.size(), "[REDACTED]"); at += 10; }
    }
    return text;
}
std::string read(const fs::path& path) {
    std::string bytes, error; require(readFileBin(path, bytes, error), error); return bytes;
}
DWORD childCliPid(const std::string& executable) {
    const auto filename=fs::u8path(executable).filename().wstring();
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snapshot==INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry{};entry.dwSize=sizeof(entry);DWORD found=0;
    if(Process32FirstW(snapshot,&entry)) do {
        if(entry.th32ParentProcessID==GetCurrentProcessId() && _wcsicmp(entry.szExeFile,filename.c_str())==0) {found=entry.th32ProcessID;break;}
    } while(Process32NextW(snapshot,&entry));
    CloseHandle(snapshot);return found;
}
}
int main(int argc, char** argv) {
    ordered_json report = {{"success", false}, {"rounds", ordered_json::array()}};
    fs::path reportPath;
    std::vector<std::string> secrets;
    try {
        std::string providerName = "kscc", model, effort, executable, pipe, token;
        bool stdio = false, discussion = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--ai-mcp-stdio") stdio = true;
            else if(arg=="--discussion") discussion=true;
            else if (i + 1 < argc && arg == "--ai-pipe") pipe = argv[++i];
            else if (i + 1 < argc && arg == "--ai-token") token = argv[++i];
            else if (i + 1 < argc && arg == "--provider") providerName = argv[++i];
            else if (i + 1 < argc && arg == "--model") model = argv[++i];
            else if (i + 1 < argc && arg == "--effort") effort = argv[++i];
            else if (i + 1 < argc && arg == "--exe") executable = argv[++i];
            else throw std::runtime_error("Usage: --provider kscc|codex|grok [--model ID] [--effort LEVEL] [--exe PATH] [--discussion]");
        }
        if (stdio) return runMcpStdio(pipe, token);
        require(providerName == "kscc" || providerName == "codex" || providerName == "grok", "Unknown provider");
        const auto provider = providerName == "kscc" ? Provider::Kscc : providerName == "codex" ? Provider::Codex : Provider::Grok;
        const auto fixtureDirectory = fs::absolute(u8path("tests/out/ai_editor_live/" + providerName + "/assets/Prefab"));
        fs::create_directories(fixtureDirectory);
        const auto fixture = fixtureDirectory / u8path(u8"测试.prefab");
        reportPath = fixtureDirectory.parent_path().parent_path() / "report.json";
        report["provider"] = providerName; report["model"] = model; report["effort"] = effort;
        report["fixture"] = fixture.u8string();
        inspector::EditDocument initial;
        initial.createEmpty();
        int label = -1;
        require(initial.addComponent(1, "cc.Label", &label).empty(), "Cannot create fixture Label");
        require(initial.set(label, "/_string", "Original").empty(), "Cannot initialize fixture Label");
        require(initial.saveAs(fixture, true).empty(), "Cannot write isolated fixture");
        const auto sourceBytes = read(fixture);
        auto document = std::make_shared<inspector::EditDocument>();
        require(document->load(fixture).empty(), "Cannot load fixture");
        const auto original = document->doc.arr;
        EditorCommands commands;
        commands.bind(document, {1}, fixtureDirectory.u8string());
        EditorBridge bridge;
        AiSession session;
        SessionConfig config;
        config.provider = provider; config.exe = executable; config.model = model; config.effort = effort;
        if(config.exe.empty()) config.exe=findProviderExecutable(provider);
        config.cwd = fixtureDirectory.u8string(); config.documentId = document->identity();
        wchar_t module[32768]{}; require(GetModuleFileNameW(nullptr, module, 32768) != 0, "Cannot locate test worker");
        config.bridgeExe = fs::path(module).u8string();
        std::string bridgeError;require(bridge.start(bridgeError),bridgeError);
        config.pipeName=bridge.pipeName();config.token=bridge.token();secrets.push_back(config.token);
        int changedBatches = 0;
        DWORD persistentPid=0;
        for (int round = 1; round <= (discussion?3:2); ++round) {
            std::string error;
            commands.bind(document, {1}, fixtureDirectory.u8string());
            config.turnId="live-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(round);
            config.readOnlyTurn=round==3;
            commands.configureTurn(config.turnId,round==3?WorkMode::Discuss:WorkMode::Execute,round==3?Permission::ReadOnly:Permission::AutoEdit);
            config.instructions="本轮每次工具调用都必须携带 turnId="+config.turnId+"。仅当前轮标识有效。";
            const auto roundStartDocument=document->doc.arr;
            const std::string instructions = round == 1 ?
                u8"第一轮：先调用 prefab_get_context、prefab_get_tree 和 prefab_get_properties 读取当前节点与属性。"
                u8"将根节点的 cc.Label 文字准确设置为 AI_TEST_第一轮；根节点 /@position 设置为 {\"x\":37,\"y\":0,\"z\":0}；"
                u8"在根节点下创建一个名为 AI_CHILD 的子节点。最后一批设置 finishEditing=true，三项都完成后结束编辑，不生成报告。" : round==2 ?
                u8"第二轮（接着上一轮同一文档）：重新调用 prefab_get_context 和 prefab_get_tree 取得最新 revision 和 token。"
                u8"把根节点 cc.Label 的文字改为 AI_TEST_第二轮；把上一轮创建的 AI_CHILD 节点重命名为 AI_CHILD_DONE。"
                u8"保持根节点 X=37，不要创建重复子节点。最后一批设置 finishEditing=true，两项完成后结束编辑，不生成报告。" :
                u8"第三轮是只读讨论：读取最新上下文和相关属性，简短说明根节点文字、位置及子节点名，并在回复中包含 AI_READONLY_OK。不要修改内容，不要调用 prefab_finish_editing，请正常完整回复。";
            const auto prompt = std::string(u8"这是隔离测试Prefab。仅使用 prefab_editor MCP 工具编辑内存，不要使用命令行、文件或保存工具。") +
                u8"写入必须调用 prefab_apply_operations，documentId/expectedRevision 来自最新上下文，每次用新 requestId。"
                u8"对象引用必须为 {id,token}。set_property 使用 object/path/value，create_node 使用 parent/name。"
                u8"Label文字路径为 /_string，节点名字路径为 /_name。根节点 id=1，Label组件 id=" + std::to_string(label) + ". " + instructions;
            auto roundReport = ordered_json{{"round", round}, {"prompt", prompt}, {"calls", ordered_json::array()},
                {"events", ordered_json::array()}, {"success", false}};
            const auto startedAt = GetTickCount64();
            require(session.start(config, prompt, error), error);
            bool gotDone = false, doneOk = false, completionSent = false;
            std::string assistantText;
            std::shared_ptr<BridgeRequest> completionReply;
            ULONGLONG editingFinishedAt = 0;
            auto events = [&] {
                for (const auto& event : session.drainEvents()) {
                    require(event.turnId==config.turnId,"Received an event from another turn");
                    roundReport["events"].push_back({{"kind", int(event.kind)}, {"text", redact(event.text, secrets)}, {"turnId", event.turnId}});
                    if(event.kind==EventKind::Text) assistantText+=event.text;
                    if (event.kind == EventKind::Done) { gotDone = true; doneOk = event.payload.value("success", false); }
                    if (event.kind == EventKind::Error) std::cout << "ERROR " << redact(event.text, secrets) << std::endl;
                }
            };
            while (session.busy() && GetTickCount64() - startedAt < 180000) {
                if (completionReply && !completionSent && (completionReply->responseDelivered || completionReply->cancelled || GetTickCount64() - editingFinishedAt >= 3000)) {
                    session.finishEditing(); completionSent = true;
                }
                while (auto request = bridge.takeRequest()) {
                    ordered_json response;
                    const auto method = request->request.value("method", "");
                    if (request->cancelled) response = {{"isError", true}, {"content", {{{"type", "text"}, {"text", "Request cancelled"}}}}};
                    else if (method == "tools/list") response = {{"tools", editorToolSchemas()}};
                    else if (method == "tools/call") {
                        const auto& params = request->request.at("params");
                        const auto tool = params.at("name").get<std::string>();
                        const auto args = params.value("arguments", ordered_json::object());
                        const auto beforeRevision = document->revision;
                        const auto result = commands.call(tool, args);
                        if (document->revision != beforeRevision) ++changedBatches;
                        roundReport["calls"].push_back({{"tool", tool}, {"arguments", args}, {"result", result},
                            {"acceptedEdit", document->revision != beforeRevision}});
                        std::cout << "ROUND " << round << " TOOL " << tool << " ok=" << result.value("ok", false)
                                  << " revision=" << document->revision << std::endl;
                        response = {{"isError", !result.value("ok", false)}, {"content", {{{"type", "text"}, {"text", result.dump()}}}}};
                    } else response = {{"isError", true}, {"content", {{{"type", "text"}, {"text", "Unsupported method"}}}}};
                    try { request->response.set_value(std::move(response)); } catch (const std::future_error&) {}
                    if (commands.editingFinished() && !completionReply) { completionReply = request; editingFinishedAt = GetTickCount64(); }
                }
                events(); Sleep(10);
            }
            if (session.busy()) {
                session.cancel(); bridge.stop();
                const auto cancelDeadline = GetTickCount64() + 8000;
                while (session.busy() && GetTickCount64() < cancelDeadline) { events(); Sleep(10); }
                events(); roundReport["timeout"] = true;
            } else events();
            roundReport["elapsedMs"] = GetTickCount64() - startedAt;
            roundReport["success"] = gotDone && doneOk && !roundReport.value("timeout", false);
            roundReport["editingFinished"] = commands.editingFinished();
            roundReport["completionRequested"] = completionSent;
            roundReport["editingMs"] = editingFinishedAt ? editingFinishedAt - startedAt : 0;
            roundReport["cleanupMs"] = editingFinishedAt ? GetTickCount64() - editingFinishedAt : 0;
            roundReport["summary"] = commands.summary();
            roundReport["connected"]=session.connected();
            roundReport["cliPid"]=childCliPid(config.exe);
            report["rounds"].push_back(roundReport);
            std::string writeError;
            require(writeFileBin(reportPath, redact(report.dump(2), secrets), writeError), writeError);
            require(roundReport["success"].get<bool>(), "Round " + std::to_string(round) + " failed or exceeded 180 seconds");
            require(session.connected(),"Healthy CLI connection was lost after the turn");
            const auto pid=roundReport["cliPid"].get<DWORD>();require(pid!=0,"Cannot locate persistent CLI process");
            if(round==1) persistentPid=pid;else require(pid==persistentPid,"CLI process restarted between live turns");
            if(round==3) {
                require(!commands.editingFinished() && document->doc.arr==roundStartDocument,"Read-only discussion changed or sealed the document");
                require(assistantText.find("AI_READONLY_OK")!=std::string::npos,"Read-only response was interrupted or missing");
            } else require(commands.editingFinished() && editingFinishedAt != 0, "Model did not explicitly finish editing");
            require(read(fixture) == sourceBytes, "Provider changed source file instead of in-memory document");
            require(document->doc.arr[label]["_string"] == (round == 1 ? u8"AI_TEST_第一轮" : u8"AI_TEST_第二轮"), "Label text mismatch");
            require(document->doc.arr[1]["_trs"]["array"][0] == 37, "Root X mismatch");
            const auto children = childIds(document->doc.arr, 1);
            require(children.size() == 1, "Expected exactly one AI child");
            require(document->doc.arr[children[0]]["_name"] == (round == 1 ? "AI_CHILD" : "AI_CHILD_DONE"), "Child name mismatch");
            std::cout << "PASS ROUND " << round << " elapsedMs=" << roundReport["elapsedMs"] << std::endl;
        }
        bridge.stop();
        const auto finalState = document->doc.arr;
        require(document->dirty() && document->canUndo() && changedBatches >= 2, "No undoable AI changes");
        int undoCount = 0;
        while (document->undo()) ++undoCount;
        require(undoCount == changedBatches && document->doc.arr == original && !document->dirty(), "Undo did not restore original document");
        int redoCount = 0;
        while (document->redo()) ++redoCount;
        require(redoCount == undoCount && document->doc.arr == finalState, "Redo did not restore AI result");
        require(read(fixture) == sourceBytes, "Source bytes changed during undo validation");
        report["success"] = true; report["changedBatches"] = changedBatches;
        report["undoCount"] = undoCount; report["sourceUnchanged"] = true; report["finalDocument"] = finalState;
        report["persistentCliPid"]=persistentPid;
        std::string error; require(writeFileBin(reportPath, redact(report.dump(2), secrets), error), error);
        std::cout << "PASS LIVE " << providerName << " rounds=" << (discussion?3:2) << " undo=" << undoCount << " sourceUnchanged=true sameProcess=true" << std::endl;
        return 0;
    } catch (const std::exception& e) {
        const auto error = redact(e.what(), secrets);
        report["error"] = error;
        if (!reportPath.empty()) { std::string ignored; writeFileBin(reportPath, redact(report.dump(2), secrets), ignored); }
        std::cerr << "FAIL LIVE " << error << std::endl; return 1;
    }
}
