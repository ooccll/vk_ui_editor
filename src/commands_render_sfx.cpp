// commands_render_sfx.cpp — render-sfx 子命令：通过客户端原生特效工作进程进行整图渲染
//
// 与 render 子命令同一渲染管线，只是额外打开 RenderOptions 的 SFX 开关并给出
// 特效数据根。用于验证「.prefab 里的 cc.SFX 能否显示」以及导出静帧/序列供人工比对。
#include "pipeline.h"
#include "render_cli.h"
#include "render_node.h"
#include "sfx_render.h"

#include <cstdlib>
#include <cstdio>

namespace {

bool parseNum(const Args& a, const char* key, double def, double& out, std::string& err) {
    if (!a.optPresent(key)) { out = def; return true; }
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

} // namespace

int cmdRenderSfx(const Args& a) {
    if (a.pos.empty()) {
        printErr("用法: prefab_render render-sfx <prefab> --sfx-root 数据根 --out 输出.png "
                 "[--time 秒] [--seq N --out-dir 目录 --fps F] [--canvas-w N] [--canvas-h N] "
                 "[--scale F] [--no-text] [--no-sprites]");
        return 2;
    }
    const std::string prefabPath = a.pos[0];
    // 特效数据根从 prefab 路径自动推导；--sfx-root 仅作显式覆盖（一般无需填写）。
    std::string sfxRoot = a.optPresent("sfx-root") ? a.get("sfx-root") : "";
    if (sfxRoot.empty()) sfxRoot = pr::detectSfxRootFromPrefab(prefabPath);
    if (sfxRoot.empty()) {
        printErr("未能从 prefab 推导出特效数据根（可显式传 --sfx-root，"
                 "指向包含 data 目录的客户端根，例如 G:/HD/sword3-products/client）");
        return 2;
    }

    double timeSeconds = 0.0, seqFrames = 1.0, fps = 12.0;
    std::string err;
    if (!parseNum(a, "time", 0.0, timeSeconds, err)) { printErr(err); return 2; }
    if (!parseNum(a, "seq", 1.0, seqFrames, err)) { printErr(err); return 2; }
    if (!parseNum(a, "fps", 12.0, fps, err)) { printErr(err); return 2; }
    int totalFrames = static_cast<int>(seqFrames < 1.0 ? 1.0 : seqFrames);

    const std::string outPath = a.optPresent("out") ? a.get("out") : "";
    const std::string outDir = a.optPresent("out-dir") ? a.get("out-dir") : "";
    if (outPath.empty() && outDir.empty()) {
        printErr("render-sfx 需要 --out 输出.png 或 --seq N --out-dir 目录");
        return 2;
    }

    pr::RenderOptions opt;
    double canvasW = 1600.0, canvasH = 900.0;
    if (!parseNum(a, "canvas-w", 1600.0, canvasW, err)) { printErr(err); return 2; }
    if (!parseNum(a, "canvas-h", 900.0, canvasH, err)) { printErr(err); return 2; }
    if (!parseNum(a, "scale", 1.0, opt.scale, err)) { printErr(err); return 2; }
    opt.canvasWidth = static_cast<int>(canvasW);
    opt.canvasHeight = static_cast<int>(canvasH);
    opt.showBackground = a.has("background");
    opt.showText = !a.has("no-text");
    opt.sprites = !a.has("no-sprites");
    opt.sfxEnabled = true;
    opt.sfxAllNodes = true;   // 整图渲染工具：渲染该 prefab 的所有 cc.SFX 节点
    opt.sfxRoot = sfxRoot;

    pr::PrefabTree tree;
    if (!pr::loadPrefabTree(u8path(prefabPath), tree, err)) { printErr(err); return 1; }
    pr::PipelineOptions pipeline;
    std::vector<pr::Diagnostic> diagnostics;
    pipeline.canvasW = canvasW;
    pipeline.canvasH = canvasH;
    pipeline.diagnostics = &diagnostics;
    pr::preparePrefabLayout(tree, prefabPath, pipeline);

    // 默认强制显示带 cc.SFX 的节点——特效节点多为 active=false、运行时才激活。
    // --no-force-visible 可关闭，严格按 prefab 的 active 状态渲染。
    if (!a.has("no-force-visible")) {
        pr::collectSfxNodeIds(tree.root, opt.forcedVisibleNodes);
    }

    const std::shared_ptr<const pr::AssetIndex> indexRef = pr::AssetIndex::forPrefab(prefabPath);
    pr::AtlasCache atlas(*indexRef);
    pr::RenderStats stats;

    std::vector<std::string> sfxWarnings;
    opt.sfxWarnings = &sfxWarnings;

    ordered_json ok = ordered_json::object();
    ok["ok"] = true;
    ordered_json frames = ordered_json::array();

    for (int frame = 0; frame < totalFrames; frame++) {
        opt.sfxTime = timeSeconds + (totalFrames > 1 ? static_cast<double>(frame) / fps : 0.0);
        sfxWarnings.clear();
        pr::Image image;
        if (!pr::renderPreview(tree.root, *indexRef, atlas, opt, image, stats, err)) {
            printErr(err);
            return 1;
        }
        std::string thisOut = outPath;
        if (totalFrames > 1 || !outDir.empty()) {
            char name[64];
            std::snprintf(name, sizeof(name), "sfx_%04d.png", frame);
            thisOut = (outDir.empty() ? std::string(".") : outDir);
            if (!thisOut.empty() && thisOut.back() != '/' && thisOut.back() != '\\') thisOut += "/";
            thisOut += name;
        }
        if (!pr::writePngRgba(thisOut, image, err)) { printErr(err); return 1; }
        ordered_json f = ordered_json::object();
        f["time"] = opt.sfxTime;
        f["output"] = thisOut;
        ordered_json ws = ordered_json::array();
        for (const std::string& w : sfxWarnings) ws.push_back(w);
        f["sfxWarnings"] = ws;
        frames.push_back(f);
    }
    ok["frames"] = frames;
    ok["width"] = opt.canvasWidth;
    ok["height"] = opt.canvasHeight;
    printJson(ok, a.has("pretty"));
    return 0;
}