// commands_manifest.cpp — manifest 子命令：切片 manifest 的节点字段
// （对应 slice_exporter._collect_node_info 中不依赖落盘的文本/精灵字段）
#include "asset_index.h"
#include "json_util.h"
#include "pipeline.h"
#include "render_cli.h"
#include "slice_manifest.h"

int cmdManifest(const Args& a) {
    if (a.pos.empty()) {
        printErr("用法: prefab_render manifest <prefab> [--canvas-w N] [--canvas-h N] "
                 "[--skeleton-only [--with-index]] [--out 结果.json] [--pretty]\n"
                 "  --with-index：即使 --skeleton-only 也带 sprite/text 字段（GUI 线框/名称叠加的判定需要）");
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
    const bool skeletonOnly = a.has("skeleton-only");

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

    // 需要文本/精灵字段时才建资源索引（字体显示名会触发 PowerShell 查询）；
// --with-index 用于「只要骨架但也要 sprite/text」的场景（GUI 线框/名称叠加的判定基准）
    const std::shared_ptr<const pr::AssetIndex> indexRef =
        (!skeletonOnly || a.has("with-index")) ? pr::AssetIndex::forPrefab(prefabPath)
                                              : nullptr;
    const pr::AssetIndex* index = indexRef.get();

    ordered_json layers = ordered_json::array();
    layers.push_back(pr::collectSliceSkeleton(tree.root, static_cast<double>(canvasH), index));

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