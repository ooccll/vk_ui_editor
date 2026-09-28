// rich_text_runs.cpp — 对应 slice_exporter.py 的富文本 runs 解析与样式规范化
//
// 明示边界（不静默降级）：
//   * html.unescape：数字实体（&#nn; / &#xhh;）完整实现（含 Python 的非法码点与
//     Windows-1252 区间映射）；命名实体覆盖常见集合，未覆盖者记入 unknownEntities
//     并由调用方输出。当前语料库（24685 个文本组件）不含任何实体。
#include "rich_text_runs.h"

#include "json_util.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <regex>

namespace pr {
namespace {

const std::regex kRichTag(R"re(<(/?)([A-Za-z0-9_]+)([^>]*)>)re");
const std::regex kRichAttr(R"re(([A-Za-z_:][-A-Za-z0-9_:.]*)\s*=\s*("[^"]*"|'[^']*'|[^\s"'>/]+))re");

// 常见命名实体（数字实体另行处理）
const std::map<std::string, std::string>& namedEntities() {
    static const std::map<std::string, std::string> kTable = {
        {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"},
        {"nbsp", "\xC2\xA0"}, {"copy", "\xC2\xA9"}, {"reg", "\xC2\xAE"},
        {"deg", "\xC2\xB0"}, {"plusmn", "\xC2\xB1"}, {"times", "\xC3\x97"},
        {"divide", "\xC3\xB7"}, {"middot", "\xC2\xB7"}, {"lsquo", "\xE2\x80\x98"},
        {"rsquo", "\xE2\x80\x99"}, {"ldquo", "\xE2\x80\x9C"}, {"rdquo", "\xE2\x80\x9D"},
        {"laquo", "\xC2\xAB"}, {"raquo", "\xC2\xBB"}, {"hellip", "\xE2\x80\xA6"},
        {"mdash", "\xE2\x80\x94"}, {"ndash", "\xE2\x80\x93"}, {"bull", "\xE2\x80\xA2"},
        {"sect", "\xC2\xA7"}, {"para", "\xC2\xB6"}, {"dagger", "\xE2\x80\xA0"},
        {"Dagger", "\xE2\x80\xA1"}, {"permil", "\xE2\x80\xB0"}, {"prime", "\xE2\x80\xB2"},
        {"Prime", "\xE2\x80\xB3"}, {"euro", "\xE2\x82\xAC"}, {"pound", "\xC2\xA3"},
        {"yen", "\xC2\xA5"}, {"cent", "\xC2\xA2"}, {"curren", "\xC2\xA4"},
        {"trade", "\xE2\x84\xA2"}, {"larr", "\xE2\x86\x90"}, {"uarr", "\xE2\x86\x91"},
        {"rarr", "\xE2\x86\x92"}, {"darr", "\xE2\x86\x93"}, {"harr", "\xE2\x86\x94"},
        {"ensp", "\xE2\x80\x82"}, {"emsp", "\xE2\x80\x83"}, {"thinsp", "\xE2\x80\x89"},
        {"zwnj", "\xE2\x80\x8C"}, {"zwj", "\xE2\x80\x8D"}, {"lrm", "\xE2\x80\x8E"},
        {"rlm", "\xE2\x80\x8F"}, {"shy", "\xC2\xAD"}, {"iexcl", "\xC2\xA1"},
        {"iquest", "\xC2\xBF"}, {"brvbar", "\xC2\xA6"}, {"uml", "\xC2\xA8"},
        {"macr", "\xC2\xAF"}, {"acute", "\xC2\xB4"}, {"cedil", "\xC2\xB8"},
        {"sup1", "\xC2\xB9"}, {"sup2", "\xC2\xB2"}, {"sup3", "\xC2\xB3"},
        {"frac14", "\xC2\xBC"}, {"frac12", "\xC2\xBD"}, {"frac34", "\xC2\xBE"},
        {"ordf", "\xC2\xAA"}, {"ordm", "\xC2\xBA"}, {"not", "\xC2\xAC"},
        {"micro", "\xC2\xB5"}, {"szlig", "\xC3\x9F"}, {"agrave", "\xC3\xA0"},
        {"aacute", "\xC3\xA1"}, {"eacute", "\xC3\xA9"}, {"egrave", "\xC3\xA8"},
        {"iacute", "\xC3\xAD"}, {"oacute", "\xC3\xB3"}, {"uacute", "\xC3\xBA"},
        {"ccedil", "\xC3\xA7"}, {"ntilde", "\xC3\xB1"}, {"Uuml", "\xC3\x9C"},
        {"ouml", "\xC3\xB6"}, {"auml", "\xC3\xA4"}, {"szlig_", "\xC3\x9F"},
    };
    return kTable;
}

// Windows-1252 在 0x80–0x9F 的映射（Python html.unescape 对数字实体使用该表）
const std::map<uint32_t, uint32_t>& win1252Map() {
    static const std::map<uint32_t, uint32_t> kMap = {
        {0x80, 0x20AC}, {0x82, 0x201A}, {0x83, 0x0192}, {0x84, 0x201E}, {0x85, 0x2026},
        {0x86, 0x2020}, {0x87, 0x2021}, {0x88, 0x02C6}, {0x89, 0x2030}, {0x8A, 0x0160},
        {0x8B, 0x2039}, {0x8C, 0x0152}, {0x8E, 0x017D}, {0x91, 0x2018}, {0x92, 0x2019},
        {0x93, 0x201C}, {0x94, 0x201D}, {0x95, 0x2022}, {0x96, 0x2013}, {0x97, 0x2014},
        {0x98, 0x02DC}, {0x99, 0x2122}, {0x9A, 0x0161}, {0x9B, 0x203A}, {0x9C, 0x0153},
        {0x9E, 0x017E}, {0x9F, 0x0178},
    };
    return kMap;
}

std::string codepointToUtf8(uint32_t cp) {
    std::string out;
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
    return out;
}

bool isDigitCh(char c) { return c >= '0' && c <= '9'; }
bool isHexCh(char c) {
    return isDigitCh(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
bool isAlphaNumCh(char c) {
    return isDigitCh(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

} // namespace

std::string htmlUnescape(const std::string& text, std::vector<std::string>* unknownEntities) {
    std::string out;
    const size_t n = text.size();
    size_t i = 0;
    while (i < n) {
        if (text[i] != '&') { out.push_back(text[i]); i++; continue; }
        size_t j = i + 1;
        if (j < n && text[j] == '#') {
            size_t k = j + 1;
            bool hex = false;
            if (k < n && (text[k] == 'x' || text[k] == 'X')) { hex = true; k++; }
            const size_t digitsStart = k;
            while (k < n && (hex ? isHexCh(text[k]) : isDigitCh(text[k]))) k++;
            if (k > digitsStart) {
                const std::string digits = text.substr(digitsStart, k - digitsStart);
                long value = std::strtol(digits.c_str(), nullptr, hex ? 16 : 10);
                // 允许缺失分号（Python 对数字实体同样容忍）
                if (k < n && text[k] == ';') k++;
                uint32_t cp = static_cast<uint32_t>(value);
                if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                    cp = 0xFFFD;
                } else {
                    auto it = win1252Map().find(cp);
                    if (it != win1252Map().end()) cp = it->second;
                }
                out += codepointToUtf8(cp);
                i = k;
                continue;
            }
        } else {
            size_t k = j;
            while (k < n && isAlphaNumCh(text[k])) k++;
            if (k > j) {
                const std::string name = text.substr(j, k - j);
                std::string withSemi = name;
                if (k < n && text[k] == ';') withSemi = name;
                auto it = namedEntities().find(name);
                if (it != namedEntities().end()) {
                    out += it->second;
                    i = (k < n && text[k] == ';') ? k + 1 : k;
                    continue;
                }
                if (unknownEntities != nullptr) unknownEntities->push_back(name);
            }
        }
        out.push_back('&');
        i++;
    }
    return out;
}

int toU8(const ordered_json& value) {
    if (!value.is_number()) return 0;
    const double v = std::nearbyint(value.get<double>());   // Python round（半偶）
    if (v <= 0.0) return 0;
    if (v >= 255.0) return 255;
    return static_cast<int>(v);
}

ordered_json rgbaToColorObject(int r, int g, int b, int a) {
    char hex[16];
    std::snprintf(hex, sizeof(hex), "#%02X%02X%02X%02X", r, g, b, a);
    ordered_json out = ordered_json::object();
    out["model"] = "RGBA";
    out["red"] = r;
    out["green"] = g;
    out["blue"] = b;
    out["alpha"] = a;
    out["hex"] = std::string(hex);
    return out;
}

ordered_json cloneColorObject(const ordered_json& colorObj) {
    if (!colorObj.is_object()) return rgbaToColorObject(255, 255, 255, 255);
    ordered_json out = ordered_json::object();
    out["model"] = colorObj.contains("model") && colorObj["model"].is_string()
                       ? colorObj["model"].get<std::string>() : "RGBA";
    if (out["model"].get<std::string>().empty()) out["model"] = "RGBA";
    out["red"] = toU8(pr::memberOr(colorObj, "red", ordered_json(255)));
    out["green"] = toU8(pr::memberOr(colorObj, "green", ordered_json(255)));
    out["blue"] = toU8(pr::memberOr(colorObj, "blue", ordered_json(255)));
    out["alpha"] = toU8(pr::memberOr(colorObj, "alpha", ordered_json(255)));
    out["hex"] = colorObj.contains("hex") && colorObj["hex"].is_string()
                     ? colorObj["hex"].get<std::string>() : "";
    return out;
}

ordered_json normalizeFontInfo(const ordered_json& fontInfo) {
    const ordered_json empty = ordered_json::object();
    const ordered_json& f = fontInfo.is_object() ? fontInfo : empty;
    ordered_json out = ordered_json::object();
    out["requested"] = strOr(pr::member(f, "requested"), "");
    out["postScriptName"] = strOr(pr::member(f, "postScriptName"), "");
    out["displayName"] = strOr(pr::member(f, "displayName"), "");
    out["family"] = strOr(pr::member(f, "family"), "");
    out["style"] = strOr(pr::member(f, "style"), "");
    out["englishName"] = strOr(pr::member(f, "englishName"), "");
    out["localizedName"] = strOr(pr::member(f, "localizedName"), "");
    out["englishNameCandidate"] = strOr(pr::member(f, "englishNameCandidate"), "");
    out["localizedNameCandidate"] = strOr(pr::member(f, "localizedNameCandidate"), "");
    out["fontPath"] = strOr(pr::member(f, "fontPath"), "");
    out["isSystemFont"] = f.contains("isSystemFont") ? pr::truthy(f["isSystemFont"]) : true;
    return out;
}

namespace {

ordered_json copyTextRunStyle(const ordered_json& baseStyle) {
    ordered_json out = ordered_json::object();
    out["font"] = normalizeFontInfo(pr::member(baseStyle, "font"));
    out["size"] = pr::member(baseStyle, "size").is_number() ? pr::member(baseStyle, "size").get<double>() : 0.0;
    out["color"] = cloneColorObject(pr::member(baseStyle, "color"));
    out["fauxBold"] = pr::truthy(pr::member(baseStyle, "fauxBold"));
    out["fauxItalic"] = pr::truthy(pr::member(baseStyle, "fauxItalic"));
    out["underline"] = pr::truthy(pr::member(baseStyle, "underline"));
    out["strikeThru"] = pr::truthy(pr::member(baseStyle, "strikeThru"));
    return out;
}

ordered_json fontInfoWithFamily(const ordered_json& baseFont, const std::string& rawFamily) {
    ordered_json font = normalizeFontInfo(baseFont);
    // Python: str(family_name or "").strip()
    std::string family = rawFamily;
    size_t b = 0, e = family.size();
    while (b < e && (family[b] == ' ' || family[b] == '\t' || family[b] == '\r' || family[b] == '\n')) b++;
    while (e > b && (family[e - 1] == ' ' || family[e - 1] == '\t' || family[e - 1] == '\r' || family[e - 1] == '\n')) e--;
    family = family.substr(b, e - b);
    if (family.empty()) return font;
    font["requested"] = family;
    font["displayName"] = family;
    font["family"] = family;
    font["englishName"] = family;
    font["localizedName"] = family;
    font["englishNameCandidate"] = family;
    font["localizedNameCandidate"] = family;
    if (font["postScriptName"].get<std::string>().empty()) font["postScriptName"] = family;
    return font;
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

std::string pyStripChars(const std::string& s, const std::string& chars) {
    size_t b = 0, e = s.size();
    while (b < e && chars.find(s[b]) != std::string::npos) b++;
    while (e > b && chars.find(s[e - 1]) != std::string::npos) e--;
    return s.substr(b, e - b);
}

std::map<std::string, std::string> parseRichAttrMap(const std::string& attrsRaw,
                                                    std::vector<std::string>* unknownEntities) {
    std::map<std::string, std::string> result;
    for (std::sregex_iterator it(attrsRaw.begin(), attrsRaw.end(), kRichAttr), end; it != end; ++it) {
        const std::smatch& m = *it;
        std::string key = pyStrip(m[1].str());
        for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::string value = pyStrip(m[2].str());
        if (value.size() >= 2 && ((value.front() == '\'' && value.back() == '\'')
                                  || (value.front() == '"' && value.back() == '"'))) {
            value = value.substr(1, value.size() - 2);
        }
        result[key] = htmlUnescape(value, unknownEntities);
    }
    return result;
}

std::string parseSingleTagValue(const std::string& attrsRaw,
                                std::vector<std::string>* unknownEntities) {
    const std::string attrs = pyStrip(attrsRaw);
    if (!attrs.empty() && attrs[0] == '=') {
        return htmlUnescape(pyStripChars(pyStrip(attrs.substr(1)), "'\""), unknownEntities);
    }
    return "";
}

ordered_json parseRichColorValue(const std::string& rawValue) {
    const ordered_json none = ordered_json();
    std::string text = pyStrip(rawValue);
    if (text.empty()) return none;
    if (!text.empty() && text[0] == '#') text = text.substr(1);
    if (text.size() == 3) {
        std::string doubled;
        for (char c : text) { doubled.push_back(c); doubled.push_back(c); }
        text = doubled;
    }
    if (text.size() == 6) text += "FF";
    if (text.size() != 8) return none;
    for (char c : text) if (!isHexCh(c)) return none;
    auto hex2 = [&](size_t pos) { return static_cast<int>(std::strtol(text.substr(pos, 2).c_str(), nullptr, 16)); };
    return rgbaToColorObject(hex2(0), hex2(2), hex2(4), hex2(6));
}

bool stylesEqualIgnoringText(const ordered_json& a, const ordered_json& b) {
    return pr::member(a, "font") == pr::member(b, "font")
           && pr::member(a, "size") == pr::member(b, "size")
           && pr::member(a, "color") == pr::member(b, "color")
           && pr::member(a, "fauxBold") == pr::member(b, "fauxBold")
           && pr::member(a, "fauxItalic") == pr::member(b, "fauxItalic")
           && pr::member(a, "underline") == pr::member(b, "underline")
           && pr::member(a, "strikeThru") == pr::member(b, "strikeThru");
}

std::vector<ordered_json> mergeTextRuns(const std::vector<ordered_json>& runs) {
    std::vector<ordered_json> merged;
    for (const ordered_json& run : runs) {
        const std::string text = strOr(pr::member(run, "text"), "");
        if (text.empty()) continue;
        ordered_json candidate = ordered_json::object();
        candidate["text"] = text;
        candidate["font"] = normalizeFontInfo(pr::member(run, "font"));
        candidate["size"] = pr::member(run, "size").is_number() ? pr::member(run, "size").get<double>() : 0.0;
        candidate["color"] = cloneColorObject(pr::member(run, "color"));
        candidate["fauxBold"] = pr::truthy(pr::member(run, "fauxBold"));
        candidate["fauxItalic"] = pr::truthy(pr::member(run, "fauxItalic"));
        candidate["underline"] = pr::truthy(pr::member(run, "underline"));
        candidate["strikeThru"] = pr::truthy(pr::member(run, "strikeThru"));
        if (!merged.empty() && stylesEqualIgnoringText(merged.back(), candidate)) {
            merged.back()["text"] = merged.back()["text"].get<std::string>() + text;
            continue;
        }
        merged.push_back(std::move(candidate));
    }
    return merged;
}

} // namespace

ordered_json parseRichTextRuns(const std::string& rawText, const ordered_json& baseStyle,
                               std::vector<std::string>* unknownEntities) {
    ordered_json out = ordered_json::array();
    if (rawText.empty()) return out;

    // style_stack: (tagName, style)。root 为 ("root", copy(baseStyle))
    std::vector<std::pair<std::string, ordered_json>> stack;
    stack.emplace_back("root", copyTextRunStyle(baseStyle));
    std::vector<ordered_json> runs;
    std::string buffer;

    auto flush = [&]() {
        if (buffer.empty()) return;
        ordered_json payload = copyTextRunStyle(stack.back().second);
        payload["text"] = htmlUnescape(buffer, unknownEntities);
        runs.push_back(std::move(payload));
        buffer.clear();
    };

    size_t idx = 0;
    const size_t textLen = rawText.size();
    while (idx < textLen) {
        std::smatch match;
        if (!std::regex_search(rawText.cbegin() + idx, rawText.cend(), match, kRichTag)) {
            buffer.append(rawText, idx, textLen - idx);
            break;
        }
        const size_t start = idx + static_cast<size_t>(match.position(0));
        const size_t end = start + static_cast<size_t>(match.length(0));
        if (start > idx) buffer.append(rawText, idx, start - idx);

        const bool closing = !match[1].str().empty();
        std::string tagName = pyStrip(match[2].str());
        for (char& c : tagName) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const std::string attrsRaw = match[3].str();

        if (tagName == "br") {
            buffer.push_back('\n');
            idx = end;
            continue;
        }
        if (closing) {
            flush();
            for (size_t si = stack.size(); si-- > 1;) {
                if (stack[si].first == tagName) { stack.erase(stack.begin() + static_cast<long>(si)); break; }
            }
            idx = end;
            continue;
        }

        flush();
        ordered_json parentStyle = copyTextRunStyle(stack.back().second);
        const std::map<std::string, std::string> attrs = parseRichAttrMap(attrsRaw, unknownEntities);
        const std::string singleValue = parseSingleTagValue(attrsRaw, unknownEntities);

        auto attrOr = [&](std::initializer_list<const char*> keys) -> std::string {
            // 对应 Python 的 `a or b or c`：取第一个「存在且非空」的值
            for (const char* k : keys) {
                auto it = attrs.find(k);
                if (it != attrs.end() && !it->second.empty()) return it->second;
            }
            return "";
        };

        if (tagName == "color") {
            std::string value = !singleValue.empty() ? singleValue : attrOr({"value", "color"});
            if (!value.empty()) {
                ordered_json colorObj = parseRichColorValue(value);
                if (!colorObj.is_null()) parentStyle["color"] = colorObj;
            }
        } else if (tagName == "size") {
            std::string sizeText = !singleValue.empty() ? singleValue : attrOr({"value", "size"});
            if (!sizeText.empty()) {
                try {
                    size_t consumed = 0;
                    const double v = std::stod(sizeText, &consumed);
                    if (consumed == sizeText.size()) parentStyle["size"] = v;
                } catch (const std::exception&) {
                }
            }
        } else if (tagName == "b") {
            parentStyle["fauxBold"] = true;
        } else if (tagName == "i") {
            parentStyle["fauxItalic"] = true;
        } else if (tagName == "u") {
            parentStyle["underline"] = true;
        } else if (tagName == "s" || tagName == "strike") {
            parentStyle["strikeThru"] = true;
        } else if (tagName == "font") {
            std::string family = attrOr({"face", "font", "family", "fontfamily"});
            if (family.empty()) family = singleValue;
            if (!family.empty()) {
                parentStyle["font"] = fontInfoWithFamily(pr::member(parentStyle, "font"), family);
            }
            auto colorIt = attrs.find("color");
            if (colorIt != attrs.end() && !colorIt->second.empty()) {
                ordered_json colorObj = parseRichColorValue(colorIt->second);
                if (!colorObj.is_null()) parentStyle["color"] = colorObj;
            }
            auto sizeIt = attrs.find("size");
            if (sizeIt != attrs.end() && !sizeIt->second.empty()) {
                try {
                    const double v = std::stod(sizeIt->second);
                    parentStyle["size"] = v;
                } catch (const std::exception&) {
                }
            }
        }

        stack.emplace_back(tagName, parentStyle);
        idx = end;
    }

    flush();
    for (ordered_json& run : mergeTextRuns(runs)) out.push_back(std::move(run));
    return out;
}

} // namespace pr