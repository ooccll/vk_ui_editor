// prefab_id_resolver.cpp — 对应参考实现的 prefab_id_resolver.py
//
// 逐函数对齐的解析口径：
//   * PREFAB_ID.lua：正则 (\w+)\s*=\s*(\d+) 的全部非重叠匹配，后者覆盖前者。
//     Python 的 \w 为 Unicode 语义；这里按「ASCII 字母数字下划线 + 任意 >=0x80 字节」
//     近似（本文件标识符为 ASCII，CJK 只出现在注释里，实测一致）。
//   * UIPrefabTab.lua：正则
//     \[(\d+)\]\s*=\s*\{[^}]*\["szFilePath"\]\s*=\s*"([^"]+)"[^}]*\["szPrefabName"\]\s*=\s*"([^"]+)"
//     （原文带 re.DOTALL，但模式中无 `.`，故 DOTALL 无影响）。这里手写等价扫描器。
//   * 文件按 utf-8 + errors="replace" 读取（无效字节替换为 U+FFFD）。
#include "prefab_id_resolver.h"
#include "lua_file_cache.h"
#include "prof.h"

#include <cstdlib>
#include <mutex>
#include <sstream>

namespace pr {
namespace {

bool isWordByte(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
           || c == '_' || c >= 0x80;
}

bool isDigitByte(char c) { return c >= '0' && c <= '9'; }

// Python 正则 \s 的常见子集（空白字符）
bool isSpaceByte(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

// (\w+)\s*=\s*(\d+)
void parsePrefabId(const std::string& content, std::map<std::string, int>& out) {
    size_t i = 0;
    const size_t n = content.size();
    while (i < n) {
        if (!isWordByte(static_cast<unsigned char>(content[i]))) { i++; continue; }
        const size_t wordStart = i;
        while (i < n && isWordByte(static_cast<unsigned char>(content[i]))) i++;
        const size_t wordEnd = i;
        size_t j = i;
        while (j < n && isSpaceByte(content[j])) j++;
        if (j < n && content[j] == '=') {
            j++;
            while (j < n && isSpaceByte(content[j])) j++;
            if (j < n && isDigitByte(content[j])) {
                const size_t ds = j;
                while (j < n && isDigitByte(content[j])) j++;
                const long long value = std::strtoll(content.substr(ds, j - ds).c_str(), nullptr, 10);
                out[content.substr(wordStart, wordEnd - wordStart)] = static_cast<int>(value);
                i = j;  // finditer 语义：从匹配结束处继续
                continue;
            }
        }
        // 无匹配：i 已越过该单词（词内起点不可能再匹配，理由同 finditer 的最左最长匹配）
    }
}

// 在 [limit) 之前查找字面量；返回其起始下标或 npos
size_t findLiteral(const std::string& s, const std::string& lit, size_t from, size_t limit) {
    if (lit.empty() || from > limit) return std::string::npos;
    const size_t pos = s.find(lit, from);
    if (pos == std::string::npos || pos + lit.size() > limit) return std::string::npos;
    return pos;
}

// 解析 `<key>` 之后的 `\s*=\s*"([^"]+)"`；成功返回 value 与 endQuote 右侧位置
bool parseQuotedAfterKey(const std::string& s, const std::string& key, size_t keyPos,
                         size_t valueRegionLimit, std::string& value, size_t& afterQuote) {
    size_t p = keyPos + key.size();
    const size_t n = s.size();
    while (p < n && isSpaceByte(s[p])) p++;
    if (p >= n || s[p] != '=') return false;
    p++;
    while (p < n && isSpaceByte(s[p])) p++;
    if (p >= n || s[p] != '"') return false;
    p++;
    const size_t valStart = p;
    while (p < n && s[p] != '"') p++;
    if (p >= n || p == valStart) return false;
    (void)valueRegionLimit;  // [^"]+ 不受 '}' 限制（与 Python 正则一致）
    value = s.substr(valStart, p - valStart);
    afterQuote = p + 1;
    return true;
}

// \[(\d+)\]\s*=\s*\{[^}]*\["szFilePath"\]\s*=\s*"([^"]+)"[^}]*\["szPrefabName"\]\s*=\s*"([^"]+)"
void parsePrefabTab(const std::string& content, std::map<int, PrefabIdInfo>& out) {
    const std::string kPathKey = "[\"szFilePath\"]";
    const std::string kNameKey = "[\"szPrefabName\"]";
    size_t i = 0;
    const size_t n = content.size();
    while (i < n) {
        if (content[i] != '[') { i++; continue; }
        size_t j = i + 1;
        const size_t ds = j;
        while (j < n && isDigitByte(content[j])) j++;
        if (j == ds) { i++; continue; }
        const long long nid = std::strtoll(content.substr(ds, j - ds).c_str(), nullptr, 10);
        if (j >= n || content[j] != ']') { i++; continue; }  // \[(\d+)\]
        size_t k = j + 1;
        while (k < n && isSpaceByte(content[k])) k++;
        if (k >= n || content[k] != '=') { i++; continue; }
        k++;
        while (k < n && isSpaceByte(content[k])) k++;
        if (k >= n || content[k] != '{') { i++; continue; }

        const size_t bodyStart = k + 1;
        const size_t brace = content.find('}', bodyStart);
        const size_t pathRegionLimit = (brace == std::string::npos) ? n : brace;

        // `[^}]*` 贪婪：从最靠后的 szFilePath 候选往左试，取第一个能配出 szPrefabName 的
        std::vector<size_t> pathCandidates;
        for (size_t pos = findLiteral(content, kPathKey, bodyStart, pathRegionLimit);
             pos != std::string::npos;
             pos = findLiteral(content, kPathKey, pos + 1, pathRegionLimit)) {
            pathCandidates.push_back(pos);
        }

        bool matched = false;
        int matchedId = 0;
        PrefabIdInfo matchedInfo;
        size_t matchEnd = 0;
        for (auto it = pathCandidates.rbegin(); it != pathCandidates.rend() && !matched; ++it) {
            std::string filePath;
            size_t afterPathQuote = 0;
            if (!parseQuotedAfterKey(content, kPathKey, *it, pathRegionLimit, filePath, afterPathQuote)) continue;

            const size_t braceAfter = content.find('}', afterPathQuote);
            const size_t nameRegionLimit = (braceAfter == std::string::npos) ? n : braceAfter;
            std::vector<size_t> nameCandidates;
            for (size_t pos = findLiteral(content, kNameKey, afterPathQuote, nameRegionLimit);
                 pos != std::string::npos;
                 pos = findLiteral(content, kNameKey, pos + 1, nameRegionLimit)) {
                nameCandidates.push_back(pos);
            }
            for (auto nit = nameCandidates.rbegin(); nit != nameCandidates.rend(); ++nit) {
                std::string prefabName;
                size_t afterNameQuote = 0;
                if (!parseQuotedAfterKey(content, kNameKey, *nit, nameRegionLimit, prefabName, afterNameQuote))
                    continue;
                matchedInfo.filePath = filePath;
                matchedInfo.prefabName = prefabName;
                matchedId = static_cast<int>(nid);
                matchEnd = afterNameQuote;
                matched = true;
                break;
            }
        }

        if (matched) {
            out[matchedId] = std::move(matchedInfo);
            i = matchEnd;  // finditer 语义：从匹配结束处继续
        } else {
            i++;
        }
    }
}

std::map<int, PrefabIdInfo> readDxPrefabTable(const fs::path& path) {
    std::map<int, PrefabIdInfo> table;
    std::string text, error;
    if (!readDxTableText(path, text, error)) return table;
    std::istringstream lines(std::move(text));
    std::string line;
    std::getline(lines, line);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line != "nID\tszPrefabName\tszFilePath\tszDesc") return table;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto nameStart = line.find('\t');
        if (nameStart == std::string::npos) continue;
        const auto pathStart = line.find('\t', nameStart + 1);
        if (pathStart == std::string::npos || pathStart == nameStart + 1) continue;
        int id = 0;
        if (!parseIntStrict(line.substr(0, nameStart), id, 1)) continue;
        const auto pathEnd = line.find('\t', pathStart + 1);
        auto file = line.substr(pathStart + 1, pathEnd == std::string::npos ? pathEnd : pathEnd - pathStart - 1);
        if (file.empty()) continue;
        table[id] = {std::move(file), line.substr(nameStart + 1, pathStart - nameStart - 1)};
    }
    return table;
}

std::optional<fs::path> resolveDxPrefabPath(std::string file, const fs::path& prefabRoot) {
    constexpr std::string_view prefix = "Prefab/";
    constexpr std::string_view suffix = ".prefab.ccreator";
    std::replace(file.begin(), file.end(), '\\', '/');
    if (file.size() <= prefix.size() + suffix.size() || file.compare(0, prefix.size(), prefix) != 0 ||
        file.compare(file.size() - suffix.size(), suffix.size(), suffix) != 0) return std::nullopt;
    file.resize(file.size() - std::string_view(".ccreator").size());
    const auto relative = fs::u8path(file.substr(prefix.size()));
    if (relative.has_root_path() || std::find(relative.begin(), relative.end(), "..") != relative.end())
        return std::nullopt;
    const auto candidate = prefabRoot / relative;
    std::error_code error;
    return fs::is_regular_file(candidate, error) ? std::optional<fs::path>(candidate) : std::nullopt;
}

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string stemOfBasename(const std::string& p) {
    size_t slash = p.find_last_of("/\\");
    std::string base = (slash == std::string::npos) ? p : p.substr(slash + 1);
    size_t dot = base.rfind('.');
    if (dot == std::string::npos || dot == 0) return base;
    return base.substr(0, dot);
}

// os.walk(topdown=True) 的等价递归：先本目录文件（目录项顺序），再按目录项顺序递归子目录。
// 回退查找对**顺序敏感**（重名 basename 时取首个命中），故必须逐序对齐而非用
// recursive_directory_iterator（后者遇到子目录会立即下钻）。
bool walkFindFile(const fs::path& dir, const std::string& targetFilename, fs::path& found) {
    std::error_code ec;
    std::vector<fs::path> files;
    std::vector<fs::path> dirs;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        std::error_code entryEc;
        if (it->is_directory(entryEc)) dirs.push_back(it->path());
        else if (it->is_regular_file(entryEc)) files.push_back(it->path());
    }
    for (const fs::path& f : files) {
        if (f.filename().u8string() == targetFilename) { found = f; return true; }
    }
    for (const fs::path& d : dirs) {
        if (walkFindFile(d, targetFilename, found)) return true;
    }
    return false;
}

// 一个工程可能只装有其中一张表。成功的表保持只读，缺失的表下次仍可加载。
template<class Table>
const Table& cachedLuaTable(const fs::path& path, void (*parse)(const std::string&, Table&)) {
    struct Entry {
        std::mutex mutex;
        std::optional<Table> table;
    };
    static LuaFileCache<Entry> files;
    static const Table empty;
    auto* slot = files.entryFor(path);
    if (!slot) return empty;
    auto& entry = slot->second;
    std::lock_guard<std::mutex> lock(entry.mutex);
    if (!entry.table) {
        const auto* content = cachedLuaSource(slot->first);
        if (!content) return empty;
        Table parsed;
        parse(*content, parsed);
        entry.table.emplace(std::move(parsed));
        if (profEnabled()) std::fprintf(stderr, "[lua-cache] map-parse %s\n", slot->first.u8string().c_str());
    }
    return *entry.table;
}

} // namespace

PrefabIdResolver::PrefabIdResolver(const fs::path& uiRoot, bool dx) {
    if (uiRoot.empty()) return;
    const auto names = uiRoot / "Lua/Def/PREFAB_ID.lua";
    if (dx) {
        // 预览重新加载时读取登记表，使 SVN 更新后的 ID 和路径生效。
        std::string text, error;
        if (readDxTableText(names, text, error)) parsePrefabId(text, dxNames_);
        dxInfo_ = readDxPrefabTable(uiRoot / kDxPrefabTablePath);
    } else {
        vkNames_ = &cachedLuaTable(names, parsePrefabId);
        vkInfo_ = &cachedLuaTable(uiRoot / "Lua/Tab/UIPrefabTab.lua", parsePrefabTab);
    }
}

std::optional<fs::path> PrefabIdResolver::resolvePrefabName(const std::string& name,
                                                           const fs::path& prefabRoot) const {
    const auto idIt = nameToId().find(name);
    if (idIt == nameToId().end()) return std::nullopt;
    const auto infoIt = idToInfo().find(idIt->second);
    if (infoIt == idToInfo().end()) return std::nullopt;

    const std::string& ccreatorPath = infoIt->second.filePath;
    if (!vkInfo_) return resolveDxPrefabPath(ccreatorPath, prefabRoot);
    const std::string prefabRel = replaceAll(ccreatorPath, ".ccreator", "");

    const fs::path absPath = prefabRoot / fs::path(prefabRel);
    std::error_code ec;
    if (fs::exists(absPath, ec)) return absPath;

    // 回退：按 basename（去扩展名）在 prefab_root 下按 os.walk 顺序查找首个命中
    const std::string base = stemOfBasename(prefabRel);
    if (base.empty() || !fs::is_directory(prefabRoot, ec)) return std::nullopt;
    fs::path found;
    if (walkFindFile(prefabRoot, base + ".prefab", found)) return found;
    return std::nullopt;
}

} // namespace pr
