// text_common.cpp — 文本判定的公共谓词
#include "text_common.h"
#include "font_tables.h"
#include "unicode_tables.h"

namespace pr {

bool isWordCharacterCp(uint32_t cp) {
    return isWordCharacter(cp);
}

bool isCjk(uint32_t cp) {
    // rich_text 的 _CHINESE_RE / _JAPANESE_RE / _KOREAN_RE 对单字符等价于并集。
    // 必须按起点升序排列（inRanges 是二分查找）。
    static const Range kCjkRanges[] = {
        {0x1100, 0x11FF},
        {0x203B, 0x203B},
        {0x2190, 0x2195},
        {0x2605, 0x2606},
        {0x3000, 0x303F},
        {0x3040, 0x309F},
        {0x30A0, 0x30FF},
        {0x3130, 0x318F},
        {0x3400, 0x4DFF},
        {0x4E00, 0x9FFF},
        {0xA960, 0xA97F},
        {0xAC00, 0xD7AF},
        {0xD7B0, 0xD7FF},
        {0xFF00, 0xFFEF},
    };
    return inRanges(kCjkRanges, sizeof(kCjkRanges) / sizeof(kCjkRanges[0]), cp);
}

bool isUnicodeSpace(uint32_t cp) {
    if (cp >= 9 && cp <= 13) return true;
    switch (cp) {
        case 32: case 133: case 160: case 5760: case 8232:
        case 8233: case 8239: case 8287: case 12288:
            return true;
        default:
            break;
    }
    return cp >= 8192 && cp <= 8202;
}

bool isJsWhitespace(uint32_t cp) {
    // JS \s 与 _is_unicode_space 的差异：含 U+FEFF、不含 U+0085
    if (cp == 65279) return true;
    if (cp == 133) return false;
    return isUnicodeSpace(cp);
}

bool isPySpace(uint32_t cp) {
    if (cp >= 0x09 && cp <= 0x0D) return true;
    if (cp >= 0x1C && cp <= 0x1F) return true;
    switch (cp) {
        case 0x20: case 0x85: case 0xA0: case 0x1680:
        case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
            return true;
        default:
            break;
    }
    return cp >= 0x2000 && cp <= 0x200A;
}

std::string normalizeNewlines(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '\r') {
            out += '\n';
            if (i + 1 < text.size() && text[i + 1] == '\n') i++;
        } else {
            out += text[i];
        }
    }
    return out;
}

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        const size_t pos = text.find('\n', start);
        if (pos == std::string::npos) {
            out.push_back(text.substr(start));
            break;
        }
        out.push_back(text.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

std::string lstrip(const std::string& text) {
    size_t i = 0;
    while (i < text.size()) {
        const uint8_t b = static_cast<uint8_t>(text[i]);
        size_t len = 1;
        if ((b & 0xE0) == 0xC0) len = 2;
        else if ((b & 0xF0) == 0xE0) len = 3;
        else if ((b & 0xF8) == 0xF0) len = 4;
        if (i + len > text.size()) len = 1;
        const std::vector<uint32_t> cps = utf8ToCodepoints(text.substr(i, len));
        if (cps.empty() || !isPySpace(cps[0])) break;
        i += len;
    }
    return text.substr(i);
}

std::vector<std::string> wordTokens(const std::string& text) {
    std::vector<std::string> tokens;
    for (const std::string& cluster : graphemes(text)) {
        const std::vector<uint32_t> cps = utf8ToCodepoints(cluster);
        if (cps.empty()) continue;
        if (!tokens.empty()) {
            const std::vector<uint32_t> lastCps = utf8ToCodepoints(tokens.back());
            if (!lastCps.empty() && isWordCharacterCp(cps[0])
                && isWordCharacterCp(lastCps[0])) {
                tokens.back() += cluster;
                continue;
            }
        }
        tokens.push_back(cluster);
    }
    return tokens;
}

} // namespace pr