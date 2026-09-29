// asset_index.cpp — UUID → 资源索引（对应 uuid_index.py 与 core.detect_paths）
#include "asset_index.h"
#include "json_util.h"

#include <algorithm>
#include <cctype>
#include <mutex>

namespace pr {

namespace {

std::string toLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string withSlashes(std::string s) {
    for (auto& c : s) if (c == '\\') c = '/';
    return s;
}

std::vector<std::string> splitSlashes(const std::string& s) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        const size_t pos = s.find('/', start);
        if (pos == std::string::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

std::string joinParts(const std::vector<std::string>& parts, size_t count) {
    std::string out;
    for (size_t i = 0; i < count; i++) {
        if (!out.empty()) out += '/';
        out += parts[i];
    }
    return out;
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

} // namespace

ProjectPaths detectProjectPaths(const std::string& prefabPath) {
    ProjectPaths paths;
    std::error_code ec;
    const fs::path abs = fs::absolute(u8path(prefabPath), ec);
    const std::string normalized = withSlashes(abs.u8string());
    const std::vector<std::string> parts = splitSlashes(normalized);

    std::string projectRoot;
    for (size_t i = 1; i < parts.size(); i++) {
        if (toLower(parts[i]) != "assets") continue;
        const fs::path candidate = u8path(joinParts(parts, i));
        if (fs::exists(candidate / "assets" / "Prefab", ec)) {
            projectRoot = candidate.u8string();
            break;
        }
    }
    if (projectRoot.empty()) {
        const size_t keep = parts.size() > 3 ? parts.size() - 3 : (parts.empty() ? 0 : 1);
        projectRoot = joinParts(parts, keep);
    }

    paths.projectRoot = projectRoot;
    const fs::path project = u8path(projectRoot);
    const fs::path toolsRoot = project.parent_path().parent_path();
    const fs::path repoRoot = toolsRoot.parent_path();
    paths.clientMui = (repoRoot / "client" / "mui").u8string();
    paths.atlasRoot = (repoRoot / "client" / "mui" / "UIAtlas2").u8string();
    paths.prefabRoot = (project / "assets" / "Prefab").u8string();
    return paths;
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
    paths_ = paths;
    const std::string assetsDir = (u8path(paths.projectRoot) / "assets").u8string();
    const std::string textureRoot =
        (u8path(paths.atlasRoot).parent_path() / "Texture").u8string();

    // 一次遍历 assets，按参考实现的处理顺序分三类消费
    std::vector<std::string> fontMetas, plistMetasFromAssets, pngMetasFromAssets;
    std::error_code ec;
    if (fs::is_directory(u8path(assetsDir), ec)) {
        for (fs::recursive_directory_iterator it(u8path(assetsDir), ec), end; it != end;
             it.increment(ec)) {
            if (ec) break;
            if (!it->is_regular_file(ec)) continue;
            const std::string name = toLower(it->path().filename().u8string());
            const std::string full = it->path().u8string();
            if (endsWith(name, ".ttf.meta") || endsWith(name, ".ttc.meta")
                || endsWith(name, ".otf.meta") || endsWith(name, ".fnt.meta")) {
                fontMetas.push_back(full);
            } else if (endsWith(name, ".plist.meta")) {
                plistMetasFromAssets.push_back(full);
            } else if (endsWith(name, ".png.meta")) {
                pngMetasFromAssets.push_back(full);
            }
        }
    }

    // 1) 字体：uuid → 字体文件（参考实现用 os.walk 单独一遍）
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
    // 2) assets 下的 .plist.meta
    for (const std::string& metaPath : plistMetasFromAssets) parsePlistMeta(metaPath);
    // 3) 图集目录下的 .plist.meta
    std::vector<std::string> plistMetasFromAtlas;
    scanDir(paths.atlasRoot, ".plist.meta", plistMetasFromAtlas);
    for (const std::string& metaPath : plistMetasFromAtlas) parsePlistMeta(metaPath);
    // 4) assets 下的 .png.meta
    for (const std::string& metaPath : pngMetasFromAssets) parseTextureMeta(metaPath);
    // 5) 贴图目录下的 .png.meta
    std::vector<std::string> pngMetasFromTexture;
    scanDir(textureRoot, ".png.meta", pngMetasFromTexture);
    for (const std::string& metaPath : pngMetasFromTexture) parseTextureMeta(metaPath);
}

const AssetIndex& AssetIndex::forPrefab(const std::string& prefabPath) {
    static std::map<std::string, std::unique_ptr<AssetIndex>> cache;
    // 进程内全局缓存：GUI 的后台线程（切图导出）与渲染线程可能并发调用，必须加锁
    static std::mutex cacheMutex;
    const std::lock_guard<std::mutex> lock(cacheMutex);
    const ProjectPaths paths = detectProjectPaths(prefabPath);
    const std::string key = toLower(withSlashes(paths.projectRoot)) + "|"
                          + toLower(withSlashes(paths.atlasRoot));
    auto it = cache.find(key);
    if (it != cache.end()) return *it->second;
    auto index = std::make_unique<AssetIndex>();
    index->build(paths);
    const AssetIndex* result = index.get();
    cache[key] = std::move(index);
    return *result;
}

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

} // namespace pr