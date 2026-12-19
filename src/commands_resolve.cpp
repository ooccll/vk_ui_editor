// commands_resolve.cpp — resolve 子命令：PrefabID 名 → .prefab 路径（prefab_id_resolver 移植）
//
// 对应参考实现 prefab_id_resolver.resolve_prefab_name；--all 额外导出两张映射表，
// 供 Python↔C++ 对拍。
#include "prefab_id_resolver.h"
#include "asset_index.h"
#include "render_cli.h"

#include <cctype>
#include <cstdlib>

namespace {

// core.detect_paths 的 client_mui 推导（从 prefab 根回溯 assets → project → repo → client/mui）
std::string detectClientMui(const std::string& prefabRoot) {
    std::error_code ec;
    const fs::path absRoot = fs::absolute(u8path(prefabRoot), ec);
    std::vector<std::string> parts;
    for (const auto& seg : absRoot) parts.push_back(seg.string());

    fs::path projectRoot;
    for (size_t i = 0; i < parts.size(); i++) {
        std::string lower = parts[i];
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower == "assets" && i > 0) {
            fs::path candidate;
            for (size_t k = 0; k < i; k++) candidate /= parts[k];
            if (fs::exists(candidate / "assets" / "Prefab", ec)) { projectRoot = candidate; break; }
        }
    }
    if (projectRoot.empty()) return "";
    const fs::path toolsRoot = projectRoot.parent_path().parent_path();
    const fs::path repoRoot = toolsRoot.parent_path();
    return (repoRoot / "client" / "mui").u8string();
}

} // namespace

int cmdResolve(const Args& a) {
    const std::string prefabRoot = a.optPresent("prefab-root") ? a.get("prefab-root") : "";
    std::string clientMui = a.optPresent("client-mui") ? a.get("client-mui") : "";
    if (clientMui.empty()) {
        const char* env = std::getenv("PREFAB_CLIENT_MUI");
        if (env != nullptr && env[0] != '\0') clientMui = env;
    }
    bool dx = !prefabRoot.empty() && !pr::hdProjectRoot(prefabRoot).empty();
    if (clientMui.empty() && !prefabRoot.empty()) {
        clientMui = dx ? pr::detectProjectPaths(prefabRoot).productUiRoot : detectClientMui(prefabRoot);
    }
    if (clientMui.empty()) {
        printErr("resolve 需要 --client-mui R（client/mui 目录），或提供 --prefab-root 以便自动推导"
                 "（亦可用环境变量 PREFAB_CLIENT_MUI）");
        return 2;
    }

    std::error_code ec;
    dx = dx || fs::is_regular_file(u8path(clientMui) / pr::kDxPrefabTablePath, ec);
    const pr::PrefabIdResolver resolver(u8path(clientMui), dx);

    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["client_mui"] = clientMui;
    out["name_count"] = resolver.nameToId().size();
    out["info_count"] = resolver.idToInfo().size();

    if (a.has("all")) {
        ordered_json names = ordered_json::array();
        for (const auto& kv : resolver.nameToId()) {
            ordered_json e = ordered_json::object();
            e["name"] = kv.first;
            e["id"] = kv.second;
            const auto infoIt = resolver.idToInfo().find(kv.second);
            if (infoIt != resolver.idToInfo().end()) {
                e["szFilePath"] = infoIt->second.filePath;
                e["szPrefabName"] = infoIt->second.prefabName;
            } else {
                e["szFilePath"] = nullptr;
                e["szPrefabName"] = nullptr;
            }
            e["path"] = nullptr;
            if (!prefabRoot.empty()) {
                const auto resolved = resolver.resolvePrefabName(kv.first, u8path(prefabRoot));
                if (resolved) e["path"] = resolved->u8string();
            }
            names.push_back(std::move(e));
        }
        out["names"] = std::move(names);

        ordered_json infos = ordered_json::array();
        for (const auto& kv : resolver.idToInfo()) {
            ordered_json e = ordered_json::object();
            e["id"] = kv.first;
            e["szFilePath"] = kv.second.filePath;
            e["szPrefabName"] = kv.second.prefabName;
            infos.push_back(std::move(e));
        }
        out["infos"] = std::move(infos);
    }

    const std::vector<std::string> names = a.getAll("name");
    if (!names.empty()) {
        ordered_json results = ordered_json::array();
        for (const std::string& name : names) {
            ordered_json e = ordered_json::object();
            e["name"] = name;
            const auto idIt = resolver.nameToId().find(name);
            e["id"] = (idIt == resolver.nameToId().end()) ? ordered_json(nullptr) : ordered_json(idIt->second);
            e["path"] = nullptr;
            if (!prefabRoot.empty()) {
                const auto resolved = resolver.resolvePrefabName(name, u8path(prefabRoot));
                if (resolved) e["path"] = resolved->u8string();
            }
            results.push_back(std::move(e));
        }
        out["results"] = std::move(results);
    }

    const std::string outPath = a.optPresent("out") ? a.get("out") : "";
    if (outPath.empty()) {
        printJson(out, a.has("pretty"));
    } else {
        std::string werr;
        if (!writeFileBin(u8path(outPath), out.dump(a.has("pretty") ? 2 : -1), werr)) {
            printErr(werr);
            return 1;
        }
        ordered_json ack = ordered_json::object();
        ack["ok"] = true;
        ack["output"] = outPath;
        ack["name_count"] = out["name_count"];
        ack["info_count"] = out["info_count"];
        printJson(ack, a.has("pretty"));
    }
    return 0;
}
