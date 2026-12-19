#include "editor_startup.h"
#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_persistence.h"
#include "editor_search.h"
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
    if (!options.rootOverride.empty()) setWorkspacePrefabRoot(st, options.rootOverride);
    st.search.indexPath = resolveIndexPath(options.indexOverride);
    const char* indexEnvironment = std::getenv("PREFAB_SEARCH_INDEX");
    st.search.indexExplicit = !options.indexOverride.empty() || (indexEnvironment && *indexEnvironment);
    if (st.search.indexExplicit) session.cliIndexPath = st.search.indexPath;
    st.search.autoIndex = !options.devNoAutoIndex && options.selftestPrefab.empty() &&
        (options.shotPath.empty() || options.startupShot);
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
    resolveWorkspaceOpenRoot(st, options.autoOpen.empty() ? st.pendingRestore : options.autoOpen);
    updateWindowTitle(app, st);
    if (!options.gameFontStyle.empty()) app.gameFont.style = options.gameFontStyle;
    if (!options.gameFontDirectory.empty()) app.gameFont.directory = options.gameFontDirectory;

    return st;
}

void prepareInteractiveWorkspace(Application& app, WorkspaceState& st, const ApplicationOptions& options) {
    // 复用加载器完成一次目录扫描及预览恢复，当前分页就绪后再显示窗口。
    // 搜索索引由目录监听器在首次盘点后统一检查。
    if (!options.autoOpen.empty()) st.pendingRestore = options.autoOpen;
    initializeWorkspaces(app, st, /*deferLoading=*/true);
    app.workspaceLoader.finishStartup(app, activeWorkspace(app, st));
}

}
