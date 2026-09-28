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

#include <cstdlib>
#include <fstream>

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

// utf-8 + errors="replace"：无效字节序列替换为 U+FFFD
std::string decodeUtf8Replace(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    size_t i = 0;
    const size_t n = raw.size();
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x80) { out.push_back(raw[i]); i++; continue; }
        int extra = 0;
        if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        bool ok = extra > 0 && i + static_cast<size_t>(extra) < n;
        if (ok) {
            for (int k = 1; k <= extra; k++) {
                if ((static_cast<unsigned char>(raw[i + k]) & 0xC0) != 0x80) { ok = false; break; }
            }
        }
        if (!ok) { out += "\xEF\xBF\xBD"; i++; continue; }
        out.append(raw, i, static_cast<size_t>(extra) + 1);
        i += static_cast<size_t>(extra) + 1;
    }
    return out;
}

std::string readTextReplace(const fs::path& path, bool& ok) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { ok = false; return ""; }
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ok = true;
    return decodeUtf8Replace(raw);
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

} // namespace

void PrefabIdResolver::load(const fs::path& clientMuiRoot) {
    if (loaded_) return;

    const fs::path prefabIdPath = clientMuiRoot / "Lua" / "Def" / "PREFAB_ID.lua";
    std::error_code ec;
    if (fs::exists(prefabIdPath, ec)) {
        bool ok = false;
        const std::string content = readTextReplace(prefabIdPath, ok);
        if (ok) parsePrefabId(content, nameToId_);
    }

    const fs::path tabPath = clientMuiRoot / "Lua" / "Tab" / "UIPrefabTab.lua";
    if (fs::exists(tabPath, ec)) {
        bool ok = false;
        const std::string content = readTextReplace(tabPath, ok);
        if (ok) parsePrefabTab(content, idToInfo_);
    }

    loaded_ = true;
}

std::optional<fs::path> PrefabIdResolver::resolvePrefabName(const std::string& name,
                                                           const fs::path& prefabRoot) const {
    const auto idIt = nameToId_.find(name);
    if (idIt == nameToId_.end()) return std::nullopt;
    const auto infoIt = idToInfo_.find(idIt->second);
    if (infoIt == idToInfo_.end()) return std::nullopt;

    const std::string& ccreatorPath = infoIt->second.filePath;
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

PrefabIdResolver& globalPrefabIdResolver() {
    static PrefabIdResolver resolver;
    return resolver;
}

} // namespace pr