#include "editor_automation.h"
#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_selection.h"
#include "editor_persistence.h"
#include "editor_search.h"
#include "editor_export.h"
#include "editor_log.h"
#include "editor_overlay.h"
#include "editor_options.h"
#include "editor_edit_actions.h"
#include "editor_external_mcp.h"

namespace editor {
std::optional<int> runProcessMode(const std::vector<std::string>& args) {
    if (args.size() >= 2 && args[1] == "--mcp-stdio") return runExternalMcp(args);
    if (args.size() == 5 && args[1] == "--apply-update" && args[3] == "--parent-handle") {
        try { return update::applyJob(std::filesystem::u8path(args[2]),
            reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(args[4])))); }
        catch (...) { return 2; }
    }
    if (args.size() >= 2 && args[1] == "--ai-mcp-stdio") {
        std::string pipe, token;
        for (size_t i = 2; i + 1 < args.size(); ++i) {
            if (args[i] == "--ai-pipe") pipe = args[++i];
            else if (args[i] == "--ai-token") token = args[++i];
        }
        return prefab_ai::runMcpStdio(pipe, token);
    }
    if (args.size() == 3 && args[1] == "--sfx-worker") return pr::runSfxPreviewWorker(args[2]);
    return std::nullopt;
}

#ifdef EDITOR_ENABLE_GUI_TESTS
int runStartupProbe(Application& app, SessionState& session, WorkspaceState& st, const ApplicationOptions& options) {
    ordered_json probe = ordered_json::object();
    probe["auto_open"] = options.autoOpen;
    probe["prefab_root"] = st.prefabRoot;
    probe["disable_state"] = st.disableState;
    probe["state_path"] = st.statePath;
    probe["preview_state"] = buildPreviewStateJson(st);
    std::string werr;
    if (!writeFileBin(u8path(options.probeDumpPath), probe.dump(2), werr)) {
        std::fprintf(stderr, "写 probe-dump 失败: %s\n", werr.c_str());
        return 3;
    }
    std::printf("probe-dump ok auto_open=%s\n", options.autoOpen.c_str());
    std::fflush(stdout);
    return 0;
}

int runSelftest(Application& app, SessionState& session, WorkspaceState& st, const ApplicationOptions& options) {
    // 无界面自检：进程内渲染 + 骨架树，打印结果后退出
    const std::string abs = options.selftestPrefab;
    // 状态持久化验证入口（默认不读状态，显式给 --state-file 时才读写）
    if (!options.statePathOverride.empty() && (options.devPrintState || options.devSaveStateNow)) loadGuiState(app, st);
    const bool ok = renderPrefab(app, st, abs);
    // collectSliceSkeleton 返回的就是根条目（对应 manifest 的 layers[0]）
    const int kids = static_cast<int>(pr::member(st.preview.skeleton, "children").size());
    // 命中测试核对：文档中心 (800,450) 处的候选（无鼠标也能验证排序与包围盒）
    std::vector<int> cands;
    int preferred = -1;
    collectHitsAt(st, 800.0f, 450.0f, cands, preferred);
    std::printf("hits=%d centerCands=%d top=%s", static_cast<int>(st.selection.hits.size()),
                static_cast<int>(cands.size()),
                preferred < 0 ? "(none)" : st.selection.hits[preferred].name.c_str());
    // 字体实际像素高度（自检不跑帧，GetFontSize()/CalcTextSize 需要活动字体，只能从
    // 样式与图集推算：有效字号 = FontSizeBase × FontScaleMain）
    const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    const float legacySize = (atlas != nullptr && !atlas->Fonts.empty()
                              && atlas->Fonts[0] != nullptr)
                                 ? atlas->Fonts[0]->LegacySize : 0.0f;
    const ImGuiStyle& styleRef = ImGui::GetStyle();
    const float effFont = (styleRef.FontSizeBase > 0.0f ? styleRef.FontSizeBase : legacySize)
                          * styleRef.FontScaleMain;
    std::printf("selftest ok=%d inproc=%d render=%dx%d children=%d dynamic=%d"
                " uiScale=%.2f fontBase=%.0f fontScaleMain=%.2f effFontPx=%.0f\n",
                ok ? 1 : 0, st.preview.hasImage ? 1 : 0, st.preview.imgW, st.preview.imgH, kids,
                static_cast<int>(st.search.dynRows.size()), static_cast<double>(app.theme.scale),
                static_cast<double>(styleRef.FontSizeBase > 0.0f ? styleRef.FontSizeBase
                                                                 : legacySize),
                static_cast<double>(styleRef.FontScaleMain), static_cast<double>(effFont));
    if (options.devWireframe || options.devNames || options.devLua) {
        // 叠加统计（不绘制）：与画布上真正画的是同一段判定逻辑
        OverlayStats overlayStats;
        drawOverlayNode(st.preview.skeleton, 0, st, nullptr, ImVec2(0, 0), 1.0f, overlayStats);
        int dynLabels = 0;
        drawDynamicLabels(st, nullptr, ImVec2(0, 0), 1.0f, dynLabels);
        std::printf("overlay wire=%d names_flag=%d outline=%d names=%d fills=%d dynlabels=%d\n",
                    st.canvas.showWireframe ? 1 : 0, st.canvas.showNames ? 1 : 0, overlayStats.outline,
                    overlayStats.names, overlayStats.fills, dynLabels);
    }
    if (options.devPrintState) {
        std::printf("state prefab_root=%s last_prefab=%s index_path=%s\n",
                    st.prefabRoot.c_str(), st.pendingRestore.c_str(), st.search.indexPath.c_str());
    }
    if (options.devSaveStateNow) {
        saveGuiState(app, st);
        std::printf("state saved=%s last_prefab=%s\n", guiStatePath(st).c_str(),
                    st.currentAbs.c_str());
    }
    if (!st.canvas.dynGeom.empty()) {
        // 文档中心 (800,450) 处的动态控件命中（对应原版 _find_dynamic_widgets_at：晚者优先）
        std::vector<int> dc;
        for (int i = static_cast<int>(st.canvas.dynGeom.size()) - 1; i >= 0; i--) {
            const DynGeom& g = st.canvas.dynGeom[i];
            if (800.0f >= g.l && 800.0f <= g.r && 450.0f >= g.t && 450.0f <= g.b) dc.push_back(i);
        }
        std::printf("dynGeom=%d centerDyn=%s\n", static_cast<int>(st.canvas.dynGeom.size()),
                    dc.empty() ? "(none)"
                               : st.search.dynRows[st.canvas.dynGeom[dc[0]].rowIndex].name.c_str());
        // 逐条输出换算后的矩形，供与 CLI `dynamic` 的 dynamic_widget_geometry 对拍
        for (const DynGeom& g : st.canvas.dynGeom) {
            std::printf("  dyn %s l=%.1f t=%.1f r=%.1f b=%.1f\n",
                        st.search.dynRows[g.rowIndex].name.c_str(), g.l, g.t, g.r, g.b);
        }
    }
    if (!options.devDumpRgba.empty() && st.preview.hasImage) {
        ensurePreviewPixels(st);
        // 落原始 RGBA 供与 CLI `render --dump-rgba` 逐字节对拍
        const std::string raw(reinterpret_cast<const char*>(st.preview.lastImage.pixels.data()),
                              st.preview.lastImage.pixels.size());
        std::string werr;
        if (writeFileBin(u8path(options.devDumpRgba), raw, werr)) {
            std::printf("dump-rgba wrote=%s bytes=%d\n", options.devDumpRgba.c_str(),
                        static_cast<int>(raw.size()));
        } else {
            std::printf("dump-rgba failed=%s\n", werr.c_str());
        }
    }
    if (!options.shotSearch.empty()) {
        // 进程内检索自检（与内核 CLI `search` 对拍用）
        std::snprintf(st.search.searchBuf, sizeof(st.search.searchBuf), "%s", options.shotSearch.c_str());
        runSearch(app, st);
        std::printf("search mode=%s count=%d query=%s rules=%s,%s\n", st.search.resultMode.c_str(),
                    static_cast<int>(st.search.results.size()), composeSearchQuery(st).c_str(),
                    st.search.selStructure.empty() ? "-" : st.search.selStructure.c_str(),
                    st.search.selFunction.empty() ? "-" : st.search.selFunction.c_str());
        for (int i = 0; i < static_cast<int>(st.search.results.size()) && i < 3; i++) {
            std::printf("  [%d] %s score=%s %s\n", i, st.search.results[i].name.c_str(),
                        st.search.results[i].scoreText.c_str(), st.search.results[i].relPath.c_str());
        }
    }
    if (options.findSimilar) {
        runFindSimilar(app, st);
        std::printf("similar count=%d mode=%s\n", static_cast<int>(st.search.results.size()),
                    st.search.resultMode.c_str());
        for (int i = 0; i < static_cast<int>(st.search.results.size()) && i < 3; i++) {
            std::printf("  [%d] %s score=%s %s\n", i, st.search.results[i].name.c_str(),
                        st.search.results[i].scoreText.c_str(), st.search.results[i].relPath.c_str());
        }
    }
    if (options.devExportNodeIdx >= 0) {
        std::vector<int> p{0};
        if (findPathByItemIndex(st.preview.skeleton, p, options.devExportNodeIdx))
            exportNodePng(st, p, "raw");
        else
            logLine(st, "未找到 itemIndex=" + std::to_string(options.devExportNodeIdx));
    }
    if (options.devCopyNodeIdx >= 0) {
        std::vector<int> p{0};
        if (findPathByItemIndex(st.preview.skeleton, p, options.devCopyNodeIdx))
            copyNodeToCocos(app, st, p);
        else
            logLine(st, "未找到 itemIndex=" + std::to_string(options.devCopyNodeIdx));
    }
    if (options.devExportSlices) {
        startSliceExport(app, st);
        for (int i = 0; i < 12000; i++) {   // 最多等约 120s
            pollSliceExport(app, st);
            if (!sliceExportState(app).running.load()) break;
            Sleep(10);
        }
    }
    if (options.devLaunchDyn >= 0) {
        // 测试用：走与右键菜单「打开」完全相同的代码路径（新开一个本工具实例）
        if (options.devLaunchDyn < static_cast<int>(st.search.dynRows.size())) {
            const DynamicRow row = st.search.dynRows[options.devLaunchDyn];
            try {
                openDynamicWidgetNewInstance(app, st, row);
                std::printf("launch-dyn ok name=%s target=%s\n", row.name.c_str(),
                            (row.path.empty() ? row.luaPath : row.path).c_str());
            } catch (const std::exception& e) {
                std::printf("launch-dyn failed name=%s err=%s\n", row.name.c_str(), e.what());
            }
        } else {
            std::printf("launch-dyn failed: 无该下标 %d（共 %d 条）\n", options.devLaunchDyn,
                        static_cast<int>(st.search.dynRows.size()));
        }
        std::fflush(stdout);
    }
    if (options.devStressThreads) {
        // 并发冒烟：后台切图导出（会走 AssetIndex/字体等进程内缓存）与主线程连续渲染并行。
        // 加锁前该组合会在静态 map 上竞争；这里只做「跑得完且结果一致」的冒烟核对。
        startSliceExport(app, st);
        for (int i = 0; i < 3; i++) {
            renderPrefab(app, st, options.selftestPrefab);
            Sleep(5);
        }
        for (int i = 0; i < 12000; i++) {
            pollSliceExport(app, st);
            if (!sliceExportState(app).running.load()) break;
            Sleep(10);
        }
        renderPrefab(app, st, options.selftestPrefab);
        std::printf("stress ok=%d rendered=%dx%d slice_running=%d\n", st.preview.hasImage ? 1 : 0,
                    st.preview.imgW, st.preview.imgH, sliceExportState(app).running.load() ? 1 : 0);
    }
    for (const std::string& l : st.logging.log) std::printf("  %s\n", l.c_str());
    return ok ? 0 : 1;
}
#endif

}
