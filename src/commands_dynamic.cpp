// commands_dynamic.cpp — dynamic 子命令：Lua 动态子控件注入与元数据
//
// 对应参考实现 core.collect_preview_metadata(prefab_path, no_lua=False,
// show_conditional=..., cocos_canvas=...)：解析 → 布局 → 注入 → 收集记录。
#include "asset_index.h"
#include "dynamic_widgets.h"
#include "json_util.h"
#include "pipeline.h"
#include "render_cli.h"

namespace {

std::string splitextExt(const std::string& path) {
    size_t slash = path.find_last_of("/\\");
    const size_t from = (slash == std::string::npos) ? 0 : slash + 1;
    const size_t dot = path.rfind('.');
    if (dot == std::string::npos || dot < from || dot == from) return "";
    return path.substr(dot);
}

} // namespace

int cmdDynamic(const Args& a) {
    if (a.pos.empty()) {
        printErr("用法: prefab_render dynamic <prefab> [--no-lua] [--hide-conditional] "
                 "[--cocos-canvas] [--canvas-w N] [--canvas-h N] [--client-mui R] "
                 "[--verbose] [--out 结果.json] [--pretty]");
        return 2;
    }
    const std::string prefabPath = a.pos[0];
    const std::string base = u8path(prefabPath).filename().u8string();
    const std::string ext = splitextExt(base);
    const std::string prefabName = ext.empty() ? base : base.substr(0, base.size() - ext.size());

    ordered_json out = ordered_json::object();
    out["prefab_name"] = prefabName;
    out["prefab_ext"] = ext.empty() ? ".prefab" : ext;

    std::error_code ec;
    if (!fs::exists(u8path(prefabPath), ec)) {
        out["dynamic_widget_names"] = ordered_json::array();
        out["dynamic_widgets"] = ordered_json::array();
        out["error"] = "File not found: " + prefabPath;
        printJson(out, a.has("pretty"));
        return 0;
    }

    const bool noLua = a.has("no-lua");
    std::vector<std::string> logs;
    pr::InjectOptions inject;
    inject.showConditional = !a.has("hide-conditional");

    try {
        pr::ProjectPaths paths = pr::detectProjectPaths(prefabPath);
        if (a.optPresent("client-mui")) paths.clientMui = a.get("client-mui");

        pr::PrefabTree tree;
        std::string err;
        if (!pr::loadPrefabTree(u8path(prefabPath), tree, err)) throw std::runtime_error(err);

        pr::PipelineOptions pipeline;
        double canvasW = 1600.0, canvasH = 900.0;
        int canvasWi = 1600, canvasHi = 900;
        if (a.optPresent("canvas-w")) {
            if (!parseIntStrict(a.get("canvas-w"), canvasWi, 1, 100000)) {
                throw std::runtime_error("--canvas-w 不是合法整数");
            }
            canvasW = static_cast<double>(canvasWi);
        }
        if (a.optPresent("canvas-h")) {
            if (!parseIntStrict(a.get("canvas-h"), canvasHi, 1, 100000)) {
                throw std::runtime_error("--canvas-h 不是合法整数");
            }
            canvasH = static_cast<double>(canvasHi);
        }
        pipeline.canvasW = canvasW;
        pipeline.canvasH = canvasH;
        pipeline.cocosCanvas = a.has("cocos-canvas");
        pr::preparePrefabLayout(tree, prefabPath, pipeline);

        if (!noLua) {
            inject.log = [&logs](const std::string& message) { logs.push_back(message); };
            pr::injectDynamicWidgetsRecursive(tree.root, tree, prefabPath, inject);
        }

        out["dynamic_widget_names"] = pr::collectDynamicWidgetNames(tree.root);
        out["dynamic_widgets"] = pr::collectDynamicWidgetRecords(tree.root);
        out["dynamic_widget_geometry"] = pr::collectDynamicWidgetGeometry(tree.root);
        out["error"] = "";
    } catch (const std::exception& e) {
        out["dynamic_widget_names"] = ordered_json::array();
        out["dynamic_widgets"] = ordered_json::array();
        out["error"] = e.what();
    }

    if (a.has("verbose")) {
        for (const std::string& line : logs) fprintf(stderr, "%s\n", line.c_str());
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
        ack["widgets"] = out["dynamic_widgets"].size();
        printJson(ack, a.has("pretty"));
    }
    return 0;
}