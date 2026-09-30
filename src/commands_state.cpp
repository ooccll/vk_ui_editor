// commands_state.cpp — state 子命令：导出 prefab 的静态节点状态
#include "pipeline.h"
#include "prof.h"
#include "render_cli.h"
#include "state_snapshot.h"

#include <cstdlib>

namespace {

bool parseCanvasOption(const Args& a, const char* key, double def, double& out, std::string& err) {
    if (!a.optPresent(key)) {
        out = def;
        return true;
    }
    const std::string v = a.get(key);
    if (v.empty()) {
        err = std::string("--") + key + " 需要数值";
        return false;
    }
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    if (end == v.c_str() || *end != '\0' || !std::isfinite(d)) {
        err = std::string("--") + key + " 不是合法数值: " + v;
        return false;
    }
    out = d;
    return true;
}

void writeAll(const std::string& s) {
    fwrite(s.data(), 1, s.size(), stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

} // namespace

int cmdState(const Args& a) {
    if (a.pos.empty()) {
        printErr("用法: prefab_render state <prefab> [--out 输出.json] [--pretty] "
                 "[--canvas-w N] [--canvas-h N]");
        return 2;
    }
    const std::string prefabPath = a.pos[0];

    pr::PipelineOptions opt;
    std::string err;
    if (!parseCanvasOption(a, "canvas-w", 1600.0, opt.canvasW, err)) { printErr(err); return 2; }
    if (!parseCanvasOption(a, "canvas-h", 900.0, opt.canvasH, err)) { printErr(err); return 2; }

    pr::PrefabTree tree;
    {
        pr::ProfScope _p("state.loadPrefabTree");
        if (!pr::loadPrefabTree(u8path(prefabPath), tree, err)) {
            printErr(err);
            return 1;
        }
    }
    std::vector<pr::Diagnostic> diagnostics;
    opt.diagnostics = &diagnostics;
    {
        pr::ProfScope _p("state.prepareLayout");
        pr::preparePrefabLayout(tree, prefabPath, opt);
    }
    for (const pr::Diagnostic& d : diagnostics) fprintf(stderr, "%s\n", pr::diagnosticLine(d).c_str());
    ordered_json state;
    {
        pr::ProfScope _p("state.buildPreviewState");
        state = pr::buildPreviewState(tree.root, opt.canvasW, opt.canvasH, prefabPath);
    }

    const std::string outPath = a.optPresent("out") ? a.get("out") : a.get("o");
    if (!outPath.empty()) {
        if (!writeFileBin(u8path(outPath), dumpPrefab(state) + "\n", err)) {
            printErr(err);
            return 1;
        }
        ordered_json ok = ordered_json::object();
        ok["ok"] = true;
        ok["output"] = outPath;
        ok["nodes"] = state["nodes"].size();
        printJson(ok, a.has("pretty"));
        return 0;
    }
    // 状态 JSON 一律走保真序列化（UTF-8 原样、浮点最短往返），与 Python 版落盘格式一致
    writeAll(dumpPrefab(state));
    return 0;
}