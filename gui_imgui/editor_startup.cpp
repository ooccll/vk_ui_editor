#include "editor_startup.h"
#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_persistence.h"
#include "editor_search.h"
#include "editor_index_jobs.h"
#include "editor_preview.h"
#include "editor_log.h"
#include "editor_options.h"

namespace editor {
WorkspaceState& initializeSession(Application& app, SessionState& session, const ApplicationOptions& options) {
    session.nodeClipboard.setPath(options.nodeClipboardPathOverride);
    app.sessionReady = true;
    session.workspaces.push_back(std::make_unique<WorkspaceState>());
    WorkspaceState& st = *session.workspaces.front();
    session.startup = &st;
    // 面板宽度按缩放给出（与字体/控件同一视觉比例）
    st.panels.leftW = 300.0f * app.theme.scale;
    st.panels.rightW = 300.0f * app.theme.scale;
    if (!options.rootOverride.empty()) st.prefabRoot = options.rootOverride;
    st.search.indexPath = resolveIndexPath(options.indexOverride);
    const char* indexEnvironment = std::getenv("PREFAB_SEARCH_INDEX");
    st.search.indexExplicit = !options.indexOverride.empty() || (indexEnvironment && *indexEnvironment);
    if (st.search.indexExplicit) session.cliIndexPath = st.search.indexPath;
    st.search.autoIndex = !options.devNoAutoIndex && options.selftestPrefab.empty() && options.shotPath.empty();
    st.statePath = options.statePathOverride;
    // 预览状态（跨实例传递）作为基准，显式开关再覆盖
    if (!options.devPreviewState.empty()) {
        try {
            applyPreviewState(st, ordered_json::parse(options.devPreviewState));
        } catch (const std::exception& e) {
            std::fprintf(stderr, "解析 --preview-state 失败: %s\n", e.what());
        }
    }
    if (options.devLua) st.preview.injectLua = true;
    if (options.devBackground) st.preview.showBackground = true;
    if (options.devNoSprites) st.preview.sprites = false;
    if (options.devNoText) st.preview.noText = true;
    if (!options.devSfxRoot.empty()) {
        st.playback.sfxRoot = resolveOptionText(options.devSfxRoot);
        st.playback.sfxRootOverride = true; session.explicitSfxRoot = st.playback.sfxRoot;
    }
    if (options.devSfx) {
        st.playback.sfxDevForceAll = true;             // 截图/脚本：渲染全部 SFX 节点
        st.playback.sfxDevTime = static_cast<float>(options.devSfxTime);
    }
    if (options.devNoDynamicOverlay) st.preview.dynamicOverlay = false;
    if (options.devWireframe) st.canvas.showWireframe = true;
    if (options.devNames) st.canvas.showNames = true;
    st.automation.spawnProbe = options.spawnProbePath;
    st.automation.hoverBatch = options.hoverBatch;
    st.disableState = options.devNoState;
    st.search.selStructure = options.devStructKw;
    st.search.selFunction = options.devFuncKw;
    for (int idx : options.preHidden) st.selection.hiddenNodes.insert(idx);
    // 交互模式才恢复上次状态；显式给了 --state-file 时各模式都读（便于脚本化验证）
    const bool forceState = !options.statePathOverride.empty();
    if (!options.devNoState) {
        const bool restoreWorkspaceState = options.rootOverride.empty() &&
            (forceState || (options.selftestPrefab.empty() && options.shotPath.empty()));
        loadGuiState(app, st, !restoreWorkspaceState);
    }
    if (!options.autoOpen.empty() || !options.rootOverride.empty()) {
        session.restoreState = ordered_json(); st.restoreWorkspace = ordered_json(); st.pendingRestore.clear();
    }
    updateWindowTitle(app, st);
    if (!options.gameFontStyle.empty()) app.gameFont.style = options.gameFontStyle;
    if (!options.gameFontDirectory.empty()) app.gameFont.directory = options.gameFontDirectory;

    return st;
}

void prepareInteractiveWorkspace(Application& app, WorkspaceState& st, const ApplicationOptions& options) {

    refreshList(st);
    // 启动即后台重建索引（增量：内容未变时不回写）。只走交互式路径——测试/出图用的
    // --selftest / --shot 在上面已 return，不会被牵连。目录为空或无效时跳过，
    // 免得首次无状态启动报一条无谓的重建失败。
    {
        std::error_code rootEc;
        if (!options.devNoAutoIndex && !st.prefabRoot.empty() &&
            std::filesystem::is_directory(u8path(st.prefabRoot), rootEc)) {
            startRebuildIndex(app, st);
        }
    }
    if (!options.autoOpen.empty()) {
        // 自动选中（若在列表内）并渲染，便于直接看效果
        renderPrefab(app, st, options.autoOpen);
        st.search.selResult = currentPrefabResult(st);
    } else if (!st.pendingRestore.empty()) {
        // 恢复上次打开的 prefab（对应原版从 gui_state.json 读回输入路径并预览）
        const std::filesystem::path restorePath(u8path(st.pendingRestore).wstring());
        std::error_code rec;
        if (!std::filesystem::is_regular_file(restorePath, rec)) {
            logLine(st, "上次打开的 prefab 已不存在，跳过恢复：" + st.pendingRestore);
        } else {
            renderPrefab(app, st, st.pendingRestore);
            st.search.selResult = currentPrefabResult(st);
        }
    }
    initializeWorkspaces(app, st);
}

}
