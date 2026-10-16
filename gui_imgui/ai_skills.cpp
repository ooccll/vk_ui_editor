#include "ai_skills.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace prefab_ai {
namespace {
namespace fs = std::filesystem;
constexpr size_t kFileLimit = 256 * 1024;
std::string trim(std::string s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    s = s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) s = s.substr(1, s.size() - 2);
    return s;
}
bool samePath(const fs::path& a, const fs::path& b) {
#ifdef _WIN32
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
    return a == b;
#endif
}
bool within(const fs::path& root, const fs::path& target) {
    auto a = root.begin(), b = target.begin();
    for (; a != root.end(); ++a, ++b) if (b == target.end() || !samePath(*a, *b)) return false;
    return b != target.end();
}
// Comparison key for a caller-supplied skillPath. Models copy paths by hand, so accept the
// same file written with other separators, different case or a trailing separator.
std::string skillKey(const std::string& value) {
    auto key = fs::u8path(trim(value)).lexically_normal().generic_u8string();
    while (key.size() > 1 && key.back() == '/') key.pop_back();
#ifdef _WIN32
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    return key;
}
#ifdef _WIN32
struct FileHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    explicit FileHandle(const fs::path& path, bool directory = false) {
        value = CreateFileW(path.c_str(), directory ? FILE_READ_ATTRIBUTES : GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL, nullptr);
        if (value == INVALID_HANDLE_VALUE) throw std::runtime_error("无法打开技能路径：" + path.u8string());
    }
    ~FileHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    fs::path finalPath() const {
        std::wstring buffer(32768, L'\0');
        const auto length = GetFinalPathNameByHandleW(value, buffer.data(), DWORD(buffer.size()), FILE_NAME_NORMALIZED);
        if (!length || length >= buffer.size()) throw std::runtime_error("无法解析技能真实路径");
        buffer.resize(length);
        if (buffer.rfind(L"\\\\?\\UNC\\", 0) == 0) buffer = L"\\\\" + buffer.substr(8);
        else if (buffer.rfind(L"\\\\?\\", 0) == 0) buffer.erase(0, 4);
        return fs::path(buffer).lexically_normal();
    }
};
#endif
fs::path realDirectory(const fs::path& path) {
    if (!fs::is_directory(path)) throw std::runtime_error("技能目录不存在：" + path.u8string());
#ifdef _WIN32
    return FileHandle(path, true).finalPath();
#else
    return fs::canonical(path);
#endif
}
bool validText(const std::string& bytes) {
    size_t i = 0;
    while (i < bytes.size()) {
        const auto c = static_cast<unsigned char>(bytes[i++]);
        if (c < 0x80) { if ((c < 0x20 && c != '\t' && c != '\r' && c != '\n') || c == 0x7f) return false; continue; }
        unsigned count = 0, value = 0, minimum = 0;
        if (c >= 0xc2 && c <= 0xdf) { count = 1; value = c & 31; minimum = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { count = 2; value = c & 15; minimum = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { count = 3; value = c & 7; minimum = 0x10000; }
        else return false;
        if (i + count > bytes.size()) return false;
        while (count--) { const auto next = static_cast<unsigned char>(bytes[i++]); if ((next & 0xc0) != 0x80) return false; value = (value << 6) | (next & 63); }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return false;
    }
    return true;
}
std::string readText(const fs::path& path, const fs::path& root, fs::path* resolved = nullptr) {
    std::string text;
#ifdef _WIN32
    FileHandle file(path);
    const auto actual = file.finalPath();
    if (!within(root, actual)) throw std::runtime_error("技能资源越过已授权目录");
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.value, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) throw std::runtime_error("技能资源必须是普通文件");
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size) || size.QuadPart < 0 || size.QuadPart > kFileLimit) throw std::runtime_error("技能资源不能超过 256 KiB");
    text.resize(size_t(size.QuadPart)); DWORD read = 0;
    if (!text.empty() && (!ReadFile(file.value, text.data(), DWORD(text.size()), &read, nullptr) || read != text.size())) throw std::runtime_error("读取技能资源失败");
#else
    const auto actual = fs::canonical(path);
    if (!within(root, actual)) throw std::runtime_error("技能资源越过已授权目录");
    if (!fs::is_regular_file(actual) || fs::file_size(actual) > kFileLimit) throw std::runtime_error("技能资源必须是 256 KiB 以内的普通文件");
    std::ifstream file(actual, std::ios::binary); text.assign(std::istreambuf_iterator<char>(file), {});
#endif
    if (resolved) *resolved = actual;
    if (!validText(text)) throw std::runtime_error("技能资源必须是 UTF-8 文本，不能读取二进制文件");
    if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);
    return text;
}
SkillEntry loadOne(const std::string& path) {
    const auto file = fs::u8path(path);
    if (!samePath(file.filename(), fs::path("SKILL.md"))) throw std::runtime_error("只能加载 SKILL.md");
    const auto root = realDirectory(file.parent_path()); fs::path actual;
    SkillEntry entry; entry.instructions = readText(file, root, &actual);
    entry.path = actual.u8string(); entry.root = root.u8string(); entry.name = root.filename().u8string();
    std::istringstream input(entry.instructions); std::string line, multiline;
    if (std::getline(input, line) && trim(line) == "---") {
        while (std::getline(input, line) && trim(line) != "---") {
            if (!multiline.empty() && !line.empty() && (line[0] == ' ' || line[0] == '\t')) {
                auto& value = multiline == "name" ? entry.name : entry.description;
                if (!value.empty()) value += ' '; value += trim(line); continue;
            }
            multiline.clear(); const auto colon = line.find(':'); if (colon == std::string::npos) continue;
            const auto key = trim(line.substr(0, colon)); if (key != "name" && key != "description") continue;
            auto value = trim(line.substr(colon + 1));
            if (value == ">" || value == "|" || value == ">-" || value == "|-") { multiline = key; value.clear(); }
            (key == "name" ? entry.name : entry.description) = value;
        }
    }
    if (entry.name.empty()) entry.name = root.filename().u8string();
    return entry;
}
}
std::vector<SkillEntry> SkillCatalog::scan(const std::vector<std::string>& directories) {
    errors_.clear(); std::vector<SkillEntry> entries; std::set<std::string> seen; size_t visited = 0;
    for (const auto& directory : directories) try {
        const auto root = realDirectory(fs::u8path(directory));
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied), end;
        for (; it != end; ++it) {
            if (++visited > 20000) throw std::runtime_error("技能扫描超过 20000 项，请缩小目录范围");
            if (it.depth() >= 16) it.disable_recursion_pending();
            if (it->is_directory()) { if (!within(root, realDirectory(it->path()))) it.disable_recursion_pending(); continue; }
            if (!samePath(it->path().filename(), fs::path("SKILL.md"))) continue;
            try { auto entry = loadOne(it->path().u8string());
                if (!within(root, fs::u8path(entry.path))) continue;
                if (seen.insert(entry.path).second) { entry.instructions.clear(); entries.push_back(std::move(entry)); }
            } catch (const std::exception& e) { errors_.push_back(e.what()); }
        }
    } catch (const std::exception& e) { errors_.push_back(e.what()); }
    std::sort(entries.begin(), entries.end(), [](const SkillEntry& a, const SkillEntry& b) { return a.name == b.name ? a.path < b.path : a.name < b.name; });
    return entries;
}
bool SkillCatalog::load(const std::vector<std::string>& paths, std::vector<SkillEntry>& selected, std::string& error) {
    selected.clear(); error.clear(); size_t total = 0; std::set<std::string> seen;
    try { for (const auto& path : paths) { auto entry = loadOne(path); if (!seen.insert(entry.path).second) continue;
        total += entry.instructions.size(); if (total > 1024 * 1024) throw std::runtime_error("选中技能指令总量不能超过 1 MiB"); selected.push_back(std::move(entry)); }
        return true;
    } catch (const std::exception& e) { selected.clear(); error = e.what(); return false; }
}
bool SkillCatalog::readResource(const std::vector<SkillEntry>& selected, const std::string& skillPath,
                               const std::string& relativePath, std::string& text, std::string& error) {
    text.clear(); error.clear();
    try {
        const auto key = skillKey(skillPath);
        const auto found = std::find_if(selected.begin(), selected.end(), [&](const SkillEntry& s) {
            return !key.empty() && (skillKey(s.path) == key || skillKey(s.root) == key); });
        if (found == selected.end()) throw std::runtime_error("skillPath 不是本轮选中的技能");
        const auto relative = fs::u8path(relativePath);
        if (relativePath.empty() || relative.is_absolute() || relative.has_root_path() || relativePath.find(':') != std::string::npos)
            throw std::runtime_error("技能资源必须使用目录内相对路径");
        const auto root = fs::u8path(found->root);
        const auto target = (root / relative).lexically_normal();
        if (!within(root, target)) throw std::runtime_error("技能资源越过已授权目录");
        text = readText(target, root); return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
}
