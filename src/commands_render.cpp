// commands_render.cpp — render 子命令：把 prefab 渲染成 PNG
//
// 与参考实现的对拍口径：Python 侧跑 core.generate_preview(..., cocos_canvas=True,
// no_lua=True) 且 PREFAB_PREVIEW_DISABLE_SKIA=1（Pillow 回退）。
// 本子命令固定走 cocos_canvas 视口；按内容自适应缩放的视口属 GUI 预览，未移植。
#include "dynamic_widgets.h"
#include "animation_clip.h"
#include "pipeline.h"
#include "prof.h"
#include "render_cli.h"
#include "render_node.h"

#include <cstdlib>

namespace {

bool parseNumber(const Args& a, const char* key, double def, double& out, std::string& err) {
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

} // namespace

int cmdRender(const Args& a) {
    if (a.pos.empty()) {
        printErr("用法: prefab_render render <prefab> --out 输出.png [--canvas-w N] "
                 "[--canvas-h N] [--scale F] [--background] [--no-text] [--no-sprites] "
                 "[--dump-rgba 输出.rgba] [--text-backend NAME] "
                 "[--animation Clip路径或UUID --animation-time 秒] "
                 "[--sprite-sampler pillow|engine|engine-quad|engine-fused|engine-premul|engine-mip|engine-trunc]");
        return 2;
    }
    const std::string prefabPath = a.pos[0];
    const std::string outPath = a.optPresent("out") ? a.get("out") : a.get("o");
    if (outPath.empty()) {
        printErr("render 需要 --out 输出.png");
        return 2;
    }

    pr::RenderOptions opt;
    std::string err;
    double canvasW = 1600.0, canvasH = 900.0;
    if (!parseNumber(a, "canvas-w", 1600.0, canvasW, err)) { printErr(err); return 2; }
    if (!parseNumber(a, "canvas-h", 900.0, canvasH, err)) { printErr(err); return 2; }
    if (!parseNumber(a, "scale", 1.0, opt.scale, err)) { printErr(err); return 2; }
    opt.canvasWidth = static_cast<int>(canvasW);
    opt.canvasHeight = static_cast<int>(canvasH);
    opt.showBackground = a.has("background");
    opt.showText = !a.has("no-text");
    opt.sprites = !a.has("no-sprites");
    if (a.optPresent("text-backend")) opt.textRasterBackend = a.get("text-backend");
    if (a.optPresent("sprite-sampler")) opt.spriteSampler = a.get("sprite-sampler");

    ordered_json renderDocument;
    pr::AnimationClipInfo animationInfo;
    bool animationEnabled = a.optPresent("animation");
    if (animationEnabled) {
        pr::PrefabDoc prefab;
        const std::string loadErr = prefab.load(u8path(prefabPath));
        if (!loadErr.empty()) { printErr(loadErr); return 1; }
        std::string clipErr;
        ordered_json clip;
        if (!pr::loadAnimationClip(prefabPath, a.get("animation"), clip, animationInfo, clipErr)) {
            printErr(clipErr); return 1;
        }
        double animationTime = 0.0;
        if (!parseNumber(a, "animation-time", 0.0, animationTime, clipErr)) {
            printErr(clipErr); return 2;
        }
        pr::AnimationApplyReport report;
        if (!pr::applyAnimationClip(prefab.arr, clip, animationTime, animationInfo, report, clipErr)) {
            printErr(clipErr); return 1;
        }
        renderDocument = std::move(prefab.arr);
        for (const std::string& warning : report.warnings)
            fprintf(stderr, "[AnimationClip] %s\n", warning.c_str());
    }
    pr::PrefabTree tree;
    {
        pr::ProfScope _p("render.loadPrefabTree");
        if (animationEnabled) {
            if (!pr::parsePrefabTreeData(renderDocument, tree, err)) {
                printErr(err); return 1;
            }
        } else if (!pr::loadPrefabTree(u8path(prefabPath), tree, err)) {
            printErr(err); return 1;
        }
    }
    pr::PipelineOptions pipeline;
    std::vector<pr::Diagnostic> diagnostics;
    pipeline.canvasW = canvasW;
    pipeline.canvasH = canvasH;
    pipeline.diagnostics = &diagnostics;
    {
        pr::ProfScope _p("render.prepareLayout");
        pr::preparePrefabLayout(tree, prefabPath, pipeline);
    }

    // --lua：注入 Lua 动态子控件后再渲染（对应参考实现 no_lua=False 路径）
    if (a.has("lua")) {
        opt.lua = true;
        opt.dynamicOverlay = !a.has("no-dynamic-overlay");
        pr::InjectOptions inject;
        inject.showConditional = !a.has("hide-conditional");
        pr::injectDynamicWidgetsRecursive(tree.root, tree, prefabPath, inject);
    }

    const std::shared_ptr<const pr::AssetIndex> indexRef =
        pr::AssetIndex::forPrefab(prefabPath);
    const pr::AssetIndex& index = *indexRef;
    pr::AtlasCache atlas(index);
    pr::RenderStats stats;
    for (const pr::Diagnostic& d : diagnostics) fprintf(stderr, "%s\n", pr::diagnosticLine(d).c_str());

    pr::Image image;
    {
        pr::ProfScope _p("render.renderPreview");
        if (!pr::renderPreview(tree.root, index, atlas, opt, image, stats, err)) {
            printErr(err);
            return 1;
        }
    }
    for (const pr::Diagnostic& d : stats.diagnostics) fprintf(stderr, "%s\n", pr::diagnosticLine(d).c_str());
    if (stats.missingSpriteFrames > 0) {
        fprintf(stderr, "[Resource] 缺失 SpriteFrame 或贴图 %d 次\n", stats.missingSpriteFrames);
    }

    // --dump-rgba：落原始 RGBA，供逐字节对拍（PNG 编码器参数会影响文件字节）
    const std::string dumpPath = a.optPresent("dump-rgba") ? a.get("dump-rgba") : "";
    if (!dumpPath.empty()) {
        const std::string raw(reinterpret_cast<const char*>(image.pixels.data()),
                              image.pixels.size());
        if (!writeFileBin(u8path(dumpPath), raw, err)) {
            printErr(err);
            return 1;
        }
    }
    if (!pr::writePngRgba(outPath, image, err)) {
        printErr(err);
        return 1;
    }
    ordered_json ok = ordered_json::object();
    ok["ok"] = true;
    ok["output"] = outPath;
    ok["width"] = image.width;
    ok["height"] = image.height;
    ok["missingSpriteFrames"] = stats.missingSpriteFrames;
    ordered_json diags = ordered_json::array();
    for (const pr::Diagnostic& d : diagnostics) diags.push_back(pr::diagnosticToJson(d, nullptr));
    for (const pr::Diagnostic& d : stats.diagnostics) diags.push_back(pr::diagnosticToJson(d, nullptr));
    ok["diagnostics"] = diags;
    printJson(ok, a.has("pretty"));
    return 0;
}
