// util.cpp — 参数解析、文件读写、备份、fileId 生成、路径白名单
#include "prefab_cli.h"
#include <cstdio>
#include <cstring>
#include <charconv>
#include <cctype>
#include <random>
#include <system_error>
#include <atomic>
#include <array>

#ifdef _WIN32
#include <windows.h>
#endif

// ---------------- Args ----------------
bool Args::optPresent(const std::string& k) const {
    for (auto& p : opts) if (p.first == k) return true;
    return false;
}
std::string Args::get(const std::string& k, const std::string& def) const {
    for (auto it = opts.rbegin(); it != opts.rend(); ++it)
        if (it->first == k) return it->second;
    return def;
}
std::vector<std::string> Args::getAll(const std::string& k) const {
    std::vector<std::string> v;
    for (auto& p : opts) if (p.first == k) v.push_back(p.second);
    return v;
}

static bool isFlagOption(const std::string& key) {
    return key == "help" || key == "pretty" || key == "force" || key == "no-sync"
        || key == "allow-duplicate" || key == "allow-unknown" || key == "with-children"
        || key == "build-index"
        || key == "all"
        || key == "no-lua"
        || key == "hide-conditional"
        || key == "cocos-canvas"
        || key == "verbose"
        || key == "lua"
        || key == "no-dynamic-overlay"
        || key == "skeleton-only"
        || key == "with-index"
        || key == "formats"
        || key == "payload"
        || key == "bridge"
        || key == "copy"
        || key == "encode-sample"
        || key == "ocr-signature"
        || key == "text-scores"
        || key == "query-scores"
        || key == "structure-terms"
        || key == "structure"
        || key == "search-image"
        || key == "resolve";
}

Args parseArgs(const std::vector<std::string>& argv) {
    Args a;
    for (size_t i = 0; i < argv.size(); i++) {
        const std::string& s = argv[i];
        if (s.rfind("--", 0) == 0) {
            std::string body = s.substr(2);
            size_t eq = body.find('=');
            if (eq != std::string::npos) {
                a.opts.push_back({body.substr(0, eq), body.substr(eq + 1)});
            } else if (!isFlagOption(body) && i + 1 < argv.size()
                       && (argv[i + 1].empty() || argv[i + 1].rfind("--", 0) != 0)) {
                a.opts.push_back({body, argv[++i]});
            } else {
                a.flags.insert(body);
            }
        } else {
            a.pos.push_back(s);
        }
    }
    return a;
}

bool parseIntStrict(const std::string& s, int& out, int minValue, int maxValue) {
    if (s.empty()) return false;
    const char* first = s.data();
    const char* last = first + s.size();
    int value = 0;
    auto result = std::from_chars(first, last, value, 10);
    if (result.ec != std::errc() || result.ptr != last) return false;
    if (value < minValue || value > maxValue) return false;
    out = value;
    return true;
}

bool parseSizeStrict(const std::string& s, size_t& out, size_t maxValue) {
    if (s.empty() || s[0] == '-') return false;
    unsigned long long value = 0;
    const char* first = s.data();
    const char* last = first + s.size();
    auto result = std::from_chars(first, last, value, 10);
    if (result.ec != std::errc() || result.ptr != last || value > maxValue) return false;
    out = static_cast<size_t>(value);
    return true;
}

// ---------------- 输出 ----------------
void printJson(const ordered_json& j, bool pretty) {
    std::string s = pretty ? j.dump(2, ' ', false) : j.dump();
    fwrite(s.data(), 1, s.size(), stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

void printErr(const std::string& msg) {
    ordered_json o;
    o["ok"] = false;
    o["error"] = msg;
    printJson(o);
}

// ---------------- 路径/文件 ----------------
fs::path u8path(const std::string& s) {
#ifdef _WIN32
    if (s.empty()) return fs::path();
    int wl = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)wl, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], wl);
    return fs::path(w);
#else
    return fs::path(s);
#endif
}

namespace pr {
namespace {

ordered_json readProjectSettings(const fs::path& path) {
    std::string bytes, error;
    if (!readFileBin(path, bytes, error)) return {};
    return ordered_json::parse(bytes, nullptr, false);
}

bool isHdProfile(const fs::path& project) {
    const auto profile = readProjectSettings(project / "project.json");
    return profile.is_object() && profile.contains("version") && profile["version"] == "2.4.9"
        && profile.contains("ui_solution") && profile["ui_solution"] == "hd";
}

fs::path canonicalOrNormal(const fs::path& path) {
    std::error_code ec;
    const auto canonical = fs::weakly_canonical(path, ec);
    return ec ? path.lexically_normal() : canonical;
}

fs::path hdOwner(const fs::path& path) {
    for (auto current = path; !current.empty() && current != current.root_path(); current = current.parent_path()) {
        if (isHdProfile(current)) return current;
        // Assets linked out of the Creator project can also be addressed by their product path.
        const auto product = current.parent_path().parent_path();
#ifdef _WIN32
        const bool isProductUi = _wcsicmp(current.filename().c_str(), L"ui") == 0
            && _wcsicmp(current.parent_path().filename().c_str(), L"JX3Native") == 0;
#else
        const bool isProductUi = current.filename() == "ui" && current.parent_path().filename() == "JX3Native";
#endif
        if (isProductUi) {
            const auto project = product / "Tools" / "CocosCreator" / "project_hd";
            if (isHdProfile(project)) {
                const auto configured = hdProductUiRoot(project.u8string());
                std::error_code ec;
                if (!configured.empty() && fs::equivalent(current, u8path(configured), ec)) return project;
            }
        }
    }
    return {};
}

} // namespace

std::string hdProjectRoot(const std::string& path) {
    if (path.empty()) return {};
    std::error_code ec;
    const auto absolute = fs::absolute(u8path(path), ec).lexically_normal();
    if (ec) return {};
    auto owner = hdOwner(absolute);
    if (owner.empty()) {
        const auto canonical = canonicalOrNormal(absolute);
        if (canonical != absolute) owner = hdOwner(canonical);
    }
    return owner.empty() ? std::string() : canonicalOrNormal(owner).u8string();
}

bool decodeDxTableText(std::string& text, std::string& error) {
    if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);
#ifdef _WIN32
    if (!text.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0)) {
        const int count = MultiByteToWideChar(54936, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0);
        if (!count) { error = "文本的 UTF-8 或 GB18030 编码无效"; return false; }
        std::wstring wide(count, L'\0');
        MultiByteToWideChar(54936, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), wide.data(), count);
        text.resize(WideCharToMultiByte(CP_UTF8, 0, wide.data(), count, nullptr, 0, nullptr, nullptr));
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), count, text.data(), int(text.size()), nullptr, nullptr);
    }
#endif
    return true;
}

bool readDxTableText(const fs::path& file, std::string& text, std::string& error) {
    return readFileBin(file, text, error) && decodeDxTableText(text, error);
}

std::string hdProductUiRoot(const std::string& projectRoot) {
    if (projectRoot.empty()) return {};
    const auto project = u8path(projectRoot);
    const auto settings = readProjectSettings(project / "settings" / "creator-luacpp-support.json");
    if (!settings.is_object() || !settings.contains("path") || !settings["path"].is_string()) return {};
    const auto configured = u8path(settings["path"].get<std::string>());
    return configured.empty() ? std::string() : canonicalOrNormal(project / configured).u8string();
}

} // namespace pr

bool readFileBin(const fs::path& p, std::string& out, std::string& err) {
    constexpr uintmax_t kMaxInputBytes = 256u * 1024u * 1024u;
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) { err = "文件不存在: " + p.u8string(); return false; }
    uintmax_t fileSize = fs::file_size(p, ec);
    if (ec) { err = "无法获取文件大小: " + p.u8string(); return false; }
    if (fileSize > kMaxInputBytes) { err = "文件过大，超过 256 MiB 限制: " + p.u8string(); return false; }
    if (fileSize > static_cast<uintmax_t>(std::numeric_limits<size_t>::max())) {
        err = "文件大小超出当前平台限制: " + p.u8string(); return false;
    }
#ifdef _WIN32
    FILE* f = _wfopen(p.c_str(), L"rb");
#else
    FILE* f = fopen(p.string().c_str(), "rb");
#endif
    if (!f) { err = "无法打开文件: " + p.u8string(); return false; }
    const size_t expected = static_cast<size_t>(fileSize);
    out.assign(expected, '\0');
    bool ok = true;
    if (expected > 0 && fread(&out[0], 1, expected, f) != expected) ok = false;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        out.clear();
        err = "读取失败: " + p.u8string();
        return false;
    }
    return true;
}

// 临时文件名后缀：只用十六进制，避免 genFileId 的 base64 字母表里含 '/' 造成伪目录
static std::string tempSuffix() {
    static std::mt19937_64 rng(std::random_device{}());
    static const char* kHex = "0123456789abcdef";
    const uint64_t v = rng();
    std::string out;
    out.reserve(16);
    for (int i = 0; i < 16; i++) out += kHex[(v >> (i * 4)) & 0xF];
    return out;
}

#ifdef _WIN32
static std::string windowsReplaceFailureReason(DWORD code) {
    switch (code) {
        case ERROR_SHARING_VIOLATION:
            return "目标文件正被其他程序占用";
        case ERROR_ACCESS_DENIED:
            return "没有写入权限，或目标文件正被其他程序占用";
        case ERROR_PATH_NOT_FOUND:
            return "目标目录不存在";
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL:
            return "磁盘空间不足";
        case ERROR_WRITE_PROTECT:
            return "目标磁盘受到写保护";
        default:
            return "Windows 文件替换失败";
    }
}
#endif

bool writeFileBin(const fs::path& p, const std::string& data, std::string& err) {
    fs::path parent = p.parent_path();
    if (parent.empty()) parent = fs::current_path();
    fs::path tmp = parent / u8path(p.filename().u8string() + ".tmp." + tempSuffix());
#ifdef _WIN32
    FILE* f = _wfopen(tmp.c_str(), L"wb");
#else
    FILE* f = fopen(tmp.string().c_str(), "wb");
#endif
    if (!f) { err = "无法创建临时文件: " + tmp.u8string(); return false; }
    bool ok = true;
    if (!data.empty() && fwrite(data.data(), 1, data.size(), f) != data.size()) ok = false;
    if (ok && fflush(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        std::error_code cleanupEc;
        fs::remove(tmp, cleanupEc);
        err = "写入临时文件失败: " + p.u8string();
        return false;
    }
#ifdef _WIN32
    // Windows 不允许替换仍被打开/内存映射的文件。索引文件可能正被同进程的读取方
    // （GUI 的 BinaryIndex 内存映射）短暂占用，这种占用会很快释放，故短重试若干次。
    bool replaced = false;
    DWORD lastErr = 0;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            replaced = true;
            break;
        }
        lastErr = GetLastError();   // 每轮先取码：Sleep 会覆盖 GetLastError
        Sleep(50);                  // 最多等约 1s
    }
    if (!replaced) {
        std::error_code cleanupEc;
        fs::remove(tmp, cleanupEc);
        err = "替换目标文件失败: " + p.u8string() + "（" + windowsReplaceFailureReason(lastErr) +
            "；Win32 错误 " + std::to_string(lastErr) + "）";
        return false;
    }
#else
    std::error_code renameEc;
    fs::rename(tmp, p, renameEc);
    if (renameEc) {
        std::error_code cleanupEc;
        fs::remove(tmp, cleanupEc);
        err = "替换目标文件失败: " + p.u8string() + "（" + renameEc.message() + "）";
        return false;
    }
#endif
    return true;
}

bool writeFileAtomic(const fs::path& path, const std::string& data, std::string& err) {
    static std::atomic<unsigned long long> serial{0};
#ifdef _WIN32
    const auto process = GetCurrentProcessId();
#else
    const auto process = std::random_device{}();
#endif
    auto temporary = path;
    temporary += "." + std::to_string(process) + "." + std::to_string(++serial) + ".tmp";
    if (!writeFileBin(temporary, data, err)) return false;
#ifdef _WIN32
    if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    err = "原子替换文件失败：" + path.u8string() + "（Win32 " + std::to_string(GetLastError()) + "）";
#else
    std::error_code ec;
    fs::rename(temporary, path, ec);
    if (!ec) return true;
    err = "原子替换文件失败：" + path.u8string() + "：" + ec.message();
#endif
    std::error_code cleanup; fs::remove(temporary, cleanup);
    return false;
}

static std::array<unsigned char, 16> randomIdBytes() {
    static thread_local std::random_device rng;
    std::uniform_int_distribution<uint32_t> word;
    std::array<unsigned char, 16> bytes;
    for (size_t i = 0; i < bytes.size(); i += sizeof(uint32_t)) {
        const uint32_t v = word(rng);
        memcpy(bytes.data() + i, &v, sizeof(v));
    }
    return bytes;
}

static constexpr char base64Digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static void appendBase64Triple(std::string& out, const unsigned char* bytes) {
    const unsigned n = (unsigned(bytes[0]) << 16) | (unsigned(bytes[1]) << 8) | bytes[2];
    for (int shift : {18, 12, 6, 0}) out += base64Digits[(n >> shift) & 63];
}

std::string genFileId() {
    const auto bytes = randomIdBytes();
    std::string out;
    out.reserve(22);
    for (int i = 0; i < 15; i += 3) appendBase64Triple(out, bytes.data() + i);
    out += base64Digits[bytes[15] >> 2];
    out += base64Digits[(bytes[15] & 3) << 4];
    return out;
}

// Editor.Utils.UuidUtils.uuid(): retain two hex digits, then encode the remaining 15 bytes.
std::string genCreatorUuid() {
    auto bytes = randomIdBytes();
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(22);
    out += hex[bytes[0] >> 4];
    out += hex[bytes[0] & 15];
    for (int i = 1; i < 16; i += 3) appendBase64Triple(out, bytes.data() + i);
    return out;
}

std::string defaultRoot() {
    const char* env = getenv("PREFAB_CLI_ROOT");
    if (env && *env) return env;
    return "G:\\HD\\sword3-products\\tools\\CocosCreator\\project\\assets\\Prefab";
}

// 用户级数据目录：缓存与界面状态都放这里，exe 旁边不再有任何自动产生的文件
// （exe 放在只读位置、或多人共用一台机器时都不会出问题）。
// 依次尝试 %LOCALAPPDATA% / %APPDATA% / %TEMP%，三者都取不到则返回空串，
// 调用方据此禁用缓存、状态文件回落到 exe 同级。
std::string userDataDir() {
    static const std::string dir = [] {
        const wchar_t* names[] = {L"LOCALAPPDATA", L"APPDATA", L"TEMP"};
        for (const wchar_t* name : names) {
            const DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
            if (len == 0) continue;
            std::wstring value(len, L'\0');
            const DWORD got = GetEnvironmentVariableW(name, &value[0], len);
            if (got == 0 || got >= len) continue;
            value.resize(got);
            // 宽字符 → UTF-8（与 u8path 反向；这里只需要能喂给 u8path 的 UTF-8）
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, value.c_str(),
                                                  static_cast<int>(value.size()), nullptr, 0,
                                                  nullptr, nullptr);
            if (bytes <= 0) continue;
            std::string base(static_cast<size_t>(bytes), '\0');
            WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
                                base.data(), bytes, nullptr, nullptr);
            const std::string candidate = base + "\\PrefabPreview";
            std::error_code ec;
            fs::create_directories(u8path(candidate), ec);
            if (ec && !fs::is_directory(u8path(candidate), ec)) continue;
            return candidate;
        }
        return std::string();
    }();
    return dir;
}

// 统一小写 + 正斜杠后做前缀比较（Windows 大小写不敏感）
bool underRoot(const fs::path& p, const std::string& root) {
    auto norm = [](fs::path q) {
        std::string s = q.u8string();
        for (auto& c : s) if (c == '\\') c = '/';
        std::string low; low.reserve(s.size());
        for (auto c : s) low += (char)tolower((unsigned char)c);
        if (low.size() > 1 && low.back() == '/') low.pop_back();
        return low;
    };
    std::string a = norm(p), b = norm(u8path(root));
    return a.size() >= b.size() && a.compare(0, b.size(), b) == 0;
}

fs::path resolvePrefabPath(const std::string& raw) {
    fs::path p = u8path(raw);
    std::error_code ec;
    if (p.is_absolute()) return p;
    fs::path joined = u8path(defaultRoot()) / p;
    if (fs::exists(joined, ec)) return joined;
    if (fs::exists(p, ec)) return p;
    return p;
}
