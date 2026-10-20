#include "ai_transport.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace prefab_ai;
static void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
static std::string utf8(const std::wstring& text) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0'); WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr); return out;
}
static std::wstring wide(const std::string& text) {
    int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(n, L'\0'); MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n); return out;
}
static void writeStdout(const std::string& text) {
    DWORD written = 0; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}
static Json readJson(HiddenProcess& process, DWORD timeout = 5000) {
    std::string text;
    if (process.readLine(text, timeout) != ReadResult::Line)
        throw std::runtime_error("Expected protocol response; exit=" + std::to_string(process.exitCode()) + "; stderr=" + process.takeStderr());
    return Json::parse(text);
}
static void send(HiddenProcess& process, const Json& value) {
    std::string error; require(process.writeLine(value.dump(), error), error.c_str());
}
static std::shared_ptr<BridgeRequest> nextRequest(EditorBridge& bridge) {
    auto deadline = GetTickCount64() + 5000;
    while (GetTickCount64() < deadline) { if (auto request = bridge.takeRequest()) return request; Sleep(2); }
    throw std::runtime_error("Editor did not receive MCP request");
}
static Json initialize(int id = 1) {
    return { {"jsonrpc", "2.0"}, {"id", id}, {"method", "initialize"}, {"params", {{"protocolVersion", "2025-06-18"}, {"capabilities", Json::object()}, {"clientInfo", {{"name", "test"}, {"version", "1"}}}}} };
}

int main(int argc, char** argv) {
    try {
        if (argc > 1) {
            std::string mode(argv[1]);
            if (mode == "--mcp") return runMcpStdio(argv[2], argv[3]);
            if (mode == "--echo") {
                int unicodeCount = 0; LPWSTR* unicodeArgs = CommandLineToArgvW(GetCommandLineW(), &unicodeCount);
                Json arguments = Json::array(); for (int i = 2; i < unicodeCount; ++i) arguments.push_back(utf8(unicodeArgs[i]));
                LocalFree(unicodeArgs);
                writeStdout(Json{{"args", arguments}, {"cwd", std::filesystem::current_path().u8string()},
                                 {"env", std::getenv("PREFAB_AI_TEST_VALUE") ? std::getenv("PREFAB_AI_TEST_VALUE") : ""}}.dump() + "\n");
                std::string line; while (std::getline(std::cin, line)) { if (line == "quit") break; writeStdout(line + "\r\n"); }
                return 7;
            }
            if (mode == "--split") {
                std::string text = Json{{"message", u8"分包测试：你好，世界"}}.dump() + "\r\n{\"final\":true}";
                for (char byte : text) { writeStdout(std::string(1, byte)); Sleep(1); }
                return 0;
            }
            if (mode == "--stderr") {
                std::string flood(65536, 'e'); DWORD written;
                for (int i = 0; i < 40; ++i) WriteFile(GetStdHandle(STD_ERROR_HANDLE), flood.data(), static_cast<DWORD>(flood.size()), &written, nullptr);
                writeStdout("{\"ok\":true}\n"); return 0;
            }
            if (mode == "--oversize") { writeStdout(std::string(33 * 1024 * 1024, 'x')); Sleep(30000); return 0; }
            if (mode == "--empty-flood") { writeStdout(std::string(100000, '\n')); Sleep(30000); return 0; }
            if (mode == "--hang") { Sleep(30000); return 0; }
            if (mode == "--descendant") {
                wchar_t self[32768]; GetModuleFileNameW(nullptr, self, 32768);
                std::wstring command = L"\"" + std::wstring(self) + L"\" --hang";
                STARTUPINFOW startup{}; startup.cb = sizeof(startup); PROCESS_INFORMATION info{};
                require(CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info) != FALSE, "Cannot spawn test descendant");
                writeStdout(Json{{"pid", info.dwProcessId}}.dump() + "\n"); CloseHandle(info.hThread); CloseHandle(info.hProcess); Sleep(30000); return 0;
            }
            return 3;
        }
        wchar_t selfPath[32768], currentPath[32768]; GetModuleFileNameW(nullptr, selfPath, 32768); GetCurrentDirectoryW(32768, currentPath);
        const std::string self = utf8(selfPath), cwd = utf8(currentPath);
        std::string error; int checks = 0;
        {
            HiddenProcess child;
            std::vector<std::string> args{"--echo", "", "with spaces", "trailing\\", "embedded\"quote", "\\\"combo", "&%|^!<>", u8"中文路径"};
            require(child.start(self, args, cwd, {{"PREFAB_AI_TEST_VALUE", "test-value"}}, error), error.c_str());
            Json started = readJson(child);
            require(started["args"] == Json(std::vector<std::string>(args.begin() + 1, args.end())), "Windows argument quoting failed");
            require(started["env"] == "test-value", "Environment override missing");
            require(started["cwd"].get<std::string>() == cwd, "Working directory not respected");
            require(child.writeLine(u8"中文往返", error), error.c_str());
            std::string line; require(child.readLine(line, 5000) == ReadResult::Line && line == u8"中文往返", "UTF-8 stdin/stdout roundtrip failed");
            require(child.writeLine("quit", error), error.c_str());
            for (int i = 0; i < 500 && child.running(); ++i) Sleep(2);
            require(!child.running() && child.exitCode() == 7, "Exit status lost");
            require(child.readLine(line, 5000) == ReadResult::Closed, "EOF not detected"); checks += 6;
        }
        {
            HiddenProcess child; require(child.start(self, {"--split"}, cwd, {}, error), error.c_str());
            require(readJson(child)["message"] == u8"分包测试：你好，世界", "Split UTF-8 line was corrupted");
            require(readJson(child)["final"] == true, "Final unterminated line was dropped"); checks += 2;
        }
        {
            HiddenProcess child; require(child.start(self, {"--stderr"}, cwd, {}, error), error.c_str());
            require(readJson(child)["ok"] == true, "stderr flood blocked stdout");
            auto text = child.takeStderr(); require(!text.empty() && text.size() <= 1024 * 1024, "stderr drain is not bounded"); checks += 2;
        }
        {
            HiddenProcess child; require(child.start(self, {"--oversize"}, cwd, {}, error), error.c_str());
            std::string line; require(child.readLine(line, 10000) == ReadResult::Closed, "Oversized protocol output not terminated");
            require(child.takeStderr().find("limit exceeded") != std::string::npos, "Output limit reason missing"); checks += 2;
        }
        {
            HiddenProcess child; require(child.start(self, {"--descendant"}, cwd, {}, error), error.c_str());
            DWORD pid = readJson(child)["pid"].get<DWORD>(); HANDLE descendant = OpenProcess(SYNCHRONIZE, FALSE, pid);
            require(descendant != nullptr, "Descendant missing before termination");
            auto start = GetTickCount64(); child.terminate();
            require(GetTickCount64() - start < 3000, "Termination blocked");
            require(WaitForSingleObject(descendant, 3000) == WAIT_OBJECT_0, "Descendant survived process-tree termination"); CloseHandle(descendant); checks += 2;
        }
        {
            HiddenProcess child;
            require(!child.start(self, {}, "Z:\\does-not-exist", {}, error) && !error.empty(), "Invalid cwd accepted");
            require(!child.start("unsafe%wrapper.cmd", {}, cwd, {}, error), "Unsafe wrapper path accepted"); checks += 2;
        }
        {
            // A non-PE target must be diagnosed before CreateProcess reports a bare 193.
            const auto directory = std::filesystem::temp_directory_path();
            const auto scriptPath = directory / "prefab-ai-script.exe";
            { std::ofstream out(scriptPath, std::ios::binary); out << "#!/bin/sh\necho hi\n"; }
            HiddenProcess bad;
            require(!bad.start(scriptPath.u8string(), {}, cwd, {}, error), "Script file accepted as executable");
            require(error.find(u8"脚本") != std::string::npos && error.find("prefab-ai-script.exe") != std::string::npos,
                    "Script diagnostic missing or does not name the file");
            const auto emptyPath = directory / "prefab-ai-empty.exe";
            { std::ofstream out(emptyPath, std::ios::binary); }
            require(!bad.start(emptyPath.u8string(), {}, cwd, {}, error) && error.find(u8"0 字节") != std::string::npos,
                    "Truncated executable diagnostic missing");
            const auto elfPath = directory / "prefab-ai-linux.exe";
            { std::ofstream out(elfPath, std::ios::binary); out << "\x7f" "ELF\x02\x01\x01" "payload"; }
            require(!bad.start(elfPath.u8string(), {}, cwd, {}, error) && error.find("Linux") != std::string::npos,
                    "Wrong-platform diagnostic missing");
            const auto pagePath = directory / "prefab-ai-page.exe";
            { std::ofstream out(pagePath, std::ios::binary); out << "<!DOCTYPE html><html></html>"; }
            require(!bad.start(pagePath.u8string(), {}, cwd, {}, error) && error.find(u8"网页") != std::string::npos,
                    "Intercepted-download diagnostic missing");
            require(executableProblem(self).empty(), "Valid executable was rejected by the pre-check");
            require(!executableProblem(pagePath.u8string()).empty(), "Invalid executable passed the pre-check");
            // A download that keeps the headers but loses the body is exactly the
            // case CreateProcess reports as a bare 193.
            const auto truncatedPath = directory / "prefab-ai-truncated.exe";
            std::filesystem::copy_file(std::filesystem::path(selfPath), truncatedPath, std::filesystem::copy_options::overwrite_existing);
            std::filesystem::resize_file(truncatedPath, 1024);
            require(executableProblem(truncatedPath.u8string()).find(u8"截断") != std::string::npos, "Truncated image not detected");
            require(!bad.start(truncatedPath.u8string(), {}, cwd, {}, error) && error.find(u8"截断") != std::string::npos,
                    "Truncated image startup error lacks the reason");
            const auto dllPath = directory / "prefab-ai-dll.exe";
            std::filesystem::copy_file(std::filesystem::path(selfPath), dllPath, std::filesystem::copy_options::overwrite_existing);
            {
                std::fstream patch(dllPath, std::ios::in | std::ios::out | std::ios::binary);
                char offset[4]{}, value[2]{};
                patch.seekg(0x3c); patch.read(offset, 4);
                const auto pe = static_cast<std::streamoff>(DWORD(static_cast<unsigned char>(offset[0])) |
                    DWORD(static_cast<unsigned char>(offset[1])) << 8 |
                    DWORD(static_cast<unsigned char>(offset[2])) << 16 |
                    DWORD(static_cast<unsigned char>(offset[3])) << 24);
                patch.seekg(pe + 22); patch.read(value, 2);
                const WORD characteristics = WORD(static_cast<unsigned char>(value[0]) | static_cast<unsigned char>(value[1]) << 8) | 0x2000;
                const char updated[2] = {static_cast<char>(characteristics & 0xff), static_cast<char>(characteristics >> 8)};
                patch.seekp(pe + 22); patch.write(updated, 2); patch.flush();
            }
            require(executableProblem(dllPath.u8string()).find("DLL") != std::string::npos, "DLL image not detected");
            require(!bad.start(dllPath.u8string(), {}, cwd, {}, error) && error.find("DLL") != std::string::npos,
                    "DLL image startup error lacks the reason");
            for (const auto& path : {scriptPath, emptyPath, elfPath, pagePath, truncatedPath, dllPath}) std::filesystem::remove(path);
            checks += 12;
        }
        {
            HiddenProcess child; require(child.start(self, {"--empty-flood"}, cwd, {}, error), error.c_str());
            auto deadline = GetTickCount64() + 5000;
            // Do not consume lines: even empty messages have container overhead.
            while (child.running() && GetTickCount64() < deadline) Sleep(2);
            require(!child.running(), "Empty-line flood bypassed the stdout queue bound");
            require(child.takeStderr().find("queued-line limit exceeded") != std::string::npos, "Queued-line limit failure not reported"); checks += 2;
        }
        {
            HiddenProcess child; require(child.start(self, {"--hang"}, cwd, {}, error), error.c_str());
            auto start = GetTickCount64();
            require(!child.writeLine(std::string(1024 * 1024, 'x'), error), "Blocked stdin unexpectedly accepted an oversized pipe write");
            require(GetTickCount64() - start < 5000 && error.find("timed out") != std::string::npos, "Blocked stdin write has no deadline");
            for (int i = 0; i < 500 && child.running(); ++i) Sleep(2);
            require(!child.running(), "Timed out stdin writer left the CLI running"); checks += 3;
        }
        {
            HiddenProcess child; require(child.start(self, {"--hang"}, cwd, {}, error), error.c_str());
            std::atomic<bool> finished{false}; bool accepted = false; std::string writeError;
            std::thread writer([&] { accepted = child.writeLine(std::string(1024 * 1024, 'x'), writeError); finished = true; });
            Sleep(100); auto start = GetTickCount64(); child.terminate(); writer.join();
            require(finished && !accepted && GetTickCount64() - start < 2000, "terminate did not interrupt the pending stdin write"); checks += 1;
        }
        {
            EditorBridge bridge, independent;
            require(bridge.start(error), error.c_str()); require(independent.start(error), error.c_str());
            require(bridge.pipeName() != independent.pipeName() && bridge.token() != independent.token(), "Editor instances share authentication");
            HiddenProcess mcp; require(mcp.start(self, {"--mcp", bridge.pipeName(), bridge.token()}, cwd, {}, error), error.c_str());
            send(mcp, initialize()); require(readJson(mcp)["result"]["capabilities"].contains("tools"), "MCP initialize failed");
            send(mcp, {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});
            send(mcp, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}});
            auto request = nextRequest(bridge); require(request->request["method"] == "tools/list", "MCP request shape changed");
            request->response.set_value({{"tools", Json::array({{{"name", "read_document"}, {"inputSchema", {{"type", "object"}}}}})}});
            auto listed = readJson(mcp); require(listed["id"] == 2 && listed["result"]["tools"][0]["name"] == "read_document", "MCP tools/list response wrong");
            send(mcp, {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/call"}, {"params", {{"name", "read_document"}, {"arguments", {{"node", u8"节点"}}}}}});
            request = nextRequest(bridge); require(request->request["params"]["arguments"]["node"] == u8"节点", "MCP UTF-8 argument corrupted");
            std::string image(2 * 1024 * 1024, 'a');
            Json result{{"content", Json::array({{{"type", "image"}, {"mimeType", "image/png"}, {"data", image}}})}};
            request->response.set_value(result); require(readJson(mcp)["result"] == result, "Large MCP response truncated or double wrapped");
            for(int i=0;i<500 && !request->responseDelivered;++i) Sleep(2);
            require(request->responseDelivered,"Editor cannot detect forwarded MCP completion result"); ++checks;
            require(request->receivedAtTick > 0 && request->deliveredAtTick >= request->receivedAtTick,
                    "Bridge delivery timing is missing or precedes dispatch"); ++checks;
            send(mcp, {{"jsonrpc", "2.0"}, {"id", 4}, {"method", "not_exposed"}});
            require(readJson(mcp)["error"]["code"] == -32601, "Unknown MCP method was accepted");
            send(mcp, {{"jsonrpc", "2.0"}, {"id", 5}, {"method", "tools/call"}, {"params", {{"name", "waiting"}}}});
            request = nextRequest(bridge);
            send(mcp, {{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}, {"params", {{"requestId", 5}}}});
            require(readJson(mcp).contains("error"), "MCP cancellation did not return");
            for (int i = 0; i < 500 && !request->cancelled.load(); ++i) Sleep(2);
            require(request->cancelled.load(), "Cancelled edit request stayed executable");
            send(mcp, {{"jsonrpc", "2.0"}, {"id", 6}, {"method", "ping"}});
            require(readJson(mcp)["result"].is_object(), "MCP server did not survive cancellation");
            send(mcp, {{"jsonrpc", "2.0"}, {"id", 7}, {"method", "tools/call"}, {"params", {{"name", "approve_edit"}}}});
            request = nextRequest(bridge); request->waitingForUser = true;
#ifdef PREFAB_AI_TEST_BRIDGE_TIMEOUT_MS
            constexpr DWORD humanWait = PREFAB_AI_TEST_BRIDGE_TIMEOUT_MS * 3;
#else
            constexpr DWORD humanWait = 2200;
#endif
            const auto waitingUntil = GetTickCount64() + humanWait;
            while (GetTickCount64() < waitingUntil) Sleep(10);
            std::string heartbeat;
            require(!request->cancelled && mcp.readLine(heartbeat, 0) == ReadResult::Timeout,
                    "Human waiting timed out or leaked transport heartbeat into MCP results");
            request->waitingForUser = false;
            request->response.set_value({{"answer", "approved"}});
            auto approved = readJson(mcp);
            require(approved["id"] == 7 && approved["result"]["answer"] == "approved", "Delayed approval response lost");
            for (int i = 0; i < 500 && !request->responseDelivered; ++i) Sleep(2);
            require(request->responseDelivered, "Long wait used expired acknowledgement deadline"); checks += 3;
            send(mcp, {{"jsonrpc", "2.0"}, {"id", 8}, {"method", "tools/call"}, {"params", {{"name", "ask_user"}}}});
            request = nextRequest(bridge); request->waitingForUser = true;
            const auto cancelAt = GetTickCount64();
            send(mcp, {{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}, {"params", {{"requestId", 8}}}});
            require(readJson(mcp).contains("error"), "Question cancellation did not return");
            for (int i = 0; i < 500 && !request->cancelled; ++i) Sleep(2);
            require(request->cancelled && GetTickCount64() - cancelAt < 2000, "Human wait blocked cancellation"); checks += 2;
#ifdef PREFAB_AI_TEST_BRIDGE_TIMEOUT_MS
            send(mcp, {{"jsonrpc", "2.0"}, {"id", 9}, {"method", "tools/call"}, {"params", {{"name", "unresponsive_host"}}}});
            request = nextRequest(bridge);
            const auto timeoutAt = GetTickCount64();
            require(readJson(mcp).contains("error"), "Ordinary unresponsive request lost finite timeout");
            for (int i = 0; i < 500 && !request->cancelled; ++i) Sleep(2);
            require(request->cancelled && GetTickCount64() - timeoutAt < PREFAB_AI_TEST_BRIDGE_TIMEOUT_MS * 3,
                    "Ordinary request timeout or host cancellation no longer bounded"); checks += 2;
#endif
            send(mcp, {{"jsonrpc", "2.0"}, {"id", 10}, {"method", "tools/call"}, {"params", {{"name", "ask_user"}}}});
            request = nextRequest(bridge); request->waitingForUser = true;
            mcp.terminate();
            for (int i = 0; i < 500 && !request->cancelled; ++i) Sleep(2);
            require(request->cancelled, "Disconnected CLI left approval executable"); ++checks;
            HiddenProcess bad; require(bad.start(self, {"--mcp", bridge.pipeName(), "wrong-token"}, cwd, {}, error), error.c_str());
            send(bad, initialize()); readJson(bad);
            send(bad, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}});
            auto denied = readJson(bad); require(denied["error"]["message"].get<std::string>().find("authentication") != std::string::npos, "Wrong bridge token accepted");
            require(!bridge.takeRequest(), "Unauthenticated request reached GUI"); bad.terminate();
            HiddenProcess stopping; require(stopping.start(self, {"--mcp", bridge.pipeName(), bridge.token()}, cwd, {}, error), error.c_str());
            send(stopping, initialize()); readJson(stopping);
            send(stopping, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}}); request = nextRequest(bridge); request->waitingForUser = true;
            auto start = GetTickCount64(); bridge.stop(); require(GetTickCount64() - start < 2000 && request->cancelled.load(), "Bridge stop failed to cancel pending request");
            require(readJson(stopping).contains("error"), "Disconnected editor not reported"); stopping.terminate(); checks += 14;
        }
        std::printf("AI transport: %d checks passed\n", checks); return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}
