// bmfont.cpp — .fnt 位图字体（对应 renderer._load_bmfont / _parse_bmfont_line / _render_bmfont_text）
#include "bmfont.h"

#include "font_tables.h"
#include "text_common.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <system_error>
#include <vector>

namespace pr {

namespace {

// 对应 os.path.dirname
std::string dirNameOf(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// 把行拆成非空 token：line.strip().split(" ") 后滤掉空串（只按 ASCII 空格切）
std::vector<std::string> splitSpaces(const std::string& line) {
    std::vector<std::string> parts;
    std::string current;
    for (char c : line) {
        if (c == ' ') {
            if (!current.empty()) parts.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) parts.push_back(current);
    return parts;
}

bool isAsciiSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

std::string stripAscii(const std::string& value) {
    size_t begin = 0;
    size_t end = value.size();
    while (begin < end && isAsciiSpace(value[begin])) begin++;
    while (end > begin && isAsciiSpace(value[end - 1])) end--;
    return value.substr(begin, end - begin);
}

std::string stripQuotes(const std::string& value) {
    size_t begin = 0;
    size_t end = value.size();
    while (begin < end && value[begin] == '"') begin++;
    while (end > begin && value[end - 1] == '"') end--;
    return value.substr(begin, end - begin);
}

// _parse_bmfont_line：返回 key → 值（值已 strip 空白与两端的引号）
std::map<std::string, std::string> parseBmFontLine(const std::string& line) {
    std::map<std::string, std::string> out;
    const std::vector<std::string> parts = splitSpaces(stripAscii(line));
    for (size_t i = 1; i < parts.size(); i++) {
        const size_t eq = parts[i].find('=');
        if (eq == std::string::npos) continue;
        out[parts[i].substr(0, eq)] = stripQuotes(stripAscii(parts[i].substr(eq + 1)));
    }
    return out;
}

const std::string& kvOr(const std::map<std::string, std::string>& kv, const char* key) {
    static const std::string kEmpty;
    auto it = kv.find(key);
    return it == kv.end() ? kEmpty : it->second;
}

// 对应 int(kv.get(key, "0") or 0)：缺键或空串按 0，其余必须能整型解析
bool parseIntField(const std::map<std::string, std::string>& kv, const char* key, bool hasKey,
                   int& out, std::string& err) {
    const std::string value = stripAscii(hasKey ? kvOr(kv, key) : std::string());
    if (value.empty()) {
        out = 0;
        return true;
    }
    const char* begin = value.c_str();
    char* endPtr = nullptr;
    const long parsed = std::strtol(begin, &endPtr, 10);
    if (endPtr == begin || *endPtr != '\0') {
        err = std::string("位图字体字段无法解析为整数: ") + key + "=" + value;
        return false;
    }
    out = static_cast<int>(parsed);
    return true;
}

// Python 的 //（地板除；负数向下取整）
int pyFloorDiv(int a, int b) {
    int q = a / b;
    if (a % b != 0 && ((a < 0) != (b < 0))) q--;
    return q;
}

} // namespace

const BmFont* loadBmFont(const std::string& filePath) {
    static std::map<std::string, std::unique_ptr<BmFont>> cache;
    // 进程内全局缓存：GUI 后台线程与渲染线程可能并发调用，必须加锁（map 结点地址稳定）
    static std::mutex cacheMutex;
    const std::lock_guard<std::mutex> lock(cacheMutex);
    auto cached = cache.find(filePath);
    if (cached != cache.end()) return cached->second.get();

    std::string raw;
    std::string readError;
    if (!readFileBin(u8path(filePath), raw, readError)) return nullptr;

    // Python 的 universal newlines：\r\n 与 \r 都归一为 \n 再按行切
    std::string text;
    text.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); i++) {
        if (raw[i] == '\r') {
            text += '\n';
            if (i + 1 < raw.size() && raw[i + 1] == '\n') i++;
        } else {
            text += raw[i];
        }
    }
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, nl - start));
        start = nl + 1;
    }

    auto font = std::make_unique<BmFont>();
    const std::string directory = dirNameOf(filePath);
    std::string err;
    for (const std::string& rawLine : lines) {
        const std::string s = stripAscii(rawLine);
        if (s.empty()) continue;
        if (s.compare(0, 7, "common ") == 0) {
            const std::map<std::string, std::string> kv = parseBmFontLine(s);
            if (!parseIntField(kv, "lineHeight", kv.count("lineHeight") != 0,
                               font->lineHeight, err)
                || !parseIntField(kv, "base", kv.count("base") != 0, font->base, err)) {
                return nullptr;   // 字段无法解析：不静默用 0
            }
        } else if (s.compare(0, 5, "info ") == 0) {
            const std::map<std::string, std::string> kv = parseBmFontLine(s);
            int size = 0;
            if (!parseIntField(kv, "size", kv.count("size") != 0, size, err)) return nullptr;
            font->fontSize = std::abs(size);
        } else if (s.compare(0, 5, "page ") == 0) {
            const std::map<std::string, std::string> kv = parseBmFontLine(s);
            int id = 0;
            if (!parseIntField(kv, "id", kv.count("id") != 0, id, err)) return nullptr;
            const std::string name = kvOr(kv, "file");
            if (name.empty()) continue;   // 参考实现在这里会去 open 目录，直接跳过
            const std::string pagePath =
                (directory.empty() ? std::string() : directory + "/") + name;
            std::error_code ec;
            if (!fs::is_regular_file(u8path(pagePath), ec)) continue;
            Image page;
            std::string decodeError;
            if (!decodePng(pagePath, page, decodeError)) continue;
            font->pages[id] = std::move(page);
        } else if (s.compare(0, 5, "char ") == 0) {
            const std::map<std::string, std::string> kv = parseBmFontLine(s);
            int id = -1;
            if (!parseIntField(kv, "id", kv.count("id") != 0, id, err)) return nullptr;
            if (id < 0) continue;
            BmFontChar entry;
            const struct { const char* key; int* target; } fields[] = {
                {"x", &entry.x},           {"y", &entry.y},
                {"width", &entry.width},   {"height", &entry.height},
                {"xoffset", &entry.xoffset}, {"yoffset", &entry.yoffset},
                {"xadvance", &entry.xadvance}, {"page", &entry.page},
            };
            for (const auto& field : fields) {
                if (!parseIntField(kv, field.key, kv.count(field.key) != 0, *field.target,
                                   err)) {
                    return nullptr;
                }
            }
            font->chars[id] = entry;
        }
    }

    const BmFont* result = font.get();
    cache[filePath] = std::move(font);
    return result;
}

bool renderBmFontText(Image& img, const std::string& text, const std::string& bmfontPath,
                      int sx, int sy, int sw, int sh, int hAlign, int vAlign, double spacingX,
                      const uint8_t nodeColor[4], double targetFontSize, std::string& err) {
    const BmFont* bm = loadBmFont(bmfontPath);
    if (bm == nullptr) {
        err = "无法读取位图字体: " + bmfontPath;
        return false;
    }
    if (bm->chars.empty() || bm->pages.empty()) return false;

    double nativeFontSize = static_cast<double>(bm->fontSize);
    const double nativeLineHeight = static_cast<double>(bm->lineHeight);
    if (nativeFontSize <= 0.0 && nativeLineHeight > 0.0) nativeFontSize = nativeLineHeight;
    if (nativeFontSize <= 0.0) nativeFontSize = 32.0;

    double requestedFontSize = targetFontSize;
    if (requestedFontSize <= 0.0) requestedFontSize = nativeFontSize;
    const double scale = std::max(0.05, requestedFontSize / nativeFontSize);

    const double lineHeight = std::max(
        1, static_cast<int>(std::nearbyint(
               (nativeLineHeight > 0.0 ? nativeLineHeight : nativeFontSize) * scale)));

    struct Placed {
        double penX = 0.0;
        const BmFontChar* info = nullptr;
    };
    std::vector<Placed> glyphs;
    double penX = 0.0;
    for (uint32_t cp : utf8ToCodepoints(text)) {
        auto it = bm->chars.find(static_cast<int>(cp));
        if (it == bm->chars.end()) it = bm->chars.find(static_cast<int>('?'));
        if (it == bm->chars.end()) {
            penX += std::max(4.0, spacingX);
            continue;
        }
        glyphs.push_back(Placed{penX, &it->second});
        penX += static_cast<double>(it->second.xadvance) + spacingX;
    }
    if (glyphs.empty()) return false;

    const int textW = static_cast<int>(std::nearbyint(std::max(1.0, penX * scale)));
    const int textH = static_cast<int>(std::nearbyint(lineHeight));

    int baseX = 0;
    if (hAlign == 1) {
        baseX = sx + pyFloorDiv(sw - textW, 2);
    } else if (hAlign == 2) {
        baseX = sx + sw - textW - 2;
    } else {
        baseX = sx + 2;
    }
    int baseY = 0;
    if (vAlign == 0) {
        baseY = sy + 1;
    } else if (vAlign == 2) {
        baseY = sy + sh - textH - 1;
    } else {
        baseY = sy + pyFloorDiv(sh - textH, 2);
    }

    const int tr = nodeColor[0];
    const int tg = nodeColor[1];
    const int tb = nodeColor[2];
    const int ta = nodeColor[3];

    for (const Placed& placed : glyphs) {
        const BmFontChar& info = *placed.info;
        auto page = bm->pages.find(info.page);
        if (page == bm->pages.end()) continue;
        if (info.width <= 0 || info.height <= 0) continue;

        Image glyph = cropImage(page->second, info.x, info.y, info.x + info.width,
                                info.y + info.height);
        const int dw = std::max(1, static_cast<int>(std::nearbyint(info.width * scale)));
        const int dh = std::max(1, static_cast<int>(std::nearbyint(info.height * scale)));
        if (glyph.width != dw || glyph.height != dh) {
            glyph = resizeBilinearRgba(glyph, dw, dh);
        }
        glyph = tintFloat32(glyph, tr, tg, tb, static_cast<double>(ta));

        const int dx = static_cast<int>(std::nearbyint(
            static_cast<double>(baseX) + (placed.penX + info.xoffset) * scale));
        const int dy = static_cast<int>(std::nearbyint(
            static_cast<double>(baseY) + info.yoffset * scale));
        alphaCompositeClipped(img, glyph, dx, dy);
    }
    return true;
}

} // namespace pr