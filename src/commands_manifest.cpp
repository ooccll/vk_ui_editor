// commands_manifest.cpp — manifest 子命令：切片 manifest 的骨架字段
// （对应 slice_exporter._collect_node_info 中不依赖文本/精灵导出的部分）
#include "json_util.h"
#include "pipeline.h"
#include "render_cli.h"
#include "slice_manifest.h"

int cmdManifest(const Args& a) {
    if (a.pos.empty()) {
        printErr("用法: prefab_render manifest <prefab> [--canvas-w N] [--canvas-h N] "
                 "[--out 结果.json] [--pretty]");
        return 2;
    }
    const std::string prefabPath = a.pos[0];
    int canvasW = 1600;
    int canvasH = 900;
    if (a.optPresent("canvas-w") && !parseIntStrict(a.get("canvas-w"), canvasW, 1, 100000)) {
        printErr("--canvas-w 不是合法整数");
        return 2;
    }
    if (a.optPresent("canvas-h") && !parseIntStrict(a.get("canvas-h"), canvasH, 1, 100000)) {
        printErr("--canvas-h 不是合法整数");
        return 2;
    }

    pr::PrefabTree tree;
    std::string err;
    if (!pr::loadPrefabTree(u8path(prefabPath), tree, err)) {
        printErr(err);
        return 1;
    }
    pr::PipelineOptions pipeline;
    pipeline.canvasW = static_cast<double>(canvasW);
    pipeline.canvasH = static_cast<double>(canvasH);
    pipeline.cocosCanvas = false;   // 与 slice_exporter.export_prefab_slices 一致
    pr::preparePrefabLayout(tree, prefabPath, pipeline);

    ordered_json layers = ordered_json::array();
    layers.push_back(pr::collectSliceSkeleton(tree.root, static_cast<double>(canvasH)));

    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["prefab"] = prefabPath;
    out["width"] = canvasW;
    out["height"] = canvasH;
    out["layers"] = std::move(layers);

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
        printJson(ack, a.has("pretty"));
    }
    return 0;
}