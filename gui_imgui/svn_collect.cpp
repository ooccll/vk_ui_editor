#include "svn_commit.h"
#include "third_party/nlohmann/json.hpp"
#include <windows.h>
#include <algorithm>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <stdexcept>

namespace svn_commit {
using Json = nlohmann::ordered_json;
namespace {
std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}
std::string read(const fs::path& p, const Cancellation& cancel) {
    checkCancelled(cancel);
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("无法读取：" + p.u8string());
    std::string body; char buffer[65536];
    while (f) { checkCancelled(cancel); f.read(buffer, sizeof(buffer)); body.append(buffer, size_t(f.gcount())); }
    return body;
}
Json json(const fs::path& p, const Cancellation& cancel) {
    try { return Json::parse(read(p, cancel), [&](int, Json::parse_event_t, Json&) { checkCancelled(cancel); return true; }); }
    catch (const Cancelled&) { throw; }
    catch (const std::exception& e) { throw std::runtime_error("JSON 读取失败：" + p.u8string() + "；" + e.what()); }
}
bool under(const fs::path& p, const fs::path& dir) {
    auto a = pathKey(p), b = pathKey(dir);
    return a == b || (a.size() > b.size() && a.compare(0, b.size(), b) == 0 && a[b.size()] == '/');
}
fs::path relativePath(std::string value) {
    std::replace(value.begin(), value.end(), '\\', '/');
    if (value.rfind("assets/", 0) == 0) value.erase(0, 7);
    auto p = fs::u8path(value).lexically_normal();
    if (p.is_absolute() || p.has_root_name()) throw std::runtime_error("资源路径不是相对路径：" + value);
    for (const auto& part : p) if (part == "..") throw std::runtime_error("资源路径超出工程：" + value);
    return p;
}
void refs(const Json& j, std::set<std::string>& uuids, std::set<std::string>& scripts, const Cancellation& cancel) {
    checkCancelled(cancel);
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.key() == "__uuid__" && it.value().is_string()) uuids.insert(it.value().get<std::string>());
            else if (it.key() == "scriptPath" && it.value().is_string()) scripts.insert(it.value().get<std::string>());
            else refs(it.value(), uuids, scripts, cancel);
        }
    } else if (j.is_array()) for (const auto& v : j) refs(v, uuids, scripts, cancel);
}
struct Collector {
    Cancellation cancel;
    Progress progress;
    Candidates result;
    std::map<std::string, fs::path> files, dirs;
    struct MetaResource { fs::path relative; std::string key; };
    using MetaIndex = std::map<std::string, std::vector<MetaResource>>;
    std::map<std::string, MetaIndex> metaIndexes;
    std::map<std::string, Json> maps;
    std::set<std::string> seenAnims, seenLua, unresolved;
    fs::path project, mui;
    bool dx = false;
    void file(const fs::path& p, bool meta = false) {
        checkCancelled(cancel);
        if (fs::is_regular_file(p)) files[pathKey(p)] = dx ? fs::canonical(p) : fs::absolute(p).lexically_normal();
        if (meta) file(fs::path(p.wstring() + L".meta"));
    }
    void directory(const fs::path& p) {
        checkCancelled(cancel);
        if (fs::is_directory(p)) dirs[pathKey(p)] = fs::absolute(p).lexically_normal();
    }
    void locate(const fs::path& prefab) {
        project.clear();
        for (auto p = prefab.parent_path(); !p.empty(); p = p.parent_path()) {
            if (lower(p.filename().u8string()) == "assets" && fs::is_directory(p / "Prefab")) {
                project = p.parent_path(); break;
            }
            if (p == p.parent_path()) break;
        }
        if (project.empty()) throw std::runtime_error("预制不在 Cocos 工程 assets/Prefab 中：" + prefab.u8string());
        const auto base = project.parent_path().parent_path().parent_path();
        dx = lower(project.filename().u8string()) == "project_hd";
        if (dx) {
            const auto profile = json(project / "settings/creator-luacpp-support.json", cancel);
            const auto configured = profile.value("path", std::string{});
            if (configured.empty()) throw std::runtime_error("DX 工程未设置客户端导出目录");
            mui = fs::weakly_canonical(project / fs::u8path(configured));
        } else mui = fs::is_directory(base / "mui") ? base / "mui" : base / "client" / "mui";
        if (!fs::is_directory(mui)) throw std::runtime_error("未找到客户端 mui：" + mui.u8string());
    }
    void atlas(const fs::path& rel) {
        if (lower(rel.extension().u8string()) != ".plist") return;
        for (const auto& root : {project / "assets", mui}) {
            const auto base = root / rel;
            if (!fs::is_regular_file(base)) continue;
            for (const auto* suffix : {".plist", ".png", ".ktx", ".json", ".meta"}) {
                auto p = base; p.replace_extension(suffix); file(p, true);
            }
        }
        if (lower(rel.generic_u8string()).rfind("uiatlas2/", 0) == 0 ||
            (dx && lower(rel.generic_u8string()).rfind("uiatlas/", 0) == 0))
            directory(project / rel.parent_path() / rel.stem());
    }
    void asset(const fs::path& rel) {
        const auto ext = lower(rel.extension().u8string()), name = lower(rel.generic_u8string());
        const std::set<std::string> extensions{".png", ".plist", ".ktx", ".jpg", ".jpeg", ".json", ".webp", ".prefab", ".anim"};
        if (!dx && !extensions.count(ext) && name.find("uiatlas") == std::string::npos && name.find("texture") == std::string::npos) return;
        const auto p = project / "assets" / rel;
        file(p, true);
        if (dx || name.rfind("uiatlas2/", 0) == 0) file(mui / rel, true);
        atlas(rel);
        if (ext == ".anim" && fs::is_regular_file(p) && seenAnims.insert(pathKey(p)).second) {
            std::set<std::string> ids, scripts; refs(json(p, cancel), ids, scripts, cancel); resolve(ids, p);
        }
    }
    void indexMeta(const Json& meta, const MetaResource& resource, MetaIndex& index) {
        checkCancelled(cancel);
        if (!meta.is_object()) return;
        const auto uuid = meta.find("uuid");
        if (uuid != meta.end() && uuid->is_string() && !uuid->get_ref<const std::string&>().empty()) {
            auto& resources = index[uuid->get<std::string>()];
            if (std::none_of(resources.begin(), resources.end(), [&](const MetaResource& r) { return r.key == resource.key; }))
                resources.push_back(resource);
        }
        const auto children = meta.find("subMetas");
        if (children != meta.end() && children->is_object())
            for (const auto& child : *children) indexMeta(child, resource, index);
    }
    const MetaIndex& metaIndex() {
        const auto key = pathKey(project);
        auto existing = metaIndexes.find(key);
        if (existing != metaIndexes.end()) return existing->second;
        if (progress) progress("正在扫描资源 META…");
        MetaIndex index;
        const auto root = project / "assets";
        std::set<std::string> visited, seenMetas;
        std::vector<fs::path> pending{root};
        while (!pending.empty()) {
            checkCancelled(cancel);
            const auto dir = pending.back(); pending.pop_back();
            if (!visited.insert(pathKey(dir)).second) continue;
            // Traverse junctions explicitly, retaining assets-relative spelling for
            // atlas companion/source discovery while deduplicating physical paths.
            std::vector<fs::path> entries;
            for (const auto& entry : fs::directory_iterator(dir)) {
                checkCancelled(cancel); entries.push_back(entry.path());
            }
            std::sort(entries.begin(), entries.end());
            std::vector<fs::path> subdirs;
            for (const auto& path : entries) {
                checkCancelled(cancel);
                if (fs::is_directory(path)) { subdirs.push_back(path); continue; }
                if (lower(path.extension().u8string()) != ".meta" || !fs::is_regular_file(path) ||
                    !seenMetas.insert(pathKey(path)).second) continue;
                auto resource = path; resource.replace_extension();
                if (!fs::is_regular_file(resource)) continue;
                Json meta;
                try {
                    meta = json(path, cancel);
                    if (!meta.is_object()) throw std::runtime_error("META 必须是对象：" + path.u8string());
                } catch (const Cancelled&) { throw; }
                  catch (const std::exception& e) { result.log.push_back("META 索引读取失败：" + std::string(e.what())); continue; }
                indexMeta(meta, {resource.lexically_relative(root), pathKey(resource)}, index);
            }
            pending.insert(pending.end(), subdirs.rbegin(), subdirs.rend());
        }
        return metaIndexes.emplace(key, std::move(index)).first->second;
    }
    const Json& libraryMap() {
        const auto key = pathKey(project);
        if (!maps.count(key)) {
            auto& map = maps[key]; map = Json::object();
            const auto p = project / "library" / "uuid-to-mtime.json";
            if (fs::is_regular_file(p)) {
                try {
                    auto value = json(p, cancel);
                    if (!value.is_object()) throw std::runtime_error("UUID 映射格式无效：" + p.u8string());
                    map = std::move(value);
                } catch (const Cancelled&) { throw; }
                  catch (const std::exception& e) { result.log.push_back("无法读取兼容 UUID 映射：" + std::string(e.what())); }
            }
        }
        return maps.at(key);
    }
    void resolve(const std::set<std::string>& ids, const fs::path& source) {
        if (ids.empty()) return;
        const auto& index = metaIndex();
        for (const auto& id : ids) {
            checkCancelled(cancel);
            const auto found = index.find(id);
            if (found != index.end()) {
                if (found->second.size() > 1) {
                    std::string message = "UUID 对应多个资源：" + id + "；引用文件：" + source.u8string();
                    for (const auto& resource : found->second) message += "；" + (project / "assets" / resource.relative).u8string();
                    throw std::runtime_error(message);
                }
                asset(found->second.front().relative); continue;
            }
            const auto& map = libraryMap();
            const auto it = map.find(id);
            std::string rel;
            if (it != map.end()) {
                if (it->is_object() && it->contains("relativePath") && (*it)["relativePath"].is_string()) rel = (*it)["relativePath"].get<std::string>();
                else if (it->is_array() && it->size() >= 2 && (*it)[1].is_string()) rel = (*it)[1].get<std::string>();
                else throw std::runtime_error("UUID 映射条目格式无效：" + id);
            }
            if (!rel.empty() && fs::is_regular_file(project / "assets" / relativePath(rel))) {
                asset(relativePath(rel)); continue;
            }
            if (unresolved.insert(pathKey(source) + "\n" + id).second)
                result.log.push_back("UUID 无法解析：" + id + "；引用文件：" + source.u8string());
        }
    }
    void lua(const fs::path& p) {
        if (!fs::is_regular_file(p) || !seenLua.insert(pathKey(p)).second) return;
        file(p);
        const auto body = read(p, cancel);
        const std::regex literal(R"re(["']([^"'\r\n]+)["'])re");
        for (auto it = std::sregex_iterator(body.begin(), body.end(), literal); it != std::sregex_iterator(); ++it) {
            checkCancelled(cancel);
            auto s = (*it)[1].str(); std::replace(s.begin(), s.end(), '\\', '/');
            if (s.rfind("Resource/", 0) == 0) {
                auto rel = relativePath(s); file(project / "assets" / rel, true); file(mui / rel, true);
            } else if (lower(s).find("uiatlas2/") != std::string::npos && lower(fs::u8path(s).extension().u8string()) == ".plist")
                atlas(relativePath(s));
        }
        for (const auto* name : {"UISystemMenuTab", "UINameCardTab"})
            if (body.find(name) != std::string::npos) lua(mui / "Lua" / "Tab" / (std::string(name) + ".lua"));
        // Intentionally do not traverse PREFAB_ID/AddPrefab dynamic child references.
    }
    void prefab(const fs::path& p) {
        checkCancelled(cancel);
        if (!fs::is_regular_file(p)) throw std::runtime_error("预制不存在：" + p.u8string());
        locate(p); file(p, true);
        auto mirror = mui / p.lexically_relative(project / "assets"); mirror += L".ccreator";
        file(mirror);
        if (!fs::is_regular_file(mirror)) throw std::runtime_error("缺少预制镜像：" + mirror.u8string());
        std::set<std::string> ids, scripts; refs(json(p, cancel), ids, scripts, cancel); resolve(ids, p);
        for (const auto& s : scripts) if (lower(fs::u8path(s).extension().u8string()) == ".lua") lua(mui / relativePath(s));
        for (const auto* rel : {"Lua/Tab/UISpriteNameToFileTab.lua", "Lua/Def/PREFAB_ID.lua", "Lua/Def/VIEW_ID.lua",
                               "Lua/Tab/UIPrefabTab.lua", "Lua/Tab/UIViewTab.lua", "Tab/UIViewTab.xls", "Tab/UIPrefabTab.xls"})
            file(mui / rel);
        if (dx) {
            for (const auto* rel : {"Scheme/Case/UIPrefabTab.tab", "Scheme/Case/UIViewTab.tab"})
                file(mui / rel);
        } else {
            directory(mui / "Resource");
        }
    }
};
}
std::string pathKey(const fs::path& p) {
    auto s = fs::weakly_canonical(fs::absolute(p)).generic_wstring();
    CharLowerBuffW(s.data(), DWORD(s.size()));
    return fs::path(s).generic_u8string();
}
Candidates collect(const std::vector<fs::path>& prefabs, const Progress& progress, const Cancellation& cancel) {
    checkCancelled(cancel);
    if (progress) progress("正在收集关联资源…");
    Collector c; c.cancel = cancel; c.progress = progress; std::set<std::string> seen;
    for (const auto& p : prefabs) if (seen.insert(pathKey(p)).second) {
        const auto path = fs::absolute(p).lexically_normal();
        c.prefab(path);
    }
    for (const auto& [key, dir] : c.dirs) {
        checkCancelled(cancel);
        bool covered = false;
        for (const auto& [other, parent] : c.dirs) if (key != other && under(dir, parent)) { covered = true; break; }
        if (!covered) c.result.directories.push_back(dir);
    }
    for (const auto& [key, p] : c.files) {
        checkCancelled(cancel);
        bool covered = false;
        for (const auto& dir : c.result.directories) if (under(p, dir)) { covered = true; break; }
        if (!covered) c.result.files.push_back(p);
    }
    checkCancelled(cancel); return c.result;
}
}
