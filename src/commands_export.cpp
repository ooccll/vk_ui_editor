// commands_export.cpp — 切片导出子命令
//   export      <prefab> --out-dir DIR               （对应 export_prefab_slices）
//   node-export <prefab> --node ID --out-dir DIR     （对应 export_prefab_node_slices）
#include "json_util.h"
#include "render_cli.h"
#include "slice_exporter.h"

namespace {

bool parseCanvas(const Args& a, const char* key, int def, int& out) {
    out = def;
    if (!a.optPresent(key)) return true;
    return parseIntStrict(a.get(key), out, 1, 100000);
}

} // namespace

int cmdExport(const Args& a) {
    if (a.pos.empty() || !a.optPresent("out-dir")) {
        printErr("用法: prefab_render export <prefab> --out-dir DIR [--canvas-w N] [--canvas-h N] "
                 "[--no-sprites] [--no-text] [--text-backend NAME] [--sprite-sampler NAME] "
                 "[--pretty]");
        return 2;
    }
    pr::SliceExportOptions opt;
    opt.prefabPath = a.pos[0];
    opt.outputDir = a.get("out-dir");
    if (!parseCanvas(a, "canvas-w", 1600, opt.canvasW) ||
        !parseCanvas(a, "canvas-h", 900, opt.canvasH)) {
        printErr("--canvas-w/--canvas-h 不是合法整数");
        return 2;
    }
    opt.noSprites = a.has("no-sprites");
    opt.showText = !a.has("no-text");
    if (a.optPresent("text-backend")) opt.textRasterBackend = a.get("text-backend");
    if (a.optPresent("sprite-sampler")) opt.spriteSampler = a.get("sprite-sampler");

    const ordered_json result = pr::exportPrefabSlices(opt);
    printJson(result, a.has("pretty"));
    return result.value("ok", false) ? 0 : 1;
}

int cmdNodeExport(const Args& a) {
    if (a.pos.empty() || !a.optPresent("node") || !a.optPresent("out-dir")) {
        printErr("用法: prefab_render node-export <prefab> --node ID --out-dir DIR "
                 "[--mode raw|stretched_9slice] [--canvas-w N] [--canvas-h N] [--pretty]");
        return 2;
    }
    pr::SliceExportOptions opt;
    opt.prefabPath = a.pos[0];
    opt.outputDir = a.get("out-dir");
    if (!parseCanvas(a, "canvas-w", 1600, opt.canvasW) ||
        !parseCanvas(a, "canvas-h", 900, opt.canvasH)) {
        printErr("--canvas-w/--canvas-h 不是合法整数");
        return 2;
    }
    const std::string mode = a.optPresent("mode") ? a.get("mode") : "raw";

    const ordered_json result = pr::exportPrefabNodeSlices(opt, a.get("node"), mode);
    printJson(result, a.has("pretty"));
    return result.value("ok", false) ? 0 : 1;
}