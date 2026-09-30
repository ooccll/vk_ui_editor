// index_binary.cpp — PBIX 写入器 / 读取器 / 轻量访问器
//
// 文件布局（小端）：
//   [0,80)        header（0:magic "PBIX"；4、8:保留；12:generated_at 串偏移；
//                 16:保留；24:池偏移 28:池大小 32:item 表偏移 36:item 数
//                 40:item 记录长度 44:字典偏移 48:字典条数 52:failed 偏移
//                 56:failed 条数 60:prefab_root 串偏移 64:meta 签名哈希 72:Tab 表哈希）
//   [80, ...)     字符串池（每条：u32 长度 + 字节；偏移 0 表示空串）
//   其后          各 item 的附属块（字符串数组 / 组件计数 / sprite 引用 / 指纹）
//   其后          item 定长记录数组
//   其后          sprite 全局字典
//   其后          failed 记录数组
//
// 偏移一律是「从文件起始的绝对字节偏移」，因此映射后可直接解引用。
// 字符串池先于正文构建完成（写入时先做一遍全量字符串池化），所以正文里的绝对
// 偏移在追加时即可确定，无需回填。
// 不设版本号：读写两端同源发布，格式变化直接改，不做旧数据兼容。
#include "index_binary.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {
namespace {

constexpr uint32_t kHeaderSize = 80;
constexpr uint32_t kItemRecordSize = 104;
constexpr uint32_t kSpriteEntrySize = 12;
constexpr uint32_t kFingerprintSize = 164;
constexpr uint32_t kBandSize = 24;
constexpr char kMagicBytes[4] = {'P', 'B', 'I', 'X'};
constexpr uint32_t kNoOff = 0;   // 空串/空块

inline void putU8(std::string& b, uint8_t v) { b.push_back(static_cast<char>(v)); }
inline void putU32(std::string& b, uint32_t v) { b.append(reinterpret_cast<const char*>(&v), 4); }
inline void putF64(std::string& b, double v) { b.append(reinterpret_cast<const char*>(&v), 8); }

template <typename T>
inline T readPod(const uint8_t* p) {
    T v{};
    std::memcpy(&v, p, sizeof(T));
    return v;
}

// ---------------------------------------------------------------- 写入

// 字符串池 + 全量去重。sprite 别名、组件名、tags 这类重复串在这里只留一份。
struct StringPool {
    std::string bytes;
    std::unordered_map<std::string, uint32_t> seen;

    uint32_t intern(const std::string& s) {
        if (s.empty()) return kNoOff;
        auto it = seen.find(s);
        if (it != seen.end()) return it->second;
        const uint32_t off = kHeaderSize + static_cast<uint32_t>(bytes.size());
        const uint32_t len = static_cast<uint32_t>(s.size());
        bytes.append(reinterpret_cast<const char*>(&len), 4);
        bytes.append(s);
        seen.emplace(s, off);
        return off;
    }
};

std::vector<std::string> jsonStringArray(const ordered_json& v) {
    std::vector<std::string> out;
    if (v.is_array()) {
        for (const ordered_json& e : v) {
            if (e.is_string()) out.push_back(e.get<std::string>());
        }
    }
    return out;
}

double jsonNumber(const ordered_json& v, double def = 0.0) {
    return v.is_number() ? v.get<double>() : def;
}

struct BandPlan {
    uint8_t present = 0;
    double splitRatio = 0.0;
    double sizeRatio = 0.0;
    uint32_t name = kNoOff;
};

struct ItemPlan {
    uint32_t name = kNoOff, rootName = kNoOff, path = kNoOff, relPath = kNoOff;
    uint32_t bucket = kNoOff, type = kNoOff, prefabKind = kNoOff, nodeCountOff = kNoOff;
    int nodeCount = 0;
    double sizeW = 0.0, sizeH = 0.0;
    std::vector<uint32_t> tags, tokens, keyNodes, uiTexts, uiTextTokens, tabDescs;
    std::vector<std::pair<uint32_t, int>> compCounts;
    std::vector<uint32_t> spriteRefs;       // 每 4 个一组：dict 下标, node_id, node_name, component_type
    uint32_t spriteRefCount = 0;
    // 指纹
    bool fpPresent = false;
    uint32_t fpFrameSource = kNoOff;
    double fpFrameFill = 0.0;
    double fpSideRatio[3] = {0.0, 0.0, 0.0};
    uint32_t fpSideCount[3] = {0, 0, 0};
    uint32_t fpPrimaryZone = kNoOff;
    BandPlan bands[4];
    uint32_t buttonZone = kNoOff, toggleZone = kNoOff, scrollZone = kNoOff;
    uint8_t centerContent = 0;
    uint32_t searchText = kNoOff;
    double mtime = 0.0;
};

// 第一遍：池化全部字符串并规划每条 item；同时建 sprite 全局字典
void planItems(const ordered_json& index, StringPool& pool, std::vector<ItemPlan>& plans,
               std::vector<uint32_t>& dictUuid, std::vector<uint32_t>& dictSpriteName,
               std::vector<std::vector<uint32_t>>& dictAliases) {
    std::unordered_map<std::string, uint32_t> dictIndex;   // 复合键 → 字典下标
    const ordered_json& items = pr::member(index, "items");
    if (!items.is_array()) return;
    plans.reserve(items.size());

    auto internArray = [&pool](const ordered_json& v) {
        std::vector<uint32_t> offs;
        for (const std::string& s : jsonStringArray(v)) offs.push_back(pool.intern(s));
        return offs;
    };

    for (const ordered_json& item : items) {
        ItemPlan p;
        p.name = pool.intern(pr::strOr(pr::member(item, "name"), ""));
        p.rootName = pool.intern(pr::strOr(pr::member(item, "root_name"), ""));
        p.path = pool.intern(pr::strOr(pr::member(item, "path"), ""));
        p.relPath = pool.intern(pr::strOr(pr::member(item, "rel_path"), ""));
        p.bucket = pool.intern(pr::strOr(pr::member(item, "bucket"), ""));
        p.type = pool.intern(pr::strOr(pr::member(item, "type"), ""));
        p.prefabKind = pool.intern(pr::strOr(pr::member(item, "prefab_kind"), ""));
        p.nodeCount = pr::intOr(pr::member(item, "node_count"), 0);

        const ordered_json& size = pr::member(item, "size");
        if (size.is_array() && size.size() >= 2) {
            p.sizeW = jsonNumber(size[0], 0.0);
            p.sizeH = jsonNumber(size[1], 0.0);
        }
        p.mtime = jsonNumber(pr::member(item, "mtime"), 0.0);

        p.tags = internArray(pr::member(item, "tags"));
        p.tokens = internArray(pr::member(item, "tokens"));
        p.keyNodes = internArray(pr::member(item, "key_nodes"));
        p.uiTexts = internArray(pr::member(item, "ui_texts"));
        p.uiTextTokens = internArray(pr::member(item, "ui_text_tokens"));
        p.tabDescs = internArray(pr::member(item, "tab_descs"));
        p.searchText = pool.intern(pr::strOr(pr::member(item, "search_text"), ""));

        const ordered_json& cc = pr::member(item, "component_counts");
        if (cc.is_object()) {
            for (auto it = cc.begin(); it != cc.end(); ++it) {
                p.compCounts.emplace_back(pool.intern(it.key()),
                                          pr::intOr(it.value(), 0));
            }
        }

        // sprite 引用：别名与精灵名由 uuid 唯一决定，因此整体压进全局字典，引用只留下标
        const ordered_json& refs = pr::member(item, "sprite_refs");
        if (refs.is_array()) {
            for (const ordered_json& ref : refs) {
                const std::string uuid = pr::strOr(pr::member(ref, "uuid"), "");
                const std::string spriteName = pr::strOr(pr::member(ref, "sprite_name"), "");
                const std::vector<std::string> aliases = jsonStringArray(pr::member(ref, "aliases"));
                std::string key = uuid;
                key.push_back('\x1f');
                key += spriteName;
                for (const std::string& a : aliases) {
                    key.push_back('\x1e');
                    key += a;
                }
                auto dit = dictIndex.find(key);
                uint32_t di = 0;
                if (dit == dictIndex.end()) {
                    di = static_cast<uint32_t>(dictUuid.size());
                    dictUuid.push_back(pool.intern(uuid));
                    dictSpriteName.push_back(pool.intern(spriteName));
                    std::vector<uint32_t> aliasOffs;
                    aliasOffs.reserve(aliases.size());
                    for (const std::string& a : aliases) aliasOffs.push_back(pool.intern(a));
                    dictAliases.push_back(std::move(aliasOffs));
                    dictIndex.emplace(std::move(key), di);
                } else {
                    di = dit->second;
                }
                p.spriteRefs.push_back(di);
                p.spriteRefs.push_back(pool.intern(pr::strOr(pr::member(ref, "node_id"), "")));
                p.spriteRefs.push_back(pool.intern(pr::strOr(pr::member(ref, "node_name"), "")));
                p.spriteRefs.push_back(pool.intern(pr::strOr(pr::member(ref, "component_type"), "")));
            }
            p.spriteRefCount = static_cast<uint32_t>(refs.size());
        }

        const ordered_json& fp = pr::member(item, "structure_fingerprint");
        p.fpPresent = fp.is_object() && !fp.empty();
        const ordered_json& frame = pr::member(fp, "frame");
        p.fpFrameSource = pool.intern(pr::strOr(pr::member(frame, "source"), ""));
        p.fpFrameFill = jsonNumber(pr::member(frame, "fill_ratio"), 0.0);
        const ordered_json& side = pr::member(fp, "side_content");
        const char* sideKeys[3] = {"left", "center", "right"};
        for (int i = 0; i < 3; i++) {
            const ordered_json& zone = pr::member(side, sideKeys[i]);
            p.fpSideRatio[i] = jsonNumber(pr::member(zone, "area_ratio"), 0.0);
            p.fpSideCount[i] = static_cast<uint32_t>(std::max(0, pr::intOr(pr::member(zone, "count"), 0)));
        }
        p.fpPrimaryZone = pool.intern(pr::strOr(pr::member(side, "primary_zone"), ""));
        const ordered_json& bands = pr::member(fp, "bands");
        const char* bandKeys[4] = {"left", "right", "top", "bottom"};
        for (int i = 0; i < 4; i++) {
            const ordered_json& b = pr::member(bands, bandKeys[i]);
            p.bands[i].present = pr::truthy(pr::member(b, "present")) ? 1 : 0;
            p.bands[i].splitRatio = jsonNumber(pr::member(b, "split_ratio"), 0.0);
            p.bands[i].sizeRatio = jsonNumber(pr::member(b, "size_ratio"), 0.0);
            p.bands[i].name = pool.intern(pr::strOr(pr::member(b, "name"), ""));
        }
        p.buttonZone = pool.intern(pr::strOr(pr::member(fp, "button_zone"), ""));
        p.toggleZone = pool.intern(pr::strOr(pr::member(fp, "toggle_zone"), ""));
        p.scrollZone = pool.intern(pr::strOr(pr::member(fp, "scroll_zone"), ""));
        p.centerContent = pr::truthy(pr::member(fp, "center_content")) ? 1 : 0;

        plans.push_back(std::move(p));
    }
}

// 第二遍：把字符串数组块追加到正文，返回其绝对偏移
uint32_t emitStringArray(std::string& body, uint32_t base, const std::vector<uint32_t>& offs) {
    if (offs.empty()) return kNoOff;
    const uint32_t at = base + static_cast<uint32_t>(body.size());
    putU32(body, static_cast<uint32_t>(offs.size()));
    for (uint32_t o : offs) putU32(body, o);
    return at;
}

uint32_t emitCompCounts(std::string& body, uint32_t base,
                        const std::vector<std::pair<uint32_t, int>>& counts) {
    if (counts.empty()) return kNoOff;
    const uint32_t at = base + static_cast<uint32_t>(body.size());
    putU32(body, static_cast<uint32_t>(counts.size()));
    for (const auto& kv : counts) {
        putU32(body, kv.first);
        putU32(body, static_cast<uint32_t>(kv.second));
    }
    return at;
}

uint32_t emitFingerprint(std::string& body, uint32_t base, const ItemPlan& p) {
    const uint32_t at = base + static_cast<uint32_t>(body.size());
    putU32(body, p.fpFrameSource);
    putF64(body, p.fpFrameFill);
    for (int i = 0; i < 3; i++) putF64(body, p.fpSideRatio[i]);
    for (int i = 0; i < 3; i++) putU32(body, p.fpSideCount[i]);
    putU32(body, p.fpPrimaryZone);
    for (int i = 0; i < 4; i++) {
        putU8(body, p.bands[i].present);
        putU8(body, 0); putU8(body, 0); putU8(body, 0);
        putF64(body, p.bands[i].splitRatio);
        putF64(body, p.bands[i].sizeRatio);
        putU32(body, p.bands[i].name);
    }
    putU32(body, p.buttonZone);
    putU32(body, p.toggleZone);
    putU32(body, p.scrollZone);
    putU8(body, p.centerContent);
    putU8(body, 0); putU8(body, 0); putU8(body, 0);
    return at;
}

} // namespace

bool writeBinaryIndex(const fs::path& path, const ordered_json& index, const AuxSignatures& aux,
                      const std::vector<uint32_t>& srcSizes, std::string& err) {
    StringPool pool;
    std::vector<ItemPlan> plans;
    std::vector<uint32_t> dictUuid, dictSpriteName;
    std::vector<std::vector<uint32_t>> dictAliases;

    const uint32_t rootOff = pool.intern(pr::strOr(pr::member(index, "prefab_root"), ""));
    const uint32_t generatedOff = pool.intern(pr::strOr(pr::member(index, "generated_at"), ""));
    // failed 段的字符串必须在这里就池化完：字符串池一旦再增长，正文里的绝对偏移就全部错位
    std::vector<std::pair<uint32_t, uint32_t>> failedPlan;
    {
        const ordered_json& failed = pr::member(index, "failed");
        if (failed.is_array()) {
            for (const ordered_json& f : failed) {
                failedPlan.emplace_back(pool.intern(pr::strOr(pr::member(f, "path"), "")),
                                        pool.intern(pr::strOr(pr::member(f, "error"), "")));
            }
        }
    }
    planItems(index, pool, plans, dictUuid, dictSpriteName, dictAliases);

    // 池已定稿，正文里的绝对偏移此时即可确定
    std::string body;
    std::string items;
    const uint32_t base = kHeaderSize + static_cast<uint32_t>(pool.bytes.size());
    items.reserve(plans.size() * kItemRecordSize);

    for (size_t planIdx = 0; planIdx < plans.size(); planIdx++) {
        const ItemPlan& p = plans[planIdx];
        const uint32_t tags = emitStringArray(body, base, p.tags);
        const uint32_t tokens = emitStringArray(body, base, p.tokens);
        const uint32_t keyNodes = emitStringArray(body, base, p.keyNodes);
        const uint32_t uiTexts = emitStringArray(body, base, p.uiTexts);
        const uint32_t uiTextTokens = emitStringArray(body, base, p.uiTextTokens);
        const uint32_t tabDescs = emitStringArray(body, base, p.tabDescs);
        const uint32_t compCounts = emitCompCounts(body, base, p.compCounts);
        const uint32_t fpOff = p.fpPresent ? emitFingerprint(body, base, p) : kNoOff;
        uint32_t refsOff = kNoOff;
        if (p.spriteRefCount > 0) {
            refsOff = base + static_cast<uint32_t>(body.size());
            for (uint32_t v : p.spriteRefs) putU32(body, v);
        }

        putU32(items, p.name);
        putU32(items, p.rootName);
        putU32(items, p.path);
        putU32(items, p.relPath);
        putU32(items, p.bucket);
        putU32(items, p.type);
        putU32(items, p.prefabKind);
        putU32(items, static_cast<uint32_t>(p.nodeCount));
        putF64(items, p.sizeW);
        putF64(items, p.sizeH);
        putU32(items, tags);
        putU32(items, tokens);
        putU32(items, keyNodes);
        putU32(items, uiTexts);
        putU32(items, uiTextTokens);
        putU32(items, tabDescs);
        putU32(items, compCounts);
        putU32(items, refsOff);
        putU32(items, p.spriteRefCount);
        putU32(items, fpOff);
        putU32(items, p.searchText);
        putU32(items, planIdx < srcSizes.size() ? srcSizes[planIdx] : 0u);   // 源文件字节数
        putF64(items, p.mtime);
    }

    const uint32_t itemsAbs = base + static_cast<uint32_t>(body.size());
    body += items;
    // 别名块必须先全部落盘，dictOff 才不会指向第一个别名块
    std::vector<uint32_t> dictAliasOff(dictUuid.size(), kNoOff);
    for (size_t i = 0; i < dictUuid.size(); i++) {
        dictAliasOff[i] = emitStringArray(body, base, dictAliases[i]);
    }
    const uint32_t dictOff = base + static_cast<uint32_t>(body.size());
    for (size_t i = 0; i < dictUuid.size(); i++) {
        putU32(body, dictUuid[i]);
        putU32(body, dictSpriteName[i]);
        putU32(body, dictAliasOff[i]);
    }

    const uint32_t failedOff = base + static_cast<uint32_t>(body.size());
    for (const auto& kv : failedPlan) {
        putU32(body, kv.first);
        putU32(body, kv.second);
    }
    const uint32_t failedCount = static_cast<uint32_t>(failedPlan.size());

    // 兜底：正文里的偏移都以「池已定稿」为前提，池若在序列化阶段增长则全部错位
    if (pool.bytes.size() != base - kHeaderSize) {
        err = "内部错误：序列化阶段字符串池发生增长，索引偏移会全部错位";
        return false;
    }

    std::string out;
    out.reserve(kHeaderSize + pool.bytes.size() + body.size());
    out.append(kHeaderSize, '\0');
    out += pool.bytes;
    out += body;

    auto patch = [&out](uint32_t at, uint32_t v) {
        std::memcpy(&out[at], &v, 4);
    };
    std::memcpy(&out[0], kMagicBytes, 4);
    // 偏移 4 与 8 保留不用（原先放格式版本与 schema 版本，现已取消版本号）
    patch(12, generatedOff);
    patch(24, kHeaderSize);
    patch(28, static_cast<uint32_t>(pool.bytes.size()));
    patch(32, itemsAbs);
    patch(36, static_cast<uint32_t>(plans.size()));
    patch(40, kItemRecordSize);
    patch(44, dictOff);
    patch(48, static_cast<uint32_t>(dictUuid.size()));
    patch(52, failedOff);
    patch(56, failedCount);
    patch(60, rootOff);
    std::memcpy(&out[64], &aux.metaSigHash, 8);
    std::memcpy(&out[72], &aux.tabHash, 8);

    return writeFileBin(path, out, err);
}

bool isBinaryIndex(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char head[4] = {0, 0, 0, 0};
    in.read(head, 4);
    return in.gcount() == 4 && std::memcmp(head, kMagicBytes, 4) == 0;
}

// ---------------------------------------------------------------- 读取

namespace {

// 统一的字节视图：Windows 走内存映射，其它平台回退成整文件读入堆
struct Blob {
    const uint8_t* data = nullptr;
    size_t size = 0;

    bool inRange(uint32_t off, size_t len) const {
        return data != nullptr && off <= size && len <= size - off;
    }
    std::string_view str(uint32_t off) const {
        if (off == kNoOff) return {};
        if (!inRange(off, 4)) return {};
        const uint32_t len = readPod<uint32_t>(data + off);
        if (!inRange(off + 4, len)) return {};
        return std::string_view(reinterpret_cast<const char*>(data + off + 4), len);
    }
    std::string_view raw(uint32_t off, size_t len) const {
        if (!inRange(off, len)) return {};
        return std::string_view(reinterpret_cast<const char*>(data + off), len);
    }
    uint32_t u32(uint32_t off) const { return inRange(off, 4) ? readPod<uint32_t>(data + off) : 0; }
    double f64(uint32_t off) const { return inRange(off, 8) ? readPod<double>(data + off) : 0.0; }
    uint8_t u8(uint32_t off) const { return inRange(off, 1) ? data[off] : 0; }

    // 字符串数组块 → 视图列表
    std::vector<std::string_view> strArray(uint32_t off) const {
        std::vector<std::string_view> out;
        if (off == kNoOff || !inRange(off, 4)) return out;
        const uint32_t n = readPod<uint32_t>(data + off);
        if (!inRange(off + 4, static_cast<size_t>(n) * 4)) return out;
        out.reserve(n);
        for (uint32_t i = 0; i < n; i++) out.push_back(str(readPod<uint32_t>(data + off + 4 + i * 4)));
        return out;
    }
};

ordered_json strArrayJson(const Blob& b, uint32_t off) {
    ordered_json arr = ordered_json::array();
    for (std::string_view s : b.strArray(off)) arr.push_back(std::string(s));
    return arr;
}

ordered_json fingerprintJson(const Blob& b, uint32_t off) {
    ordered_json fp = ordered_json::object();
    const char* sideKeys[3] = {"left", "center", "right"};
    const char* bandKeys[4] = {"left", "right", "top", "bottom"};
    // off == 0 表示原 JSON 里指纹是空对象；打分函数对「空指纹」有提前返回分支，
    // 所以这里必须还原成空对象而不是一组零值。
    if (off == kNoOff || !b.inRange(off, kFingerprintSize)) return fp;
    ordered_json frame = ordered_json::object();
    frame["source"] = std::string(b.str(b.u32(off + 0)));
    frame["fill_ratio"] = b.f64(off + 4);
    fp["frame"] = frame;

    ordered_json side = ordered_json::object();
    for (int i = 0; i < 3; i++) {
        ordered_json entry = ordered_json::object();
        entry["area_ratio"] = b.f64(off + 12 + i * 8);
        entry["count"] = static_cast<int>(b.u32(off + 36 + i * 4));
        side[sideKeys[i]] = entry;
    }
    side["primary_zone"] = std::string(b.str(b.u32(off + 48)));
    fp["side_content"] = side;

    ordered_json bands = ordered_json::object();
    for (int i = 0; i < 4; i++) {
        const uint32_t at = off + 52 + i * kBandSize;
        ordered_json band = ordered_json::object();
        band["present"] = b.u8(at) != 0;
        band["split_ratio"] = b.f64(at + 4);
        band["size_ratio"] = b.f64(at + 12);
        band["name"] = std::string(b.str(b.u32(at + 20)));
        bands[bandKeys[i]] = band;
    }
    fp["bands"] = bands;
    fp["button_zone"] = std::string(b.str(b.u32(off + 148)));
    fp["toggle_zone"] = std::string(b.str(b.u32(off + 152)));
    fp["scroll_zone"] = std::string(b.str(b.u32(off + 156)));
    fp["center_content"] = b.u8(off + 160) != 0;
    return fp;
}

// 与 JSON 索引中 fingerprint 缺省一致的空对象
ordered_json spriteRefJson(const Blob& b, uint32_t dictOff, uint32_t dictCount,
                           uint32_t refOff) {
    ordered_json ref = ordered_json::object();
    const uint32_t di = b.u32(refOff + 0);
    const bool dictOk = di < dictCount;
    ref["uuid"] = dictOk ? std::string(b.str(b.u32(dictOff + di * kSpriteEntrySize + 0))) : std::string();
    ref["node_id"] = std::string(b.str(b.u32(refOff + 4)));
    ref["node_name"] = std::string(b.str(b.u32(refOff + 8)));
    ref["component_type"] = std::string(b.str(b.u32(refOff + 12)));
    ref["sprite_name"] = dictOk ? std::string(b.str(b.u32(dictOff + di * kSpriteEntrySize + 4))) : std::string();
    ordered_json aliases = ordered_json::array();
    if (dictOk) aliases = strArrayJson(b, b.u32(dictOff + di * kSpriteEntrySize + 8));
    ref["aliases"] = aliases;
    return ref;
}

// 物化单条 item 为 schema v9 形状的 JSON（字段顺序与原构建保持一致）
ordered_json materializeItem(const Blob& b, uint32_t itemsOff, uint32_t itemRecSize, uint32_t i,
                             uint32_t dictOff, uint32_t dictCount) {
    {
        const uint32_t at = itemsOff + i * itemRecSize;
        ordered_json item = ordered_json::object();
        item["name"] = std::string(b.str(b.u32(at + 0)));
        item["root_name"] = std::string(b.str(b.u32(at + 4)));
        item["path"] = std::string(b.str(b.u32(at + 8)));
        item["rel_path"] = std::string(b.str(b.u32(at + 12)));
        item["bucket"] = std::string(b.str(b.u32(at + 16)));
        item["type"] = std::string(b.str(b.u32(at + 20)));
        item["prefab_kind"] = std::string(b.str(b.u32(at + 24)));
        item["size"] = ordered_json::array({b.f64(at + 32), b.f64(at + 40)});
        item["node_count"] = static_cast<int>(b.u32(at + 28));

        ordered_json cc = ordered_json::object();
        const uint32_t ccOff = b.u32(at + 72);
        if (ccOff != kNoOff && b.inRange(ccOff, 4)) {
            const uint32_t n = b.u32(ccOff);
            for (uint32_t k = 0; k < n; k++) {
                cc[std::string(b.str(b.u32(ccOff + 4 + k * 8)))] =
                    static_cast<int>(b.u32(ccOff + 8 + k * 8));
            }
        }
        item["component_counts"] = std::move(cc);
        item["tags"] = strArrayJson(b, b.u32(at + 48));
        item["tokens"] = strArrayJson(b, b.u32(at + 52));
        item["key_nodes"] = strArrayJson(b, b.u32(at + 56));
        item["ui_texts"] = strArrayJson(b, b.u32(at + 60));
        item["ui_text_tokens"] = strArrayJson(b, b.u32(at + 64));
        item["tab_descs"] = strArrayJson(b, b.u32(at + 68));

        ordered_json refs = ordered_json::array();
        const uint32_t refOff = b.u32(at + 76);
        const uint32_t refCount = b.u32(at + 80);
        for (uint32_t k = 0; k < refCount; k++) {
            refs.push_back(spriteRefJson(b, dictOff, dictCount, refOff + k * 16));
        }
        item["sprite_refs"] = std::move(refs);

        item["structure_fingerprint"] = fingerprintJson(b, b.u32(at + 84));
        item["search_text"] = std::string(b.str(b.u32(at + 88)));
        item["mtime"] = b.f64(at + 96);
        return item;
    }
}

} // namespace

bool readBinaryIndex(const fs::path& path, ordered_json& out, std::string& err) {
    BinaryIndex idx;
    if (!idx.open(path, err)) return false;
    const Blob b{idx.bytes(), idx.byteSize()};

    const uint32_t itemCount = b.u32(36);
    const uint32_t itemRecSize = b.u32(40);
    const uint32_t itemsOff = b.u32(32);
    const uint32_t dictOff = b.u32(44);
    const uint32_t dictCount = b.u32(48);
    const uint32_t failedOff = b.u32(52);
    const uint32_t failedCount = b.u32(56);

    out = ordered_json::object();
    out["generated_at"] = std::string(b.str(b.u32(12)));
    out["prefab_root"] = std::string(b.str(b.u32(60)));
    out["total_prefabs"] = static_cast<int>(itemCount);

    ordered_json failedArr = ordered_json::array();
    for (uint32_t i = 0; i < failedCount; i++) {
        const uint32_t at = failedOff + i * 8;
        ordered_json f = ordered_json::object();
        f["path"] = std::string(b.str(b.u32(at + 0)));
        f["error"] = std::string(b.str(b.u32(at + 4)));
        failedArr.push_back(std::move(f));
    }
    out["failed_count"] = static_cast<int>(failedCount);
    out["failed"] = std::move(failedArr);

    ordered_json items = ordered_json::array();
    for (uint32_t i = 0; i < itemCount; i++) {
        items.push_back(materializeItem(b, itemsOff, itemRecSize, i, dictOff, dictCount));
    }
    out["items"] = std::move(items);
    idx.close();
    return true;
}

// ---------------------------------------------------------------- 轻量访问器

BinaryIndex::~BinaryIndex() { close(); }

bool BinaryIndex::open(const fs::path& path, std::string& err) {
    close();
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        err = "索引文件不存在: " + path.u8string();
        return false;
    }
#ifdef _WIN32
    const HANDLE fh = CreateFileW(path.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fh == INVALID_HANDLE_VALUE) {
        err = "无法打开索引文件: " + path.u8string();
        return false;
    }
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(fh, &li) || li.QuadPart <= 0) {
        CloseHandle(fh);
        err = "索引文件为空或无法取大小: " + path.u8string();
        return false;
    }
    const HANDLE mh = CreateFileMappingW(fh, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (mh == nullptr) {
        CloseHandle(fh);
        err = "内存映射失败: " + path.u8string();
        return false;
    }
    void* view = MapViewOfFile(mh, FILE_MAP_READ, 0, 0, 0);
    if (view == nullptr) {
        CloseHandle(mh);
        CloseHandle(fh);
        err = "映射视图失败: " + path.u8string();
        return false;
    }
    fileHandle_ = fh;
    mapHandle_ = mh;
    data_ = static_cast<const uint8_t*>(view);
    size_ = static_cast<size_t>(li.QuadPart);
#else
    std::string raw;
    if (!readFileBin(path, raw, err)) return false;
    fallback_ = std::move(raw);
    data_ = reinterpret_cast<const uint8_t*>(fallback_.data());
    size_ = fallback_.size();
#endif

    if (size_ < kHeaderSize || std::memcmp(data_, kMagicBytes, 4) != 0) {
        err = "不是 PBIX 索引文件: " + path.u8string();
        close();
        return false;
    }
    const Blob b{data_, size_};
    itemCount_ = b.u32(36);
    itemRecordSize_ = b.u32(40);
    itemsOff_ = b.u32(32);
    if (itemRecordSize_ != kItemRecordSize
        || !b.inRange(itemsOff_, static_cast<size_t>(itemCount_) * itemRecordSize_)) {
        err = "PBIX 索引结构损坏: " + path.u8string();
        close();
        return false;
    }
    prefabRoot_ = b.str(b.u32(60));
    headerOk_ = true;
    return true;
}

void BinaryIndex::close() {
#ifdef _WIN32
    if (data_ != nullptr && mapHandle_ != nullptr) UnmapViewOfFile(const_cast<uint8_t*>(data_));
    if (mapHandle_ != nullptr) CloseHandle(static_cast<HANDLE>(mapHandle_));
    if (fileHandle_ != nullptr) CloseHandle(static_cast<HANDLE>(fileHandle_));
#endif
    data_ = nullptr;
    size_ = 0;
    fallback_.clear();
    fallback_.shrink_to_fit();
    fileHandle_ = nullptr;
    mapHandle_ = nullptr;
    headerOk_ = false;
    itemCount_ = 0;
    itemRecordSize_ = 0;
    itemsOff_ = 0;
    prefabRoot_ = {};
}

std::string_view BinaryIndex::relPath(size_t i) const {
    if (!headerOk_ || i >= itemCount_) return {};
    const Blob b{data_, size_};
    return b.str(b.u32(itemsOff_ + static_cast<uint32_t>(i) * itemRecordSize_ + 12));
}

std::vector<std::string_view> BinaryIndex::tabDescs(size_t i) const {
    if (!headerOk_ || i >= itemCount_) return {};
    const Blob b{data_, size_};
    return b.strArray(b.u32(itemsOff_ + static_cast<uint32_t>(i) * itemRecordSize_ + 68));
}

AuxSignatures BinaryIndex::aux() const {
    AuxSignatures a;
    if (!headerOk_ || size_ < kHeaderSize) return a;
    std::memcpy(&a.metaSigHash, data_ + 64, 8);
    std::memcpy(&a.tabHash, data_ + 72, 8);
    return a;
}

double BinaryIndex::mtime(size_t i) const {
    if (!headerOk_ || i >= itemCount_) return 0.0;
    const Blob b{data_, size_};
    return b.f64(itemsOff_ + static_cast<uint32_t>(i) * itemRecordSize_ + 96);
}

uint32_t BinaryIndex::srcSize(size_t i) const {
    if (!headerOk_ || i >= itemCount_) return 0;
    const Blob b{data_, size_};
    return b.u32(itemsOff_ + static_cast<uint32_t>(i) * itemRecordSize_ + 92);
}

std::string_view BinaryIndex::generatedAt() const {
    if (!headerOk_ || size_ < kHeaderSize) return {};
    const Blob b{data_, size_};
    return b.str(b.u32(12));
}

bool BinaryIndex::itemJson(size_t i, ordered_json& out) const {
    if (!headerOk_ || i >= itemCount_) return false;
    const Blob b{data_, size_};
    out = materializeItem(b, itemsOff_, itemRecordSize_, static_cast<uint32_t>(i), b.u32(44), b.u32(48));
    return true;
}

} // namespace pr