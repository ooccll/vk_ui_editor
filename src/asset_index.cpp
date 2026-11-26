// asset_index.cpp — UUID → 资源索引（对应 uuid_index.py 与 core.detect_paths）
#include "asset_index.h"
#include "json_util.h"
#include "prof.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <future>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {

namespace {

constexpr char kAssetCacheMagic[4] = {'A', 'I', 'X', 'C'};
// 缓存里的字段集合一旦变化就必须 +1：旧文件按格式不符丢弃，重建即可。
constexpr uint32_t kAssetCacheFormat = 1;
// 单份缓存的条目上限，防损坏文件诱导巨额分配
constexpr uint32_t kAssetCacheMaxEntries = 4u * 1024u * 1024u;

std::string toLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string withSlashes(std::string s) {
    for (auto& c : s) if (c == '\\') c = '/';
    return s;
}
std::string pathUtf8(const fs::path& path) {
#ifdef _WIN32
    const auto wide = path.wstring();
    if (wide.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), size, nullptr, nullptr);
    return out;
#else
    return path.generic_string();
#endif
}

std::string pathKey(const fs::path& path) {
#ifdef _WIN32
    auto wide = path.lexically_normal().generic_wstring();
    if (!wide.empty()) CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
    return fs::path(wide).generic_u8string();
#else
    return path.lexically_normal().generic_u8string();
#endif
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size()
        && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

double metaNumber(const ordered_json& o, const char* key, double def) {
    return numOr(member(o, key), def);
}

bool jsonFile(const std::string& path, ordered_json& out) {
    std::string raw, err;
    if (!readFileBin(u8path(path), raw, err)) return false;
    try {
        out = ordered_json::parse(raw);
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

bool hasPrefabDirectory(const fs::path& project) {
    std::error_code ec;
    return fs::is_directory(project / "assets" / "Prefab", ec);
}

fs::path selectedCreatorProject(const fs::path& directory) {
    if (hasPrefabDirectory(directory)) return directory;
    if (toLower(directory.filename().u8string()) != "cocoscreator") return {};
    const auto hd = directory / "project_hd";
    if (hasPrefabDirectory(hd) && !hdProjectRoot(hd.u8string()).empty()) return hd;
    return {};
}

// ---------------- 磁盘缓存（AIXC）----------------
//
// 每次进程启动都要扫描并解析数千个 .meta 才能建好 uuid → 资源索引（实测约 0.4~0.6s），
// 而这份索引完全由这些 .meta 的内容与兄弟文件的存在性决定。于是把它序列化成边车文件，
// 用「源文件 (路径, 大小, 修改时间) 集合」的哈希做失效判据：命中时只花一次目录遍历，
// 不再打开任何一个 .meta。
//
// 落点在用户级数据目录（userDataDir），不放在 exe 旁边——exe 是可单独分发的文件，
// 不该在运行期自动产生任何附属文件。取不到用户目录时直接禁用缓存（纯内存索引）。

void fnv1a(uint64_t& h, const void* data, size_t n) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
}

std::string hex16(uint64_t v) {
    static const char* kHex = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 0; i < 16; i++) out[15 - i] = kHex[(v >> (i * 4)) & 0xF];
    return out;
}

// 索引实际消费的文件类型：.meta 本身，以及 .meta 指向的兄弟资源（存在性参与判定）。
// .prefab 不在其中，所以编辑 prefab 不会误判缓存失效。
// 后缀按大小写不敏感就地比较，免去逐文件 toLower/子串分配（签名扫描的热路径）。
bool sourceEverIncluded(const std::string& name) {
    static const char* kSuffixes[] = {".meta", ".png", ".plist", ".ttf", ".ttc", ".otf", ".fnt"};
    for (const char* s : kSuffixes) {
        const size_t n = std::strlen(s);
        if (name.size() < n) continue;
        const size_t off = name.size() - n;
        bool match = true;
        for (size_t i = 0; i < n; i++) {
            char a = name[off + i];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (a != s[i]) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}

uint64_t mix64(uint64_t v) {
    v += 0x9E3779B97F4A7C15ull;
    v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9ull;
    v = (v ^ (v >> 27)) * 0x94D049BB133111EBull;
    return v ^ (v >> 31);
}

// 源文件签名：(路径, 大小, 修改时间) 逐项哈希后按与顺序无关的方式累加——省掉整表排序，
// 路径天然唯一，不会互相抵消。任一项变化（新增/删除/改写）都会让签名变动。
void visitHdAssetEntries(const ProjectPaths& paths,
                         const std::function<void(const fs::path&, const fs::directory_entry&)>& visit);

uint64_t computeAssetSourceSignature(const ProjectPaths& paths) {
    ProfScope _p("AssetIndex.sourceSignature");
    uint64_t total = 0;
    const auto include = [&total](const fs::directory_entry& entry) {
        if (!sourceEverIncluded(entry.path().filename().u8string())) return;
        std::error_code ec;
        const uint64_t size = entry.file_size(ec);
        if (ec) return;
        const uint64_t mtime = static_cast<uint64_t>(entry.last_write_time(ec).time_since_epoch().count());
        if (ec) return;
        const std::string full = entry.path().u8string();
        uint64_t h = 1469598103934665603ull;
        fnv1a(h, full.data(), full.size());
        fnv1a(h, &size, sizeof(size));
        fnv1a(h, &mtime, sizeof(mtime));
        total ^= mix64(h);
    };
    if (paths.isHd) {
        visitHdAssetEntries(paths, [&](const fs::path&, const fs::directory_entry& entry) { include(entry); });
        return mix64(total);
    }
    const auto collect = [&include](const std::string& root) {
        std::error_code ec;
        if (root.empty() || !fs::is_directory(u8path(root), ec)) return;
        for (fs::recursive_directory_iterator it(u8path(root), ec), end; it != end;
             it.increment(ec)) {
            if (ec) break;
            if (it->is_regular_file(ec)) include(*it);
        }
    };
    collect(paths.assetsRoot);
    collect(paths.atlasRoot);
    collect(paths.textureRoot);
    return mix64(total);
}

std::string assetCachePath(const std::string& key) {
    const std::string dir = userDataDir();
    if (dir.empty()) return std::string();   // 取不到用户目录：不落盘，走纯内存索引
    uint64_t h = 1469598103934665603ull;
    fnv1a(h, key.data(), key.size());
    return dir + "/asset_index_" + hex16(h) + ".bin";
}

void putU32(std::string& out, uint32_t v) {
    out.append(reinterpret_cast<const char*>(&v), sizeof(v));
}
void putU64(std::string& out, uint64_t v) {
    out.append(reinterpret_cast<const char*>(&v), sizeof(v));
}
void putStr(std::string& out, const std::string& s) {
    putU32(out, static_cast<uint32_t>(s.size()));
    out.append(s);
}

struct Reader {
    const char* p = nullptr;
    size_t n = 0;
    size_t off = 0;
    bool ok = true;

    bool need(size_t k) {
        if (!ok || off > n || k > n - off) { ok = false; return false; }
        return true;
    }
    // 收尾校验：游标正好走到末尾才算完整读完
    bool atEnd() const { return ok && off == n; }
    uint32_t u32() {
        if (!need(4)) return 0;
        uint32_t v = 0;
        std::memcpy(&v, p + off, 4);
        off += 4;
        return v;
    }
    uint64_t u64() {
        if (!need(8)) return 0;
        uint64_t v = 0;
        std::memcpy(&v, p + off, 8);
        off += 8;
        return v;
    }
    double f64() {
        if (!need(8)) return 0.0;
        double v = 0.0;
        std::memcpy(&v, p + off, 8);
        off += 8;
        return v;
    }
    uint8_t u8() {
        if (!need(1)) return 0;
        return static_cast<uint8_t>(p[off++]);
    }
    std::string str() {
        const uint32_t k = u32();
        if (!ok || !need(k)) { ok = false; return std::string(); }
        std::string s(p + off, k);
        off += k;
        return s;
    }
};

} // namespace

ProjectPaths detectProjectPaths(const std::string& path) {
    ProjectPaths paths;
    if (path.empty()) return paths;
    std::error_code ec;
    auto absolute = fs::absolute(u8path(path), ec).lexically_normal();
    if (ec) return paths;
    if (absolute.has_relative_path() && absolute.filename().empty()) absolute = absolute.parent_path();
    auto project = selectedCreatorProject(absolute);
    if (!project.empty()) {
        const auto canonical = fs::weakly_canonical(project, ec);
        if (!ec) project = canonical;
    }
    const auto hd = hdProjectRoot(project.empty() ? absolute.u8string() : project.u8string());
    if (!hd.empty()) {
        project = u8path(hd);
        paths.isHd = true;
        paths.productUiRoot = hdProductUiRoot(hd);
    } else if (project.empty()) {
        // Legacy callers can use a loose prefab outside a Creator project.
        for (auto current = absolute; !current.empty() && current != current.root_path(); current = current.parent_path()) {
            if (toLower(current.filename().u8string()) != "assets") continue;
            if (hasPrefabDirectory(current.parent_path())) {
                project = current.parent_path();
                break;
            }
        }
        if (project.empty()) project = absolute.parent_path().parent_path().parent_path();
    }
    const auto assets = project / "assets";
    paths.projectRoot = pathUtf8(project);
    paths.assetsRoot = pathUtf8(assets);
    paths.prefabRoot = pathUtf8(assets / "Prefab");
    paths.fontRoot = pathUtf8(assets / "Fonts");
    if (paths.isHd) {
        paths.atlasRoot = pathUtf8(assets / "UIAtlas");
        paths.textureRoot = pathUtf8(assets / "Texture");
    } else {
        const auto clientMui = clientMuiForProject(project);
        paths.clientMui = pathUtf8(clientMui);
        paths.atlasRoot = pathUtf8(clientMui / "UIAtlas2");
        paths.textureRoot = pathUtf8(clientMui / "Texture");
    }
    return paths;
}

std::string resolvePrefabDirectory(const std::string& directory) {
    if (directory.empty()) return {};
    auto input = u8path(directory).lexically_normal();
    if (input.has_relative_path() && input.filename().empty()) input = input.parent_path();
    const auto project = selectedCreatorProject(input);
    if (!project.empty()) return pathUtf8(project / "assets" / "Prefab");
    if (toLower(input.extension().u8string()) == ".prefab") {
        const auto hd = hdProjectRoot(input.u8string());
        if (!hd.empty() && hasPrefabDirectory(u8path(hd))) return pathUtf8(u8path(hd) / "assets" / "Prefab");
    }
    return directory;
}

std::vector<fs::path> projectAssetRoots(const ProjectPaths& paths) {
    std::vector<fs::path> roots;
    std::set<std::string> seen;
    for (const auto* path : {&paths.assetsRoot, &paths.atlasRoot, &paths.textureRoot, &paths.fontRoot}) {
        if (path->empty()) continue;
        std::error_code ec;
        auto root = fs::canonical(u8path(*path), ec);
        if (ec || !fs::is_directory(root, ec)) continue;
        if (seen.insert(pathKey(root)).second) roots.push_back(std::move(root));
    }
    return roots;
}

namespace {

void visitHdAssetEntries(const ProjectPaths& paths,
                         const std::function<void(const fs::path&, const fs::directory_entry&)>& visit) {
    const auto roots = projectAssetRoots(paths);
    // The explicit mounts are traversed from their real path. Prune aliases and any
    // other nested directory reparse points before recursion, even on Windows junctions.
    std::set<std::string> explicitRoots;
    for (const auto& root : roots) explicitRoots.insert(pathKey(root));
    for (const auto* mount : {&paths.atlasRoot, &paths.textureRoot, &paths.fontRoot}) {
        if (!mount->empty()) explicitRoots.insert(pathKey(u8path(*mount)));
    }
    for (const auto& root : roots) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            if (it->is_directory(ec)) {
#ifdef _WIN32
                const DWORD attributes = GetFileAttributesW(it->path().c_str());
                const bool linked = attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
                const bool linked = it->is_symlink(ec);
#endif
                if (linked || explicitRoots.count(pathKey(it->path()))) it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file(ec)) visit(root, *it);
        }
    }
}

} // namespace

void visitHdAssetFiles(const ProjectPaths& paths,
                       const std::function<void(const fs::path& root, const fs::path& file)>& visit) {
    visitHdAssetEntries(paths, [&](const fs::path& root, const fs::directory_entry& entry) {
        visit(root, entry.path());
    });
}

void AssetIndex::scanDir(const std::string& root, const std::string& suffix,
                         std::vector<std::string>& out) const {
    std::error_code ec;
    if (root.empty() || !fs::is_directory(u8path(root), ec)) return;
    for (fs::recursive_directory_iterator it(u8path(root), ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file(ec)) continue;
        const std::string name = toLower(it->path().filename().u8string());
        if (endsWith(name, suffix)) out.push_back(it->path().u8string());
    }
}

void AssetIndex::cacheSpriteSubMetas(const ordered_json& subMetas,
                                     const std::string& resourcePath) {
    if (!subMetas.is_object()) return;
    for (auto it = subMetas.begin(); it != subMetas.end(); ++it) {
        const ordered_json& sub = it.value();
        if (!sub.is_object()) continue;
        const std::string uuid = strOr(member(sub, "uuid"), "");
        if (uuid.empty()) continue;
        Entry entry;
        entry.isSprite = true;
        entry.sprite.plist = resourcePath;
        entry.sprite.sprite = it.key();
        entry.sprite.width = metaNumber(sub, "width", 0.0);
        entry.sprite.height = metaNumber(sub, "height", 0.0);
        entry.sprite.rawWidth = metaNumber(sub, "rawWidth", entry.sprite.width);
        entry.sprite.rawHeight = metaNumber(sub, "rawHeight", entry.sprite.height);
        entry.sprite.trimX = metaNumber(sub, "trimX", 0.0);
        entry.sprite.trimY = metaNumber(sub, "trimY", 0.0);
        entry.sprite.offsetX = metaNumber(sub, "offsetX", 0.0);
        entry.sprite.offsetY = metaNumber(sub, "offsetY", 0.0);
        entry.sprite.borderTop = metaNumber(sub, "borderTop", 0.0);
        entry.sprite.borderBottom = metaNumber(sub, "borderBottom", 0.0);
        entry.sprite.borderLeft = metaNumber(sub, "borderLeft", 0.0);
        entry.sprite.borderRight = metaNumber(sub, "borderRight", 0.0);
        entry.sprite.rotated = truthy(member(sub, "rotated"));
        entry.sprite.rawTextureUuid = strOr(member(sub, "rawTextureUuid"), "");
        entries_[uuid] = std::move(entry);
    }
}

void AssetIndex::parsePlistMeta(const std::string& metaPath) {
    ordered_json meta;
    if (!jsonFile(metaPath, meta)) return;
    const std::string plistPath = metaPath.substr(0, metaPath.size() - 5);   // 去掉 .meta

    const std::string atlasUuid = strOr(member(meta, "uuid"), "");
    if (!atlasUuid.empty()) {
        Entry entry;
        entry.path = plistPath;
        entries_[atlasUuid] = std::move(entry);
    }
    const std::string textureUuid = strOr(member(meta, "rawTextureUuid"), "");
    if (!textureUuid.empty()) {
        std::string pngPath = plistPath;
        const size_t dot = pngPath.find_last_of('.');
        if (dot != std::string::npos) pngPath = pngPath.substr(0, dot);
        pngPath += ".png";
        std::error_code ec;
        if (fs::is_regular_file(u8path(pngPath), ec)) {
            Entry entry;
            entry.path = pngPath;
            entries_[textureUuid] = std::move(entry);
        }
    }
    cacheSpriteSubMetas(member(meta, "subMetas"), plistPath);
}

void AssetIndex::parseTextureMeta(const std::string& metaPath) {
    ordered_json meta;
    if (!jsonFile(metaPath, meta)) return;
    std::string importer = strOr(member(meta, "importer"), "");
    importer = toLower(importer);
    while (!importer.empty() && std::isspace(static_cast<unsigned char>(importer.front())))
        importer.erase(importer.begin());
    while (!importer.empty() && std::isspace(static_cast<unsigned char>(importer.back())))
        importer.pop_back();
    if (importer != "texture") return;

    const std::string pngPath = metaPath.substr(0, metaPath.size() - 5);
    std::error_code ec;
    if (!fs::is_regular_file(u8path(pngPath), ec)) return;

    const std::string textureUuid = strOr(member(meta, "uuid"), "");
    if (!textureUuid.empty()) {
        Entry entry;
        entry.path = pngPath;
        entries_[textureUuid] = std::move(entry);
    }
    cacheSpriteSubMetas(member(meta, "subMetas"), pngPath);
}

void AssetIndex::build(const ProjectPaths& paths) {
    ProfScope _pBuild("AssetIndex::build");
    paths_ = paths;
    const auto& assetsDir = paths.assetsRoot;

    // 一次遍历 assets，按参考实现的处理顺序分三类消费
    std::vector<std::string> fontMetas, plistMetasFromAssets, pngMetasFromAssets;
    const auto collectMeta = [&](const fs::path& file) {
        const std::string name = toLower(file.filename().u8string());
        if (endsWith(name, ".ttf.meta") || endsWith(name, ".ttc.meta")
            || endsWith(name, ".otf.meta") || endsWith(name, ".fnt.meta")) {
            fontMetas.push_back(file.u8string());
        } else if (endsWith(name, ".plist.meta")) {
            plistMetasFromAssets.push_back(file.u8string());
        } else if (endsWith(name, ".png.meta")) {
            pngMetasFromAssets.push_back(file.u8string());
        }
    };
    std::error_code ec;
    {
        ProfScope _p("AssetIndex.scan(assets)");
        if (paths.isHd) {
            visitHdAssetFiles(paths, [&](const fs::path&, const fs::path& file) { collectMeta(file); });
        } else if (fs::is_directory(u8path(assetsDir), ec)) {
            for (fs::recursive_directory_iterator it(u8path(assetsDir), ec), end; it != end;
                 it.increment(ec)) {
                if (ec) break;
                if (it->is_regular_file(ec)) collectMeta(it->path());
            }
        }
    }

    // 1) 字体：uuid → 字体文件（参考实现用 os.walk 单独一遍）
    {
        ProfScope _p("AssetIndex.fonts");
        for (const std::string& metaPath : fontMetas) {
            ordered_json meta;
            if (!jsonFile(metaPath, meta)) continue;
            const std::string uuid = strOr(member(meta, "uuid"), "");
            if (uuid.empty()) continue;
            const std::string fontPath = metaPath.substr(0, metaPath.size() - 5);
            if (!fs::is_regular_file(u8path(fontPath), ec)) continue;
            Entry entry;
            entry.path = fontPath;
            entries_[uuid] = std::move(entry);
        }
    }
    // 2) assets 下的 .plist.meta
    {
        ProfScope _p("AssetIndex.plist(assets)");
        for (const std::string& metaPath : plistMetasFromAssets) parsePlistMeta(metaPath);
    }
    // 3) 图集目录下的 .plist.meta
    std::vector<std::string> plistMetasFromAtlas;
    if (!paths.isHd) {
        ProfScope _p("AssetIndex.plist(atlas scan+parse)");
        scanDir(paths.atlasRoot, ".plist.meta", plistMetasFromAtlas);
        for (const std::string& metaPath : plistMetasFromAtlas) parsePlistMeta(metaPath);
    }
    // 4) assets 下的 .png.meta
    {
        ProfScope _p("AssetIndex.png(assets)");
        for (const std::string& metaPath : pngMetasFromAssets) parseTextureMeta(metaPath);
    }
    // 5) 贴图目录下的 .png.meta
    if (!paths.isHd) {
        ProfScope _p("AssetIndex.png(texture scan+parse)");
        std::vector<std::string> pngMetasFromTexture;
        scanDir(paths.textureRoot, ".png.meta", pngMetasFromTexture);
        for (const std::string& metaPath : pngMetasFromTexture) parseTextureMeta(metaPath);
    }
}

// 序列化 entries_：头部 magic/格式/签名/条目数，随后逐条定长+变长字段。
void AssetIndex::saveCache(const std::string& cachePath, uint64_t signature) const {
    std::string out;
    out.reserve(entries_.size() * 48);
    out.append(kAssetCacheMagic, 4);
    putU32(out, kAssetCacheFormat);
    putU64(out, signature);
    putU32(out, static_cast<uint32_t>(entries_.size()));   // 上限由读取端兜底
    for (const auto& kv : entries_) {
        putStr(out, kv.first);
        const Entry& e = kv.second;
        out.push_back(e.isSprite ? 1 : 0);
        putStr(out, e.path);
        if (!e.isSprite) continue;
        putStr(out, e.sprite.plist);
        putStr(out, e.sprite.sprite);
        const double nums[12] = {e.sprite.width,      e.sprite.height,     e.sprite.rawWidth,
                                 e.sprite.rawHeight,  e.sprite.trimX,      e.sprite.trimY,
                                 e.sprite.offsetX,    e.sprite.offsetY,    e.sprite.borderTop,
                                 e.sprite.borderBottom, e.sprite.borderLeft, e.sprite.borderRight};
        out.append(reinterpret_cast<const char*>(nums), sizeof(nums));
        out.push_back(e.sprite.rotated ? 1 : 0);
        putStr(out, e.sprite.rawTextureUuid);
    }
    std::string err;
    writeFileBin(u8path(cachePath), out, err);   // 原子替换，其他进程只能读到完整的快照。
}

bool AssetIndex::loadCache(const std::string& cachePath, const uint64_t* expectedSignature) {
    std::string raw, err;
    if (!readFileBin(u8path(cachePath), raw, err)) {
        if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: read %s (%s)\n", cachePath.c_str(), err.c_str());
        return false;
    }
    if (raw.size() < 20 || std::memcmp(raw.data(), kAssetCacheMagic, 4) != 0) {
        if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: header size=%zu\n", raw.size());
        return false;
    }
    Reader r{raw.data(), raw.size(), /*off=*/4, true};   // magic 已用 memcmp 校验
    const uint32_t fmt = r.u32();
    const uint64_t sig = r.u64();
    if (fmt != kAssetCacheFormat) {
        if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: fmt=%u\n", fmt);
        return false;
    }
    if (expectedSignature && sig != *expectedSignature) {
        if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: sig %llu != %llu\n",
                                        (unsigned long long)sig, (unsigned long long)*expectedSignature);
        return false;
    }
    const uint32_t count = r.u32();
    if (!r.ok || count > kAssetCacheMaxEntries) {
        if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: count=%u ok=%d\n", count, (int)r.ok);
        return false;
    }
    std::map<std::string, Entry> loaded;
    for (uint32_t i = 0; i < count; i++) {
        Entry e;
        std::string uuid = r.str();
        const auto type = r.u8();
        if (type > 1) return false;
        e.isSprite = type == 1;
        e.path = r.str();
        if (e.isSprite) {
            e.sprite.plist = r.str();
            e.sprite.sprite = r.str();
            double nums[12];
            for (double& v : nums) v = r.f64();
            e.sprite.width = nums[0];
            e.sprite.height = nums[1];
            e.sprite.rawWidth = nums[2];
            e.sprite.rawHeight = nums[3];
            e.sprite.trimX = nums[4];
            e.sprite.trimY = nums[5];
            e.sprite.offsetX = nums[6];
            e.sprite.offsetY = nums[7];
            e.sprite.borderTop = nums[8];
            e.sprite.borderBottom = nums[9];
            e.sprite.borderLeft = nums[10];
            e.sprite.borderRight = nums[11];
            const auto rotated = r.u8();
            if (rotated > 1) return false;
            e.sprite.rotated = rotated == 1;
            e.sprite.rawTextureUuid = r.str();
        }
        if (!r.ok || uuid.empty()) {
            if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: entry %u ok=%d uuidEmpty=%d off=%zu/%zu\n",
                                            i, (int)r.ok, (int)uuid.empty(), r.off, r.n);
            return false;
        }
        if (!loaded.emplace(std::move(uuid), std::move(e)).second) return false;
    }
    if (!r.atEnd()) {
        if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: tail off=%zu/%zu\n", r.off, r.n);
        return false;
    }
    entries_ = std::move(loaded);
    sourceSignature_ = sig;
    return true;
}

// 全局锁只保护请求登记。首个调用者在自己的线程构建，同项目调用者共享结果；
// 不创建脱离调用方生命周期的线程，也不在映射锁内探测目录、读盘或等待任务。
struct AssetIndexRequest {
    std::promise<std::shared_ptr<const AssetIndex>> promise;
    std::shared_future<std::shared_ptr<const AssetIndex>> result = promise.get_future().share();
    std::shared_ptr<const AssetIndex> ready;
};

struct AssetIndexDiskGate {
    std::mutex mutex;
    bool usable = true;
    std::weak_ptr<const AssetIndex> preview;
};

struct AssetIndexStore {
    std::mutex mutex;
    std::atomic<uint64_t> generation{0};
    std::map<std::string, std::shared_ptr<AssetIndexRequest>> live;
    // 同一个工程的所有 prefab 路径都指向当前 live 请求；校正索引也同步更新其别名。
    std::map<std::string, std::string> paths;
    // 跨代保留同项目的磁盘闸门。仅缓存读写互斥，索引扫描/构建互不等待。
    std::map<std::string, std::shared_ptr<AssetIndexDiskGate>> diskGates;
};

AssetIndexStore& assetIndexStore() {
    static AssetIndexStore store;
    return store;
}

void AssetIndex::invalidateAll() {
    AssetIndexStore& store = assetIndexStore();
    decltype(store.live) retired;
    {
        const std::lock_guard<std::mutex> lock(store.mutex);
        ++store.generation;
        retired.swap(store.live);
        store.paths.clear();
    }
    // 大索引销毁同样不能占用全局锁。
}

uint64_t AssetIndex::cacheGeneration() {
    return assetIndexStore().generation.load();
}

std::string assetRequestPath(const std::string& prefabPath) {
    return toLower(withSlashes(u8path(prefabPath).lexically_normal().u8string()));
}

static std::string projectIndexKey(const ProjectPaths& paths) {
    if (paths.isHd) return "hd|" + pathKey(u8path(paths.projectRoot));
    return toLower(withSlashes(paths.projectRoot)) + "|" + toLower(withSlashes(paths.atlasRoot));
}

// 只有显式创建预览作用域的线程才会看到这一快照。后台验证与普通 CLI 总是走严格读取。
static thread_local std::shared_ptr<const AssetIndex> previewOverride;

AssetIndex::PreviewScope::PreviewScope(const std::shared_ptr<const AssetIndex>& snapshot)
    : previous_(std::move(previewOverride)) {
    previewOverride = snapshot;
}

AssetIndex::PreviewScope::~PreviewScope() { previewOverride = std::move(previous_); }

// 调用方已持有 store.mutex。
static std::shared_ptr<AssetIndexDiskGate> projectDiskGate(AssetIndexStore& store, const std::string& key) {
    auto& gate = store.diskGates[key];
    if (!gate) gate = std::make_shared<AssetIndexDiskGate>();
    return gate;
}

std::shared_ptr<const AssetIndex> AssetIndex::peekReadyForPrefab(const std::string& prefabPath) {
    AssetIndexStore& store = assetIndexStore();
    const std::string path = assetRequestPath(prefabPath);
    const std::lock_guard<std::mutex> lock(store.mutex);
    const auto it = store.paths.find(path);
    if (it == store.paths.end()) return {};
    const auto request = store.live.find(it->second);
    return request == store.live.end() ? nullptr : request->second->ready;
}

#ifdef PREFAB_ASSET_INDEX_TESTING
void assetIndexTestHook(const char* stage, const std::string& key);
#define ASSET_INDEX_TEST_HOOK(stage) assetIndexTestHook(stage, key)
#else
#define ASSET_INDEX_TEST_HOOK(stage) ((void)0)
#endif

std::shared_ptr<const AssetIndex> AssetIndex::forStartupPreview(const std::string& prefabPath,
                                                                bool& needsValidation) {
    needsValidation = false;
    auto& store = assetIndexStore();
    const auto paths = detectProjectPaths(prefabPath);
    const auto key = projectIndexKey(paths);
    const auto requestPath = assetRequestPath(prefabPath);
    std::shared_ptr<AssetIndexDiskGate> gate;
    uint64_t generation;
    {
        const std::lock_guard<std::mutex> lock(store.mutex);
        generation = store.generation.load();
        store.paths[requestPath] = key;
        const auto it = store.live.find(key);
        if (it != store.live.end() && it->second->ready) return it->second->ready;
        gate = projectDiskGate(store, key);
    }
    const auto cachePath = assetCachePath(key);
    if (!cachePath.empty()) {
        const std::lock_guard<std::mutex> lock(gate->mutex);
        if (gate->usable && generation == store.generation.load()) {
            auto snapshot = gate->preview.lock();
            if (!snapshot || snapshot->generation_ != generation) {
                auto index = std::make_shared<AssetIndex>();
                index->paths_ = paths;
                index->generation_ = generation;
                ProfScope profile("AssetIndex.startupCache");
                if (index->loadCache(cachePath, nullptr)) {
                    snapshot = index;
                    gate->preview = snapshot;
                } else snapshot.reset();
            }
            if (snapshot && generation == store.generation.load()) {
                needsValidation = true;
                return snapshot;
            }
        }
    }
    // 缺少可用快照时沿用正常的并发索引加载，保证第一次安装也能得到完整首屏。
    PreviewScope strict(nullptr);
    return forPrefab(prefabPath);
}

std::shared_ptr<const AssetIndex> AssetIndex::validateStartupPreview(const std::string& prefabPath,
                                                                    bool onlyIfRequested) {
    PreviewScope strict(nullptr);
    auto& store = assetIndexStore();
    const auto paths = detectProjectPaths(prefabPath);
    const auto key = projectIndexKey(paths);
    const auto requestPath = assetRequestPath(prefabPath);
    std::shared_ptr<AssetIndexRequest> previous;
    {
        const std::lock_guard<std::mutex> lock(store.mutex);
        const auto it = store.live.find(key);
        if (it != store.live.end()) previous = it->second;
        if (onlyIfRequested && !previous) return {};
        store.paths[requestPath] = key;
    }
    // 普通启动尚无严格请求，直接由 forPrefab 做唯一一次签名遍历。若有抢先的请求，
    // 它可能在首轮素材同步之前就取过签名；核对当前源文件再决定是否保留它。
    if (previous) {
        const auto checked = previous->result.get();
        // The monitor normalizes Windows path casing. Hash the same spelling
        // used to build this index so that an alternate path is not a change.
        const auto sig = computeAssetSourceSignature(checked->paths());
        const std::lock_guard<std::mutex> lock(store.mutex);
        const auto it = store.live.find(key);
        if (it != store.live.end() && it->second == previous) {
            if (checked->sourceSignature_ == sig) return checked;
            store.live.erase(it);
        }
    }
    return forPrefab(prefabPath);
}

std::shared_ptr<const AssetIndex> AssetIndex::forPrefab(const std::string& prefabPath) {
    AssetIndexStore& store = assetIndexStore();
    // 路径探测可能访问文件系统，必须在全局锁外。
    const ProjectPaths paths = detectProjectPaths(prefabPath);
    const std::string key = projectIndexKey(paths);
    const bool scopedPreview = previewOverride && projectIndexKey(previewOverride->paths_) == key;
    const std::string requestPath = assetRequestPath(prefabPath);
    std::shared_ptr<AssetIndexRequest> request;
    std::shared_ptr<AssetIndexDiskGate> diskGate;
    uint64_t generation = 0;
    bool owner = false;
    {
        const std::lock_guard<std::mutex> lock(store.mutex);
        generation = store.generation.load();
        store.paths[requestPath] = key;
        if (scopedPreview && previewOverride->generation_ == generation) return previewOverride;
        auto& slot = store.live[key];
        if (!slot) {
            slot = std::make_shared<AssetIndexRequest>();
            owner = true;
        }
        request = slot;
        diskGate = projectDiskGate(store, key);
    }
    if (!owner) {
        ASSET_INDEX_TEST_HOOK("joined");
        return request->result.get();
    }
    try {
        ASSET_INDEX_TEST_HOOK("build-start");
        auto index = std::make_shared<AssetIndex>();
        index->paths_ = paths;
        index->generation_ = generation;
        std::shared_ptr<const AssetIndex> result = index;
        const std::string cachePath = assetCachePath(key);
        if (cachePath.empty()) {
            index->build(paths);
        } else {
            const uint64_t sig = computeAssetSourceSignature(paths);
            bool loaded = false;
            {
                const std::lock_guard<std::mutex> diskLock(diskGate->mutex);
                ProfScope _p("AssetIndex.loadCache");
                const auto preview = diskGate->preview.lock();
                if (diskGate->usable && preview && preview->generation_ == generation && preview->sourceSignature_ == sig) {
                    result = preview;
                    loaded = true;
                } else if (diskGate->usable && index->loadCache(cachePath, &sig)) {
                    loaded = true;
                    if (store.generation.load() == generation) diskGate->preview = index;
                }
            }
            if (!loaded) {
                index->build(paths);
                index->sourceSignature_ = sig;
                ASSET_INDEX_TEST_HOOK("before-save");
                const std::lock_guard<std::mutex> diskLock(diskGate->mutex);
                if (store.generation.load() == generation) {
                    ProfScope _p("AssetIndex.saveCache");
                    index->saveCache(cachePath, sig);
                    diskGate->usable = true;
                    diskGate->preview = index;
                    ASSET_INDEX_TEST_HOOK("after-save");
                    // invalidateAll 不等待磁盘写入；跨代写入在释放闸门前删除，
                    // 后续请求不可能读到已失效任务刚写出的缓存。
                    if (store.generation.load() != generation) {
                        diskGate->usable = false;
                        std::error_code ec;
                        fs::remove(u8path(cachePath), ec);
                    }
                }
            }
        }
        {
            const std::lock_guard<std::mutex> lock(store.mutex);
            if (store.generation.load() == generation) request->ready = result;
        }
        request->promise.set_value(result);
        return result;
    } catch (...) {
        request->promise.set_exception(std::current_exception());
        {
            const std::lock_guard<std::mutex> lock(store.mutex);
            const auto it = store.live.find(key);
            if (it != store.live.end() && it->second == request) store.live.erase(it);
        }
        throw;
    }
}

#undef ASSET_INDEX_TEST_HOOK

std::string AssetIndex::resolvePath(const std::string& uuid) const {
    auto it = entries_.find(uuid);
    if (it == entries_.end() || it->second.isSprite) return "";
    return it->second.path;
}

std::string AssetIndex::resolveAtlasPath(const std::string& uuid) const {
    return resolvePath(uuid);
}

const SpriteMeta* AssetIndex::resolveSpriteFrame(const std::string& uuid) const {
    auto it = entries_.find(uuid);
    if (it == entries_.end() || !it->second.isSprite) return nullptr;
    return &it->second.sprite;
}

const SpriteMeta* AssetIndex::resolveAtlasFrame(const std::string& atlasUuid,
                                               const std::string& name) const {
    const std::string atlas = resolveAtlasPath(atlasUuid);
    if (atlas.empty()) return nullptr;
    const std::string atlasKey = toLower(withSlashes(atlas));
    std::string nameNoExt = name;
    const size_t dot = nameNoExt.find_last_of('.');
    if (dot != std::string::npos) nameNoExt = nameNoExt.substr(0, dot);
    // 参考实现按缓存顺序遍历，这里同样按 uuid 的字典序稳定遍历
    for (const auto& kv : entries_) {
        if (!kv.second.isSprite) continue;
        if (toLower(withSlashes(kv.second.sprite.plist)) != atlasKey) continue;
        const std::string& frame = kv.second.sprite.sprite;
        std::string frameNoExt = frame;
        const size_t frameDot = frameNoExt.find_last_of('.');
        if (frameDot != std::string::npos) frameNoExt = frameNoExt.substr(0, frameDot);
        if (frame == name || frame == nameNoExt || frameNoExt == name || frameNoExt == nameNoExt) {
            return &kv.second.sprite;
        }
    }
    return nullptr;
}

std::string AssetIndex::resolveTexturePath(const std::string& uuid) const {
    auto it = entries_.find(uuid);
    if (it == entries_.end() || it->second.isSprite) return "";
    const std::string& path = it->second.path;
    if (toLower(path).size() >= 4 && toLower(path).compare(toLower(path).size() - 4, 4, ".png") == 0) {
        return path;
    }
    return "";
}

std::vector<std::string> AssetIndex::fontFiles() const {
    std::vector<std::string> out;
    for (const auto& kv : entries_) {
        const Entry& e = kv.second;
        if (e.isSprite || e.path.empty()) continue;
        const std::string lower = toLower(e.path);
        if (!endsWith(lower, ".ttf") && !endsWith(lower, ".otf") && !endsWith(lower, ".ttc")
            && !endsWith(lower, ".otc")) {
            continue;
        }
        out.push_back(lower);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace pr
