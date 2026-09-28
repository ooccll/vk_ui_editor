// font_names.cpp — 对应 slice_exporter._resolve_font_display_names
#include "font_names.h"

#include "json_util.h"

#include <cctype>
#include <map>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {
namespace {

std::string lowerExt(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    std::string ext = path.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

std::string stemOfBasename(const std::string& path) {
    size_t slash = path.find_last_of("/\\");
    std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
    const size_t dot = base.rfind('.');
    if (dot == std::string::npos || dot == 0) return base;
    return base.substr(0, dot);
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

// 运行命令行并捕获 stdout（UTF-8 解码、丢弃非法字节——与 Python 的
// encoding="utf-8", errors="ignore" 一致）；超时按失败处理。
bool runCapture(const std::wstring& commandLine, int timeoutMs, std::string& out) {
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
    std::wstring mutableCmd = commandLine;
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
    const DWORD waitResult = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeoutMs > 0 ? timeoutMs : 8000));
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
    out.clear();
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
#endif

} // namespace

FontDisplayNames resolveFontDisplayNames(const std::string& fontPath) {
    FontDisplayNames result;
    if (fontPath.empty()) return result;

    const std::string ext = lowerExt(fontPath);
    if (ext != ".ttf" && ext != ".otf" && ext != ".ttc" && ext != ".otc") return result;

    static std::map<std::string, FontDisplayNames> cache;
    const std::string absPath = fs::absolute(u8path(fontPath)).string();
    std::string cacheKey = absPath;
    for (char& c : cacheKey) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto cached = cache.find(cacheKey);
    if (cached != cache.end()) return cached->second;

#ifdef _WIN32
    std::string uri = absPath;
    for (char& c : uri) if (c == '\\') c = '/';
    const std::string script =
        // 显式要求 UTF-8 输出：参考实现未设置编码，结果随宿主控制台代码页漂移；
        // 这里固定为 UTF-8，使名称稳定正确（见头文件说明）。
        "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
        "Add-Type -AssemblyName PresentationCore; "
        "$uri = New-Object System.Uri('file:///" + uri + "'); "
        "$gt = New-Object System.Windows.Media.GlyphTypeface($uri); "
        "$pairs = [ordered]@{}; "
        "$en = $gt.Win32FamilyNames[[System.Globalization.CultureInfo]::GetCultureInfo('en-US')]; "
        "$zh = $gt.Win32FamilyNames[[System.Globalization.CultureInfo]::GetCultureInfo('zh-CN')]; "
        "if (-not $en) { $en = $gt.FamilyNames[[System.Globalization.CultureInfo]::GetCultureInfo('en-US')] }; "
        "if (-not $zh) { $zh = $gt.FamilyNames[[System.Globalization.CultureInfo]::GetCultureInfo('zh-CN')] }; "
        "$pairs['englishName'] = [string]$en; "
        "$pairs['localizedName'] = [string]$zh; "
        "$pairs['postScriptName'] = [string]$gt.FontUri; "
        "$pairs | ConvertTo-Json -Compress";

    const std::wstring commandLine = L"powershell -NoProfile -ExecutionPolicy Bypass -Command \""
                                     + utf8ToWide(script) + L"\"";
    std::string raw;
    if (runCapture(commandLine, 8000, raw)) {
        std::string trimmed = raw;
        while (!trimmed.empty() && (trimmed.back() == '\r' || trimmed.back() == '\n'
                                    || trimmed.back() == ' ' || trimmed.back() == '\t')) {
            trimmed.pop_back();
        }
        if (!trimmed.empty()) {
            ordered_json payload;
            bool parsed = true;
            try {
                payload = ordered_json::parse(trimmed);
            } catch (const std::exception&) {
                parsed = false;
            }
            if (parsed && payload.is_object()) {
                result.englishName = strOr(member(payload, "englishName"), "");
                result.localizedName = strOr(member(payload, "localizedName"), "");
                result.postScriptName = stemOfBasename(fontPath);
            }
        }
    }
#endif

    cache[cacheKey] = result;
    return result;
}

} // namespace pr