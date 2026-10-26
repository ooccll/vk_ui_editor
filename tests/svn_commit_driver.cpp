#include "gui_imgui/svn_commit.h"
#include "third_party/nlohmann/json.hpp"
#include <windows.h>
#include <shellapi.h>
#include <fstream>
#include <iostream>
#include <future>
#include <chrono>
using Json = nlohmann::ordered_json;
using namespace svn_commit;
std::string read(const fs::path& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
int main() {
    int argc; auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc < 2) return 2;
    wchar_t mode[64];
    if ((std::wstring(argv[1]) == L"info" || std::wstring(argv[1]) == L"status" || std::wstring(argv[1]) == L"add") &&
        GetEnvironmentVariableW(L"SVN_TEST_PROCESS_MODE", mode, 64) && std::wstring(mode) == L"slow-add") {
        wchar_t real[32768], marker[32768];
        GetEnvironmentVariableW(L"SVN_TEST_REAL_SVN", real, 32768);
        GetEnvironmentVariableW(L"SVN_TEST_PROCESS_MARKER", marker, 32768);
        const bool adding = std::wstring(argv[1]) == L"add";
        if (adding) { std::ofstream{fs::path(marker)} << GetCurrentProcessId(); Sleep(600); }
        std::wstring command = L"\"" + std::wstring(real) + L"\"";
        for (int i = 1; i < argc; ++i) command += L" \"" + std::wstring(argv[i]) + L"\"";
        STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE); si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE); si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(real, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return 3;
        WaitForSingleObject(pi.hProcess, INFINITE); DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        if (adding) std::ofstream{fs::path(std::wstring(marker) + L".finished")} << code;
        LocalFree(argv); return int(code);
    }
    if (std::wstring(argv[1]) == L"info" && GetEnvironmentVariableW(L"SVN_TEST_PROCESS_MODE", mode, 64)) {
        if (std::wstring(mode) == L"cancel-read") {
            wchar_t marker[32768]; GetEnvironmentVariableW(L"SVN_TEST_PROCESS_MARKER", marker, 32768);
            std::ofstream{fs::path(marker)} << GetCurrentProcessId(); Sleep(5000);
        }
        if (std::wstring(mode) == L"timeout") Sleep(5000);
        std::cout << "<broken"; LocalFree(argv); return 0;
    }
    if (std::wstring(argv[1]) == L"/command:commit") {
        Json out; fs::path list, message;
        for (int i = 2; i < argc; ++i) {
            std::wstring arg = argv[i];
            if (arg.rfind(L"/pathfile:", 0) == 0) list = arg.substr(10);
            if (arg.rfind(L"/logmsgfile:", 0) == 0) message = arg.substr(12);
        }
        const auto bytes = read(list);
        std::wstring decoded(bytes.size() / 2, 0); memcpy(decoded.data(), bytes.data(), bytes.size());
        out["paths"] = fs::path(decoded).u8string(); out["message"] = read(message);
        out["directory"] = list.parent_path().u8string();
        wchar_t log[32768]; GetEnvironmentVariableW(L"SVN_TEST_LAUNCH_LOG", log, 32768);
        std::ofstream f{fs::path(log)}; f << out.dump(); LocalFree(argv); return 0;
    }
    Json result;
    try {
        auto input = Json::parse(read(fs::path(argv[1])));
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        std::future<void> cancelling;
        if (input.contains("cancel_after_ms")) cancelling = std::async(std::launch::async, [cancel, input] {
            if (input.contains("cancel_marker")) {
                auto marker = fs::u8path(input["cancel_marker"].get<std::string>());
                const auto until = GetTickCount64() + 10000;
                while (!fs::exists(marker) && GetTickCount64() < until) Sleep(5);
            }
            Sleep(input["cancel_after_ms"].get<unsigned>()); cancel->store(true);
        });
        const auto progress = [cancel, input](const std::string& text) {
            const auto needle = input.value("cancel_progress", std::string());
            if (!needle.empty() && text.find(needle) != std::string::npos) cancel->store(true);
        };
        Candidates c;
        if (input.contains("prefabs")) {
            std::vector<fs::path> prefabs; for (const auto& p : input["prefabs"]) prefabs.push_back(fs::u8path(p.get<std::string>()));
            c = collect(prefabs, progress, cancel);
        } else {
            for (const auto& p : input.value("files", Json::array())) c.files.push_back(fs::u8path(p.get<std::string>()));
            for (const auto& p : input.value("directories", Json::array())) c.directories.push_back(fs::u8path(p.get<std::string>()));
        }
        result["files"] = Json::array(); result["directories"] = Json::array();
        for (const auto& p : c.files) result["files"].push_back(p.u8string());
        for (const auto& p : c.directories) result["directories"].push_back(p.u8string());
        if (input.value("prepare", false)) {
            Tools tools{fs::u8path(input.at("svn").get<std::string>()), fs::path(argv[0])};
            tools.timeoutMs = input.value("timeout_ms", 180000u);
            tools.cancel = cancel;
            if (input.contains("tortoise")) tools.tortoise = fs::u8path(input["tortoise"].get<std::string>());
            auto groups = prepare(tools, c, c.log, progress);
            result["groups"] = Json::array();
            for (const auto& g : groups) {
                Json paths = Json::array(); for (const auto& p : g.paths) paths.push_back(p.u8string());
                result["groups"].push_back({{"paths", paths}, {"repository", g.repository}, {"message", g.message}});
            }
            if (input.value("launch", false)) launch(tools, groups);
            // Allow cleanup threads to run in this short-lived test host.
            if (input.value("launch", false)) Sleep(1500);
        }
        result["log"] = c.log; result["ok"] = true;
    } catch (const Cancelled& e) { result["ok"] = false; result["cancelled"] = true; result["error"] = e.what(); }
      catch (const std::exception& e) { result["ok"] = false; result["error"] = e.what(); }
    LocalFree(argv); std::cout << result.dump() << std::endl;
}
