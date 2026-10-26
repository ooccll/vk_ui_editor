#pragma once
#include <windows.h>
#include <shellapi.h>
#include <atomic>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace atlas::rightclick {
namespace fs = std::filesystem;
enum class Kind { Atlas, Ktx };
inline const wchar_t* fileName(Kind kind) { return kind == Kind::Atlas ? L"AtlasPacker.exe" : L"PNGToKTX.exe"; }
inline std::vector<std::wstring> registrationKeys(Kind kind) {
    const std::wstring name = kind == Kind::Atlas ? L"Jx3KMUIGenAtlas" : L"Jx3KMUIGenKtx";
    return {L"Directory\\shell\\" + name + L"\\command", L"Directory\\Background\\shell\\" + name + L"\\command",
            L"SystemFileAssociations\\.png\\shell\\" + name + L"\\command"};
}
inline void checkCancel(const std::atomic<bool>& cancel) { if (cancel.load()) throw std::runtime_error("任务已取消"); }
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
inline std::wstring readCommand(const std::wstring& key) {
    wchar_t value[32768]{}; DWORD size = sizeof(value), type = 0;
    if (RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND,
                     &type, value, &size) != ERROR_SUCCESS) return {};
    if (type == REG_EXPAND_SZ) {
        wchar_t expanded[32768]{};
        const DWORD count = ExpandEnvironmentStringsW(value, expanded, 32768);
        return count && count <= 32768 ? std::wstring(expanded) : std::wstring();
    }
    return value;
}
inline fs::path commandExecutable(const std::wstring& command, const wchar_t* argument) {
    int count = 0; auto args = CommandLineToArgvW(command.c_str(), &count);
    fs::path path;
    if (args && count == 2 && std::wstring(args[1]) == argument) path = args[0];
    if (args) LocalFree(args);
    std::error_code ec;
    if (path.empty() || !path.is_absolute() || !fs::is_regular_file(path, ec)) return {};
    // Preserve the registered spelling: the Python installers compare their
    // command strings literally against sys.executable on every invocation.
    return path;
}
inline bool samePath(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    return fs::equivalent(a, b, ec) && !ec;
}
inline void installElevated(const fs::path& executable, const std::atomic<bool>& cancel) {
    checkCancel(cancel);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    struct Uninitialize { HRESULT hr; ~Uninitialize() { if (SUCCEEDED(hr)) CoUninitialize(); } } cleanup{com};
    SHELLEXECUTEINFOW info{}; info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.lpVerb = L"runas"; info.lpFile = executable.c_str();
    const auto directory = executable.parent_path().wstring(); info.lpDirectory = directory.c_str();
    info.nShow = SW_SHOWNORMAL; // Installer/license UI and UAC need human interaction.
    if (!ShellExecuteExW(&info)) {
        const auto error = GetLastError();
        if (error == ERROR_CANCELLED) throw std::runtime_error("已取消右键工具安装（系统授权被取消）");
        throw std::runtime_error("无法启动右键工具安装（Win32 " + std::to_string(error) + "）");
    }
    Handle process; process.value = info.hProcess;
    if (!process.value) throw std::runtime_error("无法等待右键工具安装进程");
    for (;;) {
        const auto status = WaitForSingleObject(process.value, 50);
        if (status == WAIT_OBJECT_0) break;
        if (status == WAIT_FAILED) throw std::runtime_error("等待右键工具安装失败");
        // Do not abandon an elevated installer and start another one on retry.
        // Cancellation prevents the resource task from resuming after it exits.
    }
    checkCancel(cancel);
    // These installers may return 1 after successfully registering without an
    // input resource. Registration, not the exit code, is the success criterion.
}
struct Services {
    std::function<std::wstring(const std::wstring&)> read = readCommand;
    std::function<void(const fs::path&, const std::atomic<bool>&)> install = installElevated;
};
struct Tool {
    Kind kind = Kind::Atlas;
    fs::path executable, toolsRoot;
    bool installed = false;
};
inline fs::path registeredExecutable(Kind kind, const Services& services = {}) {
    const auto keys = registrationKeys(kind);
    fs::path executable;
    for (size_t i = 0; i < keys.size(); ++i) {
        const auto command = services.read(keys[i]);
        const auto argument = i == 1 ? L"%V" : L"%1";
        const auto path = commandExecutable(command, argument);
        if (path.empty()) return {};
        if (executable.empty()) executable = path;
        else if (!samePath(path, executable)) return {};
        if (command != L"\"" + executable.wstring() + L"\" \"" + argument + L"\"") return {};
    }
    return executable;
}
inline Tool discover(Kind kind, const fs::path& projectRoot, const fs::path& overrideRoot = {}, const Services& services = {}) {
    Tool tool; tool.kind = kind;
    const auto registered = registeredExecutable(kind, services);
    if (!overrideRoot.empty()) tool.toolsRoot = fs::weakly_canonical(fs::absolute(overrideRoot));
    else if (!projectRoot.empty()) tool.toolsRoot = fs::weakly_canonical(fs::absolute(projectRoot) / L"Tools");
    else if (!registered.empty()) tool.toolsRoot = registered.parent_path().parent_path();
    else throw std::runtime_error("未找到右键工具配置或当前工程；请打开工程，或设置 PREFAB_PREVIEW_ATLAS_TOOLS 指向工程 Tools 目录");
    tool.executable = fs::weakly_canonical(tool.toolsRoot / L"TexUnpacker" / fileName(kind));
    // AtlasPacker resolves source/output roots relative to its own Tools directory.
    // A valid shell registration belonging to another project must not select it.
    if (overrideRoot.empty() && projectRoot.empty() && !registered.empty()) tool.executable = registered;
    tool.installed = samePath(tool.executable, registered);
    if (tool.installed) tool.executable = registered;
    return tool;
}
inline void ensureInstalled(Tool& tool, const std::atomic<bool>& cancel,
                            const std::function<void(const std::string&)>& progress, const Services& services = {}) {
    checkCancel(cancel);
    if (!fs::is_regular_file(tool.executable)) throw std::runtime_error("缺少右键工具安装文件：" + tool.executable.u8string());
    if (samePath(tool.executable, registeredExecutable(tool.kind, services))) { tool.installed = true; return; }
    if (progress) progress("等待右键工具安装及系统授权：" + tool.executable.filename().u8string());
    Handle mutex; mutex.value = CreateMutexW(nullptr, FALSE, tool.kind == Kind::Atlas ?
        L"Local\\PrefabPreview-InstallAtlasPacker" : L"Local\\PrefabPreview-InstallPNGToKTX");
    if (!mutex.value) throw std::runtime_error("无法创建右键工具安装锁");
    for (;;) {
        checkCancel(cancel);
        const auto status = WaitForSingleObject(mutex.value, 50);
        if (status == WAIT_OBJECT_0 || status == WAIT_ABANDONED) break;
        if (status == WAIT_FAILED) throw std::runtime_error("等待右键工具安装锁失败");
    }
    struct Unlock { HANDLE mutex; ~Unlock() { ReleaseMutex(mutex); } } unlock{mutex.value};
    checkCancel(cancel);
    if (!samePath(tool.executable, registeredExecutable(tool.kind, services))) {
        services.install(tool.executable, cancel);
        checkCancel(cancel);
        if (!samePath(tool.executable, registeredExecutable(tool.kind, services)))
            throw std::runtime_error("右键工具安装后注册验证失败，任务未开始：" + tool.executable.u8string());
    }
    tool.installed = true;
}
} // namespace atlas::rightclick
