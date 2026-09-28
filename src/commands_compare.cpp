// commands_compare.cpp — compare / batch 子命令：与引擎参考态逐字段比较
#include "json_util.h"
#include "pipeline.h"
#include "render_cli.h"
#include "state_compare.h"
#include "state_snapshot.h"

#include <cstdio>
#include <cstdlib>

namespace {

bool parseNumberOption(const Args& a, const char* key, double def, double& out, std::string& err) {
    if (!a.optPresent(key)) {
        out = def;
        return true;
    }
    const std::string v = a.get(key);
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    if (v.empty() || end == v.c_str() || *end != '\0' || !std::isfinite(d)) {
        err = std::string("--") + key + " 不是合法数值: " + v;
        return false;
    }
    out = d;
    return true;
}

bool parseIntOption(const Args& a, const char* key, int def, int& out, std::string& err) {
    if (!a.optPresent(key)) {
        out = def;
        return true;
    }
    const std::string v = a.get(key);
    char* end = nullptr;
    const long d = std::strtol(v.c_str(), &end, 10);
    if (v.empty() || end == v.c_str() || *end != '\0') {
        err = std::string("--") + key + " 不是合法整数: " + v;
        return false;
    }
    out = static_cast<int>(d);
    return true;
}

bool readJson(const std::string& path, ordered_json& out, std::string& err) {
    std::string raw;
    if (!readFileBin(u8path(path), raw, err)) return false;
    try {
        out = ordered_json::parse(raw);
    } catch (const std::exception& e) {
        err = std::string("JSON 解析失败: ") + e.what();
        return false;
    }
    return true;
}

} // namespace

int cmdCompare(const Args& a) {
    const std::string cocosStatePath = a.get("cocos-state");
    const std::string prefabPath = a.pos.empty() ? "" : a.pos[0];
    if (cocosStatePath.empty() || prefabPath.empty()) {
        printErr("用法: prefab_render compare --cocos-state <参考态.json> <prefab> [--out 报告.json]");
        return 2;
    }
    pr::BatchOptions options;
    std::string err;
    if (!parseNumberOption(a, "canvas-w", 1600.0, options.canvasW, err)) { printErr(err); return 2; }
    if (!parseNumberOption(a, "canvas-h", 900.0, options.canvasH, err)) { printErr(err); return 2; }

    ordered_json cocosState;
    if (!readJson(cocosStatePath, cocosState, err)) { printErr(err); return 1; }

    pr::PrefabTree tree;
    if (!pr::loadPrefabTree(u8path(prefabPath), tree, err)) { printErr(err); return 1; }
    pr::PipelineOptions pipelineOptions;
    pipelineOptions.canvasW = options.canvasW;
    pipelineOptions.canvasH = options.canvasH;
    std::vector<pr::Diagnostic> diagnostics;
    pipelineOptions.diagnostics = &diagnostics;
    pr::preparePrefabLayout(tree, prefabPath, pipelineOptions);
    for (const pr::Diagnostic& d : diagnostics) fprintf(stderr, "%s\n", pr::diagnosticLine(d).c_str());

    const ordered_json previewState =
        pr::buildPreviewState(tree.root, options.canvasW, options.canvasH, prefabPath);
    ordered_json report = pr::compareStatesV2(cocosState, previewState);
    report["prefab"] = prefabPath;
    report["state"] = cocosStatePath;

    const std::string outPath = a.optPresent("out") ? a.get("out") : "";
    if (!outPath.empty()) {
        if (!writeFileBin(u8path(outPath), dumpPrefab(report) + "\n", err)) {
            printErr(err);
            return 1;
        }
    }
    ordered_json summary = ordered_json::object();
    summary["ok"] = true;
    summary["mismatchCount"] = report["mismatchCount"];
    summary["mismatchCategories"] = report["mismatchCategories"];
    summary["coverageCategories"] = report["coverageCategories"];
    summary["commonNodes"] = report["commonNodes"];
    summary["missingInPreview"] = report["missingInPreview"];
    summary["extraInPreview"] = report["extraInPreview"];
    if (!outPath.empty()) summary["output"] = outPath;
    printJson(summary, a.has("pretty"));
    return 0;
}

int cmdBatch(const Args& a) {
    const std::string stateRoot = a.get("cocos-state-root");
    const std::string prefabRoot = a.get("prefab-root");
    const std::string outputRoot = a.get("output-root");
    const std::string reportPath = a.get("report");
    if (stateRoot.empty() || prefabRoot.empty() || outputRoot.empty() || reportPath.empty()) {
        printErr("用法: prefab_render batch --cocos-state-root R --prefab-root P "
                 "--output-root O --report 报告.json [--canvas-w N] [--canvas-h N] "
                 "[--limit N] [--only 相对路径]...");
        return 2;
    }
    pr::BatchOptions options;
    std::string err;
    if (!parseNumberOption(a, "canvas-w", 1600.0, options.canvasW, err)) { printErr(err); return 2; }
    if (!parseNumberOption(a, "canvas-h", 900.0, options.canvasH, err)) { printErr(err); return 2; }
    if (!parseIntOption(a, "limit", 0, options.limit, err)) { printErr(err); return 2; }
    options.only = a.getAll("only");
    std::vector<pr::Diagnostic> diagnostics;
    options.diagnostics = &diagnostics;

    size_t processed = 0;
    options.progress = [&processed](const std::string&) {
        processed++;
        if (processed % 50 == 0) fprintf(stderr, "已比较 %zu 个\n", processed);
    };

    const ordered_json report = pr::runBatch(stateRoot, prefabRoot, outputRoot, reportPath, options);
    for (const pr::Diagnostic& d : diagnostics) fprintf(stderr, "%s\n", pr::diagnosticLine(d).c_str());
    if (report.contains("ok") && report["ok"].is_boolean() && !report["ok"].get<bool>()) {
        printErr(pr::strOr(pr::member(report, "error"), "批量比较失败"));
        return 1;
    }
    ordered_json summary = ordered_json::object();
    summary["ok"] = true;
    summary["report"] = reportPath;
    summary["processed"] = report["processed"];
    summary["requested"] = report["requested"];
    summary["failed"] = report["failed"];
    summary["elapsedSeconds"] = report["elapsedSeconds"];
    summary["mismatchCategories"] = report["totalMismatchCategories"];
    summary["coverageCategories"] = report["coverageCategories"];
    printJson(summary, a.has("pretty"));
    return report["failed"].get<long>() == 0 ? 0 : 1;
}