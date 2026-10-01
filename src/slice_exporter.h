#pragma once
// slice_exporter.h — 切片导出（对应 slice_exporter.py 的 export_prefab_slices /
// export_prefab_node_slices 及其精灵 PNG / 九宫格 / 合成图 / stale 清理子系统）
#include "render_cli.h"

namespace pr {

struct SliceExportOptions {
    std::string prefabPath;
    std::string outputDir;
    int canvasW = 1600;
    int canvasH = 900;
    bool noSprites = false;
    bool showWireframe = false;
    bool showNames = false;
    bool showText = true;
    // 渲染后端与精灵采样口径（默认与 render 子命令一致；对拍时可切到 Pillow 同口径）
    std::string textRasterBackend = "skia";
    std::string spriteSampler = "engine-quad";
    std::shared_ptr<const ordered_json> document;
};

// 对应 export_prefab_slices：返回 {ok, output_dir, manifest_path, warnings_path,
// composite_path, unique_files, duplicate_files} 或 {ok:false, error}。
ordered_json exportPrefabSlices(const SliceExportOptions& opt);

// 对应 export_prefab_node_slices（mode: "raw" | "stretched_9slice"）。
ordered_json exportPrefabNodeSlices(const SliceExportOptions& opt, const std::string& nodeId,
                                    const std::string& mode);

} // namespace pr
