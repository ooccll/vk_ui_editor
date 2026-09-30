// search_index.cpp — prefab 搜索索引（对应参考实现的 search_index.py）
//
// 与 Python 原版逐函数对齐；所有打分函数保持同构，以便用「C++ 结果 vs Python 结果」对拍。
// 已知的等价边界（明示，不做静默近似）：
//   * 字符串 lower 用 ASCII 规则（语料为 ASCII + CJK；Python str.lower() 对 CJK 无影响）。
//   * 空白判定按 Unicode White_Space 常见集合处理（含 U+3000/U+00A0）。
//   * round(x, n) 用「正确舍入到 n 位小数」（snprintf %.nf），与 Python 的 round-half-even 一致。
#include "search_index.h"

#include "font_tables.h"
#include "index_binary.h"
#include "json_util.h"
#include "layout_world.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {
namespace {

// ---------------------------------------------------------------- 字符串基础

bool isUnicodeSpace(uint32_t cp) {
    switch (cp) {
        case 0x20: case 0x09: case 0x0A: case 0x0D: case 0x0C: case 0x0B:
        case 0x85: case 0xA0: case 0x1680:
        case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
            return true;
        default:
            return cp >= 0x2000 && cp <= 0x200A;
    }
}

std::string utf8Of(uint32_t cp) { return codepointsToUtf8({cp}); }

// _normalize_spaces：\s+ → 单空格，去首尾，lower
std::string normalizeSpaces(const std::string& text) {
    std::string out;
    bool pendingSpace = false;
    bool started = false;
    for (uint32_t cp : utf8ToCodepoints(text)) {
        if (isUnicodeSpace(cp)) {
            if (started) pendingSpace = true;
            continue;
        }
        if (pendingSpace) { out.push_back(' '); pendingSpace = false; }
        out += utf8Of(cp);
        started = true;
    }
    return asciiLower(out);
}

// _normalize_ui_text：CR/LF → 空格，\s+ 折叠，去首尾；**不** lower
std::string normalizeUiText(const std::string& text) {
    std::string replaced;
    for (char c : text) {
        if (c == '\r' || c == '\n') replaced.push_back(' ');
        else replaced.push_back(c);
    }
    std::string out;
    bool pendingSpace = false;
    bool started = false;
    for (uint32_t cp : utf8ToCodepoints(replaced)) {
        if (isUnicodeSpace(cp)) {
            if (started) pendingSpace = true;
            continue;
        }
        if (pendingSpace) { out.push_back(' '); pendingSpace = false; }
        out += utf8Of(cp);
        started = true;
    }
    return out;
}

// _strip_rich_tags：re.sub(r"<[^>]+>", "", text)
std::string stripRichTags(const std::string& text) {
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '<') {
            size_t j = text.find('>', i + 1);
            if (j != std::string::npos && j > i + 1) { i = j + 1; continue; }
        }
        out.push_back(text[i]);
        i++;
    }
    return out;
}

bool isAsciiAlnum(uint32_t cp) {
    return (cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
}
bool isCjk(uint32_t cp) { return cp >= 0x4E00 && cp <= 0x9FFF; }

// _tokenize：驼峰切分 → 分隔符替换 → [A-Za-z0-9]+ / [\u4e00-\u9fff]+ 取词并 lower
std::vector<std::string> tokenize(const std::string& text) {
    std::vector<std::string> tokens;
    if (text.empty()) return tokens;

    std::string split;
    split.reserve(text.size() + 8);
    for (size_t i = 0; i < text.size(); i++) {
        char c = text[i];
        if (i > 0) {
            char p = text[i - 1];
            const bool prevLowerOrDigit = (p >= 'a' && p <= 'z') || (p >= '0' && p <= '9');
            if (prevLowerOrDigit && c >= 'A' && c <= 'Z') split.push_back(' ');
        }
        if (c == '\\' || c == '/' || c == '_' || c == '-') split.push_back(' ');
        else split.push_back(c);
    }

    std::string run;
    int runClass = 0;  // 1 = alnum, 2 = cjk
    auto flush = [&]() {
        if (!run.empty()) {
            tokens.push_back(runClass == 1 ? asciiLower(run) : run);
            run.clear();
        }
        runClass = 0;
    };
    for (uint32_t cp : utf8ToCodepoints(split)) {
        int cls = 0;
        if (isAsciiAlnum(cp)) cls = 1;
        else if (isCjk(cp)) cls = 2;
        if (cls == 0) { flush(); continue; }
        if (runClass != 0 && cls != runClass) flush();
        runClass = cls;
        run += utf8Of(cp);
    }
    flush();
    return tokens;
}

// round(x, n) 的 Python 语义：正确舍入到 n 位小数（half-even at exact ties）
double roundDigits(double value, int digits) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", digits, value);
    return std::strtod(buf, nullptr);
}

// Python round(x)：half-even 到整数
long pythonRoundInt(double value) { return std::nearbyint(value); }

std::string jsonStr(const ordered_json& v, const std::string& def = "") {
    return v.is_string() ? v.get<std::string>() : def;
}

std::string stripped(const std::string& s, const std::string& chars) {
    size_t b = 0, e = s.size();
    while (b < e && chars.find(s[b]) != std::string::npos) b++;
    while (e > b && chars.find(s[e - 1]) != std::string::npos) e--;
    return s.substr(b, e - b);
}

std::string trimAscii(const std::string& s) {
    // Python str.strip() 默认去空白：这里按 UTF-8 空白集处理
    std::vector<uint32_t> cps = utf8ToCodepoints(s);
    size_t b = 0, e = cps.size();
    while (b < e && isUnicodeSpace(cps[b])) b++;
    while (e > b && isUnicodeSpace(cps[e - 1])) e--;
    return codepointsToUtf8(std::vector<uint32_t>(cps.begin() + b, cps.begin() + e));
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

// ---------------------------------------------------------------- 索引常量

const std::vector<std::pair<std::string, std::vector<std::string>>> kQueryAliases = {
    {"panel", {"panel", "界面", "面板"}},
    {"widget", {"widget", "子界面", "动态加载", "动态预制"}},
    {"fullscreen", {"fullscreen", "full screen", "全屏"}},
    {"popup", {"popup", "pop", "弹窗", "弹出", "确认框", "二次确认"}},
    {"left_side", {"left side", "leftside", "左侧", "左边", "左面板", "左栏"}},
    {"right_side", {"right side", "rightside", "右侧", "右边", "右面板", "右栏"}},
    {"left_nav", {"left nav", "左导航", "左侧导航", "左边导航"}},
    {"right_detail", {"detail", "details", "右详情", "右侧详情", "详情"}},
    {"middle_content", {"middle content", "center content", "中部内容", "中间内容", "中间区"}},
    {"bottom_nav", {"bottom nav", "底部导航", "底栏", "底部栏"}},
    {"tab", {"tab", "tabs", "页签", "标签"}},
    {"list", {"list", "cell", "列表", "表格", "清单"}},
    {"tableview", {"tableview", "table view", "luatableview", "lua table view", "表格视图", "表视图"}},
    {"scrollview", {"scrollview", "scroll view", "scroll", "滚动", "滚动区"}},
    {"toggle", {"toggle", "tog", "单选", "复选", "切换"}},
    {"editbox", {"editbox", "edit box", "search", "input", "输入", "搜索"}},
    {"tree", {"tree", "树", "树状"}},
    {"progress", {"progress", "进度"}},
    {"slider", {"slider", "滑动", "拖动条"}},
    {"pageview", {"pageview", "page view", "翻页"}},
    {"mask", {"mask", "蒙版", "遮罩", "裁剪"}},
    {"button", {"button", "btn", "按钮"}},
    {"reward", {"reward", "award", "奖励"}},
    {"help", {"help", "rule", "statement", "帮助", "规则", "说明"}},
    {"currency", {"currency", "coin", "money", "货币", "金币"}},
    {"head", {"head", "portrait", "头像"}},
    {"download", {"download", "下载"}},
    {"bag", {"bag", "背包"}},
    {"confirmation", {"confirmation", "confirm", "确认"}},
    {"content_shell", {"content shell", "contentshell", "内容壳", "壳"}},
    {"safe_area", {"safe area", "safearea", "安全区"}},
};

const std::vector<std::pair<std::string, std::vector<std::string>>> kPathTagPatterns = {
    {"fullscreen", {"panelfullscreen", "fullscreen"}},
    {"popup", {"panelpop", "popup", "normalconfirmation", "confirmation"}},
    {"left_side", {"panelleftside", "leftbag"}},
    {"right_side", {"panelrightside", "rightbag"}},
    {"tab", {"tab", "toggle", "listtogcell", "tog"}},
    {"list", {"listcell", "cell", "table"}},
    {"editbox", {"editbox", "search"}},
    {"progress", {"progressbar", "progress"}},
    {"slider", {"slider",}},
    {"tree", {"tree",}},
    {"reward", {"reward", "award", "treasurebox"}},
    {"help", {"help", "statement", "rule"}},
    {"currency", {"currency", "coin"}},
    {"head", {"head",}},
    {"download", {"download",}},
    {"bag", {"bag",}},
};

const std::vector<std::string> kKeyNodePrefixes = {
    "AniAll", "WidgetAni", "WidgetAnchor", "WidgetContentShell", "ScrollView",
    "Btn", "Tog", "Label", "Img", "Edit", "Mask", "TableView", "ProgressBar", "Slider",
};

const std::set<std::string> kSideContentComponentTypes = {
    "cc.Sprite", "cc.SpriteExt", "cc.Label", "cc.RichText", "cc.Button",
    "cc.ScrollView", "cc.LuaTableView", "cc.Toggle", "cc.EditBox",
};
const std::set<std::string> kSpriteComponentTypes = {"cc.Sprite", "cc.SpriteExt"};
const std::vector<std::string> kSpriteImageExtensions = {".png", ".jpg", ".jpeg", ".bmp", ".webp", ".tga"};
constexpr double kSideContentMainRatio = 0.55;
constexpr double kSideContentStrongRatio = 0.20;
constexpr double kSideContentPresentRatio = 0.05;
constexpr double kSideContentOppositeMaxRatio = 0.20;

int sideOfTag(const std::string& tag) {  // SIDE_STRUCTURE_TAGS
    if (tag == "left_side") return 1;
    if (tag == "right_side") return 2;
    return 0;
}
const char* sideName(int side) { return side == 1 ? "left" : (side == 2 ? "right" : ""); }

std::vector<std::string> sideSpecificPatterns(const std::string& tag) {
    if (tag == "left_side") return {"panelleftside", "widgetleftside", "widgetleftbag", "leftside", "leftbag"};
    if (tag == "right_side") return {"panelrightside", "widgetrightside", "widgetrightbag", "rightside", "rightbag"};
    return {};
}

// ---------------------------------------------------------------- sprite 别名

std::string splitextExt(const std::string& text) {
    // os.path.splitext：扩展名取最后一个路径分隔符之后的最右点
    size_t slash = text.find_last_of("/\\");
    size_t searchFrom = (slash == std::string::npos) ? 0 : slash + 1;
    size_t dot = text.rfind('.');
    if (dot == std::string::npos || dot < searchFrom) return "";
    // 前导点不算扩展名（如 ".bashrc"）
    if (dot == searchFrom) return "";
    return text.substr(dot);
}

std::string withoutSpriteExt(const std::string& value) {
    const std::string ext = splitextExt(value);
    if (!ext.empty()) {
        std::string lext = asciiLower(ext);
        for (const std::string& e : kSpriteImageExtensions) {
            if (lext == e) return value.substr(0, value.size() - ext.size());
        }
    }
    return value;
}

std::string normalizeSpriteAlias(const std::string& value) {
    std::string text = trimAscii(value);
    text = stripped(text, "\"");
    text = stripped(text, "'");
    text = replaceAll(text, "\\", "/");
    size_t slash = text.rfind('/');
    if (slash != std::string::npos) text = text.substr(slash + 1);
    return asciiLower(text);
}

void addSpriteAliasVariants(std::set<std::string>& aliases, const std::string& value) {
    std::string raw = trimAscii(value);
    raw = stripped(raw, "\"");
    raw = stripped(raw, "'");
    raw = replaceAll(raw, "\\", "/");
    if (raw.empty()) return;

    std::vector<std::string> candidates{raw};
    size_t slash = raw.rfind('/');
    std::string basename = (slash == std::string::npos) ? raw : raw.substr(slash + 1);
    if (!basename.empty() && basename != raw) candidates.push_back(basename);

    for (const std::string& candidate : candidates) {
        if (candidate.empty()) continue;
        aliases.insert(candidate);
        const std::string stem = withoutSpriteExt(candidate);
        if (!stem.empty() && stem != candidate) aliases.insert(stem);
    }
}

struct SpriteAliasSortKey {
    int hasExt;
    size_t len;
    std::string lower;
    bool operator<(const SpriteAliasSortKey& o) const {
        if (hasExt != o.hasExt) return hasExt < o.hasExt;
        if (len != o.len) return len < o.len;
        return lower < o.lower;
    }
};

SpriteAliasSortKey spriteAliasSortKey(const std::string& value) {
    const std::string ext = splitextExt(value);
    int hasExt = 1;
    if (!ext.empty()) {
        std::string lext = asciiLower(ext);
        for (const std::string& e : kSpriteImageExtensions) {
            if (lext == e) { hasExt = 0; break; }
        }
    }
    return SpriteAliasSortKey{hasExt, value.size(), asciiLower(value)};
}

std::vector<std::string> sortSpriteAliases(std::vector<std::string> aliases) {
    std::stable_sort(aliases.begin(), aliases.end(),
                     [](const std::string& a, const std::string& b) {
                         return spriteAliasSortKey(a) < spriteAliasSortKey(b);
                     });
    return aliases;
}

std::set<std::string> spriteQueryKeys(const std::string& query) {
    std::string raw = trimAscii(query);
    std::set<std::string> keys;
    if (raw.empty()) return keys;
    std::set<std::string> aliases;
    addSpriteAliasVariants(aliases, raw);
    for (const std::string& alias : aliases) {
        std::string norm = normalizeSpriteAlias(alias);
        if (!norm.empty()) keys.insert(norm);
    }
    return keys;
}

// ---------------------------------------------------------------- item 取值

std::set<std::string> stringSet(const ordered_json& v) {
    std::set<std::string> out;
    if (v.is_array()) {
        for (const ordered_json& e : v) {
            if (e.is_string()) out.insert(e.get<std::string>());
        }
    }
    return out;
}

std::vector<std::string> stringList(const ordered_json& v) {
    std::vector<std::string> out;
    if (v.is_array()) {
        for (const ordered_json& e : v) {
            if (e.is_string()) out.push_back(e.get<std::string>());
        }
    }
    return out;
}

std::string joinStrings(const std::vector<std::string>& v, const std::string& sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); i++) {
        if (i) out += sep;
        out += v[i];
    }
    return out;
}

double jsonNum(const ordered_json& v, double def = 0.0) {
    return v.is_number() ? v.get<double>() : def;
}

// 对应 Python `x or default`（0/空视为假）
double orDefault(double x, double def) { return x != 0.0 ? x : def; }

// ---------------------------------------------------------------- 查询打分

std::pair<int, std::string> exactPrefabQueryScore(const std::string& normalizedQuery,
                                                  const ordered_json& item) {
    std::string queryPath = trimAscii(normalizedQuery);
    queryPath = stripped(queryPath, "\"");
    queryPath = replaceAll(queryPath, "\\", "/");
    if (queryPath.empty()) return {0, ""};

    const std::string name = asciiLower(jsonStr(pr::member(item, "name")));
    if (name.empty()) return {0, ""};

    const std::string nameWithExt = (name.size() >= 7 && name.compare(name.size() - 7, 7, ".prefab") == 0)
                                        ? name : name + ".prefab";
    const std::string relPath = asciiLower(jsonStr(pr::member(item, "rel_path")));
    std::string relNoExt = relPath;
    if (relNoExt.size() >= 7 && relNoExt.compare(relNoExt.size() - 7, 7, ".prefab") == 0)
        relNoExt = relNoExt.substr(0, relNoExt.size() - 7);

    if (queryPath == name || queryPath == nameWithExt) return {120, "exact:name"};
    if (!relPath.empty() && (queryPath == relPath || queryPath == relNoExt)) return {120, "exact:path"};
    if ((queryPath.size() > name.size() + 1 && queryPath.compare(queryPath.size() - name.size() - 1, name.size() + 1, "/" + name) == 0)
        || (queryPath.size() > nameWithExt.size() + 1
            && queryPath.compare(queryPath.size() - nameWithExt.size() - 1, nameWithExt.size() + 1, "/" + nameWithExt) == 0))
        return {100, "exact:path_suffix"};
    return {0, ""};
}

bool itemHasExplicitSideTemplate(const std::string& tag, const ordered_json& item) {
    std::vector<std::string> patterns = sideSpecificPatterns(tag);
    if (patterns.empty()) return false;
    const std::string name = asciiLower(jsonStr(pr::member(item, "name")));
    std::string relPath = asciiLower(jsonStr(pr::member(item, "rel_path")));
    relPath = replaceAll(relPath, "\\", "/");
    const std::string haystack = name + " " + relPath;
    for (const std::string& p : patterns) {
        if (haystack.find(p) != std::string::npos) return true;
    }
    return false;
}

struct SideMetrics {
    double targetRatio = 0.0;
    int targetCount = 0;
    double oppositeRatio = 0.0;
    double centerRatio = 0.0;
    std::string primaryZone;
};

SideMetrics itemSideContentMetrics(const ordered_json& item, int side) {
    SideMetrics m;
    const ordered_json& fingerprint = pr::member(item, "structure_fingerprint");
    const ordered_json& sideContent = pr::member(fingerprint, "side_content");
    const char* opposite = side == 1 ? "right" : "left";

    auto zoneRatio = [&](const char* zone) {
        return jsonNum(pr::member(pr::member(sideContent, zone), "area_ratio"), 0.0);
    };
    auto zoneCount = [&](const char* zone) {
        const ordered_json& c = pr::member(pr::member(sideContent, zone), "count");
        return c.is_number() ? static_cast<int>(c.get<double>()) : 0;
    };

    const char* sideKey = sideName(side);
    m.targetRatio = zoneRatio(sideKey);
    m.targetCount = zoneCount(sideKey);
    m.oppositeRatio = zoneRatio(opposite);
    m.centerRatio = zoneRatio("center");
    m.primaryZone = jsonStr(pr::member(sideContent, "primary_zone"));
    return m;
}

struct SideTagMatch {
    bool matched = false;
    int score = 0;
    std::vector<std::string> reasons;
};

SideTagMatch scoreSideTagMatch(const std::string& tag, const ordered_json& item) {
    SideTagMatch out;
    const int side = sideOfTag(tag);
    if (side == 0) return out;

    const bool explicitTemplate = itemHasExplicitSideTemplate(tag, item);
    const std::string prefabKind = asciiLower(jsonStr(pr::member(item, "prefab_kind")));
    const SideMetrics m = itemSideContentMetrics(item, side);
    const bool hasContent = prefabKind == "panel" && m.targetCount > 0
                            && m.targetRatio >= kSideContentPresentRatio;
    if (!explicitTemplate && !hasContent) return out;

    int score = 0;
    std::vector<std::string> reasons;
    const std::string sideStr = sideName(side);
    if (explicitTemplate) {
        score += 18;
        reasons.push_back("side_template:" + sideStr);
    }
    if (hasContent) {
        if (m.targetRatio >= kSideContentMainRatio && m.oppositeRatio <= kSideContentOppositeMaxRatio
            && m.primaryZone == sideStr) {
            score += 36;
            reasons.push_back("side_primary:" + sideStr);
        } else if (m.targetRatio >= kSideContentStrongRatio && m.targetRatio > m.oppositeRatio) {
            score += 18;
            reasons.push_back("side_content:" + sideStr);
        } else {
            score += 4;
            reasons.push_back("side_present:" + sideStr);
        }
    }

    const std::string name = asciiLower(jsonStr(pr::member(item, "name")));
    if (jsonStr(pr::member(item, "bucket")) == "public_panel_symbol" && name == "panelfullscreen") {
        score -= 10;
        reasons.push_back("generic:" + tag);
    }
    if (score <= 0) return out;
    out.matched = true;
    out.score = score;
    out.reasons = reasons;
    return out;
}

struct QueryTerms {
    std::set<std::string> rawTerms;
    std::set<std::string> tagTerms;
};
QueryTerms queryTerms(const std::string& query) {
    const std::string normalized = normalizeSpaces(query);
    QueryTerms out;
    for (const std::string& t : tokenize(normalized)) out.rawTerms.insert(t);
    for (const auto& entry : kQueryAliases) {
        for (const std::string& alias : entry.second) {
            if (normalized.find(alias) != std::string::npos) {
                out.tagTerms.insert(entry.first);
                break;
            }
        }
    }
    for (const std::string& t : out.tagTerms) out.rawTerms.insert(t);
    return out;
}

// item 的 tags / tokens / ui_text_tokens 在索引里都是升序去重的（构建时由 std::set 产出），
// 所以判成员用二分即可，不必每查一条都重建一棵红黑树。
bool sortedArrayHas(const ordered_json& arr, const std::string& value) {
    if (!arr.is_array()) return false;
    size_t lo = 0, hi = arr.size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const ordered_json& v = arr[mid];
        if (!v.is_string()) return false;
        const std::string& s = v.get_ref<const std::string&>();
        if (s == value) return true;
        if (s < value) lo = mid + 1;
        else hi = mid;
    }
    return false;
}

std::pair<int, std::vector<std::string>> scoreQueryAgainstItemCore(const std::string& normalized,
                                                                   const QueryTerms& terms,
                                                                   const ordered_json& item) {
    const ordered_json& itemTags = pr::member(item, "tags");
    const ordered_json& itemTokens = pr::member(item, "tokens");
    const std::string searchText = jsonStr(pr::member(item, "search_text"));
    const std::string relPath = asciiLower(jsonStr(pr::member(item, "rel_path")));
    const std::string name = asciiLower(jsonStr(pr::member(item, "name")));
    const std::string prefabKind = asciiLower(jsonStr(pr::member(item, "prefab_kind")));
    const std::string uiTextBlob = normalizeSpaces(joinStrings(stringList(pr::member(item, "ui_texts")), " "));
    const ordered_json& uiTextTokens = pr::member(item, "ui_text_tokens");
    const std::string tabDescBlob = normalizeSpaces(joinStrings(stringList(pr::member(item, "tab_descs")), " "));
    const std::string itemType = jsonStr(pr::member(item, "type"));
    const std::string bucket = jsonStr(pr::member(item, "bucket"));

    int score = 0;
    std::vector<std::string> reasons;
    bool matched = false;
    bool sidePrimaryMatched = false;

    auto [exactScore, exactReason] = exactPrefabQueryScore(normalized, item);
    if (exactScore) {
        score += exactScore;
        reasons.push_back(exactReason);
        matched = true;
    }

    std::set<std::string> matchedTagTerms;
    for (const std::string& tag : terms.tagTerms) {
        if (sideOfTag(tag) != 0) {
            const SideTagMatch sm = scoreSideTagMatch(tag, item);
            if (!sm.matched) continue;
            score += 14 + sm.score;
            reasons.push_back("tag:" + tag);
            for (size_t i = 0; i < sm.reasons.size() && i < 2; i++) reasons.push_back(sm.reasons[i]);
            for (const std::string& r : sm.reasons) {
                if (r.rfind("side_primary:", 0) == 0) { sidePrimaryMatched = true; break; }
            }
            matchedTagTerms.insert(tag);
            matched = true;
        } else if (sortedArrayHas(itemTags, tag)) {
            score += 14;
            reasons.push_back("tag:" + tag);
            matchedTagTerms.insert(tag);
            matched = true;
        }
    }

    size_t sharedTagCount = 0;
    for (const std::string& t : matchedTagTerms) if (sortedArrayHas(itemTags, t)) sharedTagCount++;
    if (sharedTagCount) {
        score += static_cast<int>(sharedTagCount) * 4;
        reasons.push_back("shared_tags:" + std::to_string(sharedTagCount));
        matched = true;
    }

    const bool kindIsPanelOrWidget = (prefabKind == "panel" || prefabKind == "widget");
    for (const std::string& term : terms.rawTerms) {
        if (sideOfTag(term) != 0 && !matchedTagTerms.count(term)) continue;
        if (term == prefabKind && kindIsPanelOrWidget) {
            score += 12;
            reasons.push_back("kind:" + term);
            matched = true;
        }
        if (term == itemType) {
            score += 10;
            reasons.push_back("type:" + term);
            matched = true;
        }
        if (name.find(term) != std::string::npos) {
            score += 10;
            reasons.push_back("name:" + term);
            matched = true;
        } else if (sortedArrayHas(uiTextTokens, term)) {
            score += 12;
            reasons.push_back("ui_text:" + term);
            matched = true;
        } else if (uiTextBlob.find(term) != std::string::npos) {
            score += 8;
            reasons.push_back("ui_text:" + term);
            matched = true;
        } else if (tabDescBlob.find(term) != std::string::npos) {
            score += 9;
            reasons.push_back("tab_desc:" + term);
            matched = true;
        } else if (relPath.find(term) != std::string::npos) {
            score += 7;
            reasons.push_back("path:" + term);
            matched = true;
        } else if (sortedArrayHas(itemTokens, term)) {
            score += 5;
            reasons.push_back("token:" + term);
            matched = true;
        } else if (searchText.find(term) != std::string::npos) {
            score += 3;
            reasons.push_back("text:" + term);
            matched = true;
        }
    }

    if (!matched) return {0, {}};

    if (sidePrimaryMatched && prefabKind == "panel") {
        score += 8;
        bool hasKindPanel = false;
        for (const std::string& r : reasons) if (r == "kind:panel") { hasKindPanel = true; break; }
        if (!hasKindPanel) reasons.push_back("kind:panel");
    }

    if (bucket == "public_panel_symbol") {
        score += 6;
        reasons.push_back("bucket:template");
        if (sharedTagCount >= 2) {
            score += 10;
            reasons.push_back("template_boost");
        }
    } else if (bucket == "public") {
        score += 3;
        reasons.push_back("bucket:public");
        if (sharedTagCount >= 2) {
            score += 4;
            reasons.push_back("public_boost");
        }
    }

    return {score, reasons};
}

// 单条查询打分：query 归一化与 queryTerms 只跟查询串有关，全表扫描时应只算一次
std::pair<int, std::vector<std::string>> scoreQueryAgainstItem(const std::string& query,
                                                               const ordered_json& item) {
    const std::string normalized = normalizeSpaces(query);
    if (normalized.empty()) return {0, {}};
    return scoreQueryAgainstItemCore(normalized, queryTerms(normalized), item);
}

// ---------------------------------------------------------------- 相似度打分

int sizeSimilarity(const ordered_json& targetSize, const ordered_json& otherSize) {
    if (!targetSize.is_array() || !otherSize.is_array()) return 0;
    if (targetSize.size() < 2 || otherSize.size() < 2) return 0;
    if (!targetSize[0].is_number() || !targetSize[1].is_number()
        || !otherSize[0].is_number() || !otherSize[1].is_number())
        return 0;
    const double tw = targetSize[0].get<double>(), th = targetSize[1].get<double>();
    const double ow = otherSize[0].get<double>(), oh = otherSize[1].get<double>();
    if (std::min({tw, th, ow, oh}) <= 0) return 0;
    const double widthRatio = std::min(tw, ow) / std::max(tw, ow);
    const double heightRatio = std::min(th, oh) / std::max(th, oh);
    if (widthRatio >= 0.95 && heightRatio >= 0.95) return 8;
    if (widthRatio >= 0.85 && heightRatio >= 0.85) return 5;
    if (widthRatio >= 0.70 && heightRatio >= 0.70) return 2;
    return 0;
}

double ratioCloseness(const ordered_json& a, const ordered_json& b, double tolerance) {
    if (tolerance <= 1e-6) return 0.0;
    if (!a.is_number() || !b.is_number()) return 0.0;
    return std::max(0.0, 1.0 - std::fabs(a.get<double>() - b.get<double>()) / tolerance);
}

std::string fmt2(double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return std::string(buf);
}

std::pair<double, std::vector<std::string>> scoreStructureFingerprintSimilarity(
    const ordered_json& targetFp, const ordered_json& itemFp) {
    if (!targetFp.is_object() || targetFp.empty() || !itemFp.is_object() || itemFp.empty())
        return {0.0, {}};

    double score = 0.0;
    std::vector<std::string> reasons;

    const ordered_json& targetFrame = pr::member(targetFp, "frame");
    const ordered_json& itemFrame = pr::member(itemFp, "frame");
    const double frameClose = ratioCloseness(pr::memberOr(targetFrame, "fill_ratio", ordered_json(0.0)),
                                             pr::memberOr(itemFrame, "fill_ratio", ordered_json(0.0)), 0.20);
    if (frameClose > 0.0) {
        score += frameClose * 8.0;
        reasons.push_back("frame:" + fmt2(frameClose));
    }

    const ordered_json& targetBands = pr::member(targetFp, "bands");
    const ordered_json& itemBands = pr::member(itemFp, "bands");
    for (const char* zone : {"left", "right", "top", "bottom"}) {
        const ordered_json& targetBand = pr::member(targetBands, zone);
        const ordered_json& itemBand = pr::member(itemBands, zone);
        const bool targetPresent = pr::truthy(pr::member(targetBand, "present"));
        const bool itemPresent = pr::truthy(pr::member(itemBand, "present"));
        if (targetPresent && itemPresent) {
            score += 8.0;
            reasons.push_back(std::string("band:") + zone);
            const double splitClose = ratioCloseness(pr::memberOr(targetBand, "split_ratio", ordered_json(0.0)),
                                                     pr::memberOr(itemBand, "split_ratio", ordered_json(0.0)), 0.16);
            if (splitClose > 0.0) {
                score += splitClose * 8.0;
                reasons.push_back(std::string(zone) + "_split:" + fmt2(splitClose));
            }
            const double sizeClose = ratioCloseness(pr::memberOr(targetBand, "size_ratio", ordered_json(0.0)),
                                                    pr::memberOr(itemBand, "size_ratio", ordered_json(0.0)), 0.10);
            if (sizeClose > 0.0) {
                score += sizeClose * 6.0;
                reasons.push_back(std::string(zone) + "_size:" + fmt2(sizeClose));
            }
        } else if (!targetPresent && !itemPresent) {
            score += 1.5;
        } else {
            score -= 4.0;
        }
    }

    for (const auto& entry : std::vector<std::pair<std::string, double>>{
             {"button_zone", 7.0}, {"toggle_zone", 7.0}, {"scroll_zone", 6.0}}) {
        const std::string targetZone = jsonStr(pr::member(targetFp, entry.first.c_str()));
        const std::string itemZone = jsonStr(pr::member(itemFp, entry.first.c_str()));
        if (!targetZone.empty() && !itemZone.empty() && targetZone == itemZone) {
            score += entry.second;
            reasons.push_back(entry.first + ":" + targetZone);
        } else if (!targetZone.empty() && !itemZone.empty() && targetZone != itemZone) {
            score -= entry.second * 0.5;
        }
    }

    if (pr::truthy(pr::member(targetFp, "center_content")) == pr::truthy(pr::member(itemFp, "center_content"))) {
        score += 4.0;
        reasons.push_back("center_content");
    }

    if (reasons.size() > 12) reasons.resize(12);
    return {score, reasons};
}

// ntpath.abspath/normpath 的等价实现（仅用于「同路径跳过」判定）
std::string ntNormPath(const std::string& raw) {
    std::string p = replaceAll(raw, "/", "\\");
    if (p.empty()) return p;
    std::string drive;
    std::string rest = p;
    if (p.size() >= 2 && p[1] == ':') { drive = p.substr(0, 2); rest = p.substr(2); }
    const bool rooted = !rest.empty() && rest[0] == '\\';
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < rest.size()) {
        size_t j = rest.find('\\', i);
        std::string seg = rest.substr(i, (j == std::string::npos ? rest.size() : j) - i);
        i = (j == std::string::npos) ? rest.size() : j + 1;
        if (seg.empty() || seg == ".") continue;
        if (seg == ".." && !parts.empty() && parts.back() != "..") { parts.pop_back(); continue; }
        parts.push_back(seg);
    }
    std::string out = drive;
    if (rooted) out += "\\";
    for (size_t k = 0; k < parts.size(); k++) {
        if (k) out += "\\";
        out += parts[k];
    }
    if (out.empty()) out = ".";
    return out;
}

std::pair<int, std::vector<std::string>> scoreSimilarity(const ordered_json& target,
                                                         const ordered_json& item) {
    if (ntNormPath(jsonStr(pr::member(target, "path"))) == ntNormPath(jsonStr(pr::member(item, "path"))))
        return {0, {}};

    int score = 0;
    std::vector<std::string> reasons;

    const std::string targetKind = asciiLower(jsonStr(pr::member(target, "prefab_kind")));
    const std::string itemKind = asciiLower(jsonStr(pr::member(item, "prefab_kind")));
    if (!targetKind.empty() && !itemKind.empty() && targetKind == itemKind) {
        score += 20;
        reasons.push_back("kind:" + targetKind);
    }

    if (pr::member(target, "type") == pr::member(item, "type")) {
        score += 18;
        reasons.push_back("type:" + jsonStr(pr::member(target, "type")));
    }

    {
        std::vector<std::string> shared;
        const std::set<std::string> itemTags = stringSet(pr::member(item, "tags"));
        for (const std::string& t : stringList(pr::member(target, "tags"))) {
            if (itemTags.count(t)) shared.push_back(t);
        }
        std::sort(shared.begin(), shared.end());
        shared.erase(std::unique(shared.begin(), shared.end()), shared.end());
        if (!shared.empty()) {
            score += std::min<size_t>(30, shared.size() * 3);
            std::vector<std::string> head(shared.begin(), shared.begin() + std::min<size_t>(6, shared.size()));
            reasons.push_back("tags:" + joinStrings(head, ","));
        }
    }

    {
        std::vector<std::string> shared;
        const ordered_json& tc = pr::member(target, "component_counts");
        const ordered_json& ic = pr::member(item, "component_counts");
        if (tc.is_object()) {
            for (auto it = tc.begin(); it != tc.end(); ++it) {
                if (ic.is_object() && ic.contains(it.key())) shared.push_back(it.key());
            }
        }
        std::sort(shared.begin(), shared.end());
        if (!shared.empty()) {
            score += std::min<size_t>(20, shared.size() * 2);
            std::vector<std::string> head(shared.begin(), shared.begin() + std::min<size_t>(4, shared.size()));
            reasons.push_back("components:" + joinStrings(head, ","));
        }
    }

    {
        auto [fpScore, fpReasons] = scoreStructureFingerprintSimilarity(
            pr::member(target, "structure_fingerprint"), pr::member(item, "structure_fingerprint"));
        if (fpScore != 0.0) {
            score += static_cast<int>(pythonRoundInt(fpScore));
            for (size_t i = 0; i < fpReasons.size() && i < 4; i++) reasons.push_back(fpReasons[i]);
        }
    }

    {
        std::vector<std::string> shared;
        const std::set<std::string> itemTokens = stringSet(pr::member(item, "tokens"));
        for (const std::string& t : stringList(pr::member(target, "tokens"))) {
            if (itemTokens.count(t)) shared.push_back(t);
        }
        std::sort(shared.begin(), shared.end());
        shared.erase(std::unique(shared.begin(), shared.end()), shared.end());
        if (!shared.empty()) {
            score += std::min<size_t>(10, shared.size());
            std::vector<std::string> head(shared.begin(), shared.begin() + std::min<size_t>(6, shared.size()));
            reasons.push_back("tokens:" + joinStrings(head, ","));
        }
    }

    {
        const int sizeScore = sizeSimilarity(pr::member(target, "size"), pr::member(item, "size"));
        if (sizeScore) {
            score += sizeScore;
            reasons.push_back("size:" + std::to_string(sizeScore));
        }
    }

    if (pr::member(target, "bucket") == pr::member(item, "bucket")) {
        score += 2;
        reasons.push_back("bucket:" + jsonStr(pr::member(item, "bucket")));
    }

    auto topDir = [](const std::string& rel) {
        size_t slash = rel.find('/');
        return slash == std::string::npos ? rel : rel.substr(0, slash);
    };
    if (topDir(jsonStr(pr::member(target, "rel_path"))) == topDir(jsonStr(pr::member(item, "rel_path")))) {
        score += 2;
        reasons.push_back("same_top_dir");
    }

    return {score, reasons};
}

} // namespace

// ---------------------------------------------------------------- 公开接口

// 对应 search_index.item_matches_effective_tag：侧向标签走结构性判定，其余直接查 tags
bool itemMatchesEffectiveTag(const ordered_json& item, const std::string& tag) {
    if (sideOfTag(tag) != 0) return scoreSideTagMatch(tag, item).matched;
    const ordered_json& tags = pr::member(item, "tags");
    if (!tags.is_array()) return false;
    for (const ordered_json& t : tags) {
        if (t.is_string() && t.get<std::string>() == tag) return true;
    }
    return false;
}

std::string asciiLower(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool loadSearchIndex(const fs::path& path, ordered_json& out, std::string& err) {
    std::error_code ec;
    if (!fs::exists(path, ec)) { err = "索引文件不存在: " + path.u8string(); return false; }
    // PBIX 是 C++ 原生紧凑格式：先按 magic 嗅探，命中则走二进制读取，
    // 否则仍按 schema v9 JSON 解析（保证旧索引与 Python 侧产物仍可读）。
    if (isBinaryIndex(path)) return readBinaryIndex(path, out, err);
    std::ifstream in(path, std::ios::binary);
    if (!in) { err = "无法打开索引文件: " + path.u8string(); return false; }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    try {
        out = ordered_json::parse(text);
    } catch (const std::exception& e) {
        err = std::string("索引 JSON 解析失败: ") + e.what();
        return false;
    }
    if (!out.is_object()) {
        err = "索引 JSON 结构不正确（顶层不是对象）";
        return false;
    }
    return true;
}

std::vector<std::string> tokenizeText(const std::string& text) { return tokenize(text); }

std::vector<std::string> queryTagTerms(const std::string& query) {
    const QueryTerms terms = queryTerms(query);
    std::vector<std::string> out(terms.tagTerms.begin(), terms.tagTerms.end());
    return out;
}

std::pair<int, std::vector<std::string>> scoreQueryAgainstItemResult(const std::string& query,
                                                                     const ordered_json& item) {
    return scoreQueryAgainstItem(query, item);
}

std::vector<ordered_json> searchPrefabs(const ordered_json& index, const std::string& query, int limit) {
    struct Entry { int score; std::string bucket; std::string relPath; ordered_json result; };
    std::vector<Entry> entries;
    const ordered_json& items = pr::member(index, "items");
    // 查询串的归一化与分词只跟 query 有关，全表扫描前算一次即可
    const std::string normalized = normalizeSpaces(query);
    if (!items.is_array() || normalized.empty()) return {};
    const QueryTerms terms = queryTerms(normalized);
    for (const ordered_json& item : items) {
        auto [score, reasons] = scoreQueryAgainstItemCore(normalized, terms, item);
        if (score <= 0) continue;
        Entry e;
        e.score = score;
        e.bucket = jsonStr(pr::member(item, "bucket"));
        e.relPath = jsonStr(pr::member(item, "rel_path"));
        e.result = item;
        e.result["score"] = score;
        ordered_json rs = ordered_json::array();
        for (const std::string& r : reasons) rs.push_back(r);
        e.result["reasons"] = rs;
        entries.push_back(std::move(e));
    }
    std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.bucket != b.bucket) return a.bucket < b.bucket;
        return a.relPath < b.relPath;
    });
    std::vector<ordered_json> out;
    const bool unlimited = (limit <= 0);   // limit <= 0：不限条数，返回全部命中
    for (size_t i = 0; i < entries.size() && (unlimited || (int)out.size() < limit); i++)
        out.push_back(std::move(entries[i].result));
    return out;
}

std::vector<ordered_json> searchPrefabsBySpriteName(const ordered_json& index, const std::string& query) {
    const std::set<std::string> keys = spriteQueryKeys(query);
    std::vector<ordered_json> out;
    if (keys.empty()) return out;

    const ordered_json& items = pr::member(index, "items");
    if (!items.is_array()) return out;

    struct Entry { size_t matchCount; std::string kind; std::string relPath; ordered_json result; };
    std::vector<Entry> entries;

    for (const ordered_json& item : items) {
        ordered_json matches = ordered_json::array();
        std::set<std::pair<std::string, std::string>> seenNodes;
        const ordered_json& refs = pr::member(item, "sprite_refs");
        if (refs.is_array()) {
            for (const ordered_json& ref : refs) {
                const std::vector<std::string> aliases = stringList(pr::member(ref, "aliases"));
                std::vector<std::string> matchedAliases;
                for (const std::string& alias : aliases) {
                    if (keys.count(normalizeSpriteAlias(alias))) matchedAliases.push_back(alias);
                }
                if (matchedAliases.empty()) continue;
                const std::string nodeId = jsonStr(pr::member(ref, "node_id"));
                const std::string uuid = jsonStr(pr::member(ref, "uuid"));
                const auto nodeKey = std::make_pair(nodeId, uuid);
                if (seenNodes.count(nodeKey)) continue;
                seenNodes.insert(nodeKey);
                ordered_json match = ref;
                match["matched_aliases"] = ordered_json::array();
                for (const std::string& a : sortSpriteAliases(matchedAliases)) match["matched_aliases"].push_back(a);
                matches.push_back(std::move(match));
            }
        }
        if (matches.empty()) continue;

        Entry e;
        e.matchCount = matches.size();
        const ordered_json& pk = pr::member(item, "prefab_kind");
        const ordered_json& ty = pr::member(item, "type");
        e.kind = (!pk.is_null()) ? jsonStr(pk) : jsonStr(ty);
        e.relPath = jsonStr(pr::member(item, "rel_path"));
        e.result = item;
        const int score = 100 + static_cast<int>(matches.size());
        e.result["score"] = score;
        e.result["score_float"] = static_cast<double>(score);
        e.result["sprite_matches"] = matches;

        const ordered_json& firstMatch = matches[0];
        std::string firstAlias;
        const ordered_json& ma = pr::member(firstMatch, "matched_aliases");
        if (ma.is_array() && !ma.empty()) firstAlias = jsonStr(ma[0]);
        if (firstAlias.empty()) firstAlias = jsonStr(pr::member(firstMatch, "sprite_name"));
        ordered_json rs = ordered_json::array();
        rs.push_back("sprite:" + firstAlias);
        rs.push_back("nodes:" + std::to_string(matches.size()));
        e.result["reasons"] = rs;
        entries.push_back(std::move(e));
    }

    std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.matchCount != b.matchCount) return a.matchCount > b.matchCount;
        if (a.kind != b.kind) return a.kind < b.kind;
        return a.relPath < b.relPath;
    });
    for (Entry& e : entries) out.push_back(std::move(e.result));
    return out;
}

std::vector<ordered_json> findSimilarPrefabs(const ordered_json& index, const ordered_json& target, int limit) {
    struct Entry { int score; std::string relPath; ordered_json result; };
    std::vector<Entry> entries;
    const ordered_json& items = pr::member(index, "items");
    if (items.is_array()) {
        for (const ordered_json& item : items) {
            auto [score, reasons] = scoreSimilarity(target, item);
            if (score <= 0) continue;
            Entry e;
            e.score = score;
            e.relPath = jsonStr(pr::member(item, "rel_path"));
            e.result = item;
            e.result["score"] = score;
            ordered_json rs = ordered_json::array();
            for (const std::string& r : reasons) rs.push_back(r);
            e.result["reasons"] = rs;
            entries.push_back(std::move(e));
        }
    }
    std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.relPath < b.relPath;
    });
    std::vector<ordered_json> out;
    const bool unlimited = (limit <= 0);   // limit <= 0：不限条数，返回全部命中
    for (size_t i = 0; i < entries.size() && (unlimited || (int)out.size() < limit); i++)
        out.push_back(std::move(entries[i].result));
    return out;
}

// ================================================================
// analyze_prefab：结构分析（布局 + fingerprint + tags + 文本/精灵引用）
// ================================================================
namespace {

void walkPreorder(Node* node, const std::function<void(Node*)>& fn) {
    if (node == nullptr) return;
    fn(node);
    for (Node* child : node->children) walkPreorder(child, fn);
}

std::set<std::string> componentTypeSet(Node* node) {
    std::set<std::string> out;
    for (const Comp& c : node->comps) out.insert(c.type);
    return out;
}

bool nodeEffectivelyActive(Node* node) {
    for (Node* cur = node; cur != nullptr; cur = cur->parent) {
        if (!cur->active) return false;
    }
    return true;
}

// _side_zone_from_center
std::string sideZoneFromCenter(double centerRatio) {
    if (centerRatio <= 0.38) return "left";
    if (centerRatio >= 0.62) return "right";
    return "center";
}

double clamp01(double value) { return std::max(0.0, std::min(1.0, value)); }

double safeRatio(double value, double span) {
    if (std::fabs(span) <= 1e-6) return 0.0;
    return value / span;
}

// _detect_bucket
std::string detectBucket(const std::string& relPath) {
    std::string p = replaceAll(relPath, "\\", "/");
    size_t slash = p.find('/');
    std::string first = asciiLower(slash == std::string::npos ? p : p.substr(0, slash));
    if (first == "publicpanelsymbol") return "public_panel_symbol";
    if (first == "public") return "public";
    return "business";
}

// _detect_root_type
std::string detectRootType(const std::string& name, const std::map<std::string, int>& compCounts) {
    const std::string lowered = asciiLower(name);
    auto starts = [&](const char* p) { return lowered.rfind(p, 0) == 0; };
    if (starts("panel")) return "panel";
    if (starts("widget")) return "widget";
    if (starts("listtogcell")) return "toggle_cell";
    if (starts("listcell")) return "list_cell";
    if (starts("tog")) return "toggle";
    if (starts("btn")) return "button";
    if (starts("scrollview")) return "scrollview";
    if (starts("editbox") || starts("edit")) return "editbox";
    if (starts("tableview")) return "tableview";
    if (starts("slider")) return "slider";
    if (starts("progressbar")) return "progressbar";
    auto has = [&](const char* t) { return compCounts.count(t) > 0; };
    if (has("cc.ScrollView")) return "scrollview";
    if (has("cc.EditBox")) return "editbox";
    if (has("cc.Toggle")) return "toggle";
    if (has("cc.Button")) return "button";
    return "unknown";
}

// _detect_prefab_kind
std::string detectPrefabKind(const std::string& relPath) {
    const std::string text = trimAscii(relPath);
    size_t slash = text.find_last_of("/\\");
    std::string base = (slash == std::string::npos) ? text : text.substr(slash + 1);
    std::string ext = splitextExt(base);
    if (!ext.empty()) base = base.substr(0, base.size() - ext.size());
    base = asciiLower(base);
    if (base.rfind("panel", 0) == 0) return "panel";
    if (base.rfind("widget", 0) == 0) return "widget";
    return "other";
}

std::string splitextStem(const std::string& text) {
    std::string ext = splitextExt(text);
    return ext.empty() ? text : text.substr(0, text.size() - ext.size());
}

bool startsWithAny(const std::string& text, const std::vector<std::string>& prefixes) {
    for (const std::string& p : prefixes) {
        if (text.rfind(p, 0) == 0) return true;
    }
    return false;
}

bool containsAny(const std::string& text, const std::vector<std::string>& keywords) {
    for (const std::string& k : keywords) {
        if (text.find(k) != std::string::npos) return true;
    }
    return false;
}

// _make_structure_fingerprint 的中间结构 -----------------------------------

struct NodeMeta {
    std::string name;
    std::set<std::string> components;
    double l = 0, r = 0, b = 0, t = 0, w = 0, h = 0, cx = 0, cy = 0, area = 0;
};

struct Frame {
    double left = 0, bottom = 0, width = 0, height = 0;
    std::string source;
    bool sourceIsRoot = false;
    double fillRatio = 0;
};

Frame chooseMainFrame(Node* root) {
    const double rootW = std::max(orDefault(root->absWidth, orDefault(root->width, 0.0)), 1.0);
    const double rootH = std::max(orDefault(root->absHeight, orDefault(root->height, 0.0)), 1.0);
    const double rootArea = rootW * rootH;
    const double rootCx = root->absLeft + rootW * 0.5;
    const double rootCy = root->absBottom + rootH * 0.5;

    Node* bestNode = nullptr;
    double bestScore = -1e9;
    walkPreorder(root, [&](Node* node) {
        if (node == root || !node->active) return;
        const double width = std::max(orDefault(node->absWidth, 0.0), 0.0);
        const double height = std::max(orDefault(node->absHeight, 0.0), 0.0);
        if (width <= 0.0 || height <= 0.0) return;

        const double areaRatio = (width * height) / std::max(rootArea, 1.0);
        if (areaRatio < 0.15 || areaRatio > 0.97) return;

        const double centerX = node->absLeft + width * 0.5;
        const double centerY = node->absBottom + height * 0.5;
        const double centerPenalty = std::fabs(centerX - rootCx) / rootW + std::fabs(centerY - rootCy) / rootH;

        const std::string name = asciiLower(node->name);
        const std::set<std::string> comps = componentTypeSet(node);
        double score = areaRatio * 100.0 - centerPenalty * 35.0;
        if (containsAny(name, {"bg", "panel", "content", "main", "shell", "anchor"})) score += 14.0;
        if (comps.count("cc.Sprite") || comps.count("cc.SpriteExt")) score += 8.0;
        if (comps.count("cc.Widget")) score += 5.0;
        if (width / rootW >= 0.52 && height / rootH >= 0.32) score += 6.0;

        if (score > bestScore) { bestScore = score; bestNode = node; }
    });

    Node* frameNode = bestNode != nullptr ? bestNode : root;
    Frame f;
    f.left = frameNode->absLeft;
    f.bottom = frameNode->absBottom;
    f.width = std::max(orDefault(frameNode->absWidth, orDefault(frameNode->width, root->width)), 1.0);
    f.height = std::max(orDefault(frameNode->absHeight, orDefault(frameNode->height, root->height)), 1.0);
    f.source = frameNode->name.empty() ? root->name : frameNode->name;
    f.sourceIsRoot = frameNode == root;
    f.fillRatio = roundDigits((std::max(frameNode->absWidth, 0.0) * std::max(frameNode->absHeight, 0.0))
                                  / std::max(rootArea, 1.0),
                              4);
    return f;
}

bool makeNormalizedNodeMeta(Node* node, const Frame& frame, NodeMeta& out) {
    const double frameW = std::max(frame.width, 1.0);
    const double frameH = std::max(frame.height, 1.0);
    const double width = std::max(orDefault(node->absWidth, 0.0), 0.0);
    const double height = std::max(orDefault(node->absHeight, 0.0), 0.0);
    if (width <= 0.0 || height <= 0.0) return false;

    const double left = safeRatio(node->absLeft - frame.left, frameW);
    const double bottom = safeRatio(node->absBottom - frame.bottom, frameH);
    const double right = safeRatio(node->absLeft + width - frame.left, frameW);
    const double top = safeRatio(node->absBottom + height - frame.bottom, frameH);
    const double widthRatio = safeRatio(width, frameW);
    const double heightRatio = safeRatio(height, frameH);
    if (right <= 0.0 || top <= 0.0 || left >= 1.0 || bottom >= 1.0) return false;

    out.name = asciiLower(node->name);
    out.components = componentTypeSet(node);
    out.l = clamp01(left);
    out.r = clamp01(right);
    out.b = clamp01(bottom);
    out.t = clamp01(top);
    out.w = clamp01(widthRatio);
    out.h = clamp01(heightRatio);
    out.cx = clamp01((left + right) * 0.5);
    out.cy = clamp01((bottom + top) * 0.5);
    out.area = std::max(0.0, std::min(1.0, widthRatio * heightRatio));
    return true;
}

struct Band {
    bool present = false;
    double splitRatio = 0.0;
    double sizeRatio = 0.0;
    std::string name;
};

Band pickZoneBand(const std::vector<NodeMeta>& metas, const std::string& zone) {
    const NodeMeta* bestMeta = nullptr;
    double bestScore = -1e9;
    double bestSplit = 0.0;
    for (const NodeMeta& meta : metas) {
        double score = -1e9;
        double splitRatio = 0.0;
        if (zone == "left") {
            if (meta.l > 0.12 || meta.h < 0.28 || meta.w < 0.08 || meta.w > 0.42) continue;
            score = meta.h * 45.0 + meta.w * 25.0;
            splitRatio = meta.r;
            if (containsAny(meta.name, {"left", "tab", "menu", "list", "nav"})) score += 14.0;
            if (meta.components.count("cc.Toggle")) score += 8.0;
            if (meta.components.count("cc.ScrollView")) score += 7.0;
        } else if (zone == "right") {
            if (meta.r < 0.88 || meta.h < 0.28 || meta.w < 0.08 || meta.w > 0.42) continue;
            score = meta.h * 45.0 + meta.w * 25.0;
            splitRatio = meta.l;
            if (containsAny(meta.name, {"right", "detail", "info", "attr"})) score += 14.0;
            if (meta.components.count("cc.ScrollView")) score += 5.0;
        } else if (zone == "top") {
            if (meta.t < 0.88 || meta.w < 0.18 || meta.h < 0.04 || meta.h > 0.24) continue;
            score = meta.w * 40.0 + meta.h * 20.0;
            splitRatio = meta.b;
            if (containsAny(meta.name, {"title", "top", "tab", "menu"})) score += 12.0;
            if (meta.components.count("cc.Layout")) score += 4.0;
        } else if (zone == "bottom") {
            if (meta.b > 0.12 || meta.w < 0.15 || meta.h < 0.04 || meta.h > 0.24) continue;
            score = meta.w * 40.0 + meta.h * 20.0;
            splitRatio = meta.t;
            if (containsAny(meta.name, {"btn", "bottom", "footer", "operate", "op"})) score += 12.0;
            if (meta.components.count("cc.Button") || meta.components.count("cc.Layout")) score += 6.0;
        } else {
            continue;
        }
        if (score > bestScore) { bestScore = score; bestMeta = &meta; bestSplit = splitRatio; }
    }
    Band band;
    if (bestMeta == nullptr) return band;
    band.present = true;
    band.splitRatio = roundDigits(bestSplit, 3);
    band.sizeRatio = roundDigits((zone == "left" || zone == "right") ? bestMeta->w : bestMeta->h, 3);
    band.name = bestMeta->name;
    return band;
}

// Counter.most_common(1)[0][0] 的等价：按首次插入顺序，取计数最大者（并列取先者）
std::string mostCommonZone(const std::vector<std::string>& insertionOrder,
                           const std::map<std::string, int>& counts) {
    if (insertionOrder.empty()) return "";
    std::string best;
    int bestCount = -1;
    for (const std::string& zone : insertionOrder) {
        auto it = counts.find(zone);
        const int c = (it == counts.end()) ? 0 : it->second;
        if (c > bestCount) { bestCount = c; best = zone; }
    }
    return best;
}

ordered_json makeStructureFingerprint(Node* root) {
    computeLayout(root, orDefault(root->width, 1600.0), orDefault(root->height, 900.0), false, nullptr);
    const Frame frame = chooseMainFrame(root);

    std::vector<NodeMeta> nodeMetas;
    std::vector<std::string> buttonZoneOrder, toggleZoneOrder, scrollZoneOrder;
    std::map<std::string, int> buttonZoneCounts, toggleZoneCounts, scrollZoneCounts;

    walkPreorder(root, [&](Node* node) {
        if (!node->active) return;
        NodeMeta meta;
        if (!makeNormalizedNodeMeta(node, frame, meta)) return;
        nodeMetas.push_back(meta);

        std::string zone;
        if (meta.cy <= 0.26) zone = "bottom";
        else if (meta.cx <= 0.33) zone = "left";
        else if (meta.cx >= 0.67) zone = "right";
        else if (meta.cy >= 0.74) zone = "top";
        else zone = "center";

        if (meta.components.count("cc.Button")) {
            if (!buttonZoneCounts.count(zone)) buttonZoneOrder.push_back(zone);
            buttonZoneCounts[zone]++;
        }
        if (meta.components.count("cc.Toggle")) {
            if (!toggleZoneCounts.count(zone)) toggleZoneOrder.push_back(zone);
            toggleZoneCounts[zone]++;
        }
        if (meta.components.count("cc.ScrollView")) {
            if (!scrollZoneCounts.count(zone)) scrollZoneOrder.push_back(zone);
            scrollZoneCounts[zone]++;
        }
    });

    bool centerContent = false;
    for (const NodeMeta& meta : nodeMetas) {
        if (meta.cx >= 0.30 && meta.cx <= 0.70 && meta.cy >= 0.22 && meta.cy <= 0.78
            && meta.w >= 0.32 && meta.h >= 0.24) {
            centerContent = true;
            break;
        }
    }

    // side_content（_make_side_content_summary）
    const double rootLeft = root->absLeft;
    const double rootBottom = root->absBottom;
    const double rootW = std::max(orDefault(root->absWidth, orDefault(root->width, 1600.0)), 1.0);
    const double rootH = std::max(orDefault(root->absHeight, orDefault(root->height, 900.0)), 1.0);
    const double rootRight = rootLeft + rootW;
    const double rootTop = rootBottom + rootH;
    const double rootArea = std::max(rootW * rootH, 1.0);

    std::map<std::string, double> areaByZone{{"left", 0.0}, {"center", 0.0}, {"right", 0.0}};
    std::map<std::string, int> countByZone;
    const std::vector<std::string> zoneOrder{"left", "center", "right"};

    walkPreorder(root, [&](Node* node) {
        if (node == root || !nodeEffectivelyActive(node)) return;
        const std::set<std::string> comps = componentTypeSet(node);
        std::set<std::string> usefulComps;
        for (const std::string& c : comps) if (kSideContentComponentTypes.count(c)) usefulComps.insert(c);
        if (usefulComps.empty()) return;

        const double width = std::max(orDefault(node->absWidth, 0.0), 0.0);
        const double height = std::max(orDefault(node->absHeight, 0.0), 0.0);
        if (width <= 1.0 || height <= 1.0) return;

        const double nodeLeft = node->absLeft;
        const double nodeBottom = node->absBottom;
        const double nodeRight = nodeLeft + width;
        const double nodeTop = nodeBottom + height;
        const double clippedLeft = std::max(rootLeft, nodeLeft);
        const double clippedRight = std::min(rootRight, nodeRight);
        const double clippedBottom = std::max(rootBottom, nodeBottom);
        const double clippedTop = std::min(rootTop, nodeTop);
        if (clippedRight <= clippedLeft || clippedTop <= clippedBottom) return;

        const double clippedArea = (clippedRight - clippedLeft) * (clippedTop - clippedBottom);
        if (clippedArea <= 1.0) return;
        const double areaRatio = clippedArea / rootArea;
        bool onlySprites = true;
        for (const std::string& c : usefulComps) if (c != "cc.Sprite" && c != "cc.SpriteExt") { onlySprites = false; break; }
        if (areaRatio >= 0.65 && onlySprites) return;

        const double centerX = nodeLeft + width * 0.5;
        const std::string zone = sideZoneFromCenter(safeRatio(centerX - rootLeft, rootW));
        areaByZone[zone] += clippedArea;
        countByZone[zone]++;
    });

    double totalArea = 0.0;
    for (const std::string& z : zoneOrder) totalArea += areaByZone[z];
    std::string primaryZone;
    if (totalArea > 0.0) {
        double best = -1.0;
        for (const std::string& z : zoneOrder) {
            if (areaByZone[z] > best) { best = areaByZone[z]; primaryZone = z; }
        }
    }

    ordered_json sideContent = ordered_json::object();
    for (const std::string& z : zoneOrder) {
        const double ratio = totalArea > 0.0 ? areaByZone[z] / totalArea : 0.0;
        ordered_json entry = ordered_json::object();
        entry["area_ratio"] = roundDigits(ratio, 3);
        entry["count"] = countByZone.count(z) ? countByZone[z] : 0;
        sideContent[z] = entry;
    }
    sideContent["primary_zone"] = primaryZone;

    ordered_json fp = ordered_json::object();
    ordered_json frameJson = ordered_json::object();
    frameJson["source"] = frame.source;
    frameJson["fill_ratio"] = roundDigits(frame.fillRatio, 3);
    fp["frame"] = frameJson;
    fp["side_content"] = sideContent;

    ordered_json bands = ordered_json::object();
    auto bandJson = [](const Band& band) {
        ordered_json b = ordered_json::object();
        b["present"] = band.present;
        b["split_ratio"] = band.splitRatio;
        b["size_ratio"] = band.sizeRatio;
        b["name"] = band.name;
        return b;
    };
    bands["left"] = bandJson(pickZoneBand(nodeMetas, "left"));
    bands["right"] = bandJson(pickZoneBand(nodeMetas, "right"));
    bands["top"] = bandJson(pickZoneBand(nodeMetas, "top"));
    bands["bottom"] = bandJson(pickZoneBand(nodeMetas, "bottom"));
    fp["bands"] = bands;
    fp["button_zone"] = mostCommonZone(buttonZoneOrder, buttonZoneCounts);
    fp["toggle_zone"] = mostCommonZone(toggleZoneOrder, toggleZoneCounts);
    fp["scroll_zone"] = mostCommonZone(scrollZoneOrder, scrollZoneCounts);
    fp["center_content"] = centerContent;
    return fp;
}

bool fingerprintSideHasEffectiveContent(const ordered_json& fingerprint, const char* side) {
    const ordered_json& zone = pr::member(pr::member(fingerprint, "side_content"), side);
    const double ratio = jsonNum(pr::member(zone, "area_ratio"), 0.0);
    const ordered_json& c = pr::member(zone, "count");
    const int count = c.is_number() ? static_cast<int>(c.get<double>()) : 0;
    return count > 0 && ratio >= kSideContentPresentRatio;
}

// _detect_tags
std::vector<std::string> detectTags(const std::string& name, const std::string& relPath,
                                    const std::string& bucket, const std::string& rootType,
                                    const std::string& prefabKind, const std::map<std::string, int>& compCounts,
                                    const std::vector<std::string>& nodeNames, double width, double height,
                                    const ordered_json& fingerprint) {
    std::set<std::string> tags{bucket};
    if (prefabKind == "panel" || prefabKind == "widget") tags.insert(prefabKind);
    else if (!rootType.empty() && rootType != "unknown") tags.insert(rootType);

    const std::string searchText = asciiLower(name + " " + relPath);

    if (bucket == "public_panel_symbol") { tags.insert("template"); tags.insert("motherplate"); }
    else if (bucket == "public") { tags.insert("public_module"); tags.insert("reusable"); }
    else tags.insert("business_case");

    for (const auto& entry : kPathTagPatterns) {
        for (const std::string& p : entry.second) {
            if (searchText.find(p) != std::string::npos) { tags.insert(entry.first); break; }
        }
    }

    auto has = [&](const char* t) { return compCounts.count(t) > 0; };
    if (has("cc.SafeArea")) tags.insert("safe_area");
    if (has("cc.ScrollView")) { tags.insert("scrollview"); tags.insert("list"); }
    if (has("cc.LuaTableView")) tags.insert("tableview");
    if (has("cc.Layout")) tags.insert("layout");
    if (has("cc.Toggle")) tags.insert("toggle");
    if (has("cc.Button")) tags.insert("button");
    if (has("cc.EditBox")) { tags.insert("editbox"); tags.insert("input"); }
    if (has("cc.ProgressBar")) tags.insert("progress");
    if (has("cc.Slider")) tags.insert("slider");
    if (has("cc.PageView")) tags.insert("pageview");
    if (has("cc.Mask")) tags.insert("mask");
    if (has("cc.LuaBind")) tags.insert("lua_bind");

    std::vector<std::string> loweredNames;
    loweredNames.reserve(nodeNames.size());
    for (const std::string& n : nodeNames) loweredNames.push_back(asciiLower(n));

    for (const std::string& n : loweredNames) if (n == "aniall") { tags.insert("ani_all"); break; }
    if (prefabKind == "panel" && fingerprintSideHasEffectiveContent(fingerprint, "left")) {
        tags.insert("left_side"); tags.insert("left_content");
    }
    if (prefabKind == "panel" && fingerprintSideHasEffectiveContent(fingerprint, "right")) {
        tags.insert("right_side"); tags.insert("right_content");
    }
    for (const std::string& n : loweredNames) if (n.find("widgetanibottom") != std::string::npos) { tags.insert("bottom_nav"); break; }
    for (const std::string& n : loweredNames) if (n.find("widgetanimiddle") != std::string::npos) { tags.insert("middle_content"); break; }
    for (const std::string& n : loweredNames) if (n.find("widgetani") != std::string::npos) { tags.insert("animated"); break; }
    for (const std::string& n : loweredNames) if (n.find("widgetanchor") != std::string::npos) { tags.insert("anchored"); break; }
    for (const std::string& n : loweredNames) if (n.find("widgetcontentshell") != std::string::npos) { tags.insert("content_shell"); break; }

    if (width >= 1500 && height >= 800 && rootType == "panel") tags.insert("fullscreen");
    if (width <= 1200 && height <= 760 && rootType == "panel" && !tags.count("fullscreen")) tags.insert("popup");

    return std::vector<std::string>(tags.begin(), tags.end());
}

std::vector<std::string> makeKeyNodeNames(const std::vector<std::string>& nodeNames) {
    std::vector<std::string> result;
    for (const std::string& name : nodeNames) {
        if (startsWithAny(name, kKeyNodePrefixes)) result.push_back(name);
        if (result.size() >= 40) break;
    }
    return result;
}

// _extract_component_text
std::string extractComponentText(const Comp& comp) {
    const ordered_json& data = comp.json();
    auto firstNonNullStr = [&](const char* a, const char* b) -> std::string {
        const ordered_json& v = pr::firstNonNull(data, a, b);
        if (v.is_string()) return v.get<std::string>();
        return "";
    };
    if (comp.type == "cc.Label") return normalizeUiText(firstNonNullStr("_N$string", "_string"));
    if (comp.type == "cc.RichText") return normalizeUiText(stripRichTags(firstNonNullStr("_N$string", "_string")));
    return "";
}

// _extract_sprite_frame_uuid
std::string extractSpriteFrameUuid(const Comp& comp) {
    const ordered_json& data = comp.json();
    const ordered_json& ref = pr::firstNonNull(data, "_spriteFrame", "_N$spriteFrame", "spriteFrame");
    if (ref.is_object()) return trimAscii(jsonStr(pr::member(ref, "__uuid__")));
    return "";
}

// 路径工具 -----------------------------------------------------------------

// 注意：fs::path::string() 在 Windows 上按 ANSI（CP936）转换，含非 ASCII 的路径会产出
// 非法 UTF-8（会导致整个索引无法序列化）。索引里的一切路径都必须走 u8string。
std::string relativeNative(const fs::path& child, const fs::path& ancestor) {
    std::error_code ec;
    const fs::path c = fs::absolute(child, ec);
    const fs::path a = fs::absolute(ancestor, ec);
    fs::path rel = c.lexically_relative(a);
    if (rel.empty()) rel = child.filename();
    return rel.u8string();
}

// 文件 mtime → Unix epoch 秒（double，含亚秒）。
// 不要用 fs::last_write_time() 再经 file_time_type::clock::now() 与 system_clock::now()
// 换算：两次 now() 之间流逝的时间会变成每次构建都不同的抖动（实测约 1.7ms），
// 得到的也不是文件真实的修改时间。这里直接读平台时间戳。
// sizeOut 非空时同时回填文件字节数——GetFileAttributesExW 返回的结构里本来就含
// nFileSizeLow/High，所以取大小不产生额外系统调用。
double fileMtimeEpoch(const fs::path& p, uint64_t* sizeOut = nullptr) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(p.wstring().c_str(), GetFileExInfoStandard, &fad)) {
        if (sizeOut != nullptr) {
            *sizeOut = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        }
        ULARGE_INTEGER t;
        t.LowPart = fad.ftLastWriteTime.dwLowDateTime;
        t.HighPart = fad.ftLastWriteTime.dwHighDateTime;
        if (t.QuadPart != 0) {
            // FILETIME 是 1601-01-01 起的 100ns 计数；先在整数域减去 epoch 差值，
            // 避免大整数转 double 时丢掉亚秒精度
            const long long hundredNs = static_cast<long long>(t.QuadPart) - 116444736000000000LL;
            return static_cast<double>(hundredNs) / 10000000.0;
        }
    }
#endif
    std::error_code ec;
    const auto ftime = fs::last_write_time(p, ec);
    if (ec) return 0.0;
    const auto sysTime = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    return std::chrono::duration<double>(sysTime.time_since_epoch()).count();
}

} // namespace

// 从一个 prefab 目录向上回溯，找到规范的项目 Prefab 根（同时含 Public 与
// PublicPanelSymbol 的那一层）。可选根允许是它的任意子目录；此时 tab 描述表、
// bucket/tags 等按「规范根相对路径」归一的输入仍需按规范根定位。找不到则返回空
// （调用方按「无外部输入」处理）。
fs::path canonicalPrefabRoot(const fs::path& prefabRoot) {
    std::error_code ec;
    fs::path cur = fs::absolute(prefabRoot, ec);
    while (!cur.empty()) {
        if (fs::is_directory(cur / "Public", ec) && fs::is_directory(cur / "PublicPanelSymbol", ec)) {
            return cur;
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return {};
}

ordered_json analyzePrefab(PrefabTree& tree,
                           const fs::path& prefabPath,
                           const fs::path& prefabRoot,
                           const fs::path& auxRoot,
                           const std::map<std::string, std::vector<std::string>>& spriteAliasesByUuid,
                           const std::map<std::string, std::vector<std::string>>& tabDescsByRel,
                           double mtimeEpoch) {
    Node* root = tree.root;
    if (root == nullptr) throw std::runtime_error("prefab 根节点为空");

    const ordered_json fingerprint = makeStructureFingerprint(root);

    std::map<std::string, int> compCounts;
    std::vector<std::string> nodeNames;
    std::set<std::string> nameTokens;
    std::vector<std::string> uiTexts;
    std::set<std::string> uiTextTokens;
    int totalNodes = 0;

    walkPreorder(root, [&](Node* node) {
        totalNodes++;
        nodeNames.push_back(node->name);
        for (const std::string& t : tokenize(node->name)) nameTokens.insert(t);
        for (const Comp& comp : node->comps) {
            compCounts[comp.type]++;
            const std::string text = extractComponentText(comp);
            if (!text.empty()) {
                uiTexts.push_back(text);
                for (const std::string& t : tokenize(text)) uiTextTokens.insert(t);
            }
        }
    });

    std::string relPath = replaceAll(relativeNative(prefabPath, prefabRoot), "\\", "/");
    // 逻辑路径 = 相对「规范 Prefab 根」的路径，用于查 tab 描述表与派生 bucket/tags/路径词元。
    // 所选根是规范根的子目录时，relPath 会丢掉前缀（Bag/PanelBag.prefab → PanelBag.prefab），
    // 而 tab 表等外部输入的键始终按规范根归一化，用 relPath 直接查会全部落空（描述列变空）。
    // 存进 item 的 rel_path 仍用「相对所选根」的 relPath，目录列表按所选根匹配它。
    std::string auxRelPath = relPath;
    if (!auxRoot.empty()) {
        std::error_code aec;
        if (fs::absolute(prefabRoot, aec) != auxRoot) {
            const std::string r = replaceAll(relativeNative(prefabPath, auxRoot), "\\", "/");
            if (!r.empty() && r.compare(0, 2, "..") != 0) auxRelPath = r;
        }
    }
    const std::string bucket = detectBucket(auxRelPath);
    const std::string rootType = detectRootType(root->name, compCounts);
    const std::string prefabKind = detectPrefabKind(auxRelPath);
    const std::vector<std::string> tags = detectTags(root->name, auxRelPath, bucket, rootType, prefabKind,
                                                     compCounts, nodeNames, root->width, root->height, fingerprint);
    const std::vector<std::string> pathTokens = tokenize(auxRelPath);
    const std::vector<std::string> keyNodes = makeKeyNodeNames(nodeNames);

    // sprite_refs（_collect_sprite_refs）
    ordered_json spriteRefs = ordered_json::array();
    {
        std::set<std::tuple<std::string, std::string, std::string>> seen;
        walkPreorder(root, [&](Node* node) {
            for (const Comp& comp : node->comps) {
                if (!kSpriteComponentTypes.count(comp.type)) continue;
                const std::string uuid = extractSpriteFrameUuid(comp);
                if (uuid.empty()) continue;
                auto it = spriteAliasesByUuid.find(uuid);
                if (it == spriteAliasesByUuid.end() || it->second.empty()) continue;
                const std::string nodeId = std::to_string(node->idx);
                const auto key = std::make_tuple(nodeId, uuid, comp.type);
                if (seen.count(key)) continue;
                seen.insert(key);
                ordered_json ref = ordered_json::object();
                ref["uuid"] = uuid;
                ref["node_id"] = nodeId;
                ref["node_name"] = node->name;
                ref["component_type"] = comp.type;
                ref["sprite_name"] = it->second.front();
                ref["aliases"] = it->second;
                spriteRefs.push_back(std::move(ref));
            }
        });
    }

    std::vector<std::string> tabDescs;
    auto tabIt = tabDescsByRel.find(asciiLower(auxRelPath));
    if (tabIt != tabDescsByRel.end()) tabDescs = tabIt->second;

    std::set<std::string> tabDescTokens;
    for (const std::string& desc : tabDescs) {
        for (const std::string& t : tokenize(desc)) tabDescTokens.insert(t);
    }

    std::vector<std::string> searchParts;
    searchParts.push_back(root->name);
    searchParts.push_back(auxRelPath);
    searchParts.push_back(joinStrings(tags, " "));
    searchParts.push_back(joinStrings(pathTokens, " "));
    {
        std::vector<std::string> nt(nameTokens.begin(), nameTokens.end());
        searchParts.push_back(joinStrings(nt, " "));
    }
    searchParts.push_back(joinStrings(keyNodes, " "));
    searchParts.push_back(joinStrings(uiTexts, " "));
    searchParts.push_back(joinStrings(tabDescs, " "));
    const std::string searchText = normalizeSpaces(joinStrings(searchParts, " "));

    std::set<std::string> tokenUnion(pathTokens.begin(), pathTokens.end());
    tokenUnion.insert(nameTokens.begin(), nameTokens.end());
    tokenUnion.insert(uiTextTokens.begin(), uiTextTokens.end());
    tokenUnion.insert(tabDescTokens.begin(), tabDescTokens.end());

    ordered_json item = ordered_json::object();
    item["name"] = root->name;
    item["root_name"] = root->name;
    item["path"] = fs::absolute(prefabPath).u8string();
    item["rel_path"] = relPath;
    item["bucket"] = bucket;
    item["type"] = rootType;
    item["prefab_kind"] = prefabKind;
    item["size"] = ordered_json::array({root->width, root->height});
    item["node_count"] = totalNodes;
    {
        ordered_json cc = ordered_json::object();
        for (const auto& kv : compCounts) cc[kv.first] = kv.second;
        item["component_counts"] = cc;
    }
    item["tags"] = tags;
    item["tokens"] = std::vector<std::string>(tokenUnion.begin(), tokenUnion.end());
    item["key_nodes"] = keyNodes;
    {
        ordered_json texts = ordered_json::array();
        for (size_t i = 0; i < uiTexts.size() && i < 80; i++) texts.push_back(uiTexts[i]);
        item["ui_texts"] = texts;
    }
    item["ui_text_tokens"] = std::vector<std::string>(uiTextTokens.begin(), uiTextTokens.end());
    {
        ordered_json descs = ordered_json::array();
        for (size_t i = 0; i < tabDescs.size() && i < 10; i++) descs.push_back(tabDescs[i]);
        item["tab_descs"] = descs;
    }
    item["sprite_refs"] = spriteRefs;
    item["structure_fingerprint"] = fingerprint;
    item["search_text"] = searchText;
    item["mtime"] = mtimeEpoch >= 0.0 ? mtimeEpoch : fileMtimeEpoch(prefabPath);
    return item;
}

// ================================================================
// 索引构建辅助（MUI tab 描述、sprite 别名、build_search_index）
// ================================================================
namespace {

const std::vector<std::string> kTabFileNames = {"UIViewTab.xls", "UIPrefabTab.xls"};

bool isValidUtf8(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        int extra = 0;
        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        else return false;
        if (i + extra >= s.size()) return false;
        for (int k = 1; k <= extra; k++) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        }
        i += extra + 1;
    }
    return true;
}

#ifdef _WIN32
std::string decodeGb18030(const std::string& raw) {
    if (raw.empty()) return "";
    int wideLen = MultiByteToWideChar(54936, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wideLen <= 0) return raw;
    std::wstring wide(wideLen, L'\0');
    MultiByteToWideChar(54936, 0, raw.data(), static_cast<int>(raw.size()), wide.data(), wideLen);
    int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, nullptr, 0, nullptr, nullptr);
    if (utf8Len <= 0) return raw;
    std::string out(utf8Len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, out.data(), utf8Len, nullptr, nullptr);
    return out;
}
#else
std::string decodeGb18030(const std::string& raw) { return raw; }
#endif

// _decode_tab_text：先试 utf-8-sig，失败退 gb18030
std::string decodeTabText(const std::string& raw) {
    if (isValidUtf8(raw)) {
        if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF
            && static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF)
            return raw.substr(3);
        return raw;
    }
    return decodeGb18030(raw);
}

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string cur;
    for (size_t i = 0; i < text.size(); i++) {
        char c = text[i];
        if (c == '\n') { lines.push_back(cur); cur.clear(); }
        else if (c == '\r') {
            lines.push_back(cur);
            cur.clear();
            if (i + 1 < text.size() && text[i + 1] == '\n') i++;
        } else cur.push_back(c);
    }
    lines.push_back(cur);
    return lines;
}

std::vector<std::string> splitTab(const std::string& line) {
    std::vector<std::string> cols;
    size_t start = 0;
    while (true) {
        size_t tab = line.find('\t', start);
        if (tab == std::string::npos) { cols.push_back(line.substr(start)); break; }
        cols.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
    return cols;
}

bool isAllDigits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) if (c < '0' || c > '9') return false;
    return true;
}

std::string normalizeTabFilePath(const std::string& rawPath) {
    std::string path = trimAscii(rawPath);
    path = replaceAll(path, "\\", "/");
    if (path.empty()) return "";
    std::vector<std::string> parts;
    {
        size_t start = 0;
        while (true) {
            size_t slash = path.find('/', start);
            if (slash == std::string::npos) { parts.push_back(path.substr(start)); break; }
            parts.push_back(path.substr(start, slash - start));
            start = slash + 1;
        }
    }
    if (!parts.empty() && asciiLower(parts[0]) == "prefab") parts.erase(parts.begin());
    std::string joined = joinStrings(parts, "/");
    if (joined.size() >= 9 && asciiLower(joined).compare(joined.size() - 9, 9, ".ccreator") == 0)
        joined = joined.substr(0, joined.size() - 9);
    return asciiLower(joined);
}

std::map<std::string, std::vector<std::string>> parseTabDescriptions(const fs::path& tabPath) {
    std::ifstream in(tabPath, std::ios::binary);
    std::map<std::string, std::vector<std::string>> result;
    if (!in) return result;
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::vector<std::string> lines = splitLines(decodeTabText(raw));

    int headerIdx = -1;
    std::vector<std::string> headerCols;
    for (size_t i = 0; i < lines.size(); i++) {
        std::vector<std::string> cols = splitTab(lines[i]);
        for (std::string& c : cols) c = trimAscii(c);
        bool hasPath = false, hasDesc = false;
        for (const std::string& c : cols) { if (c == "szFilePath") hasPath = true; if (c == "szDesc") hasDesc = true; }
        if (hasPath && hasDesc) { headerIdx = static_cast<int>(i); headerCols = cols; break; }
    }
    if (headerIdx < 0) return result;

    size_t pathIdx = 0, descIdx = 0;
    for (size_t i = 0; i < headerCols.size(); i++) {
        if (headerCols[i] == "szFilePath") pathIdx = i;
        if (headerCols[i] == "szDesc") descIdx = i;
    }
    const size_t need = std::max(pathIdx, descIdx);

    for (size_t i = static_cast<size_t>(headerIdx) + 1; i < lines.size(); i++) {
        std::vector<std::string> cols = splitTab(lines[i]);
        if (cols.size() <= need) continue;
        if (!isAllDigits(trimAscii(cols[0]))) continue;
        const std::string relKey = normalizeTabFilePath(cols[pathIdx]);
        const std::string desc = trimAscii(cols[descIdx]);
        if (relKey.empty() || desc.empty()) continue;
        std::vector<std::string>& descs = result[relKey];
        if (std::find(descs.begin(), descs.end(), desc) == descs.end()) descs.push_back(desc);
    }
    return result;
}

std::vector<std::string> deriveSpriteAliases(const std::string& spriteName, const fs::path& plistPath,
                                             const fs::path& scanRoot) {
    std::set<std::string> aliases;
    const std::string sprite = trimAscii(spriteName);
    addSpriteAliasVariants(aliases, sprite);
    if (sprite.empty()) return {};

    std::vector<std::string> prefixes;
    const std::string relNoExt = splitextStem(relativeNative(plistPath, scanRoot));
    std::string relPrefix = relNoExt;
    for (char& c : relPrefix) if (c == '\\' || c == '/') c = '_';
    relPrefix += "_";
    if (!relPrefix.empty()) {
        prefixes.push_back(relPrefix);
        const std::string rootName = scanRoot.filename().u8string();
        if (!rootName.empty()) prefixes.push_back(rootName + "_" + relPrefix);
    }

    const std::string lowerName = asciiLower(sprite);
    for (const std::string& prefix : prefixes) {
        if (lowerName.rfind(asciiLower(prefix), 0) == 0) {
            addSpriteAliasVariants(aliases, sprite.substr(prefix.size()));
        }
    }
    return sortSpriteAliases(std::vector<std::string>(aliases.begin(), aliases.end()));
}

int scanSpriteAliasMeta(const fs::path& metaPath, const fs::path& scanRoot,
                        std::map<std::string, std::set<std::string>>& aliasesByUuid) {
    std::ifstream in(metaPath, std::ios::binary);
    if (!in) return 0;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ordered_json meta;
    try {
        meta = ordered_json::parse(text);
    } catch (const std::exception&) {
        return 0;
    }
    if (!meta.is_object()) return 0;

    std::string metaStr = metaPath.u8string();
    std::string lower = asciiLower(metaStr);
    fs::path plistPath = metaPath;
    if (lower.size() >= 5 && lower.compare(lower.size() - 5, 5, ".meta") == 0)
        plistPath = fs::path(metaStr.substr(0, metaStr.size() - 5));

    const ordered_json& subMetas = pr::member(meta, "subMetas");
    int count = 0;
    if (!subMetas.is_object()) return 0;
    for (auto it = subMetas.begin(); it != subMetas.end(); ++it) {
        if (!it.value().is_object()) continue;
        const std::string uuid = trimAscii(jsonStr(pr::member(it.value(), "uuid")));
        if (uuid.empty()) continue;
        std::vector<std::string> aliases = deriveSpriteAliases(it.key(), plistPath, scanRoot);
        if (aliases.empty()) continue;
        aliasesByUuid[uuid].insert(aliases.begin(), aliases.end());
        count++;
    }
    return count;
}

// 工程根 = <project>/assets/Prefab 的祖父。按规范 Prefab 根（而非传入根）推断，
// 这样选中 Prefab 的子目录时也能定位到正确的 assets / client。
fs::path projectRootFromPrefabRoot(const fs::path& prefabRoot) {
    const fs::path canon = canonicalPrefabRoot(prefabRoot);
    if (canon.empty()) return {};
    return canon.parent_path().parent_path();
}

std::vector<fs::path> spriteScanRoots(const fs::path& prefabRoot) {
    const fs::path projectRoot = projectRootFromPrefabRoot(prefabRoot);
    if (projectRoot.empty()) return {};
    std::vector<fs::path> roots;
    std::error_code ec;
    const fs::path repoRoot = fs::absolute(projectRoot / ".." / ".." / "..", ec);
    const fs::path clientUiAtlas = repoRoot / "client" / "mui" / "UIAtlas2";
    const fs::path projectAssets = projectRoot / "assets";
    for (const fs::path& candidate : {clientUiAtlas, projectAssets}) {
        std::error_code e2;
        if (fs::is_directory(candidate, e2)) roots.push_back(fs::absolute(candidate, e2));
    }
    return roots;
}

// 收集 prefab 根下全部 *.prefab，按原生路径排序（全量构建与增量构建共用同一口径）
std::vector<fs::path> collectPrefabFiles(const fs::path& root) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        if (!it->is_regular_file(ec)) continue;
        const std::string filename = asciiLower(it->path().filename().u8string());
        if (filename.size() >= 7 && filename.compare(filename.size() - 7, 7, ".prefab") == 0)
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end(),
              [](const fs::path& a, const fs::path& b) { return a.u8string() < b.u8string(); });
    return files;
}

// FNV-1a 64：只用于判断「外部输入变没变」，不涉安全
uint64_t fnv1a64(const void* data, size_t n, uint64_t h = 1469598103934665603ULL) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

// 图集 *.plist.meta 的 (路径, mtime) 集合签名。只要这个集合没变，由它们派生的
// sprite 别名表就没变，已索引条目里的 sprite_refs 可以原样沿用。
uint64_t metaSignatureHash(const fs::path& prefabRoot) {
    std::vector<std::pair<std::string, double>> entries;
    std::error_code ec;
    for (const fs::path& scanRoot : spriteScanRoots(prefabRoot)) {
        if (!fs::is_directory(scanRoot, ec)) continue;
        for (fs::recursive_directory_iterator it(scanRoot, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            if (!it->is_regular_file(ec)) continue;
            const std::string lower = asciiLower(it->path().filename().u8string());
            constexpr size_t kPlistMetaLen = 11;   // ".plist.meta"
            if (lower.size() < kPlistMetaLen
                || lower.compare(lower.size() - kPlistMetaLen, kPlistMetaLen, ".plist.meta") != 0)
                continue;
            entries.emplace_back(it->path().u8string(), fileMtimeEpoch(it->path()));
        }
    }
    if (entries.empty()) return 0;
    std::sort(entries.begin(), entries.end());
    uint64_t h = 1469598103934665603ULL;
    for (const auto& e : entries) {
        h = fnv1a64(e.first.data(), e.first.size(), h);
        h = fnv1a64("\x1f", 1, h);
        h = fnv1a64(&e.second, sizeof(e.second), h);
    }
    return h;
}

// MUI Tab 描述表内容签名（std::map 已按 key 有序，直接顺序哈希即可）
uint64_t tabTableHash(const std::map<std::string, std::vector<std::string>>& tabDescs) {
    if (tabDescs.empty()) return 0;
    uint64_t h = 1469598103934665603ULL;
    for (const auto& kv : tabDescs) {
        h = fnv1a64(kv.first.data(), kv.first.size(), h);
        for (const std::string& v : kv.second) {
            h = fnv1a64("\x1e", 1, h);
            h = fnv1a64(v.data(), v.size(), h);
        }
        h = fnv1a64("\x1f", 1, h);
    }
    return h;
}

// 分析并发度：默认按核数，上限 16，可用 PBIX_JOBS 覆盖
unsigned analyzeJobs(size_t taskCount) {
    if (taskCount <= 1) return 1;
    unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
    if (const char* env = std::getenv("PBIX_JOBS")) {
        const int v = std::atoi(env);
        if (v > 0) jobs = static_cast<unsigned>(v);
    }
    return std::min<unsigned>(jobs, 16);
}

// 并行分析一组 prefab：逐文件彼此独立（别名表/Tab 表只读、字体缓存自带互斥），
// 结果按下标写回 slots / errors，调用方按下标顺序回收即可与串行结果完全一致。
void analyzeFilesParallel(const std::vector<fs::path>& files,
                          const std::vector<size_t>& taskIdx,
                          const std::vector<double>& mtimes,
                          const fs::path& root,
                          const fs::path& auxRoot,
                          const std::map<std::string, std::vector<std::string>>& spriteAliases,
                          const std::map<std::string, std::vector<std::string>>& tabDescs,
                          std::vector<ordered_json>& slots,
                          std::vector<std::string>& errors,
                          unsigned jobs) {
    auto runOne = [&](size_t i) {
        try {
            PrefabTree tree;
            std::string perr;
            if (!loadPrefabTree(files[i], tree, perr)) throw std::runtime_error(perr);
            slots[i] = analyzePrefab(tree, files[i], root, auxRoot, spriteAliases, tabDescs, mtimes[i]);
        } catch (const std::exception& e) {
            errors[i] = e.what();
        }
    };
    if (jobs <= 1 || taskIdx.size() <= 1) {
        for (size_t i : taskIdx) runOne(i);
        return;
    }
    std::atomic<size_t> cursor{0};
    auto worker = [&]() {
        for (;;) {
            const size_t k = cursor.fetch_add(1);
            if (k >= taskIdx.size()) break;
            runOne(taskIdx[k]);
        }
    };
    std::vector<std::thread> pool;
    pool.reserve(jobs);
    for (unsigned t = 0; t < jobs; t++) pool.emplace_back(worker);
    for (std::thread& th : pool) th.join();
}

} // namespace

fs::path findMuiTabDir(const fs::path& prefabRoot) {
    std::error_code ec;
    fs::path current = fs::absolute(prefabRoot, ec);
    while (!current.empty()) {
        const fs::path candidate = current / "client" / "mui" / "Tab";
        bool allFiles = true;
        for (const std::string& name : kTabFileNames) {
            if (!fs::is_regular_file(candidate / name, ec)) { allFiles = false; break; }
        }
        if (allFiles) return candidate;
        const fs::path parent = current.parent_path();
        if (parent == current) break;
        current = parent;
    }
    return {};
}

std::map<std::string, std::vector<std::string>> loadTabDescriptions(const fs::path& prefabRoot) {
    std::map<std::string, std::vector<std::string>> merged;
    const fs::path tabDir = findMuiTabDir(prefabRoot);
    if (tabDir.empty()) return merged;
    for (const std::string& name : kTabFileNames) {
        const fs::path tabPath = tabDir / name;
        std::error_code ec;
        if (!fs::is_regular_file(tabPath, ec)) continue;
        const auto parsed = parseTabDescriptions(tabPath);
        for (const auto& kv : parsed) {
            std::vector<std::string>& dest = merged[kv.first];
            for (const std::string& d : kv.second) {
                if (std::find(dest.begin(), dest.end(), d) == dest.end()) dest.push_back(d);
            }
        }
    }
    return merged;
}

std::map<std::string, std::vector<std::string>> buildSpriteAliasesByUuid(const fs::path& prefabRoot) {
    std::map<std::string, std::set<std::string>> collected;
    std::error_code ec;
    for (const fs::path& scanRoot : spriteScanRoots(prefabRoot)) {
        if (!fs::is_directory(scanRoot, ec)) continue;
        for (fs::recursive_directory_iterator it(scanRoot, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            if (!it->is_regular_file(ec)) continue;
            const std::string filename = it->path().filename().u8string();
            const std::string lower = asciiLower(filename);
            constexpr size_t kPlistMetaLen = 11;  // ".plist.meta"
            if (lower.size() < kPlistMetaLen
                || lower.compare(lower.size() - kPlistMetaLen, kPlistMetaLen, ".plist.meta") != 0)
                continue;
            scanSpriteAliasMeta(it->path(), scanRoot, collected);
        }
    }
    std::map<std::string, std::vector<std::string>> out;
    for (auto& kv : collected) {
        out[kv.first] = sortSpriteAliases(std::vector<std::string>(kv.second.begin(), kv.second.end()));
    }
    return out;
}

bool buildSearchIndex(const fs::path& prefabRoot, const fs::path& outputPath,
                      ordered_json& out, std::string& err) {
    std::error_code ec;
    const fs::path root = fs::absolute(prefabRoot, ec);
    if (root.empty() || !fs::is_directory(root, ec)) {
        err = "Prefab root is not configured or does not exist.";
        return false;
    }
    std::vector<fs::path> prefabFiles = collectPrefabFiles(root);
    if (prefabFiles.empty()) {
        err = "目录下没有 .prefab 文件: " + root.u8string();
        return false;
    }

    const auto tAlias0 = std::chrono::steady_clock::now();
    const auto spriteAliases = buildSpriteAliasesByUuid(root);
    const auto tAlias1 = std::chrono::steady_clock::now();
    const auto tabDescs = loadTabDescriptions(root);
    const auto tTab1 = std::chrono::steady_clock::now();
    // 规范 Prefab 根：所选根是它的子目录时，tab 描述表 / bucket / tags 等仍按其归一查询
    const fs::path auxRoot = canonicalPrefabRoot(root);
    if (std::getenv("PBIX_PROFILE") != nullptr) {
        std::fprintf(stderr, "[profile] sprite_aliases=%.3fs tab_desc=%.3fs uuids=%d tabkeys=%d\n",
                     std::chrono::duration<double>(tAlias1 - tAlias0).count(),
                     std::chrono::duration<double>(tTab1 - tAlias1).count(),
                     static_cast<int>(spriteAliases.size()), static_cast<int>(tabDescs.size()));
    }

    ordered_json items = ordered_json::array();
    ordered_json failed = ordered_json::array();
    std::vector<uint32_t> srcSizes;                 // 与 items 同序，供增量重建比对
    const size_t fileCount = prefabFiles.size();
    const unsigned jobs = analyzeJobs(fileCount);
    {
        // 一次 stat 采齐 mtime 与大小：mtime 传给分析函数复用，大小留给增量比对
        std::vector<double> mtimes(fileCount);
        std::vector<uint64_t> sizes(fileCount, 0);
        for (size_t i = 0; i < fileCount; i++) mtimes[i] = fileMtimeEpoch(prefabFiles[i], &sizes[i]);
        std::vector<ordered_json> slots(fileCount);
        std::vector<std::string> errors(fileCount);
        std::vector<size_t> all(fileCount);
        for (size_t i = 0; i < fileCount; i++) all[i] = i;
        analyzeFilesParallel(prefabFiles, all, mtimes, root, auxRoot, spriteAliases, tabDescs, slots, errors, jobs);
        for (size_t i = 0; i < fileCount; i++) {
            if (errors[i].empty()) {
                items.push_back(std::move(slots[i]));
                srcSizes.push_back(static_cast<uint32_t>(sizes[i]));
            } else {
                ordered_json f = ordered_json::object();
                f["path"] = prefabFiles[i].u8string();
                f["error"] = errors[i];
                if (failed.size() < 100) failed.push_back(std::move(f));
            }
        }
    }
    if (std::getenv("PBIX_PROFILE") != nullptr) {
        std::fprintf(stderr, "[profile] analyze=%d files in %.3fs (jobs=%u)\n",
                     static_cast<int>(fileCount),
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - tTab1).count(),
                     jobs);
    }

    out = ordered_json::object();
    {
        std::time_t now = std::time(nullptr);
        std::tm local{};
#ifdef _WIN32
        localtime_s(&local, &now);
#else
        localtime_r(&now, &local);
#endif
        char buf[32];
        std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &local);
        out["generated_at"] = std::string(buf);
    }
    out["prefab_root"] = root.u8string();
    out["total_prefabs"] = items.size();
    out["failed_count"] = failed.size();
    out["failed"] = failed;
    out["items"] = std::move(items);

    if (!outputPath.empty()) {
        // 输出格式按扩展名决定：.pbi 走 PBIX 紧凑二进制（体积与重建耗时的主要收益来源），
        // 其余按 schema v9 JSON 走原有美化输出（Python 侧与对拍测试仍读 JSON）。
        const std::string ext = asciiLower(outputPath.extension().u8string());
        if (ext == ".pbi") {
            const AuxSignatures aux{metaSignatureHash(root), tabTableHash(tabDescs)};
            return writeBinaryIndex(outputPath, out, aux, srcSizes, err);
        }
        std::ofstream ofs(outputPath, std::ios::binary);
        if (!ofs) { err = "无法写入索引文件: " + outputPath.u8string(); return false; }
        ofs << out.dump(2);
    }
    return true;
}

AuxSignatures readIndexAuxSignatures(const fs::path& indexPath) {
    AuxSignatures aux;
    if (indexPath.empty() || !isBinaryIndex(indexPath)) return aux;
    BinaryIndex idx;
    std::string err;
    if (!idx.open(indexPath, err)) return aux;
    return idx.aux();
}

bool buildSearchIndexIncremental(const fs::path& prefabRoot, const fs::path& outputPath,
                                 ordered_json& out, BuildStats* statsOut, std::string& err) {
    BuildStats stats;
    auto finish = [&](bool ok) {
        if (statsOut != nullptr) *statsOut = stats;
        return ok;
    };

    std::error_code ec;
    const fs::path root = fs::absolute(prefabRoot, ec);
    if (root.empty() || !fs::is_directory(root, ec)) {
        err = "Prefab root is not configured or does not exist.";
        return finish(false);
    }

    // 基线索引必须是写给同一个 prefab 根的 PBIX；否则没有可比对的签名，退化为全量
    BinaryIndex prev;
    bool havePrev = false;
    if (!outputPath.empty() && isBinaryIndex(outputPath)) {
        std::string oerr;
        if (prev.open(outputPath, oerr) && prev.prefabRoot() == root.u8string()) {
            havePrev = true;
        } else {
            // 换根（或打开失败）时基线用不上，必须立刻解除映射再走全量重建：
            // 全量重建会写回同一个 outputPath，而 Windows 不允许替换仍被映射的文件，
            // 否则 MoveFileEx 会以「替换目标文件失败」告终。
            prev.close();
        }
    }
    if (!havePrev) {
        stats.incremental = false;
        const bool ok = buildSearchIndex(prefabRoot, outputPath, out, err);
        stats.wroteIndex = ok && !outputPath.empty();
        return finish(ok);
    }
    stats.incremental = true;

    const std::vector<fs::path> prefabFiles = collectPrefabFiles(root);
    const size_t fileCount = prefabFiles.size();

    // 外部输入签名：图集元数据（别名表来源）与 Tab 描述表。任一变化都会让已索引条目的
    // sprite_refs / tab_descs 失效，此时只能全部重算（按受影响条目精准失效需要额外维护
    // uuid 倒排，收益不抵复杂度）。
    const std::map<std::string, std::vector<std::string>> tabDescs = loadTabDescriptions(root);
    const fs::path auxRoot = canonicalPrefabRoot(root);   // 规范根：子目录根也能查到 tab 描述
    const AuxSignatures aux{metaSignatureHash(root), tabTableHash(tabDescs)};
    const AuxSignatures prevAux = prev.aux();
    stats.auxChanged = (prevAux.metaSigHash != aux.metaSigHash) || (prevAux.tabHash != aux.tabHash);

    // 基线：rel_path → 条目下标
    std::unordered_map<std::string, uint32_t> prevByRel;
    prevByRel.reserve(prev.itemCount() * 2);
    for (size_t i = 0; i < prev.itemCount(); i++) {
        prevByRel.emplace(std::string(prev.relPath(i)), static_cast<uint32_t>(i));
    }

    // 第一遍：只判定哪些条目能沿用、哪些要重算，暂不物化任何一条
    // （2656 条全量物化约 0.13s；内容没变时调用方不需要这份内存副本，能省则省）
    const uint32_t kNoPrev = std::numeric_limits<uint32_t>::max();
    std::vector<uint32_t> prevIdx(fileCount, kNoPrev);
    std::vector<size_t> needAnalyze;
    std::vector<double> mtimes(fileCount);
    std::vector<uint64_t> sizes(fileCount, 0);
    for (size_t i = 0; i < fileCount; i++) mtimes[i] = fileMtimeEpoch(prefabFiles[i], &sizes[i]);
    std::string relPath;
    for (size_t i = 0; i < fileCount; i++) {
        relPath = replaceAll(relativeNative(prefabFiles[i], root), "\\", "/");
        const auto it = prevByRel.find(relPath);
        // mtime 与大小都比对：只要有一项不同就重算，避免 mtime 被还原这类改动被漏掉
        if (!stats.auxChanged && it != prevByRel.end()
            && prev.mtime(it->second) == mtimes[i]
            && static_cast<uint64_t>(prev.srcSize(it->second)) == sizes[i]) {
            prevIdx[i] = it->second;
        } else {
            needAnalyze.push_back(i);
        }
    }
    stats.analyzed = static_cast<int>(needAnalyze.size());
    stats.reused = static_cast<int>(fileCount - needAnalyze.size());

    // 基线里有、当前磁盘上已消失的条目
    {
        std::unordered_map<std::string, char> current;
        current.reserve(fileCount * 2);
        for (const fs::path& p : prefabFiles) {
            current.emplace(replaceAll(relativeNative(p, root), "\\", "/"), 1);
        }
        for (const auto& kv : prevByRel) {
            if (current.find(kv.first) == current.end()) stats.removed++;
        }
    }

    // 没有任何变化：条目集合、顺序与外部签名都与基线一致，不回写文件、也不物化条目
    const bool unchanged = stats.analyzed == 0 && stats.removed == 0 && !stats.auxChanged;

    ordered_json items = ordered_json::array();
    ordered_json failed = ordered_json::array();
    std::vector<uint32_t> srcSizes;   // 与 items 同序
    if (!unchanged) {
        // 第二遍：确有待分析或待回写时才物化沿用条目、并按需构建别名表
        std::vector<ordered_json> slots(fileCount);
        std::vector<std::string> errors(fileCount);
        for (size_t i = 0; i < fileCount; i++) {
            if (prevIdx[i] != kNoPrev) prev.itemJson(prevIdx[i], slots[i]);
        }
        if (!needAnalyze.empty()) {
            // 只有确实需要分析时才去构建别名表（0.38s 的大头），内容未变时完全跳掉
            const auto spriteAliases = buildSpriteAliasesByUuid(root);
            analyzeFilesParallel(prefabFiles, needAnalyze, mtimes, root, auxRoot, spriteAliases, tabDescs, slots,
                                 errors, analyzeJobs(needAnalyze.size()));
        }
        for (size_t i = 0; i < fileCount; i++) {
            if (!errors[i].empty()) {
                ordered_json f = ordered_json::object();
                f["path"] = prefabFiles[i].u8string();
                f["error"] = errors[i];
                if (failed.size() < 100) failed.push_back(std::move(f));
                continue;
            }
            if (!slots[i].is_null() && !slots[i].empty()) {
                items.push_back(std::move(slots[i]));
                srcSizes.push_back(static_cast<uint32_t>(sizes[i]));
            }
        }
    }

    std::string generatedAt;
    if (unchanged) generatedAt = std::string(prev.generatedAt());
    if (generatedAt.empty()) {
        std::time_t now = std::time(nullptr);
        std::tm local{};
#ifdef _WIN32
        localtime_s(&local, &now);
#else
        localtime_r(&now, &local);
#endif
        char buf[32];
        std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &local);
        generatedAt = buf;
    }

    out = ordered_json::object();
    out["generated_at"] = generatedAt;
    out["prefab_root"] = root.u8string();
    // 内容未变时 items 是空的（见函数注释），条目数从基线取
    out["total_prefabs"] = unchanged ? prev.itemCount() : items.size();
    out["failed_count"] = failed.size();
    out["failed"] = std::move(failed);
    out["items"] = std::move(items);

    if (unchanged) return finish(true);   // 不回写：磁盘上的索引已经是这个状态

    // 写回前必须关掉基线索引：Windows 不允许替换仍被映射（有打开句柄）的文件。
    // 到这里 prev 的内容已全部复制进 out / items，关闭后不再引用。
    prev.close();

    if (!outputPath.empty()) {
        const std::string ext = asciiLower(outputPath.extension().u8string());
        if (ext == ".pbi") {
            if (!writeBinaryIndex(outputPath, out, aux, srcSizes, err)) return finish(false);
        } else {
            std::ofstream ofs(outputPath, std::ios::binary);
            if (!ofs) { err = "无法写入索引文件: " + outputPath.u8string(); return finish(false); }
            ofs << out.dump(2);
        }
        stats.wroteIndex = true;
    }
    return finish(true);
}

} // namespace pr