// html_parser.cpp — 极简 HTML 解析（对应 html.parser.HTMLParser，convert_charrefs=True）
#include "html_parser.h"
#include "font_tables.h"

#include <cctype>

namespace pr {

namespace {

// HTML5 常用具名实体（足够覆盖文本实体；HTMLParser 的 full 表更大，但语料未用到）
const std::pair<const char*, const char*> kNamedEntities[] = {
    {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"},
    {"nbsp", "\xC2\xA0"}, {"copy", "\xC2\xA9"}, {"reg", "\xC2\xAE"},
    {"times", "\xC3\x97"}, {"divide", "\xC3\xB7"}, {"deg", "\xC2\xB0"},
    {"middot", "\xC2\xB7"}, {"hellip", "\xE2\x80\xA6"}, {"mdash", "\xE2\x80\x94"},
    {"ndash", "\xE2\x80\x93"}, {"lsquo", "\xE2\x80\x98"}, {"rsquo", "\xE2\x80\x99"},
    {"ldquo", "\xE2\x80\x9C"}, {"rdquo", "\xE2\x80\x9D"}, {"bull", "\xE2\x80\xA2"},
};

std::string utf8Of(uint32_t cp) {
    return codepointsToUtf8({cp});
}

bool isAsciiAlpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isAsciiDigit(char c) {
    return c >= '0' && c <= '9';
}

bool isHtmlSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

// 标签名：字母开头，后续字母/数字/`-`/`.`/`:`/`_`
std::string readTagName(const std::string& text, size_t& pos) {
    const size_t start = pos;
    while (pos < text.size()) {
        const char c = text[pos];
        if (isAsciiAlpha(c) || isAsciiDigit(c) || c == '-' || c == '.' || c == ':'
            || c == '_') {
            pos++;
        } else {
            break;
        }
    }
    return text.substr(start, pos - start);
}

// 读取 `name=value`；返回到 `>` 或结束
HtmlAttrs readAttributes(const std::string& text, size_t& pos, bool& selfClosing) {
    HtmlAttrs attrs;
    selfClosing = false;
    while (pos < text.size()) {
        while (pos < text.size() && (isHtmlSpace(text[pos]) || text[pos] == '/')) {
            if (text[pos] == '/' && pos + 1 < text.size() && text[pos + 1] == '>') {
                selfClosing = true;
                pos++;
                return attrs;
            }
            pos++;
        }
        if (pos >= text.size() || text[pos] == '>') return attrs;

        // 属性名
        const size_t nameStart = pos;
        while (pos < text.size() && !isHtmlSpace(text[pos]) && text[pos] != '='
               && text[pos] != '>' && text[pos] != '/') {
            pos++;
        }
        std::string name = text.substr(nameStart, pos - nameStart);
        for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        size_t probe = pos;
        while (probe < text.size() && isHtmlSpace(text[probe])) probe++;
        std::string value;
        if (probe < text.size() && text[probe] == '=') {
            probe++;
            while (probe < text.size() && isHtmlSpace(text[probe])) probe++;
            if (probe < text.size() && (text[probe] == '"' || text[probe] == '\'')) {
                const char quote = text[probe++];
                const size_t valueStart = probe;
                while (probe < text.size() && text[probe] != quote) probe++;
                value = text.substr(valueStart, probe - valueStart);
                if (probe < text.size()) probe++;   // 跳过收尾引号
            } else {
                const size_t valueStart = probe;
                while (probe < text.size() && !isHtmlSpace(text[probe]) && text[probe] != '>') {
                    probe++;
                }
                value = text.substr(valueStart, probe - valueStart);
            }
            value = unescapeHtml(value);
            pos = probe;
        }
        if (!name.empty()) attrs.emplace_back(name, value);
    }
    return attrs;
}

} // namespace

std::string unescapeHtml(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] != '&') {
            out += text[i++];
            continue;
        }
        const size_t semi = text.find(';', i + 1);
        if (semi == std::string::npos || semi - i > 32) {
            out += text[i++];
            continue;
        }
        const std::string body = text.substr(i + 1, semi - i - 1);
        bool decoded = false;
        if (!body.empty() && body[0] == '#') {
            const bool hex = body.size() > 1 && (body[1] == 'x' || body[1] == 'X');
            const size_t digitStart = hex ? 2 : 1;
            if (body.size() > digitStart) {
                uint32_t value = 0;
                bool allDigits = true;
                for (size_t k = digitStart; k < body.size(); k++) {
                    const char c = body[k];
                    uint32_t digit;
                    if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
                    else if (hex && c >= 'a' && c <= 'f') digit = static_cast<uint32_t>(c - 'a' + 10);
                    else if (hex && c >= 'A' && c <= 'F') digit = static_cast<uint32_t>(c - 'A' + 10);
                    else { allDigits = false; break; }
                    value = value * (hex ? 16u : 10u) + digit;
                    if (value > 0x10FFFF) { allDigits = false; break; }
                }
                if (allDigits) {
                    out += utf8Of(value);
                    decoded = true;
                }
            }
        } else {
            for (const auto& entity : kNamedEntities) {
                if (body == entity.first) {
                    out += entity.second;
                    decoded = true;
                    break;
                }
            }
        }
        if (decoded) {
            i = semi + 1;
        } else {
            out += text[i++];
        }
    }
    return out;
}

void parseHtml(const std::string& text, HtmlHandler& handler) {
    std::string pending;
    size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c == '&') {
            const size_t semi = text.find(';', i + 1);
            if (semi != std::string::npos && semi - i <= 32) {
                const std::string body = text.substr(i + 1, semi - i - 1);
                if (!body.empty()) {
                    const std::string decoded = unescapeHtml(text.substr(i, semi - i + 1));
                    if (decoded != text.substr(i, semi - i + 1)) {
                        pending += decoded;
                        i = semi + 1;
                        continue;
                    }
                }
            }
            pending += c;
            i++;
            continue;
        }
        if (c != '<') {
            pending += c;
            i++;
            continue;
        }

        const size_t tagStart = i;
        // 结束标签
        if (i + 1 < text.size() && text[i + 1] == '/') {
            // HTML5：`</>` 是缺失标签名的解析错误，整个忽略（CPython parse_endtag）
            if (i + 2 < text.size() && text[i + 2] == '>') {
                i += 3;
                continue;
            }
            size_t pos = i + 2;
            while (pos < text.size() && isHtmlSpace(text[pos])) pos++;
            if (pos < text.size() && isAsciiAlpha(text[pos])) {
                const std::string tag = readTagName(text, pos);
                while (pos < text.size() && isHtmlSpace(text[pos])) pos++;
                if (pos < text.size() && text[pos] == '>') {
                    if (!pending.empty()) { handler.handleData(pending); pending.clear(); }
                    handler.handleEndTag(tag);
                    i = pos + 1;
                    continue;
                }
            }
            // `</` + 非字母：bogus comment，整段丢弃（HTMLParser 不回调 handle_data）
            const size_t close = text.find('>', i + 2);
            i = close == std::string::npos ? text.size() : close + 1;
            continue;
        }
        // 注释 / 声明 / 处理指令
        if (text.compare(tagStart, 4, "<!--") == 0) {
            const size_t close = text.find("-->", tagStart + 4);
            i = close == std::string::npos ? text.size() : close + 3;
            continue;
        }
        if (i + 1 < text.size() && (text[i + 1] == '!' || text[i + 1] == '?')) {
            const size_t close = text.find('>', tagStart + 2);
            i = close == std::string::npos ? text.size() : close + 1;
            continue;
        }
        // 起始标签
        if (i + 1 < text.size() && isAsciiAlpha(text[i + 1])) {
            size_t pos = i + 1;
            const std::string tag = readTagName(text, pos);
            bool selfClosing = false;
            const HtmlAttrs attrs = readAttributes(text, pos, selfClosing);
            if (pos < text.size() && (text[pos] == '>' || selfClosing)) {
                if (pos < text.size() && text[pos] == '>') pos++;
                if (!pending.empty()) { handler.handleData(pending); pending.clear(); }
                handler.handleStartTag(tag, attrs);
                if (selfClosing) handler.handleEndTag(tag);
                i = pos;
                continue;
            }
        }
        pending += c;
        i++;
    }
    if (!pending.empty()) handler.handleData(pending);
}

} // namespace pr