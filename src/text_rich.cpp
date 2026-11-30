// text_rich.cpp — RichText 解析与引擎逐字断行（对应 rich_text.py 的 layout 子集）
//
// 断行是 CCRichText._updateRichTextWithMaxWidth（填充阶段，逐词）与
// textUtils.fragmentText（分片阶段）的逐字移植。正则语义按"Python 参考实现"的
// 码点索引口径实现（参考实现本身用码点索引，不是 UTF-16）。
#include "text_rich.h"
#include "color_tables.h"
#include "html_parser.h"
#include "json_util.h"
#include "math_match.h"
#include "richtext_tables.h"
#include "text_common.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <regex>

namespace pr {

namespace {

std::string trimAscii(const std::string& s) {
    size_t first = 0;
    while (first < s.size() && std::isspace(static_cast<unsigned char>(s[first]))) first++;
    size_t last = s.size();
    while (last > first && std::isspace(static_cast<unsigned char>(s[last - 1]))) last--;
    return s.substr(first, last - first);
}

// Python html.escape(value, quote=True)
std::string escapeHtmlAttribute(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (char c : value) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#x27;"; break;
            default: out += c;
        }
    }
    return out;
}

// ---------------- 颜色解析（对应 PIL.ImageColor.getcolor(value, "RGBA")）----------------

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool allHex(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) if (hexDigit(c) < 0) return false;
    return true;
}

bool allDigits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    return true;
}

std::vector<std::string> splitCommas(const std::string& body) {
    std::vector<std::string> parts;
    std::string current;
    for (char c : body) {
        if (c == ',') { parts.push_back(current); current.clear(); }
        else current += c;
    }
    parts.push_back(current);
    return parts;
}

// colorsys.hls_to_rgb（Python 标准库）的移植
void hlsToRgb(double h, double l, double s, double& r, double& g, double& b) {
    if (s == 0.0) {
        r = g = b = l;
        return;
    }
    const double m2 = l <= 0.5 ? l * (1.0 + s) : l + s - l * s;
    const double m1 = 2.0 * l - m2;
    auto hueToRgb = [&](double hue) {
        if (hue < 0.0) hue += 1.0;
        if (hue > 1.0) hue -= 1.0;
        if (hue < 1.0 / 6.0) return m1 + (m2 - m1) * hue * 6.0;
        if (hue < 1.0 / 2.0) return m2;
        if (hue < 2.0 / 3.0) return m1 + (m2 - m1) * (2.0 / 3.0 - hue) * 6.0;
        return m1;
    };
    r = hueToRgb(h + 1.0 / 3.0);
    g = hueToRgb(h);
    b = hueToRgb(h - 1.0 / 3.0);
}

// colorsys.hsv_to_rgb 的移植
void hsvToRgb(double h, double s, double v, double& r, double& g, double& b) {
    if (s == 0.0) {
        r = g = b = v;
        return;
    }
    if (h == 1.0) h = 0.0;
    const double i = std::floor(h * 6.0);
    const double f = h * 6.0 - i;
    const double p = v * (1.0 - s);
    const double q = v * (1.0 - s * f);
    const double t = v * (1.0 - s * (1.0 - f));
    switch (static_cast<int>(i)) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
}

bool parseRgbFunction(const std::string& color, int rgb[3]) {
    if (color.rfind("rgb(", 0) != 0 || color.empty() || color.back() != ')') return false;
    const std::vector<std::string> parts = splitCommas(color.substr(4, color.size() - 5));
    if (parts.size() != 3) return false;
    std::string trimmed[3];
    bool percent = false;
    for (int i = 0; i < 3; i++) {
        trimmed[i] = trimAscii(parts[i]);
        if (!trimmed[i].empty() && trimmed[i].back() == '%') {
            percent = true;
            trimmed[i].pop_back();
            trimmed[i] = trimAscii(trimmed[i]);
        }
    }
    if (!allDigits(trimmed[0]) || !allDigits(trimmed[1]) || !allDigits(trimmed[2])) return false;
    for (int i = 0; i < 3; i++) {
        const int value = std::atoi(trimmed[i].c_str());
        rgb[i] = percent ? static_cast<int>(value * 255.0 / 100.0 + 0.5) : value;
    }
    return true;
}

bool parseHueFunction(const std::string& color, int rgb[3]) {
    const char* prefixes[3] = {"hsl(", "hsb(", "hsv("};
    int mode = -1;
    for (int i = 0; i < 3; i++) {
        if (color.rfind(prefixes[i], 0) == 0) { mode = i; break; }
    }
    if (mode < 0 || color.empty() || color.back() != ')') return false;
    const std::vector<std::string> parts = splitCommas(color.substr(4, color.size() - 5));
    if (parts.size() != 3) return false;
    double values[3] = {0.0, 0.0, 0.0};
    for (int i = 0; i < 3; i++) {
        std::string part = trimAscii(parts[i]);
        if (i > 0) {
            if (part.empty() || part.back() != '%') return false;
            part.pop_back();
            part = trimAscii(part);
        }
        char* end = nullptr;
        values[i] = std::strtod(part.c_str(), &end);
        if (end == part.c_str() || *end != '\0') return false;
    }
    double r = 0.0, g = 0.0, b = 0.0;
    if (mode == 0) hlsToRgb(values[0] / 360.0, values[2] / 100.0, values[1] / 100.0, r, g, b);
    else hsvToRgb(values[0] / 360.0, values[1] / 100.0, values[2] / 100.0, r, g, b);
    rgb[0] = static_cast<int>(r * 255.0 + 0.5);
    rgb[1] = static_cast<int>(g * 255.0 + 0.5);
    rgb[2] = static_cast<int>(b * 255.0 + 0.5);
    return true;
}

// 对应 rich_text.color_value：解析失败时返回 fallback
int colorValue(const ordered_json& raw, const int fallback[4], int out[4]) {
    std::string text;
    if (raw.is_string()) text = raw.get<std::string>();
    else if (raw.is_number_integer()) text = std::to_string(raw.get<int64_t>());
    else if (raw.is_number_float()) text = std::to_string(raw.get<double>());
    else text = "None";                     // str(None)
    text = trimAscii(text);
    while (!text.empty() && (text.front() == '"' || text.front() == '\'')) text.erase(text.begin());
    while (!text.empty() && (text.back() == '"' || text.back() == '\'')) text.pop_back();

    std::string lower;
    lower.reserve(text.size());
    for (char c : text) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (lower.size() > 100) { std::copy(fallback, fallback + 4, out); return 0; }
    int rgb[3] = {0, 0, 0};
    int alpha = 255;
    bool ok = false;
    if (!lower.empty() && lower[0] == '#') {
        const std::string digits = lower.substr(1);
        if (digits.size() == 3 && allHex(digits)) {
            rgb[0] = hexDigit(digits[0]) * 17;
            rgb[1] = hexDigit(digits[1]) * 17;
            rgb[2] = hexDigit(digits[2]) * 17;
            ok = true;
        } else if (digits.size() == 4 && allHex(digits)) {
            rgb[0] = hexDigit(digits[0]) * 17;
            rgb[1] = hexDigit(digits[1]) * 17;
            rgb[2] = hexDigit(digits[2]) * 17;
            alpha = hexDigit(digits[3]) * 17;
            ok = true;
        } else if (digits.size() == 6 && allHex(digits)) {
            rgb[0] = (hexDigit(digits[0]) << 4) | hexDigit(digits[1]);
            rgb[1] = (hexDigit(digits[2]) << 4) | hexDigit(digits[3]);
            rgb[2] = (hexDigit(digits[4]) << 4) | hexDigit(digits[5]);
            ok = true;
        } else if (digits.size() == 8 && allHex(digits)) {
            rgb[0] = (hexDigit(digits[0]) << 4) | hexDigit(digits[1]);
            rgb[1] = (hexDigit(digits[2]) << 4) | hexDigit(digits[3]);
            rgb[2] = (hexDigit(digits[4]) << 4) | hexDigit(digits[5]);
            alpha = (hexDigit(digits[6]) << 4) | hexDigit(digits[7]);
            ok = true;
        }
    }
    if (!ok) {
        for (const NamedColor& entry : kNamedColors) {
            if (lower == entry.name) {
                rgb[0] = (entry.rgb >> 16) & 0xFF;
                rgb[1] = (entry.rgb >> 8) & 0xFF;
                rgb[2] = entry.rgb & 0xFF;
                ok = true;
                break;
            }
        }
    }
    if (!ok) ok = parseRgbFunction(lower, rgb);
    if (!ok) ok = parseHueFunction(lower, rgb);
    if (!ok) { std::copy(fallback, fallback + 4, out); return 0; }
    out[0] = rgb[0]; out[1] = rgb[1]; out[2] = rgb[2]; out[3] = alpha;
    return 1;
}

// 对应 rich_text._number(value, default)
double richNumber(const ordered_json& value, double fallback) {
    if (value.is_number()) {
        const double result = value.get<double>();
        return std::isfinite(result) ? result : fallback;
    }
    if (value.is_string()) {
        const std::string text = trimAscii(value.get<std::string>());
        if (text.empty()) return fallback;
        char* end = nullptr;
        const double result = std::strtod(text.c_str(), &end);
        if (end == text.c_str()) return fallback;
        while (end != nullptr && *end != '\0'
               && std::isspace(static_cast<unsigned char>(*end))) {
            end++;
        }
        if (end == nullptr || *end != '\0' || !std::isfinite(result)) return fallback;
        return result;
    }
    return fallback;
}

// ---------------- 标签解析器（对应 rich_text._RichParser）----------------

class RichParser : public HtmlHandler {
public:
    explicit RichParser(const RichStyle& base) { stack_.emplace_back("", base); }

    void handleData(const std::string& text) override {
        if (text.empty()) return;
        RichSpan span;
        span.text = normalizeNewlines(text);
        span.style = stack_.back().second;
        spans_.push_back(span);
    }

    void handleStartTag(const std::string& rawTag, const HtmlAttrs& attrs) override {
        std::string tag = rawTag;
        for (auto& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const RichStyle style = stack_.back().second;
        if (tag == "br") {
            RichSpan span;
            span.style = style;
            span.newline = true;
            spans_.push_back(span);
            return;
        }
        if (tag == "img") {
            RichSpan span;
            span.style = style;
            span.image = attrValue(attrs, "src");
            span.imageWidth = std::max(0.0, richNumber(attrJson(attrs, "width"), 0.0));
            span.imageHeight = std::max(0.0, richNumber(attrJson(attrs, "height"), 0.0));
            std::string align = attrValue(attrs, "align");
            if (align.empty()) align = "bottom";
            for (auto& c : align) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            span.align = align;
            // offset：单值时作为 y 偏移（对应 Span 的 offset 构造）
            const std::vector<std::string> parts = splitCommas(attrValue(attrs, "offset"));
            std::vector<double> offsets;
            offsets.reserve(parts.size());
            for (const std::string& part : parts) offsets.push_back(richNumber(ordered_json(part), 0.0));
            if (offsets.size() == 1) {
                span.offsetX = 0.0;
                span.offsetY = offsets[0];
            } else {
                span.offsetX = offsets[0];
                span.offsetY = offsets[1];
            }
            spans_.push_back(span);
            return;
        }
        RichStyle updated = style;
        std::string stackTag = tag;
        if (tag == "color" || tag == "c") {
            const int fallback[4] = {style.colorR, style.colorG, style.colorB, style.colorA};
            int rgba[4];
            colorValue(attrJson(attrs, "value"), fallback, rgba);
            updated.colorR = rgba[0]; updated.colorG = rgba[1];
            updated.colorB = rgba[2]; updated.colorA = rgba[3];
            stackTag = "color";
        } else if (tag == "size") {
            const double value = richNumber(attrJson(attrs, "value"), style.size);
            updated.size = static_cast<double>(
                std::max(1, std::min(4096, static_cast<int>(value))));
        } else if (tag == "b") {
            updated.bold = true;
        } else if (tag == "i") {
            updated.italic = true;
        } else if (tag == "u") {
            updated.underline = true;
        } else if (tag == "outline") {
            updated.outlineWidth = std::max(0, std::min(
                256, static_cast<int>(richNumber(attrJson(attrs, "width"), 1.0))));
            const int white[4] = {255, 255, 255, 255};
            int rgba[4];
            colorValue(attrJson(attrs, "color"), white, rgba);
            updated.outlineColorR = rgba[0]; updated.outlineColorG = rgba[1];
            updated.outlineColorB = rgba[2]; updated.outlineColorA = rgba[3];
        }
        stack_.emplace_back(stackTag, updated);
    }

    void handleEndTag(const std::string& rawTag) override {
        std::string tag = rawTag;
        for (auto& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (tag == "c") tag = "color";
        for (size_t index = stack_.size(); index-- > 1;) {
            if (stack_[index].first == tag) {
                stack_.resize(index);
                return;
            }
        }
    }

    const std::vector<RichSpan>& spans() const { return spans_; }

private:
    static std::string attrValue(const HtmlAttrs& attrs, const char* name) {
        for (const auto& attr : attrs) if (attr.first == name) return attr.second;
        return "";
    }
    static ordered_json attrJson(const HtmlAttrs& attrs, const char* name) {
        for (const auto& attr : attrs) {
            if (attr.first == name) return ordered_json(attr.second);
        }
        return ordered_json();   // null → _number 走默认值、color_value 走 fallback
    }

    std::vector<std::pair<std::string, RichStyle>> stack_;
    std::vector<RichSpan> spans_;
};

// 对应 parse_rich_text 的预处理：<color=...> / <size=...> → <color value="...">
std::string normalizeRichTags(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] != '<') { out += text[i++]; continue; }
        size_t pos = i + 1;
        while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) pos++;
        const size_t nameStart = pos;
        while (pos < text.size() && std::isalpha(static_cast<unsigned char>(text[pos]))) pos++;
        const std::string name = text.substr(nameStart, pos - nameStart);
        std::string lower = name;
        for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower != "color" && lower != "size") { out += text[i++]; continue; }
        size_t eq = pos;
        while (eq < text.size() && std::isspace(static_cast<unsigned char>(text[eq]))) eq++;
        if (eq >= text.size() || text[eq] != '=') { out += text[i++]; continue; }
        eq++;
        size_t valueStart = eq;
        while (valueStart < text.size()
               && std::isspace(static_cast<unsigned char>(text[valueStart]))) {
            valueStart++;
        }
        const size_t close = text.find('>', valueStart);
        if (close == std::string::npos) { out += text[i++]; continue; }
        std::string value = trimAscii(text.substr(valueStart, close - valueStart));
        while (!value.empty() && (value.front() == '"' || value.front() == '\'')) value.erase(value.begin());
        while (!value.empty() && (value.back() == '"' || value.back() == '\'')) value.pop_back();
        out += '<';
        out += name;
        out += " value=\"";
        out += escapeHtmlAttribute(value);
        out += "\">";
        i = close + 1;
    }
    return out;
}

// ---------------- 引擎断行的匹配原语 ----------------

std::string sliceCps(const std::vector<uint32_t>& cps, size_t from, size_t to) {
    if (from > cps.size()) from = cps.size();
    if (to > cps.size()) to = cps.size();
    if (to < from) to = from;
    return codepointsToUtf8(std::vector<uint32_t>(cps.begin() + from, cps.begin() + to));
}

// _WORD_RE.match 的匹配长度（无匹配为 0）
size_t wordMatchLen(const std::vector<uint32_t>& cps) {
    if (cps.empty() || !isWordClassCp(cps[0])) return 0;
    size_t length = 1;
    while (length < cps.size() && isWordClassCp(cps[length])) length++;
    return length;
}

// _LAST_WORD_RE.search 的匹配长度
size_t lastWordMatchLen(const std::vector<uint32_t>& cps) {
    if (cps.empty()) return 0;
    size_t run = 0;
    while (run < cps.size() && isWordClassCp(cps[cps.size() - 1 - run])) run++;
    if (run > 0) return run;
    return isJsWhitespace(cps.back()) ? 0 : 1;
}

// _LAST_ENGLISH_RE.search 的匹配长度
size_t lastEnglishLen(const std::vector<uint32_t>& cps) {
    size_t run = 0;
    while (run < cps.size() && isEnglishClassCp(cps[cps.size() - 1 - run])) run++;
    return run;
}

bool firstEnglish(const std::vector<uint32_t>& cps) {
    return !cps.empty() && isEnglishClassCp(cps[0]);
}

bool firstSymbol(const std::vector<uint32_t>& cps) {
    return !cps.empty() && isSymbolClassCp(cps[0]);
}

bool isHighSurrogateCp(uint32_t cp) { return cp >= 0xD800 && cp <= 0xDBFF; }

// CCRichText._getFirstWordLen
size_t firstWordLen(const std::vector<uint32_t>& cps, size_t startIndex) {
    if (startIndex >= cps.size()) return 1;
    const uint32_t ch = cps[startIndex];
    if (isCjk(ch) || isUnicodeSpace(ch)) return 1;
    size_t length = 1;
    for (size_t index = startIndex + 1; index < cps.size(); index++) {
        const uint32_t c = cps[index];
        if (isUnicodeSpace(c) || isCjk(c)) break;
        length++;
    }
    return length;
}

// textUtils.fragmentText，逐字移植
std::vector<std::string> engineFragmentText(const std::string& stringToken, double allWidth,
                                           double maxWidth,
                                           const std::function<double(const std::string&)>& measure) {
    std::vector<std::string> wrappedWords;
    if (stringToken.empty() || maxWidth < 0.0) {
        wrappedWords.push_back("");
        return wrappedWords;
    }
    std::vector<uint32_t> text = utf8ToCodepoints(stringToken);
    while (allWidth > maxWidth && text.size() > 1) {
        long fuzzyLen = static_cast<long>(text.size() * (maxWidth / allWidth));
        std::string tmpText = sliceCps(text, static_cast<size_t>(std::max<long>(0, fuzzyLen)), text.size());
        double width = allWidth - measure(tmpText);
        std::string sLine = tmpText;
        long pushNum = 0;

        int checkWhile = 0;
        while (width > maxWidth && checkWhile < 10) {
            checkWhile++;
            fuzzyLen = static_cast<long>(fuzzyLen * (maxWidth / width));
            tmpText = sliceCps(text, static_cast<size_t>(std::max<long>(0, fuzzyLen)), text.size());
            width = allWidth - measure(tmpText);
        }
        checkWhile = 0;
        while (width <= maxWidth && checkWhile < 10) {
            checkWhile++;
            if (!tmpText.empty()) {
                const size_t matchLen = wordMatchLen(utf8ToCodepoints(tmpText));
                pushNum = matchLen != 0 ? static_cast<long>(matchLen) : 1;
                sLine = tmpText;
            }
            fuzzyLen += pushNum;
            tmpText = sliceCps(text, static_cast<size_t>(std::max<long>(0, fuzzyLen)), text.size());
            width = allWidth - measure(tmpText);
        }
        fuzzyLen -= pushNum;
        if (fuzzyLen == 0) {
            fuzzyLen = 1;
            sLine = sliceCps(text, 1, text.size());
        } else if (fuzzyLen == 1 && isHighSurrogateCp(text[0])) {
            fuzzyLen = 2;
            sLine = sliceCps(text, 2, text.size());
        }
        std::string sText = sliceCps(text, 0, static_cast<size_t>(std::max<long>(0, fuzzyLen)));

        // kinsoku：行首不能是收尾标点
        if (firstSymbol(utf8ToCodepoints(sLine.empty() ? tmpText : sLine))) {
            const size_t matchLen = lastWordMatchLen(utf8ToCodepoints(sText));
            fuzzyLen -= static_cast<long>(matchLen);
            if (fuzzyLen == 0) fuzzyLen = 1;
            sLine = sliceCps(text, static_cast<size_t>(std::max<long>(0, fuzzyLen)), text.size());
            sText = sliceCps(text, 0, static_cast<size_t>(std::max<long>(0, fuzzyLen)));
        }
        // 避免截断英文单词
        if (firstEnglish(utf8ToCodepoints(sLine))) {
            const std::vector<uint32_t> sTextCps = utf8ToCodepoints(sText);
            const size_t matchLen = lastEnglishLen(sTextCps);
            const std::string matched = matchLen != 0
                ? sliceCps(sTextCps, sTextCps.size() - matchLen, sTextCps.size()) : std::string();
            if (matchLen != 0 && sText != matched) {
                fuzzyLen -= static_cast<long>(matchLen);
                sLine = sliceCps(text, static_cast<size_t>(std::max<long>(0, fuzzyLen)), text.size());
                sText = sliceCps(text, 0, static_cast<size_t>(std::max<long>(0, fuzzyLen)));
            }
        }
        // 首行保留前导空格，后续行去掉
        if (wrappedWords.empty()) {
            wrappedWords.push_back(sText);
        } else {
            const std::string trimmed = lstrip(sText);
            if (!trimmed.empty()) wrappedWords.push_back(trimmed);
        }
        text = utf8ToCodepoints(sLine.empty() ? tmpText : sLine);
        allWidth = measure(codepointsToUtf8(text));
    }
    if (wrappedWords.empty()) {
        wrappedWords.push_back(codepointsToUtf8(text));
    } else {
        const std::string trimmed = lstrip(codepointsToUtf8(text));
        if (!trimmed.empty()) wrappedWords.push_back(trimmed);
    }
    return wrappedWords;
}

// 填充阶段的返回值
struct FillResult {
    bool consumed = false;      // consumed 有值（前缀作为独立 segment）
    std::string prefix;
    std::string rest;           // 余下文本；`hasRest` 为 false 表示整段仍在本行
    bool hasRest = false;
};

// CCRichText._updateRichTextWithMaxWidth 的填充阶段
FillResult engineFillLine(const std::string& part,
                          const std::function<double(const std::string&)>& measure,
                          double currentWidth, double maxWidth) {
    FillResult result;
    const double fragmentWidth = measure(part);
    if (!(currentWidth > 0.0 && fragmentWidth + currentWidth > maxWidth)) return result;
    const std::vector<uint32_t> cps = utf8ToCodepoints(part);
    size_t checkStart = 0;
    while (true) {
        const size_t wordLen = firstWordLen(cps, checkStart);
        const std::string checkString = sliceCps(cps, checkStart, checkStart + wordLen);
        const double checkWidth = measure(checkString);
        if (currentWidth + checkWidth <= maxWidth) {
            currentWidth += checkWidth;
            checkStart += wordLen;
            if (checkStart >= cps.size()) return result;   // 整段恰好装下：不断行
            continue;
        }
        if (checkStart > 0) {
            result.consumed = true;
            result.prefix = sliceCps(cps, 0, checkStart);
            result.rest = sliceCps(cps, checkStart, cps.size());
            result.hasRest = true;
            return result;
        }
        result.hasRest = true;
        result.rest = part;
        return result;
    }
}

} // namespace

std::string localizedRichText(const std::string& text, const LocalizedRichTextStyleResolver& resolveStyle) {
    static const std::regex markup(R"(<(?:color|size|font|outline|shadow|b|i|u|img|br|a)[ =>/])",
                                   std::regex::icase);
    static const std::regex contentAttribute(R"DX((?:^|\s)text\s*=\s*"((?:\\[\s\S]|[^"\\])*)")DX");
    static const std::regex fontAttribute(R"((?:^|[\s"])font\s*=\s*([0-9]+))");
    static const std::regex actionPattern(R"(<KEY\s+([^>]+)>)");

    std::string output;
    output.reserve(text.size());
    const auto append = [&](std::string_view value, bool escape) {
        for (const char c : value) {
            if (c == '\n') output += "<br/>";
            else if (escape && c == '&') output += "&amp;";
            else if (escape && c == '<') output += "&lt;";
            else if (escape && c == '>') output += "&gt;";
            else output += c;
        }
    };
    constexpr std::string_view opening = "<text>", closing = "</text>";
    auto start = text.find(opening);
    if (start == std::string::npos) {
        append(text, !std::regex_search(text, markup));
        return output;
    }

    constexpr char hex[] = "0123456789abcdef";
    const std::string_view source(text);
    size_t offset = 0;
    while (start != std::string::npos) {
        const auto end = text.find(closing, start + opening.size());
        if (end == std::string::npos) break;
        append(source.substr(offset, start - offset), true);
        const auto body = text.substr(start + opening.size(), end - start - opening.size());
        offset = end + closing.size();

        std::smatch content;
        if (!std::regex_search(body, content, contentAttribute)) {
            append(source.substr(start, offset - start), true);
        } else {
            std::string value;
            for (auto it = content[1].first; it != content[1].second; ++it) {
                if (*it == '\\' && std::next(it) != content[1].second) {
                    const char next = *std::next(it);
                    if (next == '"' || next == 'n' || next == '\n') {
                        value += next == '"' ? '"' : '\n';
                        ++it;
                        continue;
                    }
                    if (next == '\r' && std::distance(it, content[1].second) >= 3 && *std::next(it, 2) == '\n') {
                        value += '\n';
                        std::advance(it, 2);
                        continue;
                    }
                }
                value += *it;
            }
            value = std::regex_replace(value, actionPattern, "[$1]");
            const auto style = [&]() -> std::optional<LocalizedRichTextStyle> {
                std::smatch font;
                if (!resolveStyle || !std::regex_search(body, font, fontAttribute)) return std::nullopt;
                const auto idText = font[1].str();
                int id = 0;
                const auto parsed = std::from_chars(idText.data(), idText.data() + idText.size(), id);
                return parsed.ec == std::errc{} ? resolveStyle(id) : std::nullopt;
            }();
            if (style) {
                output += "<color=#";
                for (const int component : style->color) {
                    const auto channel = std::clamp(component, 0, 255);
                    output += hex[channel >> 4];
                    output += hex[channel & 15];
                }
                output += "><size=" + std::to_string(style->size) + ">";
            }
            append(value, true);
            if (style) output += "</size></color>";
        }
        start = text.find(opening, offset);
    }
    append(source.substr(offset), true);
    return output;
}

std::vector<RichSpan> parseRichText(const std::string& text, const RichStyle& baseStyle) {
    RichParser parser(baseStyle);
    parseHtml(normalizeRichTags(text), parser);
    return parser.spans();
}

RichLayout layoutRichText(const std::string& text, const RichStyle& baseStyle,
                         const FontTables* tables, double maxWidth, double lineHeight,
                         int horizontalAlign, const AtlasResolver& imageResolver) {
    const double limit = std::max(0.0, maxWidth);
    const double step = std::max(1.0, lineHeight != 0.0 ? lineHeight : baseStyle.size);

    auto measureSpan = [&](const std::string& value, const RichStyle& style) -> double {
        if (tables == nullptr) return 0.0;
        // 引擎在片段尺寸处走 toFixed(2)（半上舍入）
        return roundHalfUp2(textAdvance(*tables, style.size, value) + style.outlineWidth * 2.0);
    };

    RichLayout layout;
    layout.lineHeight = step;
    layout.horizontalAlign = horizontalAlign;

    std::vector<RichFragment> current;
    double currentWidth = 0.0;

    auto finish = [&]() {
        layout.lines.push_back(current);
        current.clear();
        currentWidth = 0.0;
    };

    auto appendText = [&](const RichSpan& span, const std::string& value, bool merge) {
        if (value.empty()) return;
        // 参考实现要求 current[-1].span == span：整个 Span 相等（含样式）才合并
        const bool canMerge = merge && !current.empty() && !current.back().isImage
            && current.back().span == span;
        if (canMerge) {
            RichFragment& fragment = current.back();
            currentWidth -= fragment.width;
            fragment.text += value;
            fragment.width = measureSpan(fragment.text, span.style);
            currentWidth += fragment.width;
        } else {
            RichFragment fragment;
            fragment.isImage = false;
            fragment.text = value;
            fragment.span = span;
            fragment.width = measureSpan(value, span.style);
            current.push_back(fragment);
            currentWidth += fragment.width;
        }
    };

    for (const RichSpan& span : parseRichText(text, baseStyle)) {
        if (span.newline) {
            finish();
            continue;
        }
        if (!span.image.empty()) {
            const AtlasFrame frame = imageResolver ? imageResolver(span.image) : AtlasFrame{};
            if (!frame.found) continue;
            const double height = span.imageHeight != 0.0 ? span.imageHeight : step;
            const double width = span.imageWidth != 0.0 ? span.imageWidth
                : frame.width * height / std::max(1.0, frame.height);
            if (limit != 0.0 && !current.empty() && currentWidth + width > limit) finish();
            RichFragment fragment;
            fragment.isImage = true;
            fragment.width = width;
            // 绘制阶段要按 span.image 重新取像素、按 span.align/offset 落位
            fragment.span = span;
            current.push_back(fragment);
            currentWidth += width;
            continue;
        }
        const std::vector<std::string> parts = splitLines(span.text);
        for (size_t index = 0; index < parts.size(); index++) {
            if (index > 0) finish();
            const std::string& part = parts[index];
            if (part.empty()) continue;
            if (limit == 0.0) {
                appendText(span, part, true);
                continue;
            }
            auto measure = [&](const std::string& value) { return measureSpan(value, span.style); };

            const FillResult fill = engineFillLine(part, measure, currentWidth, limit);
            if (fill.hasRest) {
                if (fill.consumed) appendText(span, fill.prefix, false);
                finish();
            }
            const std::string& rest = fill.hasRest ? fill.rest : part;
            const double restWidth = measure(rest);
            if (restWidth > limit) {
                const std::vector<std::string> fragments =
                    engineFragmentText(rest, restWidth, limit, measure);
                for (size_t fi = 0; fi < fragments.size(); fi++) {
                    if (fi > 0) finish();
                    appendText(span, fragments[fi], true);
                }
            } else {
                appendText(span, rest, true);
            }
        }
    }
    finish();

    layout.lineWidths.reserve(layout.lines.size());
    for (const auto& line : layout.lines) {
        std::vector<double> fragmentWidths;
        fragmentWidths.reserve(line.size());
        for (const RichFragment& fragment : line) fragmentWidths.push_back(fragment.width);
        layout.lineWidths.push_back(pySum(fragmentWidths));
    }
    double maxLineWidth = 0.0;
    for (double width : layout.lineWidths) maxLineWidth = std::max(maxLineWidth, width);
    layout.width = limit != 0.0 ? limit : maxLineWidth;
    layout.height = static_cast<double>(layout.lines.size()) * step;
    return layout;
}

} // namespace pr