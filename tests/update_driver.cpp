#include "app_update.h"
#include "app_version.h"
#include <fstream>
#include <iostream>
#include <chrono>
using namespace editor::update;

int wmain(int argc, wchar_t** argv) {
    if (argc == 5 && std::wstring(argv[1]) == L"--apply-update") {
        HANDLE blocked = INVALID_HANDLE_VALUE;
#ifdef EDITOR_UPDATE_TESTS
        installTestHook = [&](const char* stage, const fs::path& target, const fs::path&) {
            const auto mode = std::getenv("VK_UPDATE_TEST_FAILURE");
            if (!mode) return;
            if (std::string(mode) == "restore" && std::string(stage) == "before-rollback")
                blocked = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (std::string(mode) == "restart" && std::string(stage) == "before-restart")
                blocked = CreateFileW(target.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        };
#endif
        const int code = applyJob(argv[2],reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(argv[4]))));
        if (blocked != INVALID_HANDLE_VALUE) CloseHandle(blocked);
        wchar_t report[32768];
        if (GetEnvironmentVariableW(L"VK_UPDATE_TEST_REPORT", report, 32768))
            std::ofstream(fs::path(report)) << Json({{"code",code}}).dump();
        return code;
    }
    try {
        if (argc >= 3 && std::wstring(argv[1]) == L"install") {
            fs::path configPath(argv[2]); Json config; std::ifstream(configPath) >> config;
            auto marker = configPath; marker += L".started";
            { std::ofstream out(marker,std::ios::app);
#ifdef UPDATE_TEST_NEW
              out << "new ";
#else
              out << "old ";
#endif
              Json args = Json::array(); for (int i=1;i<argc;++i) args.push_back(fs::path(argv[i]).u8string());
              out << Json({{"args",args},{"cwd",fs::current_path().u8string()}}).dump() << '\n'; }
            auto attempted = configPath; attempted += L".attempted";
            if (fs::exists(attempted)) {
#ifdef UPDATE_TEST_NEW
                Service service; service.enabled = true; service.readResult();
                Json startup; std::ifstream(resultPath(executablePath())) >> startup["receipt"];
                startup["backupBeforeStartup"] = fs::exists(fs::u8path(startup["receipt"].at("backup").get<std::string>()));
                if (config.value("startupReady", true)) {
                    const auto deadline = GetTickCount64() + 7000;
                    do { service.finishStartup(); if (!service.startupCleanupDone) Sleep(50); }
                    while (!service.startupCleanupDone && GetTickCount64() < deadline);
                }
                startup["log"] = service.logMessage;
                auto startupPath = configPath; startupPath += L".startup";
                std::ofstream(startupPath) << startup.dump();
#endif
                return 0;
            }
            std::ofstream(attempted) << "1";
            auto stage = resultPath(executablePath()).parent_path() / L"stage-test";
            fs::create_directories(stage);
            fs::copy_file(fs::u8path(config.at("candidate").get<std::string>()),stage/L"download.exe");
            std::string error;
            if (!launchHelper(stage/L"download.exe",Release::parse(config.at("release")),error)) {
                std::cerr << error; return 3;
            }
            return 0;
        }
        Json input; std::cin >> input; Json output;
        const auto op = input.at("op").get<std::string>();
        if (op == "compare") output["less"] = Version::parse(input.at("a")) < Version::parse(input.at("b"));
        else if (op == "manifest") output = Release::parse(input.at("value")).json();
        else if (op == "notes") {
            const auto release = Release::parse(input.at("value"));
            output["text"] = release.notesSince(input.at("current"));
            output["allText"] = release.allNotes();
            output["hasHistory"] = release.history.has_value();
            output["manifest"] = release.json();
        }
        else if (op == "validate") {
            auto path = fs::u8path(input.at("path").get<std::string>());
            validateFile(path,Release::parse(input.at("release"))); output["version"] = fileVersion(path);
        } else if (op == "hash") output["hash"] = fileHash(fs::u8path(input.at("path").get<std::string>()));
        else if (op == "result-path") output["path"] = resultPath(fs::u8path(input.at("path").get<std::string>())).u8string();
        else if (op == "startup") {
            Service service; service.enabled = true; service.readResult();
            output["statusBeforeStartup"] = service.status;
            if (input.contains("statusAfterRead")) service.status = input.at("statusAfterRead").get<std::string>();
            if (input.value("ready", true)) service.finishStartup();
            output["status"] = service.status; output["log"] = service.logMessage;
            output["startupCleanupDone"] = service.startupCleanupDone;
        }
        else if (op == "schedule") {
            Service service; service.enabled = true; service.nextCheck = 100;
            output["before"] = service.shouldCheck(99); output["due"] = service.shouldCheck(100);
            service.busy = true; output["overlap"] = service.shouldCheck(1000);
            service.busy = false; service.installPending = true; output["duringInstall"] = service.shouldCheck(1000);
            service.installPending = false;
            service.busy = true; service.done = true; service.outcome.release = Release::parse(input.at("release"));
            service.tick(500); output["available"] = bool(service.available);
            output["latest"] = service.latest ? service.latest->json() : Json();
            output["checkSucceeded"] = service.lastCheckSucceeded;
            output["next"] = service.nextCheck; output["dueAgain"] = service.shouldCheck(500+intervalMs);
            service.enabled = false; output["disabled"] = service.shouldCheck(10000000);
            service.busy = service.done = true; service.outcome = {}; service.outcome.error = "offline";
            service.tick(501);
            output["latestAfterFailure"] = service.latest ? service.latest->json() : Json();
            output["availableAfterFailure"] = bool(service.available);
            output["checkFailed"] = !service.lastCheckSucceeded;
            Service cancelled; cancelled.busy = cancelled.downloading = true;
            cancelled.done = cancelled.cancel = true;
            cancelled.tick(1); output["cancelRace"] = !cancelled.installPending && !cancelled.busy;
            Service failed; failed.busy = failed.done = true; failed.outcome.error = "offline";
            failed.tick(1); output["silentFailure"] = !failed.available && !failed.errorVisible && !failed.logMessage.empty();
            Service cached; cached.available = Release::parse(input.at("release")); cached.lastCheckSucceeded = true;
            cached.busy = cached.done = true; cached.outcome.error = "offline";
            cached.tick(1); output["failedCheckWithCachedRelease"] = cached.available.has_value() && !cached.lastCheckSucceeded;
        } else if (op == "fetch") {
            std::atomic<bool> cancel{input.value("cancel",false)};
            output["body"] = fetchText(input.at("url"),cancel);
        }
        output["ok"] = true; std::cout << output.dump(); return 0;
    } catch (const std::exception& e) { std::cout << Json({{"ok",false},{"error",e.what()}}).dump(); return 1; }
}
