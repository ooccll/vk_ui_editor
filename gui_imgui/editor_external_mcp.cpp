#include "editor_external_mcp.h"
#include "ai_transport.h"
#include "asset_index.h"
#include "editor_platform.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>

namespace editor {
namespace {
namespace fs = std::filesystem;
using ProcessHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

std::wstring currentExecutable() {
    std::wstring path(32768, L'\0');
    const DWORD count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!count || count >= path.size()) throw std::runtime_error("无法取得编辑器 EXE 路径");
    path.resize(count);
    return path;
}

bool sameExecutable(DWORD pid, const std::wstring& exe) {
    ProcessHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), CloseHandle);
    if (!process) return false;
    std::wstring path(32768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    return QueryFullProcessImageNameW(process.get(), 0, path.data(), &length) &&
           CompareStringOrdinal(path.data(), length, exe.data(), static_cast<int>(exe.size()), TRUE) == CSTR_EQUAL;
}

bool available(DWORD pid) {
    const auto name = fs::u8path(prefab_ai::externalBridgePipe(pid)).wstring();
    if (WaitNamedPipeW(name.c_str(), 1)) return true;
    return GetLastError() == ERROR_SEM_TIMEOUT;
}

struct EditorWindows {
    const std::wstring& exe;
    std::vector<DWORD> pids;
};

BOOL CALLBACK findEditorWindow(HWND window, LPARAM data) {
    wchar_t className[64]{};
    if (!GetClassNameW(window, className, 64) || wcscmp(className, L"prefab_gui_imgui") != 0) return TRUE;
    auto& windows = *reinterpret_cast<EditorWindows*>(data);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid && available(pid) && sameExecutable(pid, windows.exe)) windows.pids.push_back(pid);
    return TRUE;
}

DWORD launchEditor(const std::wstring& exe, const fs::path& prefab, const fs::path& root, bool separateWindow) {
    std::wstring command = quoteWindowsArg(exe);
    if (separateWindow) command += L" --no-state";
    if (!prefab.empty()) command += L" --open " + quoteWindowsArg(prefab.wstring());
    if (!root.empty()) command += L" --prefab-root " + quoteWindowsArg(root.wstring());

    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION process{};
    // The window and its endpoint stay available after the stdio client exits.
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup, &process))
        throw std::runtime_error("无法启动编辑器，Windows 错误 " + std::to_string(GetLastError()));
    CloseHandle(process.hThread);
    ProcessHandle lifetime(process.hProcess, CloseHandle);
    const auto deadline = GetTickCount64() + 45000;
    do {
        if (available(process.dwProcessId)) return process.dwProcessId;
        if (WaitForSingleObject(lifetime.get(), 50) == WAIT_OBJECT_0)
            throw std::runtime_error("编辑器在 MCP 就绪前退出");
    } while (GetTickCount64() < deadline);
    throw std::runtime_error("等待编辑器 MCP 启动超时");
}
uint32_t parseMcpPid(const std::string& text) {
    uint32_t pid = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), pid);
    if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size()) return 0;
    return pid;
}
}

std::string mcpPrefabRoot(const std::string& prefab) {
    const auto path = fs::u8path(prefab);
    const auto root = fs::u8path(pr::detectProjectPaths(prefab).prefabRoot);
    std::error_code error;
    if (fs::is_directory(root, error)) {
        const auto relative = fs::relative(path, root, error);
        if (!error && !relative.empty() && !relative.is_absolute() && *relative.begin() != L"..")
            return root.u8string();
    }
    return path.parent_path().u8string();
}

int runExternalMcp(const std::vector<std::string>& args) {
    try {
        bool launch = false;
        fs::path prefab, root;
        DWORD pid = 0;
        for (size_t i = 2; i < args.size(); ++i) {
            const auto& option = args[i];
            if (option == "--launch") launch = true;
            else if (option == "--allow-edit") continue; // Accepted for existing client configurations.
            else if (option == "--pid" && i + 1 < args.size() && !pid) {
                pid = parseMcpPid(args[++i]);
                if (!pid) throw std::runtime_error("--pid 需要有效的 Windows 进程 ID");
            } else if (option == "--open" && i + 1 < args.size() && prefab.empty()) {
                prefab = fs::absolute(fs::u8path(args[++i])).lexically_normal();
                if (_wcsicmp(prefab.extension().c_str(), L".prefab") != 0 || !fs::is_regular_file(prefab))
                    throw std::runtime_error("--open 需要一个存在的 .prefab 文件");
                launch = true;
            } else if (option == "--prefab-root" && i + 1 < args.size() && root.empty()) {
                root = fs::absolute(fs::u8path(args[++i])).lexically_normal();
                if (!fs::is_directory(root)) throw std::runtime_error("--prefab-root 需要一个存在的目录");
            } else throw std::runtime_error("未知、重复或缺少值的 MCP 参数：" + option);
        }
        if ((launch && pid) || (!launch && !root.empty()))
            throw std::runtime_error("--pid 用于连接现有窗口，--prefab-root 用于 --launch 或 --open");
        if (root.empty() && !prefab.empty()) root = fs::u8path(mcpPrefabRoot(prefab.u8string()));

        const auto exe = currentExecutable();
        if (launch) pid = launchEditor(exe, prefab, root, true);
        else if (pid) {
            if (!sameExecutable(pid, exe) || !available(pid))
                throw std::runtime_error("指定窗口的 MCP 尚未就绪，或使用了不同的 EXE 路径");
        } else {
            EditorWindows windows{exe, {}};
            EnumWindows(findEditorWindow, reinterpret_cast<LPARAM>(&windows));
            if (windows.pids.empty()) pid = launchEditor(exe, {}, {}, false);
            else if (windows.pids.size() == 1) pid = windows.pids.front();
            else {
                DWORD foreground = 0;
                GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
                for (const auto window : windows.pids) if (window == foreground) pid = window;
                if (!pid) throw std::runtime_error("有多个编辑器窗口，请使用 --pid 指定窗口进程");
            }
        }
        return prefab_ai::runMcpStdio(prefab_ai::externalBridgePipe(pid), "", pid);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 2;
    }
}
}
