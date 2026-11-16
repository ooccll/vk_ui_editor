#include "app_update.h"
#include "app_version.h"
#include <winhttp.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <set>
#include <cwctype>
#include <stdexcept>

namespace editor::update {
namespace {
void require(bool condition, const std::string& message) { if (!condition) throw std::runtime_error(message); }
std::string winError(const char* action) { return std::string(action) + "（Windows " + std::to_string(GetLastError()) + "）"; }
struct Handle {
    HANDLE h = nullptr;
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
struct Internet {
    HINTERNET h = nullptr;
    ~Internet() { if (h) WinHttpCloseHandle(h); }
};
struct Hash {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    Hash() {
        require(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0, "无法初始化 SHA-256");
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) < 0) {
            BCryptCloseAlgorithmProvider(alg, 0); alg = nullptr;
            throw std::runtime_error("无法创建 SHA-256");
        }
    }
    ~Hash() { if (hash) BCryptDestroyHash(hash); if (alg) BCryptCloseAlgorithmProvider(alg, 0); }
    void add(const char* data, size_t size) { require(BCryptHashData(hash, (PUCHAR)data, ULONG(size), 0) >= 0, "SHA-256 计算失败"); }
    std::string finish() {
        unsigned char bytes[32];
        require(BCryptFinishHash(hash, bytes, 32, 0) >= 0, "SHA-256 计算失败");
        std::ostringstream out; out << std::hex << std::setfill('0');
        for (auto byte : bytes) out << std::setw(2) << unsigned(byte);
        return out.str();
    }
};
std::wstring wide(const std::string& text) { return fs::u8path(text).wstring(); }
bool hex(const std::string& text, size_t count) {
    return text.size() == count && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}
Json readJson(const fs::path& path) {
    require(fs::file_size(path) <= 1024 * 1024, "更新信息文件过大");
    std::ifstream input(path, std::ios::binary); require(bool(input), "无法读取更新信息");
    return Json::parse(input);
}
void writeJson(const fs::path& path, const Json& value) {
    auto temp = path; temp += L".tmp";
    { std::ofstream out(temp, std::ios::binary | std::ios::trunc); out << value.dump(2); out.close(); require(bool(out), "无法写入更新状态"); }
    require(MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH), "无法保存更新状态");
}
fs::path installDir(const fs::path& target) {
    wchar_t buffer[32768];
    DWORD count = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, 32768);
    require(count && count < 32768, "无法定位本机更新目录");
    auto normalized = fs::absolute(target).lexically_normal().wstring();
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), towlower);
    Hash hash; hash.add((const char*)normalized.data(), normalized.size() * sizeof(wchar_t));
    return fs::path(buffer) / L"PrefabPreview" / L"updates" / hash.finish();
}
struct UpdateLock {
    Handle handle;
    bool owned = false;
    bool acquire(const fs::path& target) {
        handle.h = CreateMutexW(nullptr, FALSE, (L"Local\\VKEditorUpdate-" + installDir(target).filename().wstring()).c_str());
        const DWORD result = handle.h ? WaitForSingleObject(handle.h, 0) : WAIT_FAILED;
        return owned = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    }
    ~UpdateLock() { if (owned) ReleaseMutex(handle.h); }
};
fs::path cleanupPath(const fs::path& target) { return installDir(target) / L"backup-cleanup.json"; }
void requestCleanup(const fs::path& target) {
    writeJson(cleanupPath(target), {{"target", target.u8string()}});
}
std::optional<DWORD> backupOwner(const fs::path& path) {
    const auto name = path.filename().wstring();
    const std::wstring prefix = L".vk-previous-";
    if (name.rfind(prefix, 0) != 0 || path.extension() != L".exe") return {};
    const auto suffix = name.substr(prefix.size(), name.size() - prefix.size() - 4);
    const auto dash = suffix.find(L'-');
    if (dash == std::wstring::npos || !dash || dash + 1 == suffix.size() ||
        suffix.substr(0, dash).find_first_not_of(L"0123456789") != std::wstring::npos ||
        suffix.substr(dash + 1).find_first_not_of(L"0123456789") != std::wstring::npos) return {};
    try {
        const auto pid = std::stoull(suffix.substr(0, dash));
        if (pid && pid <= MAXDWORD) return DWORD(pid);
    } catch (...) {}
    return {};
}
bool processMayBeRunning(DWORD pid) {
    Handle process{OpenProcess(SYNCHRONIZE, FALSE, pid)};
    if (!process.h) return GetLastError() != ERROR_INVALID_PARAMETER;
    return WaitForSingleObject(process.h, 0) != WAIT_OBJECT_0;
}
struct CleanupResult {
    bool runningProcess = false;
    std::vector<std::string> errors;
};
// Caller owns the installation lock. A completed rollback may delete its own
// exact backup even though the helper PID in that filename is still alive.
CleanupResult cleanBackups(const fs::path& target, const fs::path& completedBackup = {}) {
    CleanupResult result;
    auto failed = [&](const fs::path& path, const std::string& reason) {
        result.errors.push_back(path.u8string() + "：" + reason);
    };
    try {
        fileVersion(target);
        for (const auto& entry : fs::directory_iterator(target.parent_path())) {
            const auto path = entry.path();
            const auto owner = backupOwner(path);
            if (!owner || path == target) continue;
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) { failed(path, winError("无法读取备份属性")); continue; }
            if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            Handle file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
            if (file.h == INVALID_HANDLE_VALUE) { failed(path, winError("无法读取备份")); continue; }
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(file.h, &info)) { failed(path, winError("无法识别备份文件")); continue; }
            if (info.nNumberOfLinks != 1) continue;
            try { fileVersion(path); } catch (...) { continue; } // Unrelated files are never deleted.
            if (path != completedBackup && processMayBeRunning(*owner)) {
                result.runningProcess = true; failed(path, "对应进程仍在运行，暂不清理"); continue;
            }
            if (!DeleteFileW(path.c_str())) failed(path, winError("无法删除旧版本备份"));
        }
    } catch (const std::exception& e) { failed(target.parent_path(), e.what()); }
    try {
        if (result.errors.empty()) fs::remove(cleanupPath(target));
        else writeJson(cleanupPath(target), {{"target", target.u8string()}, {"errors", result.errors}});
    } catch (const std::exception& e) { failed(cleanupPath(target), e.what()); }
    return result;
}
fs::path newStage() {
    auto root = installDir(executablePath());
    fs::create_directories(root);
    auto dir = root / (L"stage-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    require(fs::create_directory(dir), "无法创建独立更新目录");
    return dir;
}
bool start(const fs::path& exe, const std::wstring& arguments, const fs::path& cwd) {
    std::wstring command = quoteArg(exe.wstring()) + arguments;
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, cwd.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return true;
}
}

Version Version::parse(const std::string& text) {
    Version version; size_t start = 0;
    for (int i = 0; i < 3; ++i) {
        size_t end = text.find('.', start); if (end == std::string::npos) end = text.size();
        require(start < end && end - start <= 5, "无效的软件版本号");
        const auto part = text.substr(start, end - start);
        require(part.find_first_not_of("0123456789") == std::string::npos && (part.size() == 1 || part[0] != '0'), "无效的软件版本号");
        version.parts[i] = std::stoul(part); require(version.parts[i] <= 65535, "版本号超出范围");
        require(i == 2 ? end == text.size() : end < text.size(), "版本号必须为三段数字");
        start = end + 1;
    }
    return version;
}
Release Release::parse(const Json& j) {
    require(j.at("schemaVersion").get<int>() == 1, "不支持的更新信息格式");
    Release r;
    r.version = j.at("version").get<std::string>(); Version::parse(r.version);
    r.sourceCommit = j.at("sourceCommit").get<std::string>();
    r.sha256 = j.at("sha256").get<std::string>();
    r.notes = j.at("notes").get<std::string>();
    r.size = j.at("size").get<uint64_t>(); r.downloadUrl = j.at("downloadUrl").get<std::string>();
    require(hex(r.sha256, 64) && hex(r.sourceCommit, 40), "无效的更新校验信息");
    require(r.size > 0 && r.size <= 256ull * 1024 * 1024 && r.notes.size() <= maxNotesBytes, "更新信息超出大小限制");
    require(r.downloadUrl == std::string(repository) + "/releases/download/v" + r.version + "/vk_ui_editor.exe", "更新地址不属于指定正式版本");
    require(j.at("releaseUrl") == std::string(repository) + "/releases/tag/v" + r.version, "版本页面地址无效");
    if (j.contains("history")) {
        try {
            const auto& history = j.at("history");
            require(history.is_array(), "历史说明必须为数组");
            std::vector<ReleaseNotes> entries;
            std::set<std::string> versions;
            const auto latest = Version::parse(r.version), first = Version::parse("1.0.1");
            size_t total = 2 + r.version.size() + r.notes.size(); // v<version>\n<notes>
            require(total <= maxNotesBytes, "累计更新说明超过限制");
            for (const auto& item : history) {
                ReleaseNotes entry{item.at("version").get<std::string>(), item.at("notes").get<std::string>()};
                const auto version = Version::parse(entry.version);
                require(!(version < first) && version < latest && versions.insert(entry.version).second, "历史版本无效或重复");
                require(entry.notes.find_first_not_of(" \t\r\n") != std::string::npos, "历史说明为空");
                total += 4 + entry.version.size() + entry.notes.size();
                require(total <= maxNotesBytes, "累计更新说明超过限制");
                entries.push_back(std::move(entry));
            }
            std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
                return Version::parse(b.version) < Version::parse(a.version);
            });
            r.history = std::move(entries);
        } catch (const std::exception&) { r.history.reset(); }
    }
    return r;
}
Json Release::json() const {
    Json result = {{"schemaVersion",1},{"version",version},{"sourceCommit",sourceCommit},{"size",size},
        {"sha256",sha256},{"notes",notes},{"downloadUrl",downloadUrl},
        {"releaseUrl",std::string(repository)+"/releases/tag/v"+version}};
    if (history) {
        result["history"] = Json::array();
        for (const auto& entry : *history) result["history"].push_back({{"version",entry.version},{"notes",entry.notes}});
    }
    return result;
}
std::string Release::notesSince(const std::string& currentVersion) const {
    const auto current = Version::parse(currentVersion);
    if (!(current < Version::parse(version))) return {};
    std::string text = "v" + version + "\n" + notes;
    if (!history) return "历史更新说明不可用，以下仅显示最新版本说明。\n\n" + text;
    for (const auto& entry : *history)
        if (current < Version::parse(entry.version)) text += "\n\nv" + entry.version + "\n" + entry.notes;
    return text;
}
std::string Release::allNotes() const {
    std::string text = "v" + version + "\n" + notes;
    if (!history) return "历史更新说明不可用，以下仅显示最新版本说明。\n\n" + text;
    for (const auto& entry : *history) text += "\n\nv" + entry.version + "\n" + entry.notes;
    return text;
}
fs::path executablePath() {
    std::wstring buffer(32768, 0); DWORD size = GetModuleFileNameW(nullptr, buffer.data(), DWORD(buffer.size()));
    require(size && size < buffer.size(), "无法定位程序文件"); buffer.resize(size); return fs::path(buffer);
}
std::string fileHash(const fs::path& path) {
    std::ifstream in(path, std::ios::binary); require(bool(in), "无法读取待校验程序");
    Hash hash; char buffer[65536];
    while (in) { in.read(buffer, sizeof(buffer)); if (in.gcount()) hash.add(buffer, size_t(in.gcount())); }
    require(in.eof(), "读取待校验程序失败"); return hash.finish();
}
std::string fileVersion(const fs::path& path) {
    DWORD unused = 0, size = GetFileVersionInfoSizeW(path.c_str(), &unused);
    require(size > 0, "程序缺少版本信息"); std::vector<char> data(size);
    require(GetFileVersionInfoW(path.c_str(), 0, size, data.data()), "无法读取程序版本");
    VS_FIXEDFILEINFO* version = nullptr; UINT bytes = 0;
    require(VerQueryValueW(data.data(), L"\\", (void**)&version, &bytes) && bytes >= sizeof(*version) &&
        version->dwSignature == 0xfeef04bd && LOWORD(version->dwFileVersionLS) == 0, "无效的程序版本资源");
    wchar_t* product = nullptr;
    require(VerQueryValueW(data.data(), L"\\StringFileInfo\\040904b0\\ProductName", (void**)&product, &bytes) &&
        product && std::wstring(product) == L"VK UI Editor", "下载文件不是本工具");
    return std::to_string(HIWORD(version->dwFileVersionMS))+"."+std::to_string(LOWORD(version->dwFileVersionMS))+"."+std::to_string(HIWORD(version->dwFileVersionLS));
}
void validateFile(const fs::path& path, const Release& release) {
    require(fs::file_size(path) == release.size, "下载文件大小不一致");
    require(fileHash(path) == release.sha256, "下载文件 SHA-256 不一致");
    require(fileVersion(path) == release.version, "下载文件内嵌版本不一致");
}
void fetch(const std::string& url, uint64_t limit, std::atomic<bool>& cancel,
           const std::function<void(const char*, size_t)>& consume, std::atomic<uint64_t>* received) {
    auto address = wide(url); URL_COMPONENTS parts{}; parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
    require(WinHttpCrackUrl(address.c_str(), DWORD(address.size()), 0, &parts) && parts.nScheme == INTERNET_SCHEME_HTTPS, "更新仅支持 HTTPS");
    auto host = std::wstring(parts.lpszHostName, parts.dwHostNameLength);
    auto path = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    Internet session{WinHttpOpen(L"VK-UI-Editor/" L"1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)};
    require(session.h, winError("无法初始化网络")); WinHttpSetTimeouts(session.h, 5000, 5000, 5000, 5000);
    Internet connection{WinHttpConnect(session.h, host.c_str(), parts.nPort, 0)};
    require(connection.h, winError("无法连接更新服务器"));
    Internet request{WinHttpOpenRequest(connection.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    require(request.h, winError("无法创建更新请求"));
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(request.h, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    DWORD redirects = 5; WinHttpSetOption(request.h, WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS, &redirects, sizeof(redirects));
    DWORD disable = WINHTTP_DISABLE_COOKIES; WinHttpSetOption(request.h, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
    // Abort blocked I/O too: the watchdog only closes request.h; its owner joins
    // before destroying connection/session, so shutdown cannot race their lifetime.
    std::atomic<bool> finished{false}, aborted{false};
    const uint64_t deadline = GetTickCount64() + (limit <= 1024*1024 ? 20000 : 300000);
    std::thread watchdog([&] {
        while (!finished.load()) {
            if (cancel.load() || GetTickCount64() >= deadline) {
                aborted = true; WinHttpCloseHandle(request.h); return;
            }
            Sleep(50);
        }
    });
    auto finish = [&] { finished = true; watchdog.join(); if (aborted) request.h = nullptr; };
    try {
        require(WinHttpSendRequest(request.h, L"Cache-Control: no-cache\r\n", DWORD(-1), nullptr, 0, 0, 0) &&
            WinHttpReceiveResponse(request.h, nullptr), winError("更新请求失败"));
        DWORD status = 0, length = sizeof(status);
        require(WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &length, nullptr), "无法读取更新服务器状态");
        require(status == 200, "更新服务器返回 HTTP " + std::to_string(status));
        uint64_t total = 0; char buffer[65536]; DWORD count = 0;
        for (;;) {
            require(!cancel.load(), "下载已取消");
            require(WinHttpReadData(request.h, buffer, sizeof(buffer), &count), winError("下载中断"));
            if (!count) break;
            total += count; require(total <= limit, "下载内容超出大小限制");
            consume(buffer, count); if (received) *received = total;
        }
        finish(); require(!aborted && !cancel.load(), "下载取消或超时");
    } catch (...) { if (watchdog.joinable()) finish(); throw; }
}
std::string fetchText(const std::string& url, std::atomic<bool>& cancel) {
    std::string out; fetch(url, 1024*1024, cancel, [&](const char* data, size_t n) { out.append(data,n); }); return out;
}
std::wstring quoteArg(const std::wstring& arg) {
    std::wstring out = L"\""; size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(slashes * (c == L'"' ? 2 : 1) + (c == L'"' ? 1 : 0), L'\\');
        slashes = 0; out += c;
    }
    out.append(slashes*2,L'\\'); return out + L'"';
}
fs::path resultPath(const fs::path& target) { return installDir(target) / L"result.json"; }

bool launchHelper(const fs::path& staged, const Release& release, std::string& error) {
    try {
        validateFile(staged, release);
        const auto target = executablePath();
        // Fail while the editor is still alive when the install directory is read-only.
        const auto probe = target.parent_path() / (L".vk-update-probe-" + std::to_wstring(GetCurrentProcessId()));
        { Handle h{CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr)};
          require(h.h != INVALID_HANDLE_VALUE, winError("程序目录不可写")); }
        require(staged.parent_path().parent_path() == installDir(target), "更新暂存目录无效");
        auto helper = staged.parent_path() / L"updater.exe";
        require(CopyFileW(target.c_str(), helper.c_str(), TRUE), winError("无法准备更新助手"));
        int argc = 0; auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        require(argv, "无法读取启动参数"); Json args = Json::array();
        for (int i = 1; i < argc; ++i) args.push_back(fs::path(argv[i]).u8string());
        LocalFree(argv);
        auto job = staged.parent_path() / L"job.json";
        writeJson(job, {{"target",target.u8string()},{"cwd",fs::current_path().u8string()},
                       {"arguments",args},{"release",release.json()}});
        Handle parent;
        require(DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &parent.h,
                                SYNCHRONIZE, TRUE, 0), winError("无法保留主进程句柄"));
        SIZE_T bytes = 0; InitializeProcThreadAttributeList(nullptr,1,0,&bytes);
        std::vector<char> attributes(bytes);
        auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        require(InitializeProcThreadAttributeList(list,1,0,&bytes), "无法初始化更新助手进程");
        const bool configured = UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,&parent.h,sizeof(parent.h),nullptr,nullptr);
        STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof(si); si.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
        si.StartupInfo.wShowWindow = SW_HIDE; si.lpAttributeList = list;
        PROCESS_INFORMATION pi{};
        auto command = quoteArg(helper.wstring()) + L" --apply-update " + quoteArg(job.wstring()) +
                       L" --parent-handle " + std::to_wstring(reinterpret_cast<uintptr_t>(parent.h));
        const bool launched = configured && CreateProcessW(helper.c_str(), command.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, helper.parent_path().c_str(), &si.StartupInfo, &pi);
        const auto failure = winError("无法启动更新助手");
        DeleteProcThreadAttributeList(list);
        require(launched, failure); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}

#ifdef EDITOR_UPDATE_TESTS
std::function<void(const char*, const fs::path&, const fs::path&)> installTestHook;
#endif
int applyJob(const fs::path& jobPath, HANDLE parentHandle) {
    Handle parent{parentHandle};
    fs::path target, backup, candidate, result;
    std::wstring args; fs::path cwd;
    UpdateLock mutex;
    bool replaced = false, safeToRestart = false;
    try {
        const auto job = readJson(jobPath);
        target = fs::u8path(job.at("target").get<std::string>());
        require(target.is_absolute() && target.wstring().rfind(L"\\\\",0) != 0 &&
            GetDriveTypeW(target.root_path().c_str()) != DRIVE_REMOTE, "更新目标必须位于本机");
        const auto root = installDir(target);
        require(fs::absolute(jobPath).lexically_normal().parent_path().parent_path() == root &&
                jobPath.filename() == L"job.json", "更新任务路径无效");
        require(mutex.acquire(target), "另一个更新任务正在安装");
        result = resultPath(target);
        // An older successful cleanup request must not authorize deletion if
        // this installation subsequently needs manual recovery.
        fs::remove(cleanupPath(target));
        auto release = Release::parse(job.at("release"));
        auto staged = jobPath.parent_path() / L"download.exe";
        validateFile(staged, release);
        cwd = fs::u8path(job.at("cwd").get<std::string>());
        for (const auto& arg : job.at("arguments")) args += L" " + quoteArg(wide(arg.get<std::string>()));
        require(parent.h && WaitForSingleObject(parent.h,120000) == WAIT_OBJECT_0, "主程序尚未正常退出，已停止安装");
        safeToRestart = true;
        // Do not rename an image still used by a second editor instance.
        { Handle exclusive{CreateFileW(target.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr)};
          require(exclusive.h != INVALID_HANDLE_VALUE, winError("程序被其他实例占用或不可写")); }
        const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        candidate = target.parent_path() / (L".vk-update-" + suffix + L".exe");
        backup = target.parent_path() / (L".vk-previous-" + suffix + L".exe");
        require(CopyFileW(staged.c_str(),candidate.c_str(),TRUE),winError("无法写入新版程序"));
        validateFile(candidate,release);
        require(ReplaceFileW(target.c_str(),candidate.c_str(),backup.c_str(),0,nullptr,nullptr),winError("替换程序失败"));
        replaced = true;
        writeJson(result,{{"ok",true},{"message","已更新至 " + release.version},{"backup",backup.u8string()}});
        require(start(target,args,cwd),winError("新版程序启动失败"));
        std::error_code ec; fs::remove(staged,ec); fs::remove(jobPath,ec);
        return 0;
    } catch (const std::exception& e) {
        std::string error = e.what();
        std::error_code ec;
        const bool needsRestore = replaced || (!target.empty() && !fs::exists(target,ec) && !backup.empty() && fs::exists(backup,ec));
        bool restored = false;
        if (needsRestore) {
#ifdef EDITOR_UPDATE_TESTS
            if (installTestHook) installTestHook("before-rollback", target, backup);
#endif
            // Retain the backup until the restored executable can be started.
            // Moving it directly would lose the recovery copy on restart failure.
            restored = CopyFileW(backup.c_str(), candidate.c_str(), FALSE) &&
                MoveFileExW(candidate.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            if (!restored) error += "；恢复旧版失败，备份保留在：" + backup.u8string();
        }
        if (!candidate.empty()) fs::remove(candidate,ec);
        Json report = {{"ok", false}, {"message", error}, {"rollbackSucceeded", false}, {"backup", backup.u8string()}};
        try { if (!result.empty()) writeJson(result, report); } catch (...) {}
        bool restarted = false;
        if (safeToRestart && !target.empty() && (!needsRestore || restored)) {
#ifdef EDITOR_UPDATE_TESTS
            if (installTestHook) installTestHook("before-restart", target, backup);
#endif
            restarted = start(target, args, cwd);
            if (!restarted) error += "；旧版程序重新启动失败，已保留恢复文件";
        }
        report["rollbackSucceeded"] = restored && restarted;
        report["message"] = error;
        if (restored && restarted) {
            // Cleanup failures must never enter the rollback path again.
            try {
                requestCleanup(target);
                const auto cleanup = cleanBackups(target, backup);
                report["cleanupComplete"] = cleanup.errors.empty();
                if (!cleanup.errors.empty()) report["cleanupErrors"] = cleanup.errors;
            } catch (const std::exception& cleanupError) { report["cleanupErrors"] = Json::array({cleanupError.what()}); }
        }
        try { if (!result.empty()) writeJson(result, report); } catch (...) {}
        return 1;
    }
}

Service::~Service() { stop(); }
void Service::stop() { cancel = true; if (worker.joinable()) worker.join(); }
void Service::check(bool manual) {
    if (!enabled || busy || installPending) return;
    lastCheckSucceeded = false;
#ifdef EDITOR_ENABLE_GUI_TESTS
    if (simulated) { lastCheckSucceeded = true; status = available ? "可更新至 " + available->version : "当前已是最新版本"; return; }
#endif
    if (worker.joinable()) worker.join();
    busy = true; downloading = false; done = false; cancel = false; outcome = {};
    nextCheck = GetTickCount64() + intervalMs;
    if (manual) { status = "正在检查更新…"; errorVisible = false; }
    worker = std::thread([this] {
        try { outcome.release = Release::parse(Json::parse(fetchText(manifestUrl,cancel))); }
        catch (const std::exception& e) { outcome.error = e.what(); outcome.cancelled = cancel.load(); }
        done = true;
    });
}
void Service::download() {
    if (!enabled || busy || !available || installPending) return;
#ifdef EDITOR_ENABLE_GUI_TESTS
    ++downloadStarts;
    if (simulated) { downloading = busy = true; status = "正在下载更新…"; return; }
#endif
    if (worker.joinable()) worker.join();
    const Release pinned = *available;
    busy = downloading = true; cancel = false; done = false; received = 0; outcome = {};
    status = "正在下载更新…"; errorVisible = false;
    worker = std::thread([this,pinned] {
        fs::path file;
        try {
            file = newStage() / L"download.exe";
            { std::ofstream out(file,std::ios::binary); require(bool(out),"无法创建下载文件");
              fetch(pinned.downloadUrl,pinned.size,cancel,[&](const char* data,size_t size) {
                  out.write(data,std::streamsize(size)); require(bool(out),"写入下载文件失败");
              },&received);
              out.close(); require(bool(out),"保存下载文件失败"); }
            validateFile(file,pinned); require(!cancel.load(),"下载已取消");
            outcome.file = file;
        } catch (const std::exception& e) {
            outcome.error = e.what(); outcome.cancelled = cancel.load();
            std::error_code ec; if (!file.empty()) { fs::remove(file,ec); fs::remove(file.parent_path(),ec); }
        }
        done = true;
    });
}
void Service::tick(uint64_t now) {
    if (busy && done.load()) {
        if (worker.joinable()) worker.join();
        bool wasDownload = downloading; busy = downloading = false; done = false;
        if (!wasDownload) lastCheckSucceeded = outcome.error.empty() && !outcome.cancelled && outcome.release.has_value();
        if (wasDownload && cancel.load() && outcome.error.empty()) {
            std::error_code ec;
            if (!outcome.file.empty()) { fs::remove(outcome.file,ec); fs::remove(outcome.file.parent_path(),ec); }
            outcome.error = "下载已取消"; outcome.cancelled = true;
        }
        if (!outcome.error.empty()) {
            const bool preserveError = errorVisible && !wasDownload;
            const auto previousStatus = status;
            status = outcome.cancelled ? "下载已取消" : "更新失败：" + outcome.error;
            logMessage = status; errorVisible = !outcome.cancelled && (wasDownload || errorVisible);
            if (preserveError) status = previousStatus;
        } else if (wasDownload) {
            staged = outcome.file; installPending = true; status = "下载已校验，正在准备退出更新…";
        } else if (outcome.release) {
            latest = outcome.release;
            if (Version::parse(VK_EDITOR_VERSION) < Version::parse(outcome.release->version)) {
                available = outcome.release; if (!errorVisible) status = "可更新至 " + available->version;
            } else { available.reset(); if (!errorVisible) status = "当前已是最新版本"; }
        }
        nextCheck = now + intervalMs;
    }
    if (shouldCheck(now)) check();
}
void Service::abandonInstall() {
    installPending = false; status = "更新安装已取消，可再次选择更新";
    std::error_code ec; if (!staged.empty()) { fs::remove(staged,ec); fs::remove(staged.parent_path(),ec); } staged.clear();
}
void Service::readResult() {
    try {
        auto path = resultPath(executablePath()); if (!fs::exists(path)) return;
        auto result = readJson(path); status = result.at("message").get<std::string>();
        startupResultMessage = status;
        logMessage = status; errorVisible = !result.at("ok").get<bool>();
        // Leave the receipt for finishStartup(), which reads it again under the
        // helper's lock after the first frame, including any final rollback state.
    } catch (const std::exception& e) { logMessage = std::string("读取更新结果失败：") + e.what(); }
}
void Service::finishStartup() {
    if (!enabled || startupCleanupDone || GetTickCount64() < nextStartupCleanup) return;
    nextStartupCleanup = GetTickCount64() + 1000;
    try {
        const auto target = executablePath(), receipt = resultPath(target), pending = cleanupPath(target);
        UpdateLock lock;
        if (!lock.acquire(target)) return;
        if (fs::exists(receipt)) {
            const auto result = readJson(receipt);
            const auto message = result.at("message").get<std::string>();
            if (message != startupResultMessage) {
                startupResultMessage = status = message; logMessage = status;
                errorVisible = !result.at("ok").get<bool>();
            }
            if (result.at("ok").get<bool>() || result.value("rollbackSucceeded", false)) {
                if (!result.value("cleanupComplete", false)) requestCleanup(target);
            } else fs::remove(pending);
            fs::remove(receipt);
        }
        startupCleanupDone = true;
        if (!fs::exists(pending)) return;
        const auto recordedTarget = fs::u8path(readJson(pending).at("target").get<std::string>());
        require(recordedTarget.is_absolute() && installDir(recordedTarget) == installDir(target), "备份清理记录与当前安装不匹配");
        const auto cleanup = cleanBackups(target);
        if (!cleanup.errors.empty()) {
            logMessage = "旧版本备份暂未清理，将在下次启动重试：";
            for (const auto& error : cleanup.errors) logMessage += "\n" + error;
            if (cleanup.runningProcess && ++startupCleanupAttempts < 5) startupCleanupDone = false;
        }
    } catch (const std::exception& e) {
        startupCleanupDone = true;
        logMessage = std::string("清理旧版本备份失败，将在下次启动重试：") + e.what();
    }
}
}
