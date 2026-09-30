// commands_search.cpp — search 子命令：基于 schema v9 索引的关键词/精灵名/相似度检索
//
// 与参考实现 search_index.py 的三个入口一一对应：
//   --query    → search_prefabs（按 (-score, bucket, rel_path) 排序，取前 limit 条）
//   --sprite   → search_prefabs_by_sprite_name（按命中节点数排序，默认不截断）
//   --similar  → find_similar_prefabs（需现场解析目标 prefab，按其结构指纹打分）
// 本命令只输出检索事实，不做通过/失败判定。
#include "render_cli.h"
#include "json_util.h"
#include "prefab_tree.h"
#include "search_index.h"

#include <chrono>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

std::string executableDir() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    std::string path(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), path.data(), len, nullptr, nullptr);
    return fs::path(u8path(path)).parent_path().u8string();
#else
    return "";
#endif
}

// 结果投影：只保留定位/判定所需的字段（避免把 search_text、fingerprint 全量回吐）
ordered_json projectResult(const ordered_json& item, bool withSprite) {
    static const char* kKeys[] = {"name",  "rel_path",    "path",  "bucket", "type",
                                  "prefab_kind", "size", "node_count", "tags", "score", "reasons"};
    ordered_json out = ordered_json::object();
    for (const char* key : kKeys) out[key] = pr::member(item, key);
    if (withSprite) {
        out["score_float"] = pr::member(item, "score_float");
        out["sprite_matches"] = pr::member(item, "sprite_matches");
    }
    return out;
}

std::string defaultIndexPath(const std::string& exeDir) {
    const char* env = std::getenv("PREFAB_SEARCH_INDEX");
    if (env != nullptr && env[0] != '\0') return env;
    if (!exeDir.empty()) {
        fs::path candidate = u8path(exeDir) / ".." / "prefab_preview" / "prefab_search_index.json";
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec)) return candidate.lexically_normal().u8string();
    }
    return "";
}

} // namespace

int cmdSearch(const Args& a) {
    const bool hasQuery = a.optPresent("query");
    const bool hasSprite = a.optPresent("sprite");
    const bool hasSimilar = a.optPresent("similar");
    const bool hasAnalyze = a.optPresent("analyze");
    const std::string query = hasQuery ? a.get("query") : "";
    const std::string sprite = hasSprite ? a.get("sprite") : "";
    const std::string similar = hasSimilar ? a.get("similar") : "";
    const std::string analyze = hasAnalyze ? a.get("analyze") : "";
    const int modes = (hasQuery ? 1 : 0) + (hasSprite ? 1 : 0) + (hasSimilar ? 1 : 0) + (hasAnalyze ? 1 : 0);
    if (!a.has("build-index") && !a.has("export-json") && modes != 1) {
        printErr("用法: prefab_render search --index <索引.json> "
                 "(--query Q | --sprite NAME | --similar PREFAB | --analyze PREFAB) "
                 "[--limit N] [--prefab-root R] [--out 结果.json] [--pretty]\n"
                 "  或: prefab_render search --build-index --prefab-root R --out 索引.json");
        return 2;
    }

    const std::string mode = hasQuery ? "query"
                             : (hasSprite ? "sprite"
                                          : (hasSimilar ? "similar" : "analyze"));

    // --build-index：全量构建 schema v9 索引（对应 build_search_index，无需读取既有索引）
    if (a.has("build-index")) {
        const std::string root = a.get("prefab-root");
        const std::string outPath = a.optPresent("out") ? a.get("out") : "";
        if (root.empty() || outPath.empty()) {
            printErr("--build-index 需要 --prefab-root R 与 --out 索引.json");
            return 2;
        }
        ordered_json built;
        std::string err;
        pr::BuildStats stats;
        const auto t0 = std::chrono::steady_clock::now();
        // 默认走增量：以 --out 上已有的 PBIX 为基线，没有基线或加了 --full 时自动全量
        bool ok = false;
        if (a.has("full")) {
            ok = pr::buildSearchIndex(u8path(root), u8path(outPath), built, err);
            stats.incremental = false;
            stats.analyzed = ok ? pr::intOr(pr::member(built, "total_prefabs"), 0) : 0;
            stats.wroteIndex = ok && !outPath.empty();
        } else {
            ok = pr::buildSearchIndexIncremental(u8path(root), u8path(outPath), built, &stats, err);
        }
        if (!ok) {
            printErr(err);
            return 1;
        }
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        ordered_json ack = ordered_json::object();
        ack["ok"] = true;
        ack["mode"] = "build-index";
        ack["output"] = outPath;
        ack["total_prefabs"] = built["total_prefabs"];
        ack["failed_count"] = built["failed_count"];
        ack["seconds"] = secs;
        ack["incremental"] = stats.incremental;
        ack["analyzed"] = stats.analyzed;
        ack["reused"] = stats.reused;
        ack["removed"] = stats.removed;
        ack["aux_changed"] = stats.auxChanged;
        ack["wrote_index"] = stats.wroteIndex;
        if (built["failed_count"].get<size_t>() > 0) ack["failed_sample"] = built["failed"];
        printJson(ack, a.has("pretty"));
        return 0;
    }

    // --export-json：把索引（含 PBIX）按 schema v9 JSON 导出，供 Python 侧与对拍测试使用
    if (a.has("export-json")) {
        const std::string idx = a.optPresent("index") ? a.get("index") : defaultIndexPath(executableDir());
        if (idx.empty()) {
            printErr("--export-json 需要 --index，或设置 PREFAB_SEARCH_INDEX");
            return 2;
        }
        ordered_json index;
        std::string err;
        if (!pr::loadSearchIndex(u8path(idx), index, err)) {
            printErr(err);
            return 1;
        }
        const std::string outPath = a.optPresent("out") ? a.get("out") : "";
        if (outPath.empty()) {
            printJson(index, a.has("pretty"));
            return 0;
        }
        std::string werr;
        if (!writeFileBin(u8path(outPath), index.dump(a.has("pretty") ? 2 : -1), werr)) {
            printErr(werr);
            return 1;
        }
        ordered_json ack = ordered_json::object();
        ack["ok"] = true;
        ack["mode"] = "export-json";
        ack["output"] = outPath;
        ack["total_prefabs"] = index["total_prefabs"];
        printJson(ack, a.has("pretty"));
        return 0;
    }

    std::string indexPath = a.optPresent("index") ? a.get("index") : defaultIndexPath(executableDir());
    if (indexPath.empty()) {
        printErr("未指定 --index，且未能在可执行文件同级 ../prefab_preview/ 找到 prefab_search_index.json"
                 "（可用环境变量 PREFAB_SEARCH_INDEX 指定）");
        return 2;
    }

    ordered_json index;
    std::string err;
    if (!pr::loadSearchIndex(u8path(indexPath), index, err)) {
        printErr(err);
        return 1;
    }

    const bool limitGiven = a.optPresent("limit");
    int limit = 30;
    if (limitGiven && !parseIntStrict(a.get("limit"), limit, 0, 100000)) {
        printErr("--limit 需要 0..100000 的整数");
        return 2;
    }

    ordered_json results = ordered_json::array();
    const auto tQuery0 = std::chrono::steady_clock::now();
    if (mode == "query") {
        for (ordered_json& r : pr::searchPrefabs(index, query, limitGiven ? limit : 30))
            results.push_back(projectResult(r, false));
    } else if (mode == "sprite") {
        std::vector<ordered_json> all = pr::searchPrefabsBySpriteName(index, sprite);
        // Python 语义不截断；显式给出 --limit>0 时仅截断输出展示
        const size_t keep = (limitGiven && limit > 0 && static_cast<size_t>(limit) < all.size())
                                ? static_cast<size_t>(limit) : all.size();
        for (size_t i = 0; i < keep; i++) results.push_back(projectResult(all[i], true));
    } else {
        // similar / analyze：均需现场解析目标 prefab
        const std::string prefabRoot = a.optPresent("prefab-root")
                                           ? a.get("prefab-root")
                                           : pr::strOr(pr::member(index, "prefab_root"), "");
        const fs::path prefabPath = resolvePrefabPath(mode == "analyze" ? analyze : similar);
        pr::PrefabTree tree;
        if (!pr::loadPrefabTree(prefabPath, tree, err)) {
            printErr(err);
            return 1;
        }
        ordered_json target;
        try {
            // 与 Python find_similar_prefabs 一致：不传 sprite 别名 / tab 描述
            // （auxRoot 仍传规范根，保证 bucket/tags/路径词元与索引条目同一口径）
            target = pr::analyzePrefab(tree, prefabPath, u8path(prefabRoot),
                                       pr::canonicalPrefabRoot(u8path(prefabRoot)));
        } catch (const std::exception& e) {
            printErr(std::string("分析目标 prefab 失败: ") + e.what());
            return 1;
        }
        if (mode == "analyze") {
            ordered_json out = ordered_json::object();
            out["ok"] = true;
            out["mode"] = mode;
            out["index"] = indexPath;
            out["item"] = std::move(target);
            printJson(out, a.has("pretty"));
            return 0;
        }
        for (ordered_json& r : pr::findSimilarPrefabs(index, target, limitGiven ? limit : 20))
            results.push_back(projectResult(r, false));
    }

    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["mode"] = mode;
    out["index"] = indexPath;
    out["count"] = results.size();
    out["results"] = std::move(results);
    if (std::getenv("PBIX_PROFILE") != nullptr) {
        std::fprintf(stderr, "[profile] query %s \"%s\" = %.1f ms\n", mode.c_str(),
                     (mode == "query" ? query : sprite).c_str(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tQuery0).count());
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
        ack["mode"] = mode;
        ack["count"] = out["count"];
        ack["output"] = outPath;
        printJson(ack, a.has("pretty"));
    }
    return 0;
}