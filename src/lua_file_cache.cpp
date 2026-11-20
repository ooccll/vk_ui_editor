#include "lua_file_cache.h"
#include "prof.h"

#include <fstream>
#include <optional>

namespace pr {
namespace {

// 与原 Lua 分析器和 prefab 映射表一致：无效的 UTF-8 字节替换为 U+FFFD。
std::string decodeUtf8Replace(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    size_t i = 0;
    const size_t n = raw.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x80) { out.push_back(raw[i]); i++; continue; }
        int extra = 0;
        if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        bool ok = extra > 0 && i + static_cast<size_t>(extra) < n;
        if (ok) {
            for (int k = 1; k <= extra; k++) {
                if ((static_cast<unsigned char>(raw[i + k]) & 0xC0) != 0x80) { ok = false; break; }
            }
        }
        if (!ok) { out += "\xEF\xBF\xBD"; i++; continue; }
        out.append(raw, i, static_cast<size_t>(extra) + 1);
        i += static_cast<size_t>(extra) + 1;
    }
    return out;
}

} // namespace

const std::string* cachedLuaSource(const std::filesystem::path& path) {
    struct Entry {
        std::mutex mutex;
        std::optional<std::string> content;
    };
    static LuaFileCache<Entry> sources;
    auto* slot = sources.entryFor(path);
    if (!slot) return nullptr;
    auto& entry = slot->second;
    std::lock_guard<std::mutex> lock(entry.mutex);
    if (!entry.content) {
        std::ifstream in(slot->first, std::ios::binary);
        if (!in) return nullptr;
        std::string raw;
        char block[16384];
        while (in.read(block, sizeof(block))) raw.append(block, sizeof(block));
        if (in.bad() || !in.eof()) return nullptr;
        raw.append(block, static_cast<size_t>(in.gcount()));
        entry.content = decodeUtf8Replace(raw);
        if (profEnabled()) std::fprintf(stderr, "[lua-cache] read %s\n", slot->first.u8string().c_str());
    }
    return &*entry.content;
}

} // namespace pr
