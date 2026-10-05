// cocos_clipboard.cpp — 对应 cocos_clipboard.py
#include "cocos_clipboard.h"

#include "json_util.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {
namespace {

constexpr unsigned int kCfText = 1;
constexpr unsigned int kCfUnicodeText = 13;
constexpr unsigned int kGmemMoveable = 0x0002;
#ifndef _WIN32
const char* kBridgeRuntimeEnv = "PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR";
#endif

std::string lowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool contains(const std::vector<int>& v, int x) {
    return std::find(v.begin(), v.end(), x) != v.end();
}

// 对应 _ref_id：dict 且 __id__ 为整数
bool refId(const ordered_json& value, int& out) {
    if (!value.is_object()) return false;
    auto it = value.find("__id__");
    if (it == value.end()) return false;
    if (it->is_number_integer()) { out = it->get<int>(); return true; }
    if (it->is_number_unsigned()) { out = static_cast<int>(it->get<unsigned int>()); return true; }
    return false;
}

bool isOnlyIdKey(const ordered_json& obj) {
    return obj.is_object() && obj.size() == 1 && obj.contains("__id__");
}

std::string typeName(const ordered_json& obj) {
    return strOr(member(obj, "__type__"), "");
}

// 对应 _looks_like_cocos_objects
bool looksLikeCocosObjects(const ordered_json& value) {
    if (value.is_array()) {
        for (const ordered_json& item : value) {
            if (item.is_object() && typeName(item) == "cc.Node") return true;
        }
        return false;
    }
    if (value.is_object()) return typeName(value) == "cc.Node";
    return false;
}

// 对应 _find_cocos_json_container
bool findCocosJsonContainer(const ordered_json& payload, ordered_json& out,
                            std::string& containerKey) {
    if (looksLikeCocosObjects(payload)) {
        out = payload;
        containerKey.clear();
        return true;
    }
    if (payload.is_object()) {
        for (auto it = payload.begin(); it != payload.end(); ++it) {
            if (looksLikeCocosObjects(it.value())) {
                out = it.value();
                containerKey = it.key();
                return true;
            }
        }
    }
    return false;
}

// 对应 _parse_json_payload：解析文本并查找 Cocos 容器
bool parseJsonPayload(const std::string& text, ordered_json& out, std::string& containerKey) {
    if (text.empty()) return false;
    ordered_json parsed;
    try {
        parsed = ordered_json::parse(text);
    } catch (const std::exception&) {
        return false;
    }
    return findCocosJsonContainer(parsed, out, containerKey);
}

// ---------------- UTF 解码（对应 _decode_text） ----------------

bool utf8Strict(const std::string& data, std::string& out) {
    out.clear();
    size_t i = 0;
    const size_t n = data.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        size_t extra = 0;
        unsigned int cp = 0;
        if (c < 0x80) { out.push_back(static_cast<char>(c)); i++; continue; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else return false;
        if (i + extra >= n) return false;
        for (size_t k = 1; k <= extra; k++) {
            const unsigned char cc = static_cast<unsigned char>(data[i + k]);
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        // 过短编码/代理区/越界 → 非法
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800)
            || (extra == 3 && cp < 0x10000)) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        out.append(data, i, extra + 1);
        i += extra + 1;
    }
    return true;
}

bool utf16leStrict(const std::string& data, std::string& out) {
    out.clear();
    if (data.size() % 2 != 0) return false;
    const size_t units = data.size() / 2;
    for (size_t i = 0; i < units; i++) {
        const unsigned int u = static_cast<unsigned char>(data[i * 2])
                               | (static_cast<unsigned char>(data[i * 2 + 1]) << 8);
        if (u >= 0xD800 && u <= 0xDBFF) {
            if (i + 1 >= units) return false;
            const unsigned int lo = static_cast<unsigned char>(data[(i + 1) * 2])
                                    | (static_cast<unsigned char>(data[(i + 1) * 2 + 1]) << 8);
            if (lo < 0xDC00 || lo > 0xDFFF) return false;
            const unsigned int cp = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
            // 重新编码为 UTF-8
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            i++;
        } else if (u >= 0xDC00 && u <= 0xDFFF) {
            return false;
        } else if (u < 0x80) {
            out.push_back(static_cast<char>(u));
        } else if (u < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (u >> 6)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (u >> 12)));
            out.push_back(static_cast<char>(0x80 | ((u >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        }
    }
    return true;
}

// gb18030：以 Windows CP936(GBK) 近似（4 字节 gb18030 序列不覆盖，见文档）
bool gb18030Approx(const std::string& data, std::string& out) {
    out.clear();
#ifdef _WIN32
    if (data.empty()) return true;
    const int wlen = MultiByteToWideChar(936, 0, data.data(), static_cast<int>(data.size()),
                                         nullptr, 0);
    if (wlen <= 0) return false;
    std::wstring wide(static_cast<size_t>(wlen), 0);
    MultiByteToWideChar(936, 0, data.data(), static_cast<int>(data.size()), &wide[0], wlen);
    const int ulen = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, nullptr, 0, nullptr, nullptr);
    if (ulen <= 0) return false;
    out.assign(static_cast<size_t>(ulen), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, &out[0], ulen, nullptr, nullptr);
    return true;
#else
    out = data;
    return true;
#endif
}

bool utf16AnyStrict(const std::string& data, std::string& out) {
    if (data.size() % 2 != 0) return false;
    if (data.size() >= 2) {
        const unsigned char b0 = static_cast<unsigned char>(data[0]);
        const unsigned char b1 = static_cast<unsigned char>(data[1]);
        if (b0 == 0xFF && b1 == 0xFE) return utf16leStrict(data.substr(2), out);
        if (b0 == 0xFE && b1 == 0xFF) {
            std::string swapped;
            swapped.reserve(data.size() - 2);
            for (size_t i = 2; i + 1 < data.size(); i += 2) {
                swapped.push_back(data[i + 1]);
                swapped.push_back(data[i]);
            }
            return utf16leStrict(swapped, out);
        }
    }
    return utf16leStrict(data, out);
}

std::string stripNullOrBlank(const std::string& s) {
    size_t b = 0, e = s.size();
    auto isStrip = [](char c) {
        return c == '\x00' || c == '\r' || c == '\n' || c == '\t' || c == ' ';
    };
    while (b < e && isStrip(s[b])) b++;
    while (e > b && isStrip(s[e - 1])) e--;
    return s.substr(b, e - b);
}

// 对应 _decode_text
std::string decodeText(const std::string& data, unsigned int fmt) {
    if (data.empty()) return "";
    if (fmt == kCfUnicodeText) {
        std::string text;
        utf16leStrict(data, text);   // Python errors="ignore"：失败时尽量解出
        if (text.empty()) {
            // errors="ignore"：逐单元宽松解码
            text.clear();
            const size_t units = data.size() / 2;
            for (size_t i = 0; i < units; i++) {
                const unsigned int u = static_cast<unsigned char>(data[i * 2])
                                       | (static_cast<unsigned char>(data[i * 2 + 1]) << 8);
                if (u >= 0xD800 && u <= 0xDFFF) continue;   // 忽略孤立代理
                if (u < 0x80) text.push_back(static_cast<char>(u));
                else if (u < 0x800) {
                    text.push_back(static_cast<char>(0xC0 | (u >> 6)));
                    text.push_back(static_cast<char>(0x80 | (u & 0x3F)));
                } else {
                    text.push_back(static_cast<char>(0xE0 | (u >> 12)));
                    text.push_back(static_cast<char>(0x80 | ((u >> 6) & 0x3F)));
                    text.push_back(static_cast<char>(0x80 | (u & 0x3F)));
                }
            }
        }
        while (!text.empty() && text.back() == '\x00') text.pop_back();
        return text;
    }
    std::string decoded;
    std::string body = data;
    bool hasBom = body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF
                  && static_cast<unsigned char>(body[1]) == 0xBB
                  && static_cast<unsigned char>(body[2]) == 0xBF;
    if (utf8Strict(hasBom ? body.substr(3) : body, decoded)) {
        const std::string stripped = stripNullOrBlank(decoded);
        if (!stripped.empty()) return stripped;
    }
    if (utf16leStrict(data, decoded)) {
        const std::string stripped = stripNullOrBlank(decoded);
        if (!stripped.empty()) return stripped;
    }
    if (utf16AnyStrict(data, decoded)) {
        const std::string stripped = stripNullOrBlank(decoded);
        if (!stripped.empty()) return stripped;
    }
    if (gb18030Approx(data, decoded)) {
        const std::string stripped = stripNullOrBlank(decoded);
        if (!stripped.empty()) return stripped;
    }
    return "";
}

// 对应 _is_cocos_candidate
bool isCocosCandidate(const ClipboardFormat& entry) {
    const std::string name = lowerAscii(entry.name);
    for (const char* token : {"cocos", "creator", "cc.node", "node"}) {
        if (name.find(token) != std::string::npos) return true;
    }
    return entry.text.find("__type__") != std::string::npos
           && entry.text.find("cc.Node") != std::string::npos;
}

// Python str[:n]（按码点截断）
std::string utf8Truncate(const std::string& s, size_t maxCodepoints) {
    size_t count = 0;
    size_t i = 0;
    while (i < s.size() && count < maxCodepoints) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if (c >= 0xF0) len = 4;
        else if (c >= 0xE0) len = 3;
        else if (c >= 0xC0) len = 2;
        if (i + len > s.size()) len = 1;
        i += len;
        count++;
    }
    return s.substr(0, i);
}

// ---------------- 负载算法 ----------------

// 对应 _collect_node_subtree_ids
std::vector<int> collectNodeSubtreeIds(const ordered_json& data, int nodeId) {
    std::vector<int> result;
    std::function<void(int)> walk = [&](int currentId) {
        if (contains(result, currentId) || currentId < 0
            || currentId >= static_cast<int>(data.size())) return;
        const ordered_json& obj = data[currentId];
        if (!obj.is_object() || typeName(obj) != "cc.Node") return;
        result.push_back(currentId);
        const ordered_json& children = member(obj, "_children");
        if (children.is_array()) {
            for (const ordered_json& childRef : children) {
                int childId = 0;
                if (refId(childRef, childId)) walk(childId);
            }
        }
    };
    walk(nodeId);
    return result;
}

// 对应 _iter_ref_ids
void iterRefIds(const ordered_json& value, const std::set<std::string>& skipKeys,
                std::vector<int>& out) {
    if (value.is_array()) {
        for (const ordered_json& item : value) iterRefIds(item, skipKeys, out);
        return;
    }
    if (value.is_object()) {
        if (isOnlyIdKey(value)) {
            int id = 0;
            if (refId(value, id)) out.push_back(id);
            return;
        }
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (skipKeys.count(it.key())) continue;
            iterRefIds(it.value(), skipKeys, out);
        }
    }
}

// 对应 _component_node_id
bool componentNodeId(const ordered_json& obj, int& out) {
    if (!obj.is_object()) return false;
    const ordered_json& node = member(obj, "node");
    return refId(node, out);
}

// 对应 _should_copy_ref_object
bool shouldCopyRefObject(const ordered_json& data, int ref, const std::set<int>& nodeIdSet) {
    if (ref < 0 || ref >= static_cast<int>(data.size())) return false;
    const ordered_json& obj = data[ref];
    if (!obj.is_object()) return false;
    if (typeName(obj) == "cc.Node") return nodeIdSet.count(ref) > 0;
    int owner = 0;
    if (componentNodeId(obj, owner)) return nodeIdSet.count(owner) > 0;
    return true;
}

// 对应 _collect_clipboard_object_ids
std::vector<int> collectClipboardObjectIds(const ordered_json& data, int nodeId) {
    const std::vector<int> nodeIds = collectNodeSubtreeIds(data, nodeId);
    const std::set<int> nodeIdSet(nodeIds.begin(), nodeIds.end());
    std::set<int> objectIds(nodeIds.begin(), nodeIds.end());
    for (int nid : nodeIds) {
        const ordered_json& obj = data[nid];
        const ordered_json& comps = member(obj, "_components");
        if (comps.is_array()) {
            for (const ordered_json& compRef : comps) {
                int compId = 0;
                if (refId(compRef, compId)) objectIds.insert(compId);
            }
        }
        int prefabRef = 0;
        if (refId(member(obj, "_prefab"), prefabRef)) objectIds.insert(prefabRef);
    }
    for (int index = 0; index < static_cast<int>(data.size()); index++) {
        const ordered_json& obj = data[index];
        if (!obj.is_object()) continue;
        int owner = 0;
        if (componentNodeId(obj, owner) && nodeIdSet.count(owner)) objectIds.insert(index);
    }

    std::deque<int> queue(objectIds.begin(), objectIds.end());
    std::set<int> seen;
    while (!queue.empty()) {
        const int currentId = queue.front();
        queue.pop_front();
        if (seen.count(currentId) || currentId < 0
            || currentId >= static_cast<int>(data.size())) continue;
        seen.insert(currentId);
        const ordered_json& obj = data[currentId];
        if (!obj.is_object()) continue;
        std::set<std::string> skipKeys;
        if (typeName(obj) == "cc.Node") {
            skipKeys.insert("_prefab");
            if (currentId == nodeId) skipKeys.insert("_parent");
        }
        std::vector<int> refs;
        iterRefIds(obj, skipKeys, refs);
        for (int ref : refs) {
            if (objectIds.count(ref)) continue;
            if (shouldCopyRefObject(data, ref, nodeIdSet)) {
                objectIds.insert(ref);
                queue.push_back(ref);
            }
        }
    }

    std::vector<int> ordered;
    ordered.push_back(nodeId);
    for (int index = 0; index < static_cast<int>(data.size()); index++) {
        if (index != nodeId && objectIds.count(index)) ordered.push_back(index);
    }
    return ordered;
}

// 对应 _remap_refs
ordered_json remapRefs(const ordered_json& value, const std::map<int, int>& idMap) {
    if (value.is_array()) {
        ordered_json out = ordered_json::array();
        for (const ordered_json& item : value) out.push_back(remapRefs(item, idMap));
        return out;
    }
    if (value.is_object()) {
        if (isOnlyIdKey(value)) {
            auto it = idMap.find(value["__id__"].get<int>());
            if (it == idMap.end()) return ordered_json();
            ordered_json out = ordered_json::object();
            out["__id__"] = it->second;
            return out;
        }
        ordered_json out = ordered_json::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (it.key() == "_prefab") out[it.key()] = nullptr;
            else out[it.key()] = remapRefs(it.value(), idMap);
        }
        return out;
    }
    return value;   // 标量
}

std::string nowIsoSeconds() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tm);
    return buf;
}

} // namespace

// ---------------- Win32 剪贴板 ----------------

#ifdef _WIN32
namespace {

std::string win32LastError(const std::string& prefix) {
    return prefix + ": Win32 error " + std::to_string(GetLastError());
}

bool openClipboardChecked(std::string& err) {
    if (!OpenClipboard(nullptr)) { err = win32LastError("OpenClipboard failed"); return false; }
    return true;
}

std::string formatName(unsigned int fmt) {
    if (fmt == kCfText) return "CF_TEXT";
    if (fmt == kCfUnicodeText) return "CF_UNICODETEXT";
    wchar_t buf[256] = {0};
    const int length = GetClipboardFormatNameW(fmt, buf, 256);
    if (length > 0) {
        const int ulen = WideCharToMultiByte(CP_UTF8, 0, buf, length, nullptr, 0, nullptr, nullptr);
        std::string out(static_cast<size_t>(ulen), '\0');
        WideCharToMultiByte(CP_UTF8, 0, buf, length, &out[0], ulen, nullptr, nullptr);
        return out;
    }
    return "FORMAT_" + std::to_string(fmt);
}

std::string readFormatBytes(unsigned int fmt) {
    HANDLE handle = GetClipboardData(fmt);
    if (handle == nullptr) return "";
    const SIZE_T size = GlobalSize(handle);
    if (size == 0) return "";
    void* ptr = GlobalLock(handle);
    if (ptr == nullptr) return "";
    std::string out(static_cast<size_t>(size), '\0');
    std::memcpy(&out[0], ptr, static_cast<size_t>(size));
    GlobalUnlock(handle);
    return out;
}

} // namespace
#endif

std::vector<ClipboardFormat> sampleCocosClipboard() {
    std::vector<ClipboardFormat> entries;
#ifdef _WIN32
    std::string err;
    if (!openClipboardChecked(err)) return entries;
    try {
        unsigned int fmt = 0;
        while (true) {
            fmt = EnumClipboardFormats(fmt);
            if (fmt == 0) break;
            ClipboardFormat entry;
            entry.fmt = fmt;
            entry.name = formatName(fmt);
            entry.data = readFormatBytes(fmt);
            entry.text = decodeText(entry.data, fmt);
            ordered_json container;
            std::string containerKey;
            if (parseJsonPayload(entry.text, container, containerKey)) {
                entry.jsonPayload = container;
                entry.jsonContainerKey = containerKey;
                entry.hasJson = true;
            }
            entries.push_back(std::move(entry));
        }
    } catch (...) {
    }
    CloseClipboard();
#else
    (void)entries;
#endif
    return entries;
}

std::vector<std::string> describeClipboardFormats(const std::vector<ClipboardFormat>& entries) {
    std::vector<std::string> lines;
    for (const ClipboardFormat& entry : entries) {
        const std::string marker = isCocosCandidate(entry) ? " *" : "  ";
        std::string preview = entry.text;
        for (char& c : preview) {
            if (c == '\r' || c == '\n') c = ' ';
        }
        if (preview.size() > 0) preview = utf8Truncate(preview, 160);
        const std::string jsonNote = entry.hasJson ? " json" : "";
        lines.push_back(marker + " fmt=" + std::to_string(entry.fmt) + " name=" + entry.name
                        + " bytes=" + std::to_string(entry.data.size()) + jsonNote + " " + preview);
    }
    return lines;
}

std::vector<ordered_json> buildNodeSubtreePayload(const std::string& prefabPath,
                                                  const std::string& nodeId) {
    std::string raw;
    std::string err;
    if (!readFileBin(u8path(prefabPath), raw, err)) {
        throw std::runtime_error("Invalid prefab JSON: " + prefabPath);
    }
    ordered_json data;
    try {
        data = ordered_json::parse(raw);
    } catch (const std::exception&) {
        throw std::runtime_error("Invalid prefab JSON: " + prefabPath);
    }
    if (!data.is_array()) throw std::runtime_error("Invalid prefab JSON: " + prefabPath);

    return buildNodeSubtreePayloadFromDocument(data, nodeId);
}

std::vector<ordered_json> buildNodeSubtreePayloadFromDocument(const ordered_json& data, const std::string& nodeId) {
    if (!data.is_array()) throw std::runtime_error("Invalid prefab JSON document");

    int selectedId = -1;
    {
        std::string s = nodeId;
        // Python int(str)：允许前后空白与正负号，其余非法
        size_t b = 0, e = s.size();
        while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
        while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
        const std::string t = s.substr(b, e - b);
        bool ok = !t.empty();
        size_t i = 0;
        bool neg = false;
        if (ok && (t[0] == '+' || t[0] == '-')) { neg = t[0] == '-'; i = 1; }
        if (i >= t.size()) ok = false;
        long long value = 0;
        for (; ok && i < t.size(); i++) {
            if (t[i] < '0' || t[i] > '9') { ok = false; break; }
            value = value * 10 + (t[i] - '0');
        }
        if (!ok) throw std::runtime_error("Invalid node id: " + nodeId);
        selectedId = static_cast<int>(neg ? -value : value);
    }
    if (selectedId < 0 || selectedId >= static_cast<int>(data.size())) {
        throw std::runtime_error("Node id out of range: " + nodeId);
    }
    if (!data[selectedId].is_object() || typeName(data[selectedId]) != "cc.Node") {
        throw std::runtime_error("Selected object is not cc.Node: " + nodeId);
    }

    const std::vector<int> objectIds = collectClipboardObjectIds(data, selectedId);
    std::map<int, int> idMap;
    for (size_t newId = 0; newId < objectIds.size(); newId++) idMap[objectIds[newId]] = static_cast<int>(newId);

    std::vector<ordered_json> cloned;
    for (int oldId : objectIds) {
        ordered_json mapped = remapRefs(data[oldId], idMap);
        if (oldId == selectedId && mapped.is_object()) mapped["_parent"] = nullptr;
        cloned.push_back(std::move(mapped));
    }
    return cloned;
}

#ifdef _WIN32
std::string bridgeRuntimeDir() {
    const DWORD configuredLength = GetEnvironmentVariableW(L"PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR", nullptr, 0);
    if (configuredLength > 1) {
        std::wstring configured(configuredLength, L'\0');
        const DWORD got = GetEnvironmentVariableW(L"PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR", configured.data(), configuredLength);
        if (got > 0 && got < configuredLength) {
            configured.resize(got);
            std::error_code ec;
            const auto full = fs::absolute(fs::path(configured), ec);
            return ec ? fs::path(configured).u8string() : full.u8string();
        }
    }
    wchar_t tmp[MAX_PATH];
    const DWORD len = GetTempPathW(MAX_PATH, tmp);
    std::string out;
    if (len > 0) {
        const int ulen = WideCharToMultiByte(CP_UTF8, 0, tmp, static_cast<int>(len), nullptr, 0,
                                             nullptr, nullptr);
        out.assign(static_cast<size_t>(ulen), '\0');
        WideCharToMultiByte(CP_UTF8, 0, tmp, static_cast<int>(len), &out[0], ulen, nullptr, nullptr);
    }
    if (!out.empty() && (out.back() == '\\' || out.back() == '/')) out.pop_back();
    return out + "\\prefab_preview_cocos_bridge";
}
#else
std::string bridgeRuntimeDir() {
    const char* configured = std::getenv(kBridgeRuntimeEnv);
    if (configured != nullptr && *configured != '\0') return configured;
    return "/tmp/prefab_preview_cocos_bridge";
}
#endif

std::string bridgePayloadPath() {
    return bridgeRuntimeDir() + "\\prefab_preview_node.json";
}

std::string writeNodeSubtreeBridgePayload(const std::string& prefabPath,
                                          const std::string& nodeId, const std::string& nodeName) {
    return writeNodeSubtreeBridgePayload(prefabPath, nodeId, nodeName, nullptr);
}

std::string writeNodeSubtreeBridgePayload(const std::string& prefabPath,
                                          const std::string& nodeId,
                                          const std::string& nodeName, const ordered_json* document) {
    const std::vector<ordered_json> objects = document ? buildNodeSubtreePayloadFromDocument(*document, nodeId)
                                                     : buildNodeSubtreePayload(prefabPath, nodeId);
    ordered_json payload = ordered_json::object();
    payload["version"] = 1;
    payload["source"] = "prefab_preview";
    std::error_code ec;
    std::string abs = fs::absolute(u8path(prefabPath), ec).u8string();
    fs::path absPath = u8path(abs);
    absPath.make_preferred();
    payload["prefabPath"] = absPath.u8string();
    payload["nodeId"] = nodeId;
    payload["nodeName"] = nodeName;
    payload["createdAt"] = nowIsoSeconds();
    ordered_json arr = ordered_json::array();
    for (const ordered_json& obj : objects) arr.push_back(obj);
    payload["objects"] = std::move(arr);
    return writeNodeSubtreeBridgePayload(payload);
}

std::string writeNodeSubtreeBridgePayload(const ordered_json& payload) {
    const std::string dir = bridgeRuntimeDir();
    std::error_code ec;
    fs::create_directories(u8path(dir), ec);
    if (ec) throw std::runtime_error("无法创建桥接目录：" + ec.message());
    const std::string finalPath = bridgePayloadPath();
    std::string werr;
    if (!writeFileAtomic(u8path(finalPath), payload.dump(-1, ' ', false), werr)) {
        throw std::runtime_error(werr);
    }
    return finalPath;
}

std::string replaceSampleJson(const ClipboardFormat& sample,
                              const std::vector<ordered_json>& objects) {
    if (sample.text.empty()) {
        throw std::runtime_error("Clipboard format " + sample.name + " is not text JSON.");
    }
    ordered_json parsed;
    try {
        parsed = ordered_json::parse(sample.text);
    } catch (const std::exception&) {
        throw std::runtime_error("Clipboard format " + sample.name + " is not text JSON.");
    }
    ordered_json replacement;
    ordered_json arr = ordered_json::array();
    for (const ordered_json& obj : objects) arr.push_back(obj);
    if (!sample.jsonContainerKey.empty()) {
        replacement = parsed;
        replacement[sample.jsonContainerKey] = std::move(arr);
    } else if (parsed.is_array()) {
        replacement = std::move(arr);
    } else if (parsed.is_object() && typeName(parsed) == "cc.Node") {
        replacement = objects.empty() ? ordered_json::object() : objects[0];
    } else {
        throw std::runtime_error("Unsupported Cocos clipboard JSON shape in " + sample.name + ".");
    }
    return replacement.dump(-1, ' ', false);
}

std::string encodeLikeSample(const ClipboardFormat& sample, const std::string& text) {
    auto utf16le = [](const std::string& s) {
        std::string out;
        out.reserve(s.size() * 2 + 2);
        for (unsigned char c : s) { out.push_back(static_cast<char>(c)); out.push_back('\0'); }
        out.push_back('\0');
        out.push_back('\0');
        return out;
    };
    if (sample.fmt == kCfUnicodeText) return utf16le(text);
    const size_t prefixLen = std::min<size_t>(8, sample.data.size());
    const std::string prefix = sample.data.substr(0, prefixLen);
    bool utf16Like = prefix.size() >= 2 && static_cast<unsigned char>(prefix[0]) == 0xFF
                     && static_cast<unsigned char>(prefix[1]) == 0xFE;
    for (size_t i = 1; i < prefix.size() && !utf16Like; i += 2) {
        if (prefix[i] == '\0') utf16Like = true;
    }
    if (utf16Like) return utf16le(text);
    std::string encoded = text;
    if (!sample.data.empty() && sample.data.back() == '\0') encoded.push_back('\0');
    return encoded;
}

#ifdef _WIN32
namespace {

bool allocClipboardData(const std::string& data, HANDLE& handle, std::string& err) {
    handle = GlobalAlloc(kGmemMoveable, data.size());
    if (handle == nullptr) { err = win32LastError("GlobalAlloc failed"); return false; }
    void* ptr = GlobalLock(handle);
    if (ptr == nullptr) {
        GlobalFree(handle);
        handle = nullptr;
        err = win32LastError("GlobalLock failed");
        return false;
    }
    if (!data.empty()) std::memcpy(ptr, data.data(), data.size());
    GlobalUnlock(handle);
    return true;
}

bool setClipboardPayload(const std::vector<std::pair<unsigned int, std::string>>& formats,
                         std::string& err) {
    if (!openClipboardChecked(err)) return false;
    std::vector<HANDLE> owned;
    bool ok = true;
    if (!EmptyClipboard()) {
        err = win32LastError("EmptyClipboard failed");
        ok = false;
    }
    if (ok) {
        for (const auto& fmtData : formats) {
            HANDLE handle = nullptr;
            std::string allocErr;
            if (!allocClipboardData(fmtData.second, handle, allocErr)) { err = allocErr; ok = false; break; }
            owned.push_back(handle);
            if (!SetClipboardData(fmtData.first, handle)) {
                err = win32LastError("SetClipboardData failed for format " + std::to_string(fmtData.first));
                ok = false;
                break;
            }
            owned.pop_back();
        }
    }
    for (HANDLE handle : owned) GlobalFree(handle);
    CloseClipboard();
    return ok;
}

} // namespace
#endif

bool copyNodeSubtreeToCocos(const std::string& prefabPath, const std::string& nodeId,
                            std::string& usedFormatName, std::string& err) {
#ifdef _WIN32
    std::vector<ClipboardFormat> entries = sampleCocosClipboard();
    std::vector<ClipboardFormat> candidates;
    for (const ClipboardFormat& entry : entries) {
        if (isCocosCandidate(entry)) candidates.push_back(entry);
    }
    if (candidates.empty()) {
        err = "请先在 Cocos Creator 中复制任意节点，再回到这里执行 Ctrl+C。";
        return false;
    }
    const std::vector<ordered_json> objects = buildNodeSubtreePayload(prefabPath, nodeId);
    std::vector<std::string> errors;
    for (const ClipboardFormat& sample : candidates) {
        if (!sample.hasJson) {
            errors.push_back(sample.name + ": not JSON");
            continue;
        }
        try {
            const std::string payloadText = replaceSampleJson(sample, objects);
            const std::string payloadBytes = encodeLikeSample(sample, payloadText);
            std::vector<std::pair<unsigned int, std::string>> formats;
            formats.emplace_back(sample.fmt, payloadBytes);
            if (sample.fmt != kCfUnicodeText) {
                std::string u16;
                for (unsigned char c : payloadText) { u16.push_back(static_cast<char>(c)); u16.push_back('\0'); }
                u16.push_back('\0');
                u16.push_back('\0');
                formats.emplace_back(kCfUnicodeText, u16);
            }
            std::string setErr;
            if (!setClipboardPayload(formats, setErr)) {
                errors.push_back(sample.name + ": " + setErr);
                continue;
            }
            usedFormatName = sample.name;
            return true;
        } catch (const std::exception& exc) {
            errors.push_back(sample.name + ": " + exc.what());
        }
    }
    std::string joined;
    for (size_t i = 0; i < errors.size(); i++) {
        if (i > 0) joined += "; ";
        joined += errors[i];
    }
    err = "未能识别可写的 Cocos 剪贴板 JSON 格式；" + joined;
    return false;
#else
    (void)prefabPath; (void)nodeId; (void)usedFormatName;
    err = "剪贴板仅支持 Windows";
    return false;
#endif
}

} // namespace pr
