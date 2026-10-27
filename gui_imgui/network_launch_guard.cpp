#include "network_launch_guard.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace editor {
namespace launch_guard {
enum class Location { Local, Network, Unknown };
struct Inspection {
    Location location = Location::Unknown;
    std::wstring path;
    std::wstring reason;
    DWORD error = ERROR_SUCCESS;
};
struct WarningResult {
    DWORD processId = 0;
    DWORD error = ERROR_SUCCESS;
};

bool startsWith(const std::wstring& text, const wchar_t* prefix) {
    const size_t size = wcslen(prefix);
    return text.size() >= size &&
        CompareStringOrdinal(text.data(), static_cast<int>(size), prefix,
                             static_cast<int>(size), TRUE) == CSTR_EQUAL;
}

std::wstring normalizeSeparators(std::wstring path) {
    std::replace(path.begin(), path.end(), L'/', L'\\');
    return path;
}

bool isUnc(const std::wstring& path) {
    return startsWith(path, L"\\\\?\\UNC\\") || startsWith(path, L"\\\\.\\UNC\\") ||
        (startsWith(path, L"\\\\") && !startsWith(path, L"\\\\?\\") &&
         !startsWith(path, L"\\\\.\\"));
}

UINT driveType(const std::wstring& path) {
    size_t offset = (startsWith(path, L"\\\\?\\") || startsWith(path, L"\\\\.\\")) ? 4 : 0;
    if (path.size() < offset + 3 || path[offset + 1] != L':' || path[offset + 2] != L'\\')
        return DRIVE_UNKNOWN;
    return GetDriveTypeW(path.substr(offset, 3).c_str());
}

Inspection inspectPath(const std::wstring& suppliedPath,
                       decltype(&GetFinalPathNameByHandleW) resolvePath = &GetFinalPathNameByHandleW) {
    const auto path = normalizeSeparators(suppliedPath);
    if (path.empty()) return {Location::Unknown, path, L"EXE 路径为空", ERROR_BAD_PATHNAME};
    if (isUnc(path)) return {Location::Network, path, L"UNC 网络路径"};
    if (driveType(path) == DRIVE_REMOTE)
        return {Location::Network, path, L"映射网络盘"};

    // Open metadata only, follow reparse points, and never prevent another reader,
    // writer or publisher from opening the file. A local-looking path is not proof
    // of local storage: it may be a symlink to a network executable.
    HANDLE file = CreateFileW(path.c_str(), 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return {Location::Unknown, path, L"无法打开 EXE 元数据", GetLastError()};
    std::vector<wchar_t> buffer(512);
    DWORD length = 0, error = ERROR_SUCCESS;
    for (;;) {
        length = resolvePath(file, buffer.data(), static_cast<DWORD>(buffer.size()),
                             FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (!length) { error = GetLastError(); break; }
        if (length < buffer.size()) break;
        if (length > 32768) { error = ERROR_FILENAME_EXCED_RANGE; break; }
        buffer.resize(static_cast<size_t>(length) + 1);
    }
    CloseHandle(file);
    if (error != ERROR_SUCCESS)
        return {Location::Unknown, path, L"无法解析 EXE 的实际路径", error};
    const std::wstring finalPath(buffer.data(), length);
    if (isUnc(finalPath) || driveType(finalPath) == DRIVE_REMOTE)
        return {Location::Network, finalPath, L"EXE 实际位置在网络盘"};

    // Resolve the volume root as well, so mounted local volumes are handled without
    // assuming that the initial drive letter describes the final storage device.
    std::vector<wchar_t> root(32768);
    if (!GetVolumePathNameW(finalPath.c_str(), root.data(), static_cast<DWORD>(root.size())))
        return {Location::Unknown, finalPath, L"无法查询 EXE 所在卷", GetLastError()};
    const UINT type = GetDriveTypeW(root.data());
    if (type == DRIVE_REMOTE) return {Location::Network, finalPath, L"EXE 所在卷为网络盘"};
    if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_CDROM || type == DRIVE_RAMDISK)
        return {Location::Local, finalPath, L"已确认本地存储"};
    return {Location::Unknown, finalPath, L"无法确认 EXE 所在卷类型", ERROR_NOT_SUPPORTED};
}

Inspection inspectCurrentExecutable() {
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (!length) return {Location::Unknown, {}, L"无法获取当前 EXE 路径", GetLastError()};
        if (length < buffer.size()) return inspectPath(std::wstring(buffer.data(), length));
        if (buffer.size() >= 32768)
            return {Location::Unknown, {}, L"当前 EXE 路径过长", ERROR_FILENAME_EXCED_RANGE};
        buffer.resize(buffer.size() * 2);
    }
}

// PowerShell -EncodedCommand expects UTF-16LE bytes. Encode directly so the helper
// needs neither a script file nor any file/resource from the shared directory.
std::wstring encodedCommand(const std::wstring& script) {
    static_assert(sizeof(wchar_t) == 2, "Windows UTF-16 required");
    static constexpr wchar_t alphabet[] = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto* bytes = reinterpret_cast<const unsigned char*>(script.data());
    const size_t size = script.size() * sizeof(wchar_t);
    std::wstring result;
    result.reserve((size + 2) / 3 * 4);
    for (size_t i = 0; i < size; i += 3) {
        unsigned value = static_cast<unsigned>(bytes[i]) << 16;
        if (i + 1 < size) value |= static_cast<unsigned>(bytes[i + 1]) << 8;
        if (i + 2 < size) value |= bytes[i + 2];
        result += alphabet[(value >> 18) & 63];
        result += alphabet[(value >> 12) & 63];
        result += i + 1 < size ? alphabet[(value >> 6) & 63] : L'=';
        result += i + 2 < size ? alphabet[value & 63] : L'=';
    }
    return result;
}

std::wstring warningScript(Location location) {
    const std::wstring message = location == Location::Network
        ? L"请勿在共享盘中直接运行，请复制到本地磁盘后使用"
        : L"无法确认程序所在位置，请复制到本地磁盘后运行";
    return L"$ErrorActionPreference='Stop'; "
        L"Add-Type -AssemblyName System.Windows.Forms; "
        L"[System.Windows.Forms.Application]::EnableVisualStyles(); "
        L"$form=New-Object System.Windows.Forms.Form; "
        L"$timer=New-Object System.Windows.Forms.Timer; "
        L"try { "
        L"$form.Text='剑网三界面辅助工具 — 启动提示'; "
        L"$form.ClientSize=New-Object System.Drawing.Size(480,150); "
        L"$form.StartPosition='CenterScreen'; $form.FormBorderStyle='FixedDialog'; "
        L"$form.MaximizeBox=$false; $form.MinimizeBox=$false; $form.ShowIcon=$false; "
        L"$form.TopMost=$true; "
        L"$label=New-Object System.Windows.Forms.Label; "
        L"$label.Text='" + message + L"'; "
        L"$label.SetBounds(24,24,432,55); $form.Controls.Add($label); "
        L"$button=New-Object System.Windows.Forms.Button; "
        L"$button.Text='确定'; $button.SetBounds(376,104,80,28); "
        L"$button.DialogResult=[System.Windows.Forms.DialogResult]::OK; "
        L"$form.Controls.Add($button); $form.AcceptButton=$button; $form.CancelButton=$button; "
        L"$timer.Interval=10000; $timer.Add_Tick({ $timer.Stop(); $form.Close() }); "
        L"$form.Add_Shown({ $timer.Start(); $form.Activate() }); "
        L"[void]$form.ShowDialog(); "
        L"} finally { $timer.Stop(); $timer.Dispose(); $form.Dispose() }";
}

// The injectable Win32 call is private to this translation unit's test harness;
// production startup has no command-line/environment bypass for the guard.
WarningResult launchWarning(Location location, decltype(&CreateProcessW) createProcess = &CreateProcessW) {
    std::vector<wchar_t> buffer(32768);
    const UINT length = GetSystemDirectoryW(buffer.data(), static_cast<UINT>(buffer.size()));
    if (!length) return {0, GetLastError()};
    if (length >= buffer.size()) return {0, ERROR_INSUFFICIENT_BUFFER};
    const std::wstring directory(buffer.data(), length);
    const std::wstring executable = directory + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    const auto directoryLocation = inspectPath(directory);
    if (directoryLocation.location != Location::Local)
        return {0, directoryLocation.error ? directoryLocation.error : ERROR_BAD_NETPATH};
    const auto helperLocation = inspectPath(executable);
    if (helperLocation.location != Location::Local)
        return {0, helperLocation.error ? helperLocation.error : ERROR_BAD_NETPATH};
    std::wstring command = L"\"" + executable +
        L"\" -NoLogo -NoProfile -NonInteractive -STA -WindowStyle Hidden -EncodedCommand " +
        encodedCommand(warningScript(location));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    // CREATE_NO_WINDOW hides the console. STARTF_USESHOWWINDOW/SW_HIDE would also
    // hide WinForms' first dialog, even though ShowDialog runs its message loop.
    PROCESS_INFORMATION process{};
    if (!createProcess(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, directory.c_str(), &startup, &process))
        return {0, GetLastError()};
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return {process.dwProcessId, ERROR_SUCCESS};
}

int reject(const Inspection& inspection, decltype(&CreateProcessW) createProcess = &CreateProcessW) {
    if (inspection.location == Location::Local) return 0;
    const std::wstring diagnostic = L"[network-launch-guard] " + inspection.reason +
        L"; path=" + inspection.path + L"; error=" + std::to_wstring(inspection.error) + L"\n";
    OutputDebugStringW(diagnostic.c_str());
    const auto warning = launchWarning(inspection.location, createProcess);
    if (!warning.processId) {
        const std::wstring failure = L"[network-launch-guard] 本地提示进程启动失败; error=" +
            std::to_wstring(warning.error) + L"\n";
        OutputDebugStringW(failure.c_str());
        std::fwprintf(stderr, L"%ls", failure.c_str());
        return 3;
    }
    return inspection.location == Location::Network ? 1 : 2;
}
}

int checkNetworkLaunch() {
    return launch_guard::reject(launch_guard::inspectCurrentExecutable());
}
}
