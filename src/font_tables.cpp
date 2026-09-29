// font_tables.cpp — TTF/TTC 裸表测量（对应 font_metrics.py）
#include "font_tables.h"
#include "unicode_tables.h"

#include <cstring>
#include <mutex>

namespace pr {

namespace {

constexpr uint32_t kFe0e = 0xFE0E;
constexpr uint32_t kFe0f = 0xFE0F;
constexpr uint32_t kZwj = 0x200D;

struct Bytes {
    const uint8_t* data = nullptr;
    size_t size = 0;

    bool has(size_t offset, size_t length) const {
        return offset <= size && length <= size - offset;
    }
    uint16_t u16(size_t offset) const {
        return static_cast<uint16_t>((data[offset] << 8) | data[offset + 1]);
    }
    uint32_t u32(size_t offset) const {
        return (static_cast<uint32_t>(data[offset]) << 24)
             | (static_cast<uint32_t>(data[offset + 1]) << 16)
             | (static_cast<uint32_t>(data[offset + 2]) << 8)
             | static_cast<uint32_t>(data[offset + 3]);
    }
};

// cmap 子表 (platformID, platEncID) 的优先序，与 fontTools.TTFont.getBestCmap 一致
const std::pair<int, int> kCmapPreference[] = {
    {3, 10}, {0, 6}, {0, 4}, {3, 1}, {0, 3}, {0, 2}, {0, 1}, {0, 0},
};

bool parseCmapFormat4(const Bytes& raw, size_t off, std::map<uint32_t, uint16_t>& out) {
    if (!raw.has(off, 14)) return false;
    const uint16_t segX2 = raw.u16(off + 6);
    const size_t seg = segX2 / 2;
    const size_t endsOff = off + 14;
    const size_t startsOff = off + 16 + segX2;
    const size_t deltasOff = off + 16 + 2 * segX2;
    const size_t rangesOff = off + 16 + 3 * segX2;
    if (!raw.has(endsOff, segX2) || !raw.has(startsOff, segX2)
        || !raw.has(deltasOff, segX2) || !raw.has(rangesOff, segX2)) return false;
    for (size_t i = 0; i < seg; i++) {
        const uint16_t end = raw.u16(endsOff + 2 * i);
        const uint16_t start = raw.u16(startsOff + 2 * i);
        const int16_t delta = static_cast<int16_t>(raw.u16(deltasOff + 2 * i));
        const uint16_t rangeOffset = raw.u16(rangesOff + 2 * i);
        if (start > end) continue;
        for (uint32_t cp = start; cp <= end && cp <= 0xFFFF; cp++) {
            uint16_t gid;
            if (rangeOffset == 0) {
                gid = static_cast<uint16_t>((cp + delta) & 0xFFFF);
            } else {
                const size_t gi = rangesOff + 2 * i + rangeOffset + 2 * (cp - start);
                if (!raw.has(gi, 2)) continue;
                gid = raw.u16(gi);
                if (gid == 0) continue;
                gid = static_cast<uint16_t>((gid + delta) & 0xFFFF);
            }
            if (gid != 0) out[cp] = gid;
            if (cp == 0xFFFF) break;   // 避免 uint32 回绕
        }
    }
    return true;
}

bool parseCmapFormat12(const Bytes& raw, size_t off, std::map<uint32_t, uint16_t>& out) {
    if (!raw.has(off, 16)) return false;
    const uint32_t groups = raw.u32(off + 12);
    if (!raw.has(off + 16, static_cast<size_t>(groups) * 12)) return false;
    for (uint32_t i = 0; i < groups; i++) {
        const size_t p = off + 16 + static_cast<size_t>(i) * 12;
        const uint32_t start = raw.u32(p);
        const uint32_t end = raw.u32(p + 4);
        const uint32_t startGid = raw.u32(p + 8);
        if (start > end || end > 0x10FFFF) continue;
        for (uint32_t cp = start; cp <= end; cp++) {
            const uint32_t gid = startGid + (cp - start);
            if (gid != 0 && gid <= 0xFFFF) out[cp] = static_cast<uint16_t>(gid);
            if (cp == end) break;
        }
    }
    return true;
}

bool parseCmapFormat0(const Bytes& raw, size_t off, std::map<uint32_t, uint16_t>& out) {
    if (!raw.has(off, 6 + 256)) return false;
    for (uint32_t cp = 0; cp < 256; cp++) {
        const uint8_t gid = raw.data[off + 6 + cp];
        if (gid != 0) out[cp] = gid;
    }
    return true;
}

bool parseCmap(const Bytes& raw, std::map<uint32_t, uint16_t>& out) {
    if (!raw.has(0, 4)) return false;
    const uint16_t numTables = raw.u16(2);
    if (!raw.has(4, static_cast<size_t>(numTables) * 8)) return false;
    int bestRank = -1;
    size_t bestOffset = 0;
    int bestFormat = 0;
    for (uint16_t i = 0; i < numTables; i++) {
        const size_t p = 4 + static_cast<size_t>(i) * 8;
        const uint16_t platformId = raw.u16(p);
        const uint16_t platEncId = raw.u16(p + 2);
        const uint32_t subtableOffset = raw.u32(p + 4);
        int rank = -1;
        for (int r = 0; r < 8; r++) {
            if (kCmapPreference[r].first == platformId && kCmapPreference[r].second == platEncId) {
                rank = r;
                break;
            }
        }
        if (rank < 0) continue;
        if (!raw.has(subtableOffset, 2)) continue;
        if (bestRank < 0 || rank < bestRank) {
            bestRank = rank;
            bestOffset = subtableOffset;
            bestFormat = raw.u16(subtableOffset);
        }
    }
    if (bestRank < 0) return false;
    if (bestFormat == 4) return parseCmapFormat4(raw, bestOffset, out);
    if (bestFormat == 12) return parseCmapFormat12(raw, bestOffset, out);
    if (bestFormat == 0) return parseCmapFormat0(raw, bestOffset, out);
    return false;
}

// 仅 MS 版 kern（version 0）的 format 0 子表；coverage 位 1 表示横向 kern
void parseKern(const Bytes& raw, std::map<uint64_t, int32_t>& out) {
    if (!raw.has(0, 4)) return;
    if (raw.u16(0) != 0) return;   // Apple 版（0x00010000）暂不支持
    const uint16_t nTables = raw.u16(2);
    size_t off = 4;
    for (uint16_t i = 0; i < nTables; i++) {
        if (!raw.has(off, 6)) return;
        const uint16_t length = raw.u16(off + 2);
        const uint16_t coverage = raw.u16(off + 4);
        if (length == 0) return;
        if ((coverage & 1) && ((coverage >> 8) == 0) && raw.has(off, 14)) {
            const uint16_t nPairs = raw.u16(off + 6);
            for (uint16_t k = 0; k < nPairs; k++) {
                const size_t p = off + 14 + static_cast<size_t>(k) * 6;
                if (!raw.has(p, 6)) break;
                const uint16_t left = raw.u16(p);
                const uint16_t right = raw.u16(p + 2);
                const int16_t value = static_cast<int16_t>(raw.u16(p + 4));
                out[(static_cast<uint64_t>(left) << 16) | right] = value;
            }
        }
        off += length;
    }
}

bool readWholeFile(const std::string& path, std::string& out) {
    std::string err;
    return readFileBin(u8path(path), out, err);
}

uint16_t glyphOf(const FontTables& t, uint32_t cp) {
    auto it = t.cmap.find(cp);
    return it == t.cmap.end() ? static_cast<uint16_t>(0) : it->second;
}

double advanceOf(const FontTables& t, uint16_t gid) {
    if (t.advances.empty()) return 0.0;
    if (gid < t.advances.size()) return t.advances[gid];
    return t.advances[0];
}

} // namespace

std::vector<uint32_t> utf8ToCodepoints(const std::string& text) {
    std::vector<uint32_t> out;
    out.reserve(text.size());
    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        const uint8_t b = static_cast<uint8_t>(text[i]);
        uint32_t cp;
        size_t len;
        if (b < 0x80) { cp = b; len = 1; }
        else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; len = 2; }
        else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; len = 3; }
        else if ((b & 0xF8) == 0xF0) { cp = b & 0x07; len = 4; }
        else { cp = b; len = 1; }   // 非法起始字节：按单字节处理（可原样回写）
        if (i + len > n) { cp = b; len = 1; }
        else {
            for (size_t k = 1; k < len; k++) {
                const uint8_t c = static_cast<uint8_t>(text[i + k]);
                if ((c & 0xC0) != 0x80) { cp = b; len = 1; break; }
                cp = (cp << 6) | (c & 0x3F);
            }
        }
        out.push_back(cp);
        i += len;
    }
    return out;
}

std::string codepointsToUtf8(const std::vector<uint32_t>& codepoints) {
    std::string out;
    out.reserve(codepoints.size() * 2);
    for (uint32_t cp : codepoints) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    return out;
}

std::vector<std::string> graphemes(const std::string& text) {
    std::vector<std::string> chunks;
    for (uint32_t cp : utf8ToCodepoints(text)) {
        const std::string bytes = codepointsToUtf8({cp});
        bool join = false;
        if (!chunks.empty()) {
            if (isCombining(cp) || cp == kFe0e || cp == kFe0f || cp == kZwj) {
                join = true;
            } else {
                const std::vector<uint32_t> prev = utf8ToCodepoints(chunks.back());
                join = !prev.empty() && prev.back() == kZwj;
            }
        }
        if (join) chunks.back() += bytes;
        else chunks.push_back(bytes);
    }
    return chunks;
}

double roundHalfUp2(double value) {
    return std::floor(value * 100.0 + 0.5) / 100.0;
}

const FontTables* loadFontTables(const std::string& filePath) {
    static std::map<std::string, std::unique_ptr<FontTables>> cache;
    // 进程内全局缓存：GUI 后台线程与渲染线程可能并发调用，必须加锁（map 结点地址稳定）
    static std::mutex cacheMutex;
    const std::lock_guard<std::mutex> lock(cacheMutex);
    auto cached = cache.find(filePath);
    if (cached != cache.end()) return cached->second.get();

    auto tables = std::make_unique<FontTables>();
    std::string raw;
    if (!readWholeFile(filePath, raw)) return nullptr;
    const Bytes file{reinterpret_cast<const uint8_t*>(raw.data()), raw.size()};
    if (!file.has(0, 12)) return nullptr;

    size_t base = 0;
    if (file.u32(0) == 0x74746366) {          // 'ttcf'
        if (!file.has(12, 4)) return nullptr;
        base = file.u32(12);
        if (!file.has(base, 12)) return nullptr;
    }
    const uint32_t sfnt = file.u32(base);
    if (sfnt != 0x00010000 && sfnt != 0x4F54544F && sfnt != 0x74727565) return nullptr;

    const uint16_t numTables = file.u16(base + 4);
    if (!file.has(base + 12, static_cast<size_t>(numTables) * 16)) return nullptr;

    Bytes head{}, hhea{}, hmtx{}, maxp{}, cmap{}, kern{};
    bool hasKern = false;
    for (uint16_t i = 0; i < numTables; i++) {
        const size_t p = base + 12 + static_cast<size_t>(i) * 16;
        char tag[5] = {0};
        for (int k = 0; k < 4; k++) tag[k] = static_cast<char>(file.data[p + k]);
        const uint32_t offset = file.u32(p + 8);
        const uint32_t length = file.u32(p + 12);
        if (!file.has(offset, length)) continue;
        const Bytes table{file.data + offset, length};
        if (std::strcmp(tag, "head") == 0) head = table;
        else if (std::strcmp(tag, "hhea") == 0) hhea = table;
        else if (std::strcmp(tag, "hmtx") == 0) hmtx = table;
        else if (std::strcmp(tag, "maxp") == 0) maxp = table;
        else if (std::strcmp(tag, "cmap") == 0) cmap = table;
        else if (std::strcmp(tag, "kern") == 0) { kern = table; hasKern = true; }
    }
    // head.unitsPerEm@18(2)、hhea.numberOfHMetrics@34(2)、maxp.numGlyphs@4(2)、cmap 表头
    if (!head.has(18, 2) || !hhea.has(34, 2) || !maxp.has(4, 2) || !cmap.has(4, 2)) {
        return nullptr;
    }

    tables->unitsPerEm = head.u16(18);
    if (tables->unitsPerEm == 0) return nullptr;
    const uint16_t numGlyphs = maxp.u16(4);
    if (numGlyphs == 0) return nullptr;
    const uint16_t numHMetrics = hhea.u16(34);
    if (numHMetrics == 0) return nullptr;

    tables->advances.resize(numGlyphs, 0);
    uint16_t lastAdvance = 0;
    const uint16_t metrics = std::min<uint16_t>(numHMetrics, numGlyphs);
    for (uint16_t g = 0; g < metrics; g++) {
        if (!hmtx.has(static_cast<size_t>(g) * 4, 2)) return nullptr;
        lastAdvance = hmtx.u16(static_cast<size_t>(g) * 4);
        tables->advances[g] = lastAdvance;
    }
    // hhea.numberOfHMetrics 之后的字形沿用最后一条 advance（TTF 规范）
    for (size_t g = metrics; g < numGlyphs; g++) tables->advances[g] = lastAdvance;

    if (!parseCmap(cmap, tables->cmap)) return nullptr;
    if (hasKern) parseKern(kern, tables->kern);

    tables->valid = true;
    const FontTables* result = tables.get();
    cache[filePath] = std::move(tables);
    return result;
}

double textAdvance(const FontTables& tables, double size, const std::string& text) {
    if (text.empty()) return 0.0;
    const double scale = size / static_cast<double>(tables.unitsPerEm);
    double x = 0.0;
    int previous = -1;
    for (const std::string& cluster : graphemes(text)) {
        const std::vector<uint32_t> cps = utf8ToCodepoints(cluster);
        if (cps.empty()) continue;
        const uint16_t glyph = glyphOf(tables, cps[0]);
        if (previous >= 0) {
            auto it = tables.kern.find((static_cast<uint64_t>(previous) << 16) | glyph);
            if (it != tables.kern.end()) x += it->second * scale;
        }
        for (uint32_t cp : cps) {
            if (cp == kFe0e || cp == kFe0f || cp == kZwj) continue;
            x += advanceOf(tables, glyphOf(tables, cp)) * scale;
        }
        previous = glyph;
    }
    return x;
}

std::vector<TextCluster> textPlacements(const FontTables& tables, double size,
                                        const std::string& utf8Text) {
    std::vector<TextCluster> placements;
    if (utf8Text.empty()) return placements;
    const double scale = size / static_cast<double>(tables.unitsPerEm);
    double x = 0.0;
    int previous = -1;
    for (const std::string& cluster : graphemes(utf8Text)) {
        const std::vector<uint32_t> cps = utf8ToCodepoints(cluster);
        if (cps.empty()) continue;
        const uint16_t glyph = glyphOf(tables, cps[0]);
        if (previous >= 0) {
            auto it = tables.kern.find((static_cast<uint64_t>(previous) << 16) | glyph);
            if (it != tables.kern.end()) x += it->second * scale;
        }
        placements.push_back(TextCluster{x, cluster});
        for (uint32_t cp : cps) {
            if (cp == kFe0e || cp == kFe0f || cp == kZwj) continue;
            x += advanceOf(tables, glyphOf(tables, cp)) * scale;
        }
        previous = glyph;
    }
    return placements;
}

bool fontCoversText(const FontTables& tables, const std::string& text) {
    for (uint32_t cp : utf8ToCodepoints(text)) {
        if (cp == 0x0A || cp == 0x0D || cp == 0x09) continue;
        if (tables.cmap.find(cp) == tables.cmap.end()) return false;
    }
    return true;
}

} // namespace pr