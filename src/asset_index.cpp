// asset_index.cpp — UUID → 资源索引（对应 uuid_index.py 与 core.detect_paths）
#include "asset_index.h"
#include "dx_resource_scan.h"

#include <charconv>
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

#ifdef PREFAB_ASSET_INDEX_TESTING
void assetIndexTestHook(const char* stage, const std::string& key);
#endif

namespace {

constexpr char kAssetCacheMagic[4] = {'A', 'I', 'X', 'C'};
// VK uses a flat snapshot. DX v3 adds source stamps to the v2 snapshot.
constexpr uint32_t kAssetCacheFormat = 1;
constexpr uint32_t kDxAssetCacheLegacy = 2;
constexpr uint32_t kDxAssetCacheStamped = 3;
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

std::string stableKey(std::string_view input) {
    uint64_t hash = 1469598103934665603ull;
    fnv1a(hash, input.data(), input.size());
    return hex16(hash);
}

struct DxScanRules {
    bool optedIn = false;
    std::set<std::string> directories;
    std::set<std::pair<std::string, std::string>> suffixes;
    std::string fingerprint, error;
};

fs::path dxRuleFile(const ProjectPaths& paths) {
    if (!paths.isHd || paths.projectRoot.empty()) return {};
    return u8path(paths.projectRoot) / "packages" / "creator-luacpp-support" / "resource-scan-filter.json";
}

fs::path dxScanSettingsFile(const ProjectPaths& paths) {
    if (!paths.isHd || paths.projectRoot.empty() || userDataDir().empty()) return {};
    return u8path(userDataDir()) / "dx-resource-scan" / (stableKey(pathKey(u8path(paths.projectRoot))) + ".json");
}

bool readDxScanPreference(const ProjectPaths& paths, std::string& error) {
    const auto file = dxScanSettingsFile(paths);
    if (file.empty()) return false;
    std::error_code ec;
    if (!fs::exists(file, ec) && !ec) return false;
    ordered_json settings;
    if (!jsonFile(file.u8string(), settings) || !settings.is_object() ||
        member(settings, "project") != pathKey(u8path(paths.projectRoot)) ||
        !member(settings, "enabled").is_boolean()) {
        error = "无法读取本工具的 DX 扫描设置：" + file.u8string();
        return false;
    }
    return settings["enabled"].get<bool>();
}

std::string normalizeRuleScope(const ordered_json& value, bool requireChild) {
    if (!value.is_string()) return {};
    const auto raw = withSlashes(value.get<std::string>());
    const auto slash = raw.find('/');
    const auto first = toLower(raw.substr(0, slash));
    if ((first != "texture" && first != "uiatlas") || (requireChild && slash == std::string::npos)) return {};
    for (size_t begin = 0; begin <= raw.size();) {
        const auto end = raw.find('/', begin);
        const auto part = raw.substr(begin, end - begin);
        if (part.empty() || part.back() == ' ' || part.back() == '.' || endsWith(toLower(part), ".meta") ||
            part.find_first_of("<>:\"|?*") != std::string::npos ||
            std::any_of(part.begin(), part.end(), [](unsigned char code) { return code < 32; })) return {};
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return toLower(pathKey(u8path(raw)));
}

bool validSuffix(const std::string& suffix) {
    return suffix.size() > 1 && suffix.front() == '.' && suffix != ".meta" &&
        std::all_of(suffix.begin() + 1, suffix.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        });
}

DxScanRules loadDxScanRules(const ProjectPaths& paths) {
    DxScanRules rules;
    rules.optedIn = readDxScanPreference(paths, rules.error);
    if (!rules.optedIn) return rules;
    const auto file = dxRuleFile(paths);
    ordered_json config;
    const auto invalid = [&](const char* reason) {
        return DxScanRules{true, {}, {}, {}, std::string(reason) + "：" + file.u8string()};
    };
    if (!jsonFile(file.u8string(), config) || !config.is_object())
        return invalid("无法读取 DX 资源扫描规则");
    const auto& enabled = member(config, "enabled");
    if (!enabled.is_boolean()) return invalid("DX 资源扫描规则的 enabled 应为布尔值");
    if (enabled == false) return rules;
    const auto& directories = member(config, "directories");
    const auto& suffixes = member(config, "suffixes");
    if (!directories.is_array() || !suffixes.is_array()) return invalid("DX 资源扫描规则需要目录和后缀数组");
    for (const auto& value : directories) {
        auto directory = normalizeRuleScope(value, true);
        if (directory.empty()) return invalid("DX 资源扫描规则包含无效子目录");
        rules.directories.insert(std::move(directory));
    }
    for (const auto& value : suffixes) {
        auto directory = normalizeRuleScope(member(value, "directory"), false);
        auto suffix = toLower(strOr(member(value, "suffix"), ""));
        if (directory.empty() || !validSuffix(suffix)) return invalid("DX 资源扫描规则包含无效后缀");
        rules.suffixes.emplace(std::move(directory), std::move(suffix));
    }
    if (!rules.directories.empty() || !rules.suffixes.empty())
        rules.fingerprint = stableKey(ordered_json::array({rules.directories, rules.suffixes}).dump());
    return rules;
}

std::shared_ptr<const DxScanRules> frozenDxScanRules(const ProjectPaths& paths) {
    if (!paths.isHd || paths.projectRoot.empty()) return {};
    static std::mutex mutex;
    static std::map<std::string, std::shared_ptr<const DxScanRules>> projects;
    const auto project = pathKey(u8path(paths.projectRoot));
    const std::lock_guard<std::mutex> lock(mutex);
    const auto found = projects.find(project);
    if (found != projects.end()) return found->second;
    return projects.emplace(project, std::make_shared<DxScanRules>(loadDxScanRules(paths))).first->second;
}

bool withinRule(const std::string& path, const std::string& directory) {
    return path == directory ||
        (path.size() > directory.size() && path[directory.size()] == '/' &&
         path.compare(0, directory.size(), directory) == 0);
}

class DxPathFilter {
public:
    explicit DxPathFilter(const ProjectPaths& paths) : rules_(frozenDxScanRules(paths)) {
        if (!active()) return;
        const auto mount = [&](const std::string& path, const char* prefix) {
            if (path.empty()) return;
            const auto logical = u8path(path);
            mounts_[pathKey(logical)].insert(prefix);
            std::error_code error;
            const auto physical = fs::canonical(logical, error);
            if (!error) mounts_[pathKey(physical)].insert(prefix);
        };
        mount(paths.assetsRoot, "");
        mount(paths.atlasRoot, "uiatlas");
        mount(paths.textureRoot, "texture");
        mount(paths.fontRoot, "fonts");
    }

    bool active() const { return rules_ && !rules_->fingerprint.empty(); }

    bool excludes(const fs::path& physical, bool directory) const {
        if (!active()) return false;
        const auto path = pathKey(physical);
        // Physical mounts can live outside assets. Use the most specific root, and preserve
        // sources reachable through another logical mount of the same physical directory.
        const std::pair<const std::string, std::set<std::string>>* best = nullptr;
        for (const auto& mount : mounts_)
            if (withinRule(path, mount.first) && (!best || mount.first.size() > best->first.size())) best = &mount;
        if (!best) return false;
        const auto tail = path.size() == best->first.size() ? std::string{} : path.substr(best->first.size() + 1);
        return std::all_of(best->second.begin(), best->second.end(), [&](const std::string& prefix) {
            return excludesLogical(prefix.empty() ? toLower(tail) : prefix + "/" + toLower(tail), physical, directory);
        });
    }

private:
    bool excludesLogical(std::string logical, const fs::path& physical, bool directory) const {
        const bool sidecar = !directory && endsWith(logical, ".meta");
        if (sidecar) logical.resize(logical.size() - 5);
        if (!withinRule(logical, "texture") && !withinRule(logical, "uiatlas")) return false;
        for (const auto& excluded : rules_->directories) {
            if (!withinRule(logical, excluded)) continue;
            if (directory || logical != excluded) return true;
            if (sidecar) {
                std::error_code error;
                auto source = physical;
                if (!fs::is_regular_file(source.replace_extension(), error)) return true;
            }
        }
        if (directory) return false;
        const auto slash = logical.rfind('/');
        if (slash == std::string::npos) return false;
        const auto folder = logical.substr(0, slash);
        for (const auto& [scope, suffix] : rules_->suffixes) {
            if (!withinRule(folder, scope) || !endsWith(logical, suffix)) continue;
            if (!sidecar) return true;
            std::error_code error;
            auto source = physical;
            return !fs::is_directory(source.replace_extension(), error);
        }
        return false;
    }

    std::shared_ptr<const DxScanRules> rules_;
    std::map<std::string, std::set<std::string>> mounts_;
};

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

uint64_t computeAssetSourceSignature(const ProjectPaths& paths, DxFileInventory* inventory = nullptr) {
    ProfScope _p("AssetIndex.sourceSignature");
    uint64_t total = 0;
    if (inventory) *inventory = {};
    const auto include = [&](const fs::directory_entry& entry) {
        if (!sourceEverIncluded(entry.path().filename().u8string())) return;
        std::error_code ec;
        const uint64_t size = entry.file_size(ec);
        if (ec) {
            if (inventory) throw fs::filesystem_error("resource size", entry.path(), ec);
            return;
        }
        const auto writeTime = entry.last_write_time(ec);
        if (ec) {
            if (inventory) throw fs::filesystem_error("resource timestamp", entry.path(), ec);
            return;
        }
        const auto mtime = static_cast<uint64_t>(writeTime.time_since_epoch().count());
        if (paths.isHd) {
            auto key = pathKey(entry.path());
            if (inventory) {
                if (!inventory->files.emplace(key, std::make_pair(static_cast<uintmax_t>(size), writeTime)).second)
                    return;
                if (endsWith(key, ".meta")) inventory->metaPaths.emplace(key, entry.path().u8string());
            }
            total ^= dxFileSignature(key, size, static_cast<int64_t>(mtime));
            return;
        }
        const std::string full = entry.path().u8string();
        uint64_t h = 1469598103934665603ull;
        fnv1a(h, full.data(), full.size());
        fnv1a(h, &size, sizeof(size));
        fnv1a(h, &mtime, sizeof(mtime));
        total ^= mix64(h);
    };
    if (paths.isHd) {
        visitHdAssetEntries(paths, [&](const fs::path&, const fs::directory_entry& entry) { include(entry); });
        if (inventory) inventory->signature = total;
        return total;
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
    return dir + "/asset_index_" + stableKey(key) + ".bin";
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

std::string creatorAssetType(const ordered_json& meta, const fs::path& file) {
    const auto importer = meta.contains("importer") && meta["importer"].is_string() ? meta["importer"].get<std::string>() : "";
    static const std::map<std::string, std::string> types = {{"sprite-frame", "cc.SpriteFrame"},
        {"sprite-atlas", "cc.SpriteAtlas"}, {"texture", "cc.Texture2D"}, {"ttf-font", "cc.TTFFont"},
        {"bitmap-font", "cc.BitmapFont"}, {"material", "cc.Material"}, {"animation-clip", "cc.AnimationClip"},
        {"audio-clip", "cc.AudioClip"}, {"prefab", "cc.Prefab"}, {"json", "cc.JsonAsset"},
        {"text", "cc.TextAsset"}, {"spine", "sp.SkeletonData"}, {"dragonbones", "dragonBones.DragonBonesAsset"},
        {"dragonbones-atlas", "dragonBones.DragonBonesAtlasAsset"}, {"auto-atlas", "cc.SpriteAtlas"},
        {"video-clip", "cc.VideoClip"}, {"texture-cube", "cc.TextureCube"}, {"cube-map", "cc.TextureCube"},
        {"mesh", "cc.Mesh"}, {"effect", "cc.EffectAsset"}, {"tiled-map", "cc.TiledMapAsset"},
        {"particle", "cc.ParticleAsset"}, {"physics-material", "cc.PhysicsMaterial"},
        {"label-atlas", "cc.BitmapFont"}, {"scene", "cc.SceneAsset"}, {"buffer", "cc.BufferAsset"}};
    auto it = types.find(importer);
    if (it != types.end()) return it->second;
    const auto ext = toLower(file.extension().u8string());
    if (ext == ".ttf" || ext == ".otf" || ext == ".ttc" || ext == ".otc") return "cc.TTFFont";
    if (ext == ".fnt" || ext == ".labelatlas") return "cc.BitmapFont";
    if (ext == ".mtl" || ext == ".material") return "cc.Material";
    if (ext == ".anim") return "cc.AnimationClip";
    if (ext == ".prefab") return "cc.Prefab";
    if (ext == ".plist") return "cc.SpriteAtlas";
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg") return "cc.Texture2D";
    if (ext == ".mp3" || ext == ".wav" || ext == ".ogg") return "cc.AudioClip";
    if (ext == ".mp4" || ext == ".webm" || ext == ".mov") return "cc.VideoClip";
    if (ext == ".tmx") return "cc.TiledMapAsset";
    if (ext == ".effect") return "cc.EffectAsset";
    if (ext == ".json") return "cc.JsonAsset";
    return "cc.Asset";
}
uint64_t dxFileSignature(const std::string& key, uintmax_t size, int64_t mtime) {
    uint64_t hash = 1469598103934665603ull;
    fnv1a(hash, key.data(), key.size());
    // Only metadata bytes affect UUID resolution. Sibling resources contribute existence.
    if (endsWith(key, ".meta")) {
        fnv1a(hash, &size, sizeof(size));
        fnv1a(hash, &mtime, sizeof(mtime));
    }
    return mix64(hash);
}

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
    const DxPathFilter filter(paths);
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
                if (linked || toLower(it->path().filename().u8string()) == ".svn" ||
                    explicitRoots.count(pathKey(it->path())) || filter.excludes(it->path(), true))
                    it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file(ec) && !filter.excludes(it->path(), false)) visit(root, *it);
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

DxResourceScanStatus dxResourceScanStatus(const ProjectPaths& paths) {
    DxResourceScanStatus status;
    const auto rules = frozenDxScanRules(paths);
    if (!rules) return status;
    status.ruleFile = dxRuleFile(paths);
    status.settingsFile = dxScanSettingsFile(paths);
    status.configured = readDxScanPreference(paths, status.error);
    status.optedIn = rules->optedIn;
    status.active = !rules->fingerprint.empty();
    if (status.error.empty()) status.error = rules->error;
    return status;
}

bool setDxResourceScanPreference(const ProjectPaths& paths, bool enabled, std::string& error) {
    error.clear();
    const auto file = dxScanSettingsFile(paths);
    if (file.empty()) {
        error = "无法定位本工具的 DX 扫描设置目录";
        return false;
    }
    // Capture the live policy before saving, including when its first index is still pending.
    (void)frozenDxScanRules(paths);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (ec) {
        error = "无法创建本工具的 DX 扫描设置目录：" + file.parent_path().u8string();
        return false;
    }
    return writeFileAtomic(file, ordered_json{{"project", pathKey(u8path(paths.projectRoot))},
        {"enabled", enabled}}.dump(2) + "\n", error);
}

std::function<bool(const fs::path&)> dxResourceFileFilter(const ProjectPaths& paths) {
    DxPathFilter filter(paths);
    if (!filter.active()) return {};
    return [filter = std::move(filter)](const fs::path& file) { return filter.excludes(file, false); };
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

void AssetIndex::parsePlistMeta(const std::string& metaPath, const ordered_json& meta,
                               std::optional<bool> pngPresent) {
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
        if (pngPresent ? *pngPresent : fs::is_regular_file(u8path(pngPath), ec)) {
            Entry entry;
            entry.path = pngPath;
            entries_[textureUuid] = std::move(entry);
        }
    }
    cacheSpriteSubMetas(member(meta, "subMetas"), plistPath);
}

void AssetIndex::parseTextureMeta(const std::string& metaPath, const ordered_json& meta,
                                 std::optional<bool> pngPresent) {
    std::string importer = strOr(member(meta, "importer"), "");
    importer = toLower(importer);
    while (!importer.empty() && std::isspace(static_cast<unsigned char>(importer.front())))
        importer.erase(importer.begin());
    while (!importer.empty() && std::isspace(static_cast<unsigned char>(importer.back())))
        importer.pop_back();
    if (importer != "texture") return;

    const std::string pngPath = metaPath.substr(0, metaPath.size() - 5);
    std::error_code ec;
    if (!(pngPresent ? *pngPresent : fs::is_regular_file(u8path(pngPath), ec))) return;

    const std::string textureUuid = strOr(member(meta, "uuid"), "");
    if (!textureUuid.empty()) {
        Entry entry;
        entry.path = pngPath;
        entries_[textureUuid] = std::move(entry);
    }
    cacheSpriteSubMetas(member(meta, "subMetas"), pngPath);
}

void AssetIndex::replaceDxSource(const std::string& key, SourcePtr source) {
    const auto previous = dxSources_.find(key);
    if (previous != dxSources_.end()) {
        for (const auto& item : previous->second->entries) {
            auto it = dxOwners_.find(item.first);
            auto& owners = it->second;
            owners.erase(std::remove(owners.begin(), owners.end(), previous->second.get()), owners.end());
            if (owners.empty()) dxOwners_.erase(it);
        }
        dxSources_.erase(previous);
    }
    if (!source) return;
    for (const auto& item : source->entries) {
        auto& owners = dxOwners_[item.first];
        auto position = std::lower_bound(owners.begin(), owners.end(), source.get(), [](auto a, auto b) {
            return std::tie(a->priority, a->key) < std::tie(b->priority, b->key);
        });
        owners.insert(position, source.get());
    }
    dxSources_[key] = std::move(source);
}

AssetIndex::SourcePtr AssetIndex::readDxSource(const fs::path& file, bool strict, const DxSourceStamp* stamp) {
    const auto path = file.u8string();
    const auto key = pathKey(file);
#ifdef PREFAB_ASSET_INDEX_TESTING
    assetIndexTestHook("dx-meta-read", key);
#endif
    ordered_json meta;
    if (!jsonFile(path, meta) || !meta.is_object()) {
        if (strict) throw std::runtime_error("无法读取资源元数据：" + path);
        return {};
    }
    auto source = std::make_shared<DxSource>();
    source->path = path;
    source->key = key;
    auto resource = file; resource.replace_extension();
    auto collect = [&](auto&& self, const ordered_json& value, const std::string& name, bool sub) -> void {
        if (!value.is_object()) return;
        const auto uuid = strOr(member(value, "uuid"), "");
        auto type = creatorAssetType(value, resource);
        if (sub && type == "cc.Texture2D") type = "cc.SpriteFrame";
        if (!uuid.empty()) source->choices.push_back({uuid, name, {}, type});
        const auto& children = member(value, "subMetas");
        if (children.is_object()) for (auto it = children.begin(); it != children.end(); ++it)
            self(self, it.value(), resource.stem().u8string() + "/" + it.key(), true);
    };
    collect(collect, meta, resource.filename().u8string(), false);
    prepareDxSourceChoices(*source);
    AssetIndex parsed;
    const auto ext = toLower(resource.extension().u8string());
    const auto present = stamp ? std::optional<bool>{stamp->siblingPresent} : std::nullopt;
    if (ext == ".png") {
        source->priority = 2;
        parsed.parseTextureMeta(path, meta, present);
    } else if (ext == ".plist") {
        source->priority = 1;
        parsed.parsePlistMeta(path, meta, present);
    } else if (ext == ".ttf" || ext == ".otf" || ext == ".ttc" || ext == ".fnt") {
        const auto uuid = strOr(member(meta, "uuid"), "");
        if (!uuid.empty() && (stamp ? stamp->siblingPresent : fs::is_regular_file(resource)))
            parsed.entries_[uuid].path = resource.u8string();
    }
    source->entries = std::move(parsed.entries_);
    return source;
}

void AssetIndex::findDxMounts() {
    for (const auto* mount : {&paths_.atlasRoot, &paths_.textureRoot, &paths_.fontRoot, &paths_.assetsRoot}) {
        std::error_code ec;
        const auto root = fs::canonical(u8path(*mount), ec);
        if (!ec) dxMounts_.emplace(pathKey(root) + "/", mount == &paths_.assetsRoot ? "" : u8path(*mount).filename().u8string() + "/");
    }
}
void AssetIndex::prepareDxSourceChoices(DxSource& source) const {
    if (source.choices.empty()) return;
    // Every candidate from this .meta shares the same resource and mount path.
    const auto path = source.path.substr(0, source.path.size() - 5);
    const auto resource = u8path(path);
    const auto key = pathKey(resource);
    const auto mount = std::find_if(dxMounts_.rbegin(), dxMounts_.rend(), [&](const auto& entry) {
        return key.compare(0, entry.first.size(), entry.first) == 0;
    });
    std::string displayPath;
    if (mount == dxMounts_.rend()) {
        displayPath = resource.lexically_relative(u8path(paths_.assetsRoot)).u8string();
    } else {
        // Split by components so Unicode case folding never changes the byte offset used for display.
        const auto suffix = u8path(resource.lexically_normal().generic_u8string());
        const auto prefix = u8path(mount->first).lexically_normal();
        auto part = suffix.begin();
        for (const auto& element : prefix) if (!element.empty() && part != suffix.end()) ++part;
        fs::path tail;
        for (; part != suffix.end(); ++part) tail /= *part;
        displayPath = mount->second + tail.generic_u8string();
    }
    std::replace(displayPath.begin(), displayPath.end(), '/', '\\');
    for (auto& choice : source.choices) {
        choice.path = path;
        choice.source = displayPath;
        choice.searchText = toLower(choice.name + " " + path + " " + choice.uuid);
        std::replace(choice.searchText.begin(), choice.searchText.end(), '/', '\\');
    }
}

void AssetIndex::updateDxChoices(const std::set<std::string>* affected) {
    if (affected && affected->empty()) return;
    auto result = std::make_shared<std::vector<AssetChoiceInfo>>();
    if (affected && dxChoices_) {
        result->reserve(dxChoices_->size());
        for (const auto& choice : *dxChoices_)
            if (!affected->count(choice.uuid)) result->push_back(choice);
        for (const auto& uuid : *affected) dxFonts_.erase(uuid);
    } else dxFonts_.clear();
    const auto kept = result->size();
    std::set<std::string> seen;
    for (const auto& source : dxSources_) {
        for (const auto& choice : source.second->choices) {
            if (affected && !affected->count(choice.uuid)) continue;
            if (!seen.insert(choice.uuid).second) continue;
            result->push_back(choice);
            if (choice.type == "cc.TTFFont" || choice.type == "cc.BitmapFont")
                dxFonts_[choice.uuid] = choice.type == "cc.BitmapFont";
        }
    }
    const auto less = [](const auto& a, const auto& b) {
        return std::tie(a.name, a.path, a.uuid) < std::tie(b.name, b.path, b.uuid);
    };
    const auto split = result->begin() + kept;
    std::sort(split, result->end(), less);
    std::inplace_merge(result->begin(), split, result->end(), less);
    dxChoices_ = std::move(result);
}

AssetIndex::DxSourceStamp AssetIndex::dxSourceStamp(const std::string& key, const DxFileInventory& inventory) {
    const auto& file = inventory.files.at(key);
    DxSourceStamp stamp{static_cast<uint64_t>(file.first),
                        static_cast<uint64_t>(file.second.time_since_epoch().count()), false};
    if (endsWith(key, ".png.meta") || endsWith(key, ".ttf.meta") || endsWith(key, ".otf.meta") ||
        endsWith(key, ".ttc.meta") || endsWith(key, ".fnt.meta")) {
        stamp.siblingPresent = inventory.files.count(key.substr(0, key.size() - 5)) != 0;
    } else if (endsWith(key, ".plist.meta")) {
        stamp.siblingPresent = inventory.files.count(key.substr(0, key.size() - 11) + ".png") != 0;
    }
    return stamp;
}

static bool sameDxMetaSpelling(const std::string& path, const std::string& scanned) {
    return path == scanned || withSlashes(path) == withSlashes(scanned);
}

bool AssetIndex::dxSnapshotMatches(const DxFileInventory& inventory) const {
    for (const auto& item : dxSources_) {
        const auto spelling = inventory.metaPaths.find(item.first);
        if (spelling != inventory.metaPaths.end() && !sameDxMetaSpelling(item.second->path, spelling->second)) return false;
        if (!inventory.files.count(item.first)) return false;
        if (dxStampsComplete_ && !(dxSourceStamps_.at(item.first) == dxSourceStamp(item.first, inventory))) return false;
    }
    return true;
}

void AssetIndex::rebuildDxSources(const DxFileInventory& inventory, bool reuse) {
    const auto previousMounts = std::move(dxMounts_);
    dxMounts_.clear();
    findDxMounts();
    const bool mountsChanged = previousMounts != dxMounts_;
    std::vector<std::string> removed;
    for (const auto& item : dxSources_) if (!inventory.files.count(item.first)) removed.push_back(item.first);
    for (const auto& key : removed) {
        replaceDxSource(key, {});
        dxSourceStamps_.erase(key);
    }
    size_t parsed = 0;
    for (const auto& item : inventory.files) {
        const auto& key = item.first;
        if (!endsWith(key, ".meta")) continue;
        const auto old = dxSources_.find(key);
        const auto spelling = inventory.metaPaths.find(key);
        const auto stamp = dxSourceStamp(key, inventory);
        const auto oldStamp = dxSourceStamps_.find(key);
        if (reuse && old != dxSources_.end() && oldStamp != dxSourceStamps_.end() &&
            oldStamp->second == stamp &&
            (spelling == inventory.metaPaths.end() || sameDxMetaSpelling(old->second->path, spelling->second))) {
            if (mountsChanged) {
                auto source = std::make_shared<DxSource>(*old->second);
                prepareDxSourceChoices(*source);
                replaceDxSource(key, std::move(source));
            }
            continue;
        }
        // A scan supplies the physical spelling. Watcher updates may only have a normalized key.
        const auto path = spelling != inventory.metaPaths.end() ? u8path(spelling->second) : fs::canonical(u8path(key));
        ++parsed;
        auto source = readDxSource(path, old != dxSources_.end(), &stamp);
        if (source) dxSourceStamps_[key] = stamp;
        replaceDxSource(key, std::move(source));
    }
    if (profEnabled()) std::fprintf(stderr, "[prof] DX offline meta reads: %zu\n", parsed);
    dxStampsComplete_ = true;
    updateDxChoices();
}

static uint64_t dxStampDigest(const std::string& key, uint64_t size, uint64_t mtime, bool siblingPresent) {
    return mix64(dxFileSignature(key, size, static_cast<int64_t>(mtime)) ^ static_cast<uint64_t>(siblingPresent));
}

void AssetIndex::build(const ProjectPaths& paths, const DxFileInventory* inventory) {
    ProfScope _pBuild("AssetIndex::build");
    paths_ = paths;
    if (paths.isHd) {
        if (inventory) {
            rebuildDxSources(*inventory, false);
            return;
        }
        findDxMounts();
        visitHdAssetFiles(paths, [&](const fs::path&, const fs::path& file) {
            if (toLower(file.extension().u8string()) == ".meta") replaceDxSource(pathKey(file), readDxSource(file, false));
        });
        updateDxChoices();
        return;
    }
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
        if (fs::is_directory(u8path(assetsDir), ec)) {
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
        for (const std::string& metaPath : plistMetasFromAssets) {
            ordered_json meta;
            if (jsonFile(metaPath, meta)) parsePlistMeta(metaPath, meta);
        }
    }
    // 3) 图集目录下的 .plist.meta
    std::vector<std::string> plistMetasFromAtlas;
    {
        ProfScope _p("AssetIndex.plist(atlas scan+parse)");
        scanDir(paths.atlasRoot, ".plist.meta", plistMetasFromAtlas);
        for (const std::string& metaPath : plistMetasFromAtlas) {
            ordered_json meta;
            if (jsonFile(metaPath, meta)) parsePlistMeta(metaPath, meta);
        }
    }
    // 4) assets 下的 .png.meta
    {
        ProfScope _p("AssetIndex.png(assets)");
        for (const std::string& metaPath : pngMetasFromAssets) {
            ordered_json meta;
            if (jsonFile(metaPath, meta)) parseTextureMeta(metaPath, meta);
        }
    }
    // 5) 贴图目录下的 .png.meta
    {
        ProfScope _p("AssetIndex.png(texture scan+parse)");
        std::vector<std::string> pngMetasFromTexture;
        scanDir(paths.textureRoot, ".png.meta", pngMetasFromTexture);
        for (const std::string& metaPath : pngMetasFromTexture) {
            ordered_json meta;
            if (jsonFile(metaPath, meta)) parseTextureMeta(metaPath, meta);
        }
    }
}

// 序列化 entries_：头部 magic/格式/签名/条目数，随后逐条定长+变长字段。
void AssetIndex::saveCache(const std::string& cachePath, uint64_t signature, const DxFileInventory* verifiedDx) const {
    std::string out;
    out.reserve(entries_.size() * 48);
    out.append(kAssetCacheMagic, 4);
    const bool stamped = paths_.isHd && (dxStampsComplete_ || verifiedDx);
    putU32(out, paths_.isHd ? (stamped ? kDxAssetCacheStamped : kDxAssetCacheLegacy) : kAssetCacheFormat);
    putU64(out, signature);
    const auto writeEntries = [&](const Entries& entries) {
        putU32(out, static_cast<uint32_t>(entries.size()));   // 上限由读取端兜底
        for (const auto& kv : entries) {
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
    };
    if (paths_.isHd) {
        uint64_t stampDigest = signature;
        putU32(out, static_cast<uint32_t>(dxSources_.size()));
        for (const auto& item : dxSources_) {
            const auto& source = *item.second;
            putStr(out, source.path);
            if (stamped) {
                const auto stamp = verifiedDx ? dxSourceStamp(item.first, *verifiedDx) : dxSourceStamps_.at(item.first);
                putU64(out, stamp.size);
                putU64(out, stamp.mtime);
                out.push_back(static_cast<char>(stamp.siblingPresent));
                stampDigest ^= dxStampDigest(item.first, stamp.size, stamp.mtime, stamp.siblingPresent);
            }
            out.push_back(static_cast<char>(source.priority));
            writeEntries(source.entries);
            putU32(out, static_cast<uint32_t>(source.choices.size()));
            for (const auto& choice : source.choices) {
                putStr(out, choice.uuid); putStr(out, choice.name); putStr(out, choice.type);
            }
        }
        if (stamped) putU64(out, stampDigest);
    } else writeEntries(entries_);
    std::string err;
    writeFileBin(u8path(cachePath), out, err);   // 原子替换，其他进程只能读到完整的快照。
}

bool AssetIndex::loadCache(const std::string& cachePath, const uint64_t* expectedSignature, bool allowStaleDx) try {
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
    const bool stamped = fmt == kDxAssetCacheStamped;
    if (paths_.isHd ? (fmt != kDxAssetCacheLegacy && !stamped) : fmt != kAssetCacheFormat) {
        if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: fmt=%u\n", fmt);
        return false;
    }
    if (expectedSignature && sig != *expectedSignature && !(allowStaleDx && stamped)) {
        if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: sig %llu != %llu\n",
                                        (unsigned long long)sig, (unsigned long long)*expectedSignature);
        return false;
    }
    const auto readEntries = [&](Entries& loaded) {
        const uint32_t count = r.u32();
        if (!r.ok || count > kAssetCacheMaxEntries) {
            if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: count=%u ok=%d\n", count, (int)r.ok);
            return false;
        }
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
        return true;
    };
    AssetIndex decoded;
    if (paths_.isHd) {
        uint64_t stampDigest = sig;
        findDxMounts();
        const auto count = r.u32();
        if (count > kAssetCacheMaxEntries) return false;
        for (uint32_t n = 0; n < count; ++n) {
            auto source = std::make_shared<DxSource>();
            source->path = r.str();
            source->key = pathKey(u8path(source->path));
            if (stamped) {
                const auto size = r.u64();
                const auto mtime = r.u64();
                const auto sibling = r.u8();
                const DxSourceStamp stamp{size, mtime, sibling != 0};
                if (sibling > 1 || !decoded.dxSourceStamps_.emplace(source->key, stamp).second) return false;
                stampDigest ^= dxStampDigest(source->key, size, mtime, stamp.siblingPresent);
            }
            source->priority = r.u8();
            if (!endsWith(toLower(source->path), ".meta") || source->priority > 2 || !readEntries(source->entries))
                return false;
            const auto choices = r.u32();
            if (choices > kAssetCacheMaxEntries) return false;
            for (uint32_t i = 0; i < choices; ++i) {
                AssetChoiceInfo choice{r.str(), r.str(), {}, r.str()};
                if (!r.ok || choice.uuid.empty()) return false;
                source->choices.push_back(std::move(choice));
            }
            prepareDxSourceChoices(*source);
            decoded.replaceDxSource(source->key, source);
        }
        if (stamped && r.u64() != stampDigest) return false;
    } else if (!readEntries(decoded.entries_)) return false;
    if (!r.atEnd()) {
        if (profEnabled()) std::fprintf(stderr, "[prof] cache miss: tail off=%zu/%zu\n", r.off, r.n);
        return false;
    }
    entries_ = std::move(decoded.entries_);
    dxSources_ = std::move(decoded.dxSources_);
    dxSourceStamps_ = std::move(decoded.dxSourceStamps_);
    dxStampsComplete_ = stamped;
    dxOwners_ = std::move(decoded.dxOwners_);
    if (paths_.isHd) updateDxChoices();
    sourceSignature_ = sig;
    return true;
} catch (const fs::filesystem_error&) {
    // A malformed UTF-8 path in the disk snapshot is a cache miss.
    return false;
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

// Called under the project's disk gate. invalidateAll can advance the generation during an atomic write.
static void checkSavedGeneration(const AssetIndexStore& store, AssetIndexDiskGate& gate,
                                 uint64_t generation, const std::string& cachePath) {
    gate.usable = store.generation.load() == generation;
    if (!gate.usable) {
        std::error_code ec;
        fs::remove(u8path(cachePath), ec);
    }
}

uint64_t AssetIndex::cacheGeneration() {
    return assetIndexStore().generation.load();
}

std::string assetRequestPath(const std::string& prefabPath) {
    return toLower(withSlashes(u8path(prefabPath).lexically_normal().u8string()));
}

static std::string projectIndexKey(const ProjectPaths& paths) {
    if (paths.isHd) {
        auto key = "hd|" + pathKey(u8path(paths.projectRoot));
        const auto rules = frozenDxScanRules(paths);
        if (rules && !rules->fingerprint.empty()) key += "|scan-filter-v1|" + rules->fingerprint;
        return key;
    }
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

std::shared_ptr<const AssetIndex> AssetIndex::peekReadyForProject(const ProjectPaths& paths) {
    auto& store = assetIndexStore();
    const auto key = projectIndexKey(paths);
    const std::lock_guard<std::mutex> lock(store.mutex);
    const auto request = store.live.find(key);
    return request == store.live.end() ? nullptr : request->second->ready;
}

#ifdef PREFAB_ASSET_INDEX_TESTING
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
                                                                    bool onlyIfRequested,
                                                                    const DxFileInventory* inventory) {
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
    DxFileInventory checkedFiles;
    if (previous) {
        const auto checked = previous->result.get();
        // The monitor normalizes Windows path casing. Hash the same spelling
        // used to build this index so that an alternate path is not a change.
        if (!inventory && checked->paths().isHd) {
            computeAssetSourceSignature(checked->paths(), &checkedFiles);
            inventory = &checkedFiles;
        }
        const auto sig = inventory ? inventory->signature : computeAssetSourceSignature(checked->paths());
        const bool current = checked->sourceSignature_ == sig && (!inventory || checked->dxSnapshotMatches(*inventory));
        const std::lock_guard<std::mutex> lock(store.mutex);
        const auto it = store.live.find(key);
        if (it != store.live.end() && it->second == previous) {
            if (current) return checked;
            store.live.erase(it);
        }
    }
    return forPrefabWithInventory(prefabPath, inventory);
}

std::shared_ptr<const AssetIndex> AssetIndex::forPrefab(const std::string& prefabPath) {
    return forPrefabWithInventory(prefabPath, nullptr);
}

std::shared_ptr<const AssetIndex> AssetIndex::forPrefabWithInventory(const std::string& prefabPath,
                                                                    const DxFileInventory* inventory) {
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
            index->build(paths, inventory);
            if (inventory) index->sourceSignature_ = inventory->signature;
        } else {
            DxFileInventory localInventory;
            if (paths.isHd && !inventory) {
                computeAssetSourceSignature(paths, &localInventory);
                inventory = &localInventory;
            }
            const uint64_t sig = inventory ? inventory->signature : computeAssetSourceSignature(paths);
            bool loaded = false;
            std::shared_ptr<const AssetIndex> previousDx;
            {
                const std::lock_guard<std::mutex> diskLock(diskGate->mutex);
                ProfScope _p("AssetIndex.loadCache");
                const auto preview = diskGate->preview.lock();
                if (diskGate->usable) {
                    std::shared_ptr<const AssetIndex> candidate;
                    if (preview && preview->generation_ == generation &&
                        (preview->sourceSignature_ == sig || (inventory && preview->dxStampsComplete_))) {
                        candidate = preview;
                    } else if (index->loadCache(cachePath, &sig, inventory != nullptr)) {
                        candidate = index;
                    }
                    if (candidate) {
                        loaded = candidate->sourceSignature_ == sig &&
                            (!inventory || candidate->dxSnapshotMatches(*inventory));
                        if (loaded) {
                            result = candidate;
                            if (store.generation.load() == generation) diskGate->preview = result;
                        } else if (inventory && candidate->dxStampsComplete_) previousDx = candidate;
                    }
                }
            }
            if (!loaded) {
                if (previousDx) {
                    if (previousDx != index) *index = *previousDx;
                    index->rebuildDxSources(*inventory, true);
                } else {
                    // A decoded legacy snapshot is only reusable when its entire signature matches.
                    *index = AssetIndex{};
                    index->build(paths, inventory);
                }
                index->generation_ = generation;
                index->sourceSignature_ = sig;
            }
            const bool upgradeDx = loaded && inventory && !result->dxStampsComplete_;
            if (!loaded || upgradeDx) {
                ASSET_INDEX_TEST_HOOK("before-save");
                const std::lock_guard<std::mutex> diskLock(diskGate->mutex);
                if (store.generation.load() == generation) {
                    ProfScope _p("AssetIndex.saveCache");
                    result->saveCache(cachePath, sig, upgradeDx ? inventory : nullptr);
                    diskGate->usable = true;
                    diskGate->preview = result;
                    ASSET_INDEX_TEST_HOOK("after-save");
                    checkSavedGeneration(store, *diskGate, generation, cachePath);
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

AssetIndex::DxUpdate AssetIndex::prepareDx(const ProjectPaths& paths, const std::set<std::string>& changed,
                                            uint64_t signature, size_t& parsed, bool remounted,
                                            const DxUpdate& staged, const std::set<std::string>& unpublished,
                                            const DxFileInventory* inventory) {
    const auto key = projectIndexKey(paths);
    auto& store = assetIndexStore();
    std::shared_ptr<AssetIndexRequest> previous;
    {
        const std::lock_guard<std::mutex> lock(store.mutex);
        const auto it = store.live.find(key);
        if (it != store.live.end()) previous = it->second;
    }
    if (!previous) {
        // A cold project has no in-memory baseline. Strict loading validates its disk snapshot.
        // A concurrently opened tab will use the strict index request too.
        auto current = forPrefabWithInventory((u8path(paths.prefabRoot) / "__resource_context.prefab").u8string(),
                                              inventory);
        return {current, current};
    }
    const auto base = previous->result.get();
    if (remounted) {
        auto next = std::make_shared<AssetIndex>();
        next->paths_ = paths;
        next->generation_ = base->generation_;
        next->sourceSignature_ = signature;
        next->build(paths, inventory);
        return {base, next};
    }
    const bool reuse = staged.next && staged.base == base;
    if (reuse && changed.empty()) return staged;
    auto next = std::make_shared<AssetIndex>(reuse ? *staged.next : *base);
    if (!inventory) {
        next->dxSourceStamps_.clear();
        next->dxStampsComplete_ = false;
    }
    std::set<std::string> metas;
    const auto add = [&](const std::string& path) {
        if (endsWith(path, ".meta")) metas.insert(path);
        else {
            metas.insert(path + ".meta");
            if (endsWith(path, ".png")) metas.insert(path.substr(0, path.size() - 4) + ".plist.meta");
        }
    };
    for (const auto& path : changed) add(path);
    if (!reuse) for (const auto& path : unpublished) add(path);
    std::set<std::string> affected;
    const auto excluded = inventory ? nullptr : dxResourceFileFilter(paths);
    for (const auto& keyPath : metas) {
        const auto old = next->dxSources_.find(keyPath);
        if (old != next->dxSources_.end())
            for (const auto& choice : old->second->choices) affected.insert(choice.uuid);
        const auto file = u8path(keyPath);
        SourcePtr source;
        const bool found = inventory ? inventory->files.count(keyPath) != 0 :
            (!excluded || !excluded(file)) && fs::is_regular_file(file);
        next->dxSourceStamps_.erase(keyPath);
        if (found) {
            // The watcher folds paths for identity. Recover both filename and directory casing for display.
            const auto actual = fs::canonical(file);
            ++parsed;
            if (inventory) {
                const auto stamp = dxSourceStamp(keyPath, *inventory);
                source = next->readDxSource(actual, true, &stamp);
                next->dxSourceStamps_[keyPath] = stamp;
            } else source = next->readDxSource(actual, true);
        }
        if (source) for (const auto& choice : source->choices) affected.insert(choice.uuid);
        next->replaceDxSource(keyPath, std::move(source));
    }
    // A v2 startup preview keeps its identity when validation upgrades the disk cache.
    // Carry that migration into the first live edit so persisting it cannot downgrade to v2.
    if (inventory && !next->dxStampsComplete_ && next->dxSnapshotMatches(*inventory)) {
        for (const auto& item : next->dxSources_)
            next->dxSourceStamps_[item.first] = dxSourceStamp(item.first, *inventory);
        next->dxStampsComplete_ = true;
    }
    next->updateDxChoices(&affected);
    next->sourceSignature_ = signature;
    return {base, next};
}

bool AssetIndex::publishDx(const DxUpdate& update) {
    if (!update.next) return true;
    auto& store = assetIndexStore();
    const auto key = projectIndexKey(update.next->paths_);
    auto request = std::make_shared<AssetIndexRequest>();
    request->ready = update.next;
    request->promise.set_value(update.next);
    const std::lock_guard<std::mutex> lock(store.mutex);
    const auto it = store.live.find(key);
    if (it == store.live.end() || it->second->ready != update.base) return false;
    it->second = std::move(request);
    return true;
}

void AssetIndex::persistDx(const std::shared_ptr<const AssetIndex>& snapshot) {
    auto& store = assetIndexStore();
    const auto key = projectIndexKey(snapshot->paths_);
    std::shared_ptr<AssetIndexDiskGate> gate;
    {
        const std::lock_guard<std::mutex> lock(store.mutex);
        gate = projectDiskGate(store, key);
    }
    const std::lock_guard<std::mutex> diskLock(gate->mutex);
    {
        const std::lock_guard<std::mutex> lock(store.mutex);
        const auto it = store.live.find(key);
        if (it == store.live.end() || it->second->ready != snapshot) return;
        gate->preview = snapshot;
    }
    const auto cache = assetCachePath(key);
    if (!cache.empty()) {
        snapshot->saveCache(cache, snapshot->sourceSignature_);
        checkSavedGeneration(store, *gate, snapshot->generation_, cache);
    }
}

const AssetIndex::Entry* AssetIndex::lookup(const std::string& uuid) const {
    if (paths_.isHd) {
        const auto owners = dxOwners_.find(uuid);
        return owners == dxOwners_.end() ? nullptr : &owners->second.back()->entries.at(uuid);
    }
    const auto it = entries_.find(uuid);
    return it == entries_.end() ? nullptr : &it->second;
}

std::string AssetIndex::resolvePath(const std::string& uuid) const {
    const auto* entry = lookup(uuid);
    return entry && !entry->isSprite ? entry->path : "";
}

std::string AssetIndex::resolveAtlasPath(const std::string& uuid) const {
    return resolvePath(uuid);
}

const SpriteMeta* AssetIndex::resolveSpriteFrame(const std::string& uuid) const {
    const auto* entry = lookup(uuid);
    return entry && entry->isSprite ? &entry->sprite : nullptr;
}

std::vector<AtlasAnimationGroup> AssetIndex::atlasAnimationGroups(const std::string& atlasUuid) const {
    if (!paths_.isHd || atlasUuid.empty()) return {};
    const auto atlas = resolveAtlasPath(atlasUuid);
    if (toLower(u8path(atlas).extension().u8string()) != ".plist") return {};
    const auto source = dxSources_.find(pathKey(u8path(atlas + ".meta")));
    if (source == dxSources_.end()) return {};

    // Match Creator's atlas-animation-groups.js: a numeric suffix before an optional extension.
    const auto split = [](std::string_view name, uint64_t& index) -> size_t {
        const auto underscore = name.rfind('_');
        if (underscore == 0 || underscore == name.npos || underscore + 1 == name.size()) return name.npos;
        const auto end = name.data() + name.size();
        const auto result = std::from_chars(name.data() + underscore + 1, end, index);
        if (result.ec != std::errc{} || result.ptr != end || index > 9007199254740991ULL) return name.npos;
        return underscore;
    };
    std::map<std::string, std::vector<std::pair<uint64_t, std::string>>> groups;
    for (const auto& [uuid, entry] : source->second->entries) {
        if (!entry.isSprite || lookup(uuid) != &entry) continue;
        const std::string_view name = entry.sprite.sprite;
        uint64_t index = 0;
        auto prefix = split(name, index);
        if (prefix == name.npos) {
            const auto dot = name.rfind('.');
            if (dot != name.npos && dot + 1 < name.size() && name.find('/', dot) == name.npos)
                prefix = split(name.substr(0, dot), index);
        }
        if (prefix != name.npos) groups[std::string(name.substr(0, prefix))].emplace_back(index, uuid);
    }

    std::vector<AtlasAnimationGroup> result;
    result.reserve(groups.size());
    for (auto& [name, frames] : groups) {
        std::sort(frames.begin(), frames.end());
        AtlasAnimationGroup group{name, {}, false};
        for (size_t i = 0; i < frames.size(); ++i) {
            if (i > 0 && frames[i - 1].first == frames[i].first) group.duplicateIndices = true;
            group.frames.push_back(std::move(frames[i].second));
        }
        result.push_back(std::move(group));
    }
    return result;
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
    const Entries* entries = &entries_;
    if (paths_.isHd) {
        const auto source = dxSources_.find(pathKey(u8path(atlas + ".meta")));
        if (source == dxSources_.end()) return nullptr;
        entries = &source->second->entries;
    }
    for (const auto& kv : *entries) {
        if (paths_.isHd && lookup(kv.first) != &kv.second) continue;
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
    const auto path = resolvePath(uuid);
    if (toLower(path).size() >= 4 && toLower(path).compare(toLower(path).size() - 4, 4, ".png") == 0) {
        return path;
    }
    return "";
}

std::vector<std::string> AssetIndex::fontFiles() const {
    std::vector<std::string> out;
    const auto add = [&](const Entry& e) {
        if (e.isSprite || e.path.empty()) return;
        const std::string lower = toLower(e.path);
        if (!endsWith(lower, ".ttf") && !endsWith(lower, ".otf") && !endsWith(lower, ".ttc")
            && !endsWith(lower, ".otc")) {
            return;
        }
        out.push_back(lower);
    };
    if (paths_.isHd) {
        for (const auto& item : dxOwners_) add(item.second.back()->entries.at(item.first));
    } else for (const auto& item : entries_) add(item.second);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace pr
