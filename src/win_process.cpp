// win_process.cpp — Windows 子进程捕获（对应 Python subprocess.run(capture_output=True)）
#include "win_process.h"

#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {

#ifdef _WIN32

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

bool runCaptureCommand(const std::string& commandLineUtf8, int timeoutMs, std::string& out) {
    out.clear();
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return false;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = utf8ToWide(commandLineUtf8);
    const BOOL created = CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(writePipe);
    if (!created) {
        CloseHandle(readPipe);
        return false;
    }

    std::string raw;
    char buffer[4096];
    DWORD read = 0;
    // 先读管道再等待，避免子进程写满管道而阻塞
    while (true) {
        const BOOL ok = ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr);
        if (!ok || read == 0) break;
        raw.append(buffer, read);
    }
    const DWORD waitResult =
        WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeoutMs > 0 ? timeoutMs : 8000));
    DWORD exitCode = 1;
    if (waitResult == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        GetExitCodeProcess(pi.hProcess, &exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(readPipe);
        return false;
    }
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(readPipe);
    if (exitCode != 0) return false;

    // utf-8 + errors="ignore"
    size_t i = 0;
    while (i < raw.size()) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x80) { out.push_back(raw[i]); i++; continue; }
        int extra = 0;
        if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        bool valid = extra > 0 && i + static_cast<size_t>(extra) < raw.size();
        if (valid) {
            for (int k = 1; k <= extra; k++) {
                if ((static_cast<unsigned char>(raw[i + k]) & 0xC0) != 0x80) { valid = false; break; }
            }
        }
        if (!valid) { i++; continue; }   // ignore
        out.append(raw, i, static_cast<size_t>(extra) + 1);
        i += static_cast<size_t>(extra) + 1;
    }
    return true;
}

#else

std::wstring utf8ToWide(const std::string& s) { return std::wstring(s.begin(), s.end()); }

bool runCaptureCommand(const std::string&, int, std::string&) { return false; }

#endif

} // namespace pr