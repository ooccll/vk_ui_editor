// bmfont.cpp — .fnt 位图字体（对应 renderer._load_bmfont / _parse_bmfont_line / _render_bmfont_text）
#include "bmfont.h"

#include "font_tables.h"
#include "sprite_frame.h"
#include "text_common.h"
#include "text_label.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <system_error>
#include <vector>

namespace pr {

void applyVerticalBmFontOptions(const ordered_json& data, BmFontLayoutOptions& options) {
    if (!verticalLabelEnabled(data)) return;
    options.fontSize = numOr(firstNonNull(data, "_fontSize", "_N$fontSize", "fontSize"), 24.0);
    options.vertical = readVerticalLabelOptions(data, options.boxWidth, options.boxHeight, options.fontSize);
    options.overflow = options.vertical->overflow;
}

namespace {

struct BmFontCache {
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<const BmFont>> fonts;
};

BmFontCache& bmFontCache() {
    static BmFontCache cache;
    return cache;
}

std::string physicalFontPath(const std::string& path) {
    std::error_code error;
    const auto physical = fs::weakly_canonical(u8path(path), error);
    return error ? path : physical.u8string();
}

// 对应 os.path.dirname
std::string dirNameOf(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// Split at ASCII spaces outside quotes so a page file name can contain spaces.
std::vector<std::string> splitSpaces(const std::string& line) {
    std::vector<std::string> parts;
    std::string current;
    bool quoted = false;
    for (char c : line) {
        if (c == '"') quoted = !quoted;
        if (c == ' ' && !quoted) {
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

std::shared_ptr<const BmFont> loadCachedBmFont(const std::string& filePath) {
    auto& cache = bmFontCache();
    const std::lock_guard<std::mutex> lock(cache.mutex);
    auto cached = cache.fonts.find(filePath);
    if (cached != cache.fonts.end()) return cached->second;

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

    auto font = std::make_shared<BmFont>();
    font->sourcePath = physicalFontPath(filePath);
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
            font->pagePaths.push_back(physicalFontPath(pagePath));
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
        } else if (s.compare(0, 8, "kerning ") == 0) {
            const std::map<std::string, std::string> kv = parseBmFontLine(s);
            int first = 0, second = 0, amount = 0;
            if (!parseIntField(kv, "first", kv.count("first") != 0, first, err)
                || !parseIntField(kv, "second", kv.count("second") != 0, second, err)
                || !parseIntField(kv, "amount", kv.count("amount") != 0, amount, err)) {
                return nullptr;
            }
            font->kerning[(static_cast<uint64_t>(static_cast<uint32_t>(first)) << 32)
                          | static_cast<uint32_t>(second)] = amount;
        }
    }

    cache.fonts.emplace(filePath, font);
    return font;
}

} // namespace

std::shared_ptr<const BmFont> loadBmFont(const std::string& filePath, AtlasCache* atlas) {
    const auto font = loadCachedBmFont(filePath);
    if (atlas && font) {
        for (const auto& pagePath : font->pagePaths) atlas->recordTextureUse(pagePath);
    }
    return font;
}

void invalidateBmFontTextures(const std::function<bool(const std::string&)>& changed) {
    auto& cache = bmFontCache();
    const std::lock_guard<std::mutex> lock(cache.mutex);
    for (auto it = cache.fonts.begin(); it != cache.fonts.end();) {
        const auto& font = *it->second;
        if (changed(font.sourcePath) || std::any_of(font.pagePaths.begin(), font.pagePaths.end(), changed)) {
            it = cache.fonts.erase(it);
        } else ++it;
    }
}

namespace {

const BmFontChar* bmGlyph(const BmFont& font, uint32_t cp) {
    auto it = font.chars.find(static_cast<int>(cp));
    if (it != font.chars.end()) return &it->second;
    it = font.chars.find(static_cast<int>('?'));
    return it == font.chars.end() ? nullptr : &it->second;
}

int bmKerning(const BmFont& font, uint32_t first, uint32_t second) {
    if (first == 0) return 0;
    const uint64_t key = (static_cast<uint64_t>(first) << 32) | second;
    auto it = font.kerning.find(key);
    return it == font.kerning.end() ? 0 : it->second;
}

double bmVisibleRight(const BmFont& font, const std::vector<uint32_t>& line,
                      double scale, double spacingX) {
    double pen = 0.0;
    uint32_t previous = 0;
    double right = 0.0;
    for (uint32_t cp : line) {
        const BmFontChar* glyph = bmGlyph(font, cp);
        if (glyph == nullptr) continue;
        pen += static_cast<double>(bmKerning(font, previous, cp));
        right = std::max(right, pen + static_cast<double>(glyph->xoffset) * scale
                                + static_cast<double>(glyph->width) * scale);
        pen += static_cast<double>(glyph->xadvance) * scale + spacingX;
        previous = cp;
    }
    return std::max(0.0, right);
}

double bmLineWidth(const BmFont& font, const std::vector<uint32_t>& line,
                   double scale, double spacingX) {
    return bmVisibleRight(font, line, scale, spacingX);
}

double bmLegacyLineWidth(const BmFont& font, const std::vector<uint32_t>& line,
                         double scale, double spacingX) {
    double pen = 0.0;
    for (uint32_t cp : line) {
        const BmFontChar* glyph = bmGlyph(font, cp);
        if (glyph == nullptr) {
            pen += std::max(4.0, spacingX);
            continue;
        }
        pen += static_cast<double>(glyph->xadvance) + spacingX;
    }
    return std::max(1.0, pen * scale);
}

bool bmLineFits(const BmFont& font, const std::vector<uint32_t>& line,
                double scale, double spacingX, double width) {
    return width <= 0.0 || bmLineWidth(font, line, scale, spacingX) <= width;
}

std::vector<std::vector<uint32_t>> bmWrapParagraph(const BmFont& font,
                                                    const std::vector<uint32_t>& paragraph,
                                                    double scale, double spacingX,
                                                    double maxWidth, bool wrap) {
    if (!wrap || maxWidth <= 0.0 || paragraph.empty()) return {paragraph};

    std::vector<std::vector<uint32_t>> lines;
    std::vector<uint32_t> current;
    size_t index = 0;
    while (index < paragraph.size()) {
        const uint32_t first = paragraph[index];
        size_t tokenLen = 1;
        if (!isCjk(first) && !isUnicodeSpace(first)) {
            std::vector<uint32_t> token;
            for (size_t j = index; j < paragraph.size(); j++) {
                const uint32_t cp = paragraph[j];
                if (j > index && (isCjk(cp) || isUnicodeSpace(cp))) break;
                token.push_back(cp);
                if (bmVisibleRight(font, token, scale, spacingX) > maxWidth && token.size() > 1) {
                    token.pop_back();
                    break;
                }
                tokenLen = token.size();
            }
        }
        std::vector<uint32_t> candidate = current;
        candidate.insert(candidate.end(), paragraph.begin() + index,
                         paragraph.begin() + index + tokenLen);
        if (!current.empty() && !bmLineFits(font, candidate, scale, spacingX, maxWidth)
            && !isUnicodeSpace(first)) {
            lines.push_back(std::move(current));
            current.clear();
            continue;
        }
        current = std::move(candidate);
        index += tokenLen;
    }
    if (!current.empty()) lines.push_back(std::move(current));
    if (lines.empty()) lines.push_back({});
    return lines;
}

bool bmMeasureAtScale(const BmFont& font, const std::vector<std::vector<uint32_t>>& paragraphs,
                      double scale, const BmFontLayoutOptions& options,
                      BmFontLayout& layout) {
    layout = BmFontLayout();
    const double nativeLineHeight = font.lineHeight > 0 ? font.lineHeight : font.fontSize;
    const bool legacySingleLine = options.overflow == 0 && paragraphs.size() == 1;
    const double effectiveSpacing = legacySingleLine ? options.spacingX * scale
                                                     : options.spacingX;
    const double baseScale = options.fontSize > 0.0
        ? std::max(0.05, options.fontSize) / std::max(1.0, static_cast<double>(font.fontSize))
        : 1.0;
    const double lineHeight = std::max(1.0, options.lineHeight > 0.0
                                               ? options.lineHeight
                                                   * (options.overflow == 2
                                                      ? scale / baseScale : 1.0)
                                               : nativeLineHeight * scale);
    const double effectiveLineHeight = legacySingleLine
        ? nativeLineHeight * scale : lineHeight;
    const bool wrap = options.overflow == 3
        || (options.overflow != 0 && options.enableWrapText);
    std::vector<std::vector<uint32_t>> lines;
    for (const auto& paragraph : paragraphs) {
        std::vector<std::vector<uint32_t>> wrapped =
            bmWrapParagraph(font, paragraph, scale, effectiveSpacing,
                            options.boxWidth, wrap);
        lines.insert(lines.end(), wrapped.begin(), wrapped.end());
    }
    if (lines.empty()) lines.push_back({});

    layout.glyphScale = scale;
    layout.lineHeight = effectiveLineHeight;
    layout.contentWidth = options.boxWidth;
    layout.textHeight = effectiveLineHeight * static_cast<double>(lines.size());
    layout.contentHeight = options.overflow == 3 ? layout.textHeight
                                                  : options.boxHeight;
    layout.lineWidths.reserve(lines.size());
    for (const auto& line : lines) layout.lineWidths.push_back(
        legacySingleLine ? bmLegacyLineWidth(font, line, scale, options.spacingX)
                         : bmLineWidth(font, line, scale, effectiveSpacing));
    layout.textWidth = *std::max_element(layout.lineWidths.begin(), layout.lineWidths.end());
    for (size_t lineIndex = 0; lineIndex < lines.size(); lineIndex++) {
        double pen = 0.0;
        uint32_t previous = 0;
        for (uint32_t cp : lines[lineIndex]) {
            const BmFontChar* glyph = bmGlyph(font, cp);
            if (glyph == nullptr) continue;
            pen += static_cast<double>(bmKerning(font, previous, cp));
            layout.placements.push_back(BmFontPlacement{
                cp,
                pen + static_cast<double>(glyph->xoffset) * scale,
                static_cast<double>(lineIndex) * effectiveLineHeight
                    + static_cast<double>(glyph->yoffset) * scale,
                static_cast<int>(lineIndex)});
            pen += static_cast<double>(glyph->xadvance) * scale + effectiveSpacing;
            previous = cp;
        }
    }
    return true;
}

template<class Visit>
double walkInlineBmFont(const BmFont& font, const std::string& text, double scale, double spacing, Visit visit) {
    double pen = 0;
    uint32_t previous = 0;
    for (uint32_t cp : utf8ToCodepoints(text)) {
        pen += bmKerning(font, previous, cp);
        previous = cp;
        const auto glyph = font.chars.find(static_cast<int>(cp));
        if (glyph == font.chars.end()) continue;
        visit(cp, glyph->second, pen);
        pen += std::floor(glyph->second.xadvance * scale + spacing);
    }
    return pen;
}

void measureInlineBmFont(const BmFont& font, double scale, const BmFontLayoutOptions& options, BmFontLayout& layout) {
    const auto& wrap = *options.inlineLayout;
    layout = {};
    layout.glyphScale = scale;
    layout.contentWidth = wrap.width;
    layout.contentHeight = layout.textHeight = wrap.height;
    double firstGlyphTop = std::numeric_limits<double>::infinity();
    for (const auto& line : wrap.lines) {
        const int index = static_cast<int>(layout.lineWidths.size());
        layout.lineWidths.push_back(line.width);
        layout.textWidth = std::max(layout.textWidth, line.width);
        walkInlineBmFont(font, line.text, scale, options.spacingX, [&](uint32_t cp, const BmFontChar& glyph, double pen) {
            const double y = line.y + glyph.yoffset * scale;
            if (glyph.height > 0) firstGlyphTop = std::min(firstGlyphTop, y);
            layout.placements.push_back({cp, line.x + pen + glyph.xoffset * scale, y, index});
        });
    }
    if (std::isfinite(firstGlyphTop)) {
        for (auto& glyph : layout.placements) glyph.y -= firstGlyphTop;
    }
}

void measureVerticalBmFont(const BmFont& font, const std::string& text, double nativeSize,
                           double requested, VerticalLabelOptions options, BmFontLayout& layout) {
    const double baseScale = requested / nativeSize;
    options.fontSize = requested;
    const auto codepoints = utf8ToCodepoints(text);
    std::vector<VerticalLabelGlyph> glyphs;
    glyphs.reserve(codepoints.size());
    for (const auto cp : codepoints) {
        const auto glyph = font.chars.find(static_cast<int>(cp));
        const double width = glyph == font.chars.end() ? requested
            : std::max(0, glyph->second.xadvance) * baseScale;
        glyphs.push_back({cp, width});
    }
    const auto vertical = layoutVerticalLabel(glyphs, options);
    layout = {};
    layout.glyphScale = baseScale * vertical.scale;
    layout.contentWidth = vertical.width;
    layout.contentHeight = vertical.height;
    layout.textWidth = vertical.desiredWidth;
    layout.textHeight = vertical.desiredHeight;
    for (const auto& column : vertical.columns) layout.lineWidths.push_back(column.width);
    if (layout.glyphScale <= 0) return;
    for (size_t i = 0; i < codepoints.size(); ++i) {
        const auto& cell = vertical.letters[i];
        if (!cell.valid) continue;
        const auto glyph = font.chars.find(static_cast<int>(codepoints[i]));
        // Creator keeps the cell for a missing character but draws no fallback glyph.
        if (glyph == font.chars.end()) continue;
        const auto& info = glyph->second;
        const double x = cell.x + (cell.width - info.xadvance * layout.glyphScale) * .5
                       + info.xoffset * layout.glyphScale;
        const double y = cell.y + info.yoffset * layout.glyphScale;
        layout.placements.push_back({codepoints[i], x, y, static_cast<int>(cell.column)});
    }
}

} // namespace

double bmFontLineAdvance(const BmFont& font, const std::string& text, double fontSize, double spacingX) {
    const double nativeSize = font.fontSize > 0 ? font.fontSize : font.lineHeight > 0 ? font.lineHeight : 32;
    const double scale = std::max(0.05, fontSize > 0 ? fontSize : nativeSize) / nativeSize;
    const auto codepoints = utf8ToCodepoints(text);
    double pen = 0;
    uint32_t previous = 0;
    for (const auto cp : codepoints) {
        const auto* glyph = bmGlyph(font, cp);
        if (!glyph) continue;
        pen += bmKerning(font, previous, cp) + glyph->xadvance * scale + spacingX;
        previous = cp;
    }
    return std::max(0.0, pen);
}

double bmFontInlineAdvance(const BmFont& font, const std::string& text, double fontSize, double spacingX) {
    return walkInlineBmFont(font, text, fontSize / font.fontSize, spacingX, [](auto, const auto&, double) {});
}

bool measureBmFontText(const BmFont& font, const std::string& text,
                       const BmFontLayoutOptions& options, BmFontLayout& layout) {
    if (font.chars.empty() || font.pages.empty()) return false;
    double nativeFontSize = static_cast<double>(font.fontSize);
    if (nativeFontSize <= 0.0) nativeFontSize = font.lineHeight > 0 ? font.lineHeight : 32.0;
    if (options.vertical) {
        measureVerticalBmFont(font, text, nativeFontSize, options.fontSize, *options.vertical, layout);
        return true;
    }
    double requested = options.fontSize > 0.0 ? options.fontSize : nativeFontSize;
    requested = std::max(0.05, requested);
    if (options.inlineLayout) {
        measureInlineBmFont(font, requested / nativeFontSize, options, layout);
        return true;
    }

    const std::string normalized = normalizeNewlines(text);
    std::vector<std::vector<uint32_t>> paragraphs;
    for (const std::string& line : splitLines(normalized)) {
        paragraphs.push_back(utf8ToCodepoints(line));
    }

    double scale = requested / nativeFontSize;
    if (options.overflow == 2 && options.boxWidth > 0.0 && options.boxHeight > 0.0) {
        int low = 1;
        int high = std::max(1, static_cast<int>(std::floor(requested)));
        while (low < high) {
            const int mid = (low + high + 1) / 2;
            BmFontLayout candidate;
            bmMeasureAtScale(font, paragraphs, static_cast<double>(mid) / nativeFontSize,
                             options, candidate);
            if (candidate.textHeight <= options.boxHeight
                && std::all_of(candidate.lineWidths.begin(), candidate.lineWidths.end(),
                               [&](double width) { return width <= options.boxWidth; })) {
                low = mid;
            } else {
                high = mid - 1;
            }
        }
        scale = static_cast<double>(low) / nativeFontSize;
    }
    return bmMeasureAtScale(font, paragraphs, scale, options, layout);
}

bool layoutBmFontGlyphs(const BmFont& font, const std::string& text,
                        int sx, int sy, int sw, int sh,
                        const BmFontLayoutOptions& options,
                        std::vector<BmFontDrawGlyph>& glyphs, std::string& err) {
    glyphs.clear();
    BmFontLayout layout;
    if (!measureBmFontText(font, text, options, layout)) return false;
    // Keep subsequent integer additions/subtractions safe, including caller padding.
    const auto representable = [](double value) {
        return std::isfinite(value) && std::abs(value) < std::numeric_limits<int>::max() / 4.0;
    };
    if (!representable(layout.textHeight)) {
        err = "位图字体排版尺寸超限";
        return false;
    }
    const int textHeightPx = static_cast<int>(std::nearbyint(layout.textHeight));
    const int baseY = (options.vertical || options.inlineLayout) ? sy
        : options.verticalAlign == 0 ? sy + 1
        : options.verticalAlign == 2 ? sy + sh - textHeightPx - 1
        : sy + pyFloorDiv(sh - textHeightPx, 2);

    for (const BmFontPlacement& placed : layout.placements) {
        const BmFontChar* infoPtr = bmGlyph(font, placed.codepoint);
        if (infoPtr == nullptr) continue;
        const BmFontChar& info = *infoPtr;
        if (font.pages.find(info.page) == font.pages.end()) continue;
        if (info.width <= 0 || info.height <= 0) continue;
        const double lineWidth = placed.line < static_cast<int>(layout.lineWidths.size())
            ? layout.lineWidths[placed.line] : 0.0;
        if (!representable(lineWidth) || !representable(placed.x) || !representable(placed.y)
            || !representable(info.width * layout.glyphScale)
            || !representable(info.height * layout.glyphScale)) {
            err = "位图字体排版尺寸超限";
            return false;
        }
        const int dw = std::max(1, static_cast<int>(std::nearbyint(
            info.width * layout.glyphScale)));
        const int dh = std::max(1, static_cast<int>(std::nearbyint(
            info.height * layout.glyphScale)));
        const int lineWidthPx = static_cast<int>(std::nearbyint(lineWidth));
        const int baseX = (options.vertical || options.inlineLayout) ? sx
            : options.horizontalAlign == 1
                ? sx + pyFloorDiv(sw - lineWidthPx, 2)
                : options.horizontalAlign == 2
                    ? sx + sw - lineWidthPx - 2
                    : sx + 2;
        const int dx = static_cast<int>(std::nearbyint(static_cast<double>(baseX) + placed.x));
        const int dy = static_cast<int>(std::nearbyint(static_cast<double>(baseY)
                                                       + placed.y));
        glyphs.push_back({infoPtr, dx, dy, dw, dh});
    }
    return true;
}

bool renderBmFontText(Image& img, const std::string& text, const BmFont& font,
                      int sx, int sy, int sw, int sh, const BmFontLayoutOptions& options,
                      const uint8_t nodeColor[4], std::string& err) {
    std::vector<BmFontDrawGlyph> glyphs;
    if (!layoutBmFontGlyphs(font, text, sx, sy, sw, sh, options, glyphs, err)) return false;
    const bool clip = options.overflow != 0 && !options.disablePixelClip;
    for (const auto& placed : glyphs) {
        const auto& info = *placed.glyph;
        Image glyph = cropImage(font.pages.at(info.page), info.x, info.y,
                                info.x + info.width, info.y + info.height);
        if (glyph.width != placed.width || glyph.height != placed.height) {
            glyph = resizeBilinearRgba(glyph, placed.width, placed.height);
        }
        glyph = tintFloat32(glyph, nodeColor[0], nodeColor[1], nodeColor[2],
                           static_cast<double>(nodeColor[3]));
        const int dx = placed.x, dy = placed.y;
        if (!clip) {
            alphaCompositeClipped(img, glyph, dx, dy);
        } else {
            const int left = std::max(0, sx - dx);
            const int top = std::max(0, sy - dy);
            const int right = std::min(glyph.width, sx + sw - dx);
            const int bottom = std::min(glyph.height, sy + sh - dy);
            if (right > left && bottom > top) {
                Image clipped = cropImage(glyph, left, top, right, bottom);
                alphaCompositeClipped(img, clipped, dx + left, dy + top);
            }
        }
    }
    return true;
}

} // namespace pr
