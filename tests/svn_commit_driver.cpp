#include "gui_imgui/svn_commit.h"
#include "third_party/nlohmann/json.hpp"
#include <windows.h>
#include <shellapi.h>
#include <fstream>
#include <iostream>
#include <future>
#include <chrono>
#ifdef SVN_COMMIT_TEST_METRICS
#include "tests/svn_metrics.h"
#endif
using Json = nlohmann::ordered_json;
using namespace svn_commit;
std::string read(const fs::path& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
// Model TortoiseProc's raw /key:"value" syntax. Do NOT use argv to extract
// these values: argv hides the misplaced-quote regression this test guards.
std::wstring rawTortoiseValue(const std::wstring& raw, const wchar_t* key) {
    const auto token = std::wstring(L"/") + key + L":";
    auto start = raw.find(token);
    if (start == std::wstring::npos) return {};
    start += token.size();
    if (start < raw.size() && raw[start] == L'"') {
        ++start; return raw.substr(start, raw.find(L'"', start) - start);
    }
    return raw.substr(start, raw.find(L' ', start) - start);
}
int main() {
    int argc; auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc < 2) return 2;
    wchar_t mode[64];
    if ((std::wstring(argv[1]) == L"info" || std::wstring(argv[1]) == L"status") &&
        GetEnvironmentVariableW(L"SVN_TEST_PROCESS_MODE", mode, 64) &&
        (std::wstring(mode) == L"parallel-slow" || std::wstring(mode) == L"parallel-fail")) {
        wchar_t directory[32768]; GetEnvironmentVariableW(L"SVN_TEST_PROCESS_DIRECTORY", directory, 32768);
        fs::path root(directory);
        std::ofstream{root / (std::to_string(GetCurrentProcessId()) + ".pid")} << GetCurrentProcessId();
        auto until = GetTickCount64() + 10000;
        while (GetTickCount64() < until) {
            int count = 0; for (const auto& f : fs::directory_iterator(root)) if (f.path().extension() == ".pid") ++count;
            if (count >= 8) break; Sleep(5);
        }
        std::ofstream{root / "ready"} << "ready";
        if (std::wstring(mode) == L"parallel-fail" && std::wstring(argv[argc - 1]).find(L"000-fail") != std::wstring::npos) {
            std::cerr << "intentional-query-failure"; return 1;
        }
        Sleep(5000); std::cout << "<broken"; return 0;
    }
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
    if ((std::wstring(argv[1]) == L"info" || std::wstring(argv[1]) == L"status") && GetEnvironmentVariableW(L"SVN_TEST_PROCESS_MODE", mode, 64)) {
        if (std::wstring(mode) == L"cancel-read") {
            wchar_t marker[32768]; GetEnvironmentVariableW(L"SVN_TEST_PROCESS_MARKER", marker, 32768);
            std::ofstream{fs::path(marker)} << GetCurrentProcessId(); Sleep(5000);
        }
        if (std::wstring(mode) == L"timeout") Sleep(5000);
        std::cout << "<broken"; LocalFree(argv); return 0;
    }
    if (std::wstring(argv[1]) == L"/command:update" ||
        (std::wstring(argv[1]) == L"/command:commit" &&
         std::wstring(GetCommandLineW()).find(L"/pathfile:") == std::wstring::npos)) {
        Json out; out["command"] = std::wstring(argv[1]) == L"/command:commit" ? "commit" : "update";
        out["paths"] = Json::array();
        out["raw"] = fs::path(GetCommandLineW()).u8string();
        out["message"] = fs::path(rawTortoiseValue(GetCommandLineW(), L"logmsg")).u8string();
        out["closeonend"] = fs::path(rawTortoiseValue(GetCommandLineW(), L"closeonend")).u8string();
        {
            const std::wstring joined = rawTortoiseValue(GetCommandLineW(), L"path");
            size_t start = 0;
            while (start <= joined.size()) {
                const auto pos = joined.find(L'*', start);
                const std::wstring part = joined.substr(start, pos == std::wstring::npos ? std::wstring::npos : pos - start);
                if (!part.empty()) out["paths"].push_back(fs::path(part).u8string());
                if (pos == std::wstring::npos) break;
                start = pos + 1;
            }
        }
        wchar_t log[32768] = L"";
        GetEnvironmentVariableW(L"SVN_TEST_LAUNCH_LOG", log, 32768);
        if (log[0]) { std::ofstream f{fs::path(log)}; f << out.dump(); }
        LocalFree(argv); return 0;
    }
    if (std::wstring(argv[1]) == L"/command:commit") {
        Json out; fs::path list, message;
        out["raw"] = fs::path(GetCommandLineW()).u8string();
        list = rawTortoiseValue(GetCommandLineW(), L"pathfile");
        message = rawTortoiseValue(GetCommandLineW(), L"logmsgfile");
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
        std::vector<std::pair<ULONGLONG, std::string>> progressEvents;
        const auto progressStart = GetTickCount64();
        const auto progress = [cancel, input, &progressEvents, progressStart](const std::string& text) {
            progressEvents.emplace_back(GetTickCount64() - progressStart, text);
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
        if (input.value("update", false)) {
            const auto gameRoot = fs::u8path(input.at("game_root").get<std::string>());
            auto targets = updateTargets(gameRoot);
            if (input.contains("update_paths")) {
                targets.clear(); for (const auto& p : input["update_paths"]) targets.push_back(fs::u8path(p.get<std::string>()));
            }
            result["update_targets"] = Json::array();
            for (const auto& p : targets) result["update_targets"].push_back(p.u8string());
            if (input.value("launch_update", false)) {
                Tools tools; tools.tortoise = fs::u8path(input.value("tortoise", std::string()));
                launchUpdate(tools, targets);
                Sleep(1500);
            }
        }
        if (input.value("directory_commit", false)) {
            const auto gameRoot = fs::u8path(input.at("game_root").get<std::string>());
            auto targets = commitTargets(gameRoot);
            if (input.contains("directory_commit_paths")) {
                targets.clear();
                for (const auto& p : input["directory_commit_paths"]) targets.push_back(fs::u8path(p.get<std::string>()));
            }
            result["commit_targets"] = Json::array();
            for (const auto& p : targets) result["commit_targets"].push_back(p.u8string());
            if (input.value("launch_directory_commit", false)) {
                Tools tools; tools.tortoise = fs::u8path(input.value("tortoise", std::string()));
                launchDirectoryCommit(tools, targets);
                Sleep(1500);
            }
        }
        if (input.contains("commit_paths")) {
            Tools tools; tools.tortoise = fs::u8path(input.value("tortoise", fs::path(argv[0]).u8string()));
            CommitGroup group; group.message = input.value("message", "参数回归测试");
            for (const auto& p : input["commit_paths"]) group.paths.push_back(fs::u8path(p.get<std::string>()));
            launch(tools, {group});
            if (input.contains("launch_wait_marker")) {
                const auto marker = fs::u8path(input["launch_wait_marker"].get<std::string>());
                const auto until = GetTickCount64() + 45000;
                while (!fs::exists(marker) && GetTickCount64() < until) Sleep(20);
                Sleep(300);
            } else Sleep(1500);
        }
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
        result["log"] = c.log; result["progress"] = progressEvents; result["ok"] = true;
    } catch (const Cancelled& e) { result["ok"] = false; result["cancelled"] = true; result["error"] = e.what(); }
      catch (const std::exception& e) { result["ok"] = false; result["error"] = e.what(); }
#ifdef SVN_COMMIT_TEST_METRICS
    result["metrics"] = svn_test::report();
#endif
    LocalFree(argv); std::cout << result.dump() << std::endl;
}
