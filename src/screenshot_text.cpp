// screenshot_text.cpp — 对应 screenshot_search 的 OCR 文本特征与打分
#include "screenshot_text.h"

#include "json_util.h"
#include "ocr.h"
#include "search_index.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace pr {
namespace {

constexpr uint32_t kCjkMin = 0x4E00;
constexpr uint32_t kCjkMax = 0x9FFF;

bool isCjkCp(uint32_t cp) { return cp >= kCjkMin && cp <= kCjkMax; }

// 严格 UTF-8 → 码点；非法字节跳过（本项目输入均为合法 UTF-8）
std::vector<uint32_t> decodeUtf8(const std::string& s) {
    std::vector<uint32_t> out;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { out.push_back(c); i++; continue; }
        int extra = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else { i++; continue; }
        if (i + extra >= s.size()) break;
        bool ok = true;
        for (int k = 1; k <= extra; k++) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) { i++; continue; }
        out.push_back(cp);
        i += extra + 1;
    }
    return out;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string encodeUtf8(const std::vector<uint32_t>& cps) {
    std::string out;
    for (uint32_t cp : cps) appendUtf8(out, cp);
    return out;
}

bool hasCjkCodepoint(const std::string& token) {
    for (uint32_t cp : decodeUtf8(token)) {
        if (isCjkCp(cp)) return true;
    }
    return false;
}

std::string pyStrip(const std::string& s) {
    size_t b = 0, e = s.size();
    auto isWS = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    };
    while (b < e && isWS(static_cast<unsigned char>(s[b]))) b++;
    while (e > b && isWS(static_cast<unsigned char>(s[e - 1]))) e--;
    return s.substr(b, e - b);
}

std::string joinStrings(const std::vector<std::string>& values, const std::string& sep) {
    std::string out;
    for (size_t i = 0; i < values.size(); i++) {
        if (i > 0) out += sep;
        out += values[i];
    }
    return out;
}

} // namespace

std::string flattenCjkText(const std::string& text) {
    std::string out;
    for (uint32_t cp : decodeUtf8(text)) {
        if (isCjkCp(cp)) appendUtf8(out, cp);
    }
    return out;
}

std::string compactOcrText(const std::string& text) {
    const std::string normalized = normalizeOcrSpaces(text);
    if (normalized.empty()) return "";
    const std::vector<uint32_t> cps = decodeUtf8(normalized);
    std::vector<uint32_t> out;
    for (size_t i = 0; i < cps.size(); i++) {
        if (cps[i] == ' ') {
            const bool prevCjk = !out.empty() && isCjkCp(out.back());
            const bool nextCjk = i + 1 < cps.size() && isCjkCp(cps[i + 1]);
            if (prevCjk && nextCjk) continue;   // 去掉汉字之间的空白
        }
        out.push_back(cps[i]);
    }
    // re.sub(r"\s+", " ", ...).strip()：归一后已无多空白，仅需去首尾
    std::string joined = encodeUtf8(out);
    return pyStrip(joined);
}

std::vector<std::string> uniquePreserveOrder(const std::vector<std::string>& values) {
    std::vector<std::string> result;
    std::set<std::string> seen;
    for (const std::string& raw : values) {
        const std::string value = pyStrip(raw);
        if (value.empty() || seen.count(value)) continue;
        seen.insert(value);
        result.push_back(value);
    }
    return result;
}

std::vector<std::string> buildCjkGrams(const std::string& flatCjkText, int maxCount) {
    std::vector<std::string> grams;
    const std::string sourceStripped = pyStrip(flatCjkText);
    const std::vector<uint32_t> source = decodeUtf8(sourceStripped);
    if (source.size() < 2) return grams;

    std::set<std::string> seen;
    const int sizes[5] = {8, 6, 4, 3, 2};
    const int steps[5] = {4, 3, 2, 1, 1};
    for (int k = 0; k < 5; k++) {
        const int size = sizes[k];
        const int step = steps[k];
        if (static_cast<int>(source.size()) < size) continue;
        for (int start = 0; start + size <= static_cast<int>(source.size()); start += step) {
            std::vector<uint32_t> sub(source.begin() + start, source.begin() + start + size);
            std::set<uint32_t> distinct(sub.begin(), sub.end());
            if (distinct.size() <= 1) continue;   // 全同字符的 gram 丢弃
            const std::string gram = encodeUtf8(sub);
            if (seen.count(gram)) continue;
            seen.insert(gram);
            grams.push_back(gram);
            if (static_cast<int>(grams.size()) >= maxCount) return grams;
        }
    }
    return grams;
}

double gramWeight(const std::string& gram) {
    const size_t length = decodeUtf8(gram).size();
    if (length >= 8) return 18.0;
    if (length >= 6) return 14.0;
    if (length >= 4) return 10.0;
    if (length == 3) return 6.0;
    return 3.0;
}

std::vector<std::string> makeStructureTerms(const std::vector<std::string>& tags) {
    static const std::map<std::string, std::string> kTermMap = {
        {"panel", "面板"}, {"widget", "子界面"}, {"popup", "弹窗"}, {"fullscreen", "全屏"},
        {"left_side", "左侧"}, {"right_side", "右侧"}, {"middle_content", "中部内容"},
        {"left_nav", "左导航"}, {"right_detail", "右详情"}, {"bottom_nav", "底部导航"},
        {"tab", "页签"}, {"toggle", "切换"}, {"list", "列表"}, {"scrollview", "滚动"},
        {"mask", "蒙版"}, {"tableview", "表格视图"}, {"button", "按钮"},
        {"content_shell", "内容壳"},
    };
    std::vector<std::string> out;
    for (const std::string& tag : tags) {
        auto it = kTermMap.find(tag);
        if (it != kTermMap.end()) out.push_back(it->second);
    }
    return out;
}

ordered_json buildOcrSignature(const std::string& ocrText, const std::string& extraQuery) {
    const std::string compactText = compactOcrText(ocrText);
    const std::string flatCjk = flattenCjkText(compactText);
    const std::vector<std::string> tokens = tokenizeText(compactText + " " + extraQuery);
    std::vector<std::string> latinTerms;
    for (const std::string& token : tokens) {
        if (token.empty()) continue;
        if (hasCjkCodepoint(token)) continue;
        if (decodeUtf8(token).size() <= 1) continue;
        std::string lowered = token;
        for (char& c : lowered) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        latinTerms.push_back(lowered);
    }
    std::vector<std::string> uniqueLatin = uniquePreserveOrder(latinTerms);
    if (uniqueLatin.size() > 24) uniqueLatin.resize(24);

    ordered_json grams = ordered_json::array();
    for (const std::string& g : buildCjkGrams(flatCjk)) grams.push_back(g);
    ordered_json latin = ordered_json::array();
    for (const std::string& t : uniqueLatin) latin.push_back(t);

    ordered_json out = ordered_json::object();
    out["raw_text"] = normalizeOcrSpaces(ocrText);
    out["compact_text"] = compactText;
    out["flat_cjk"] = flatCjk;
    out["cjk_grams"] = std::move(grams);
    out["latin_terms"] = std::move(latin);
    return out;
}

std::pair<double, std::vector<std::string>> scoreTextSignatureAgainstItem(
    const ordered_json& ocrSignature, const std::string& extraQuery, const ordered_json& item) {
    double score = 0.0;
    std::vector<std::string> reasons;

    std::vector<std::string> uiTexts;
    const ordered_json& uiTextsNode = member(item, "ui_texts");
    if (uiTextsNode.is_array()) {
        for (const ordered_json& t : uiTextsNode) {
            if (t.is_string()) uiTexts.push_back(t.get<std::string>());
        }
    }
    const std::string uiTextBlob = normalizeOcrSpaces(joinStrings(uiTexts, " "));
    const std::string uiCjkFlat = flattenCjkText(uiTextBlob);
    const std::string searchText = strOr(member(item, "search_text"), "");
    const std::string searchTextCjkFlat = flattenCjkText(searchText);
    const std::string searchTextLower = asciiLower(searchText);
    std::set<std::string> itemTokens;
    const ordered_json& tokensNode = member(item, "tokens");
    if (tokensNode.is_array()) {
        for (const ordered_json& t : tokensNode) {
            if (t.is_string()) itemTokens.insert(t.get<std::string>());
        }
    }

    int matchedGrams = 0;
    const ordered_json& cjkGrams = member(ocrSignature, "cjk_grams");
    if (cjkGrams.is_array()) {
        for (const ordered_json& gramNode : cjkGrams) {
            if (!gramNode.is_string()) continue;
            const std::string gram = gramNode.get<std::string>();
            if (uiCjkFlat.find(gram) != std::string::npos) {
                score += gramWeight(gram);
                if (reasons.size() < 4) reasons.push_back("ocr_ui:" + gram);
                matchedGrams += 1;
            } else if (searchTextCjkFlat.find(gram) != std::string::npos) {
                score += gramWeight(gram) * 0.55;
                if (reasons.size() < 4) reasons.push_back("ocr_text:" + gram);
                matchedGrams += 1;
            }
            if (matchedGrams >= 6) break;
        }
    }

    const ordered_json& latinTerms = member(ocrSignature, "latin_terms");
    if (latinTerms.is_array()) {
        for (const ordered_json& termNode : latinTerms) {
            if (!termNode.is_string()) continue;
            const std::string term = termNode.get<std::string>();
            if (itemTokens.count(term)) {
                score += 4.0;
                if (reasons.size() < 6) reasons.push_back("ocr_token:" + term);
            } else if (searchTextLower.find(term) != std::string::npos) {
                score += 2.0;
                if (reasons.size() < 6) reasons.push_back("ocr_text:" + term);
            }
        }
    }

    if (!extraQuery.empty()) {
        const auto base = scoreQueryAgainstItemResult(extraQuery, item);
        if (base.first > 0) {
            score += static_cast<double>(base.first);
            // 参考实现取 base_reasons[:3] 后整体 [:8] 截断；该前缀受 Python set 迭代顺序
            // 影响（见 search_index.h 说明），故本实现保留**完整**理由多重集供对拍。
            for (const std::string& r : base.second) reasons.push_back(r);
        }
    }
    return {score, reasons};
}

ordered_json collectTextScoreMap(const ordered_json& indexData, const std::string& query) {
    ordered_json out = ordered_json::object();
    if (query.empty()) return out;
    const ordered_json& items = member(indexData, "items");
    if (!items.is_array()) return out;
    std::error_code ec;
    for (const ordered_json& item : items) {
        const auto scored = scoreQueryAgainstItemResult(query, item);
        if (scored.first <= 0) continue;
        const std::string path = strOr(member(item, "path"), "");
        std::string key = fs::absolute(u8path(path), ec).u8string();
        fs::path keyPath = u8path(key);
        keyPath.make_preferred();
        key = keyPath.u8string();
        ordered_json entry = ordered_json::object();
        entry["score"] = static_cast<double>(scored.first);
        ordered_json reasons = ordered_json::array();
        for (const std::string& r : scored.second) reasons.push_back(r);
        entry["reasons"] = std::move(reasons);
        out[key] = std::move(entry);
    }
    return out;
}

} // namespace pr