// Standalone: zig c++ -std=c++17 -O1 -I. tests/atlas_tool_install_test.cpp -lshell32 -lole32 -ladvapi32 -o gui_imgui/build/atlas_tool_install_test.exe
#include "gui_imgui/atlas_console_process.h"
#include <conio.h>
#include <fstream>
#include <iostream>
#include <map>

using namespace atlas::rightclick;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void fails(F action, const std::string& text) {
    try { action(); } catch (const std::exception& e) { check(std::string(e.what()).find(text) != std::string::npos, e.what()); return; }
    throw std::runtime_error("expected failure");
}
std::wstring env(const wchar_t* name) { wchar_t value[32768]{}; GetEnvironmentVariableW(name, value, 32768); return value; }
int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--pause") { std::cout << "press any key\n" << std::flush; _getch(); return 0; }
    if (argc > 1 && std::string(argv[1]) == "--sleep") { Sleep(30000); return 0; }
    try {
        if (argc > 1 && std::string(argv[1]) == "--convert") {
            const fs::path exe(env(L"PREFAB_RIGHTCLICK_TEST_EXE")), input(env(L"PREFAB_RIGHTCLICK_TEST_INPUT"));
            std::atomic<bool> cancel{false};
            std::cout << consoleProcess(exe, L"\"" + exe.wstring() + L"\" \"" + input.wstring() + L"\"", exe.parent_path(), cancel);
            return 0;
        }
        const auto root = fs::absolute("tests/out/atlas_tool_install") / std::to_string(GetTickCount64());
        const auto project = root / "game/tools/CocosCreator/project";
        const auto tools = project / "Tools";
        fs::create_directories(tools / "TexUnpacker");
        for (auto kind : {Kind::Atlas, Kind::Ktx}) {
            const auto exe = tools / "TexUnpacker" / fileName(kind);
            std::ofstream(exe) << "test installer";
            std::map<std::wstring, std::wstring> registry;
            int installs = 0;
            auto registerTool = [&](const fs::path& installed) {
                const auto keys = registrationKeys(kind);
                for (size_t i = 0; i < keys.size(); ++i) registry[keys[i]] = L"\"" + installed.wstring() + L"\" \"" + (i == 1 ? L"%V" : L"%1") + L"\"";
            };
            Services services;
            services.read = [&](const auto& key) { return registry[key]; };
            services.install = [&](const fs::path& path, const std::atomic<bool>&) { ++installs; check(samePath(path, exe), "wrong installer"); registerTool(path); };
            auto tool = discover(kind, project, {}, services);
            check(!tool.installed && samePath(tool.executable, exe) && installs == 0, "read-only discovery installed a tool");
            std::atomic<bool> cancel{false};
            ensureInstalled(tool, cancel, {}, services);
            check(installs == 1 && tool.installed, "missing tool was not installed");
            tool = discover(kind, {}, {}, services);
            ensureInstalled(tool, cancel, {}, services);
            check(installs == 1, "valid registration reinstalled");
            const auto overrideRoot = root / "override" / (kind == Kind::Atlas ? "atlas" : "ktx");
            fs::create_directories(overrideRoot / "TexUnpacker");
            const auto overrideExe = overrideRoot / "TexUnpacker" / fileName(kind);
            std::ofstream(overrideExe) << "override installer";
            const auto overridden = discover(kind, project, overrideRoot, services);
            check(!overridden.installed && samePath(overridden.executable, overrideExe) && installs == 1,
                  "explicit tools directory ignored or installed during discovery");
            registerTool(overrideExe);
            const auto foreignRegistry = registry;
            tool = discover(kind, project, {}, services);
            check(samePath(tool.executable, exe) && samePath(tool.toolsRoot, tools) && !tool.installed,
                  "another project's shell registration hijacked the current project's tools");
            check(registry == foreignRegistry && installs == 1, "project discovery modified shell registration");
            check(samePath(discover(kind, {}, {}, services).executable, overrideExe), "no-project registry fallback lost");
            const auto missingProject = root / "missing-project";
            const auto missingTool = discover(kind, missingProject, {}, services);
            check(missingTool.toolsRoot == fs::weakly_canonical(missingProject / "Tools") && !missingTool.installed,
                  "missing project tools silently fell back to another project");
            registerTool(exe);
            const auto savedCommand = registry[registrationKeys(kind)[0]];
            registry[registrationKeys(kind)[0]] += L" --unexpected";
            check(!discover(kind, project, {}, services).installed, "malformed registration accepted");
            registry[registrationKeys(kind)[0]] = savedCommand;
            registry[registrationKeys(kind)[1]] = L"\"C:\\missing\\Tool.exe\" \"%V\"";
            tool = discover(kind, project, {}, services);
            ensureInstalled(tool, cancel, {}, services);
            check(installs == 2, "stale registration not repaired");
            registry.clear();
            auto cancelledInstall = services;
            cancelledInstall.install = [&](const auto&, const auto&) { ++installs; throw std::runtime_error("系统授权被取消"); };
            fails([&] { ensureInstalled(tool, cancel, {}, cancelledInstall); }, "系统授权被取消");
            check(installs == 3, "installer cancellation retried");
            auto failedInstall = services;
            failedInstall.install = [&](const auto&, const auto&) { ++installs; };
            fails([&] { ensureInstalled(tool, cancel, {}, failedInstall); }, "注册验证失败");
            check(installs == 4, "failed verification retried");
            cancel.store(true);
            fails([&] { ensureInstalled(tool, cancel, {}, services); }, "任务已取消");
            check(installs == 4, "cancelled task installed"); cancel.store(false);
            fs::remove(exe);
            fails([&] { ensureInstalled(tool, cancel, {}, services); }, "缺少右键工具安装文件");
            check(installs == 4, "missing installer launched");
        }
        std::cout << "PASS tool discovery, read-only preflight, install/recheck, stale registration, UAC cancellation, missing installer\n";
        wchar_t path[32768]{}; GetModuleFileNameW(nullptr, path, 32768); const fs::path exe(path);
        std::atomic<bool> cancel{false};
        fails([&] { consoleProcess(root / "missing.exe", L"missing.exe", root, cancel); }, "无法启动");
        const auto output = consoleProcess(exe, L"\"" + exe.wstring() + L"\" --pause", exe.parent_path(), cancel);
        check(output.find("press any key") != std::string::npos, "console output missing");
        std::thread stop([&] { Sleep(300); cancel.store(true); });
        try { fails([&] { consoleProcess(exe, L"\"" + exe.wstring() + L"\" --sleep", exe.parent_path(), cancel); }, "任务已取消"); }
        catch (...) { stop.join(); throw; }
        stop.join();
        std::cout << "PASS hidden console pause and process-tree cancellation\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
