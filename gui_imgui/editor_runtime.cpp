#include "editor_runtime.h"
#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_playback.h"
#include "editor_ai_controller.h"
#include "editor_theme.h"
#include "editor_ui.h"
#include "editor_options.h"
#include "editor_automation.h"
#include "editor_startup.h"
#include "editor_window_runtime.h"
#include "editor_persistence.h"
#include "editor_directory_refresh.h"
#include "network_launch_guard.h"
#include "editor_log.h"
#include "editor_export.h"

namespace editor {
namespace {
void drawInteractiveFrame(Application& app, SessionState& session, WorkspaceState& st, bool& running, ULONGLONG guiStartedAt) {
    const double frameStart = workspaceLoadClockMs();
    // 缩放导致的后备缓冲调整必须在帧间处理。
    if (app.platform.pendingWindowFit) {
        app.platform.pendingWindowFit = false;
        fitWindowToUiScale(app);
    }
    tickSfxPlayback(app, st, /*fixedStep=*/false);
    tickAnimationPlayback(app, st, /*fixedStep=*/false);

    ImGui_ImplDX11_NewFrame();
    app.platform.nodeDragCursor.newFrame();
    auto& wheelWorkspace = activeWorkspace(app, st);
    wheelWorkspace.panels.inspectorUi.prepareWheel(wheelWorkspace.panels.showInspector &&
        !wheelWorkspace.panels.nodePanelCollapsed && !aiDocumentBusy(app, wheelWorkspace));
    ui::prepareModalEscapeFrame();
    ImGui::NewFrame();
    drawSessionUi(app, st, running);
    ImGui::Render();

    const float clear[4] = {0x1e / 255.0f, 0x1e / 255.0f, 0x24 / 255.0f, 1.0f};
    app.platform.context->OMSetRenderTargets(1, &app.platform.renderTarget, nullptr);
    app.platform.context->ClearRenderTargetView(app.platform.renderTarget, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    const HRESULT presented = app.platform.swapChain->Present(1, 0);
    if (presented == S_OK) app.updater.finishStartup();
    app.workspaceFrameTimings.push_back(workspaceLoadClockMs() - frameStart);
    if (app.workspaceFrameTimings.size() > 512) app.workspaceFrameTimings.erase(app.workspaceFrameTimings.begin());
    if (presented == S_OK && !session.sfxBackgroundStarted) {
        session.firstFrameMs = GetTickCount64() - guiStartedAt;
        startBackgroundSfx(app, activeWorkspace(app, st));
    }
    if (presented == S_OK) app.workspaceLoader.presented(app);
}

void runInteractiveLoop(Application& app, SessionState& session, WorkspaceState& st, HWND hwnd, ULONGLONG guiStartedAt) {
    bool running = true;
    while (running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;

        app.updater.tick(GetTickCount64());
        if (!app.updater.logMessage.empty()) {
            logLine(activeWorkspace(app, st), app.updater.logMessage);
            app.updater.logMessage.clear();
        }
        if (app.updater.installPending && !app.updateExitRequested) {
            app.updateExitRequested = true;
            session.exitRequested = true;
        }
        if (app.updateExitRequested && !session.exitRequested) {
            app.updater.abandonInstall(); app.updateExitRequested = false;
        }

        // 最小化时没有可画的内容，而 Present 也不再按刷新率节流——整帧循环会空转
        // （实测约 2 万帧/秒，白烧 CPU 并刷屏布局探针）。这里只轮询消息、不跑帧。
        if (IsIconic(hwnd)) {
            activeWorkspace(app, st).playback.animationLastTick=std::chrono::steady_clock::now();
            pollAiTasks(app);
            Sleep(10);
            continue;
        }

        drawInteractiveFrame(app, session, st, running, guiStartedAt);
        if (!running && app.updateExitRequested && app.updater.installPending) {
            std::string error;
            if (!update::launchHelper(app.updater.staged, *app.updater.available, error)) {
                app.updater.abandonInstall();
                app.updater.status = "更新安装失败：" + error;
                app.updater.errorVisible = true;
                logLine(activeWorkspace(app, st), app.updater.status);
                app.updateExitRequested = session.exitRequested = false;
                running = true;
            }
        }
    }
}

void shutdownSession(Application& app, WorkspaceState& st, const GuiWindow& window, bool saveState) {
    app.updater.stop();
    const char* tracePath = std::getenv("PREFAB_PREVIEW_SHUTDOWN_TRACE");
    ordered_json trace = ordered_json::object();
    const auto started = workspaceLoadClockMs();
    auto previous = started;
    auto stage = [&](const char* name) {
        const auto now = workspaceLoadClockMs();
        if (tracePath && *tracePath) trace[name] = now - previous;
        previous = now;
    };
    cancelPrefabDirectoryRefresh(app);
    shutdownAi(app);
    stage("aiMs");
    app.workspaceLoader.shutdown();
    stage("workspaceLoaderMs");
    // 后台任务可能持有工作区或 GPU 资源，必须先等待任务退出。
    app.jobs.finish();
    // finish 只等待 future；必须在工作区释放前收取结果并写入生成记录。
    if (auto* owner = workspaceById(app, ccreatorExportState(app).ownerId)) pollCcreatorExport(app, *owner);
    else pollCcreatorExport(app, st);
    stage("backgroundJobsMs");
    if (tracePath && *tracePath) trace["resources"] = prefabDirectoryRefreshReport(app);
    shutdownPrefabDirectoryRefresh(app);
    stage("directoryMonitorMs");
    atlas::shutdown([](atlas::Texture texture) {
        if (texture) reinterpret_cast<ID3D11ShaderResourceView*>(texture)->Release();
    });
    stage("atlasToolsMs");
    if (saveState) saveGuiState(app, st);
    stage("saveStateMs");
    for (auto& workspace : app.session.workspaces) releaseWorkspaceResources(app, *workspace);
    app.session.workspaces.clear();
    app.session.startup = nullptr;
    app.sessionReady = false;
    stage("workspaceReleaseMs");
    shutdownGuiWindow(app, window);
    stage("windowMs");
    if (tracePath && *tracePath) {
        trace["totalMs"] = workspaceLoadClockMs() - started;
        std::string error; writeFileBin(u8path(tracePath), trace.dump(2), error);
    }
}
}

int runApplication(int argc, char** argv) {
    if (const int result = checkNetworkLaunch()) return result;
    Application app;
    (void)argv;
    const std::vector<std::string> args = wideArgsUtf8();
    if (const auto result = runProcessMode(args)) return *result;
    const ULONGLONG guiStartedAt = GetTickCount64();
    ApplicationOptions options;
    if (const int result = parseApplicationOptions(argc, args, options)) return result;
    app.platform.gpuPreviewEnabled = options.gpuPreviewEnabled;
    app.platform.previewTextBackend = options.previewTextBackend;

    GuiWindow window;
    if (!initializeGuiWindow(app, options, window)) {
        shutdownGuiWindow(app, window);
        return 1;
    }
    SessionState& session = app.session;
    WorkspaceState& st = initializeSession(app, session, options);
    int result = 0;
    bool saveState = false;
    if (!options.probeDumpPath.empty()) result = runStartupProbe(app, session, st, options);
    else if (!options.selftestPrefab.empty()) result = runSelftest(app, session, st, options);
    else if (!options.shotPath.empty()) result = runScreenshot(app, session, st, window.hwnd, guiStartedAt, options);
    else {
#ifdef EDITOR_RELEASE_UPDATES
        app.updater.enabled = true;
        app.updater.readResult();
#endif
        if (options.mcpListen || options.mcpLauncherPid) {
            std::string error;
            const auto access = options.mcpAllowEdit ? ExternalMcpAccess::Edit : ExternalMcpAccess::ReadOnly;
            if (!setExternalMcpAccess(app, access, options.mcpLauncherPid, error)) {
                logLine(activeWorkspace(app, st), "外部 MCP 启动失败：" + error);
                shutdownSession(app, st, window, false);
                return 2;
            }
        }
        prepareInteractiveWorkspace(app, st, options);
        ShowWindow(window.hwnd, SW_SHOWDEFAULT);
        UpdateWindow(window.hwnd);
        runInteractiveLoop(app, session, st, window.hwnd, guiStartedAt);
        saveState = true;
    }
    shutdownSession(app, st, window, saveState);
    return result;
}
}
