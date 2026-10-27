// Include the isolated implementation so failure injection stays out of the GUI's
// public API and no production flag can bypass startup protection.
#include "../gui_imgui/network_launch_guard.cpp"
#include <json.hpp>
#include <iostream>
#include <stdexcept>

namespace {
nlohmann::json processInfo;
std::string utf8(const std::wstring& value) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                                        nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}
BOOL WINAPI captureCreateProcess(LPCWSTR executable, LPWSTR command, LPSECURITY_ATTRIBUTES processAttributes,
    LPSECURITY_ATTRIBUTES threadAttributes, BOOL inherit, DWORD flags, LPVOID environment,
    LPCWSTR directory, LPSTARTUPINFOW startup, LPPROCESS_INFORMATION process) {
    processInfo = {{"executable", utf8(executable)}, {"cwd", utf8(directory)},
                   {"inherit", bool(inherit)}, {"hidden", bool(flags & CREATE_NO_WINDOW)}};
    const BOOL ok = CreateProcessW(executable, command, processAttributes, threadAttributes,
                                   inherit, flags, environment, directory, startup, process);
    if (ok) processInfo["pid"] = process->dwProcessId;
    return ok;
}
BOOL WINAPI failCreateProcess(LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
    BOOL, DWORD, LPVOID, LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION) {
    processInfo["failedAsRequested"] = true;
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}
DWORD WINAPI networkFinalPath(HANDLE, LPWSTR buffer, DWORD size, DWORD) {
    const std::wstring path = L"\\\\?\\UNC\\localhost\\test-only\\guard.exe";
    if (size <= path.size()) return static_cast<DWORD>(path.size() + 1);
    wcscpy(buffer, path.c_str());
    return static_cast<DWORD>(path.size());
}
DWORD WINAPI failFinalPath(HANDLE, LPWSTR, DWORD, DWORD) {
    SetLastError(ERROR_ACCESS_DENIED);
    return 0;
}
}

int wmain(int argc, wchar_t** argv) {
    using namespace editor::launch_guard;
    if (argc < 2) return 99;
    const std::wstring mode = argv[1];
    if ((mode == L"--inspect" || mode == L"--simulate-network-link" || mode == L"--fail-final-path") && argc == 3) {
        const auto result = inspectPath(argv[2], mode == L"--simulate-network-link" ? &networkFinalPath :
            mode == L"--fail-final-path" ? &failFinalPath : &GetFinalPathNameByHandleW);
        std::cout << nlohmann::json{{"location", static_cast<int>(result.location)},
            {"path", utf8(result.path)}, {"reason", utf8(result.reason)}, {"error", result.error}}.dump();
        return 0;
    }
    if (mode == L"--encoding") {
        const auto script = warningScript(Location::Network);
        std::cout << nlohmann::json{{"script", utf8(script)}, {"encoded", utf8(encodedCommand(script))}}.dump();
        return 0;
    }
    Inspection result;
    if (mode == L"--guard" || mode == L"--local") result = inspectCurrentExecutable();
    else if (mode == L"--unknown") result = {Location::Unknown, {}, L"测试查询失败", ERROR_ACCESS_DENIED};
    else if (mode == L"--network" || mode == L"--fail-helper")
        result = {Location::Network, L"\\\\test-only\\isolated\\guard.exe", L"测试网络位置"};
    else return 98;
    const auto started = GetTickCount64();
    const int code = reject(result, mode == L"--fail-helper" ? &failCreateProcess : &captureCreateProcess);
    std::cout << nlohmann::json{{"exitCode", code}, {"elapsedMs", GetTickCount64() - started},
        {"process", processInfo}, {"location", static_cast<int>(result.location)}}.dump() << std::endl;
    return code;
}
