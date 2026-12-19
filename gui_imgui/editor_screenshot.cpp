#include "editor_automation.h"
#include "editor_context.h"
#include "editor_directory_refresh.h"
#include "editor_index_jobs.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_selection.h"
#include "editor_search.h"
#include "editor_playback.h"
#include "editor_test_driver.h"
#include "editor_ai_controller.h"
#include "editor_theme.h"
#include "editor_ui.h"
#include "editor_options.h"
#include "editor_startup.h"
#include <cstdlib>

namespace editor {
int runScreenshot(Application& app, SessionState& session, WorkspaceState& st, HWND hwnd, ULONGLONG guiStartedAt, const ApplicationOptions& options) {
    bool runningDummy = true;
    // Non-SFX regression suites must not initialize the locally installed client
    // engine (whose adapter may open a native error dialog on initialization).
    const bool skipSfxWarmup = std::getenv("PREFAB_TEST_DISABLE_SFX_WARMUP") != nullptr;

    // 自出帧：跑若干帧后把后备缓冲读回并写成 PNG（不依赖外部截屏）
    if (options.startupShot) {
        prepareInteractiveWorkspace(app, st, options);
        const auto& prepared = activeWorkspace(app, st);
        std::printf("startup-before-show ready=%d loading=%d visible=%d\n",
            prepared.workspaceReady, workspaceLoading(prepared), IsWindowVisible(hwnd) != FALSE);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        UpdateWindow(hwnd);
    } else {
        refreshList(st);
        // 探针：目录列表的前几行（含描述），供 headless 校验描述列是否取到
        if (options.shotSearch.empty() && st.search.resultMode == "directory") {
            std::printf("list mode=%s count=%d descKeyRoot=%s\n", st.search.resultMode.c_str(),
                        static_cast<int>(st.search.results.size()), st.search.descKeyRoot.c_str());
            for (int i = 0; i < static_cast<int>(st.search.results.size()) && i < 3; i++) {
                std::printf("  [%d] %s | %s\n", i, st.search.results[i].relPath.c_str(),
                            st.search.results[i].desc.c_str());
            }
        }
        if (!options.shotSearch.empty()) {
            std::snprintf(st.search.searchBuf, sizeof(st.search.searchBuf), "%s", options.shotSearch.c_str());
            runSearch(app, st);   // 收尾已含「回到顶部 + 选中第一条」
        } else if (!st.pendingRestore.empty()) {
            // 状态恢复：上次打开的 prefab（对应原版从 gui_state.json 读回路径并预览）
            renderPrefab(app, st, st.pendingRestore);
        } else if (!options.autoOpen.empty()) {
            renderPrefab(app, st, options.autoOpen);
            st.search.selResult = currentPrefabResult(st);
            // 出图用：自动选中文档中心的命中节点，便于展示高亮
            // （--hover/--click 注入鼠标时不预选，否则「悬停项==选中项」会按原版规则不画虚线框）
            std::vector<int> cands;
            int preferred = -1;
            collectHitsAt(st, 800.0f, 450.0f, cands, preferred);
            if (preferred >= 0 && options.devMouse.empty()) {
                selectHit(st, preferred);
            }
        }
    }
    if (options.findSimilar && !st.currentAbs.empty()) {
        runFindSimilar(app, st);   // 收尾已含「回到顶部 + 选中第一条」
    }
    // 开发用：脚本化验证快捷键时，强制焦点面板并在最后几帧注入按键
    if (options.devFocus >= 0) st.panels.focusPanel = options.devFocus;
    // 注入按键/鼠标时关掉输入的「滴漏」摊帧（`io.ConfigInputTrickleEventQueue`，默认开）：
    // 开启时同一帧队列里的第二个 MousePos 会被推迟到下一帧处理，于是后端每帧按真实光标
    // 补的那个位置（`ImGui_ImplWin32_UpdateMouseData`）会把注入点挤掉——
    // 出图与不注入时逐像素相同，`--hover/--click` 静默失效（且是否失效还取决于窗口有没有焦点）。
    if (!options.devMouse.empty() || !options.devMouseMove.empty() || !options.devKey.empty() ||
        options.devWheelTicks > 0 || options.devCtrlWheelTicks > 0) {
        ImGui::GetIO().ConfigInputTrickleEventQueue = false;
    }
    // --key 可用 ';' 串多个按键（如 "ctrl+plus;ctrl+plus;ctrl+0"）：排在最后几帧，
    // 每个按键占两帧（按下 / 抬起），因此能真实复现连按与复位；
    // 帧数不够时从第 0 帧起排，超出的按键会被丢掉（需要 --shot-frames ≥ 2×按键数）。
    std::vector<std::string> keySeq;
    for (size_t p = 0; p < options.devKey.size();) {
        const size_t sep = options.devKey.find(';', p);
        const std::string item =
            options.devKey.substr(p, sep == std::string::npos ? std::string::npos : sep - p);
        if (!item.empty()) keySeq.push_back(item);
        p = (sep == std::string::npos) ? options.devKey.size() + 1 : sep + 1;
    }
    const int keyActions = static_cast<int>(keySeq.size()) * 2;
    const int keyStart = std::max(0, options.shotFrames - keyActions);
    // --click/--rclick/--hover 同样支持 ';' 串多个点（如 "2077,759;1500,1100"）：每个点占两帧
    // （按下 / 抬起），依次排在最后几帧，用来复现「先选中、再点空白」这类多步鼠标操作。
    // 需要 --shot-frames ≥ 2×点数，否则从第 0 帧起排、超出的点会被丢掉（同 --key）。
    std::vector<std::string> mouseSeq;
    for (size_t p = 0; p < options.devMouse.size();) {
        const size_t sep = options.devMouse.find(';', p);
        const std::string item =
            options.devMouse.substr(p, sep == std::string::npos ? std::string::npos : sep - p);
        if (!item.empty()) mouseSeq.push_back(item);
        p = (sep == std::string::npos) ? options.devMouse.size() + 1 : sep + 1;
    }
    // 每个点补上动作种类：--click "a,b;c,d" 里只有第一个点带前缀，后续点沿用同一个 kind
    // （也允许逐点混用，如 "hover:a,b;click:c,d"）
    auto mouseSpec = [&](const std::string& point) {
        return point.find(':') == std::string::npos ? options.devMouseKind + ":" + point : point;
    };
    // --shift-wheel 的滚动帧数：留出最后两帧给点击，故上限是 shotFrames-3。
    // 未给 --hover/--click（没有鼠标目标点）时不做，滚轮不知道该落在哪个窗口上。
    const int wheelTicks =
        options.devMouse.empty() ? 0 : std::max(0, std::min(options.devWheelTicks, options.shotFrames - 3));
    // --ctrl-wheel 与 --shift-wheel 共用鼠标定位和收尾帧；两者不应同时使用。
    // 首帧先完成画布布局和自动适配，Ctrl 滚轮从下一帧开始生效，因此内部多留一帧。
    const int ctrlWheelTicks =
        options.devMouse.empty() ? 0 : std::max(0, std::min(options.devCtrlWheelTicks + 1, options.shotFrames - 3));
    ordered_json editActions = ordered_json::array();
    if (!options.devEditScript.empty()) {
        std::string bytes, err;
        if (!readFileBin(u8path(options.devEditScript), bytes, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 3; }
        editActions = ordered_json::parse(bytes, nullptr, false);
        if (!editActions.is_array()) { std::fprintf(stderr, "Invalid edit script\n"); return 3; }
        ImGui::GetIO().ConfigInputTrickleEventQueue = false;
    }
    if (options.devInspectNode >= 0) applyInspectorTestAction(app, st, ordered_json{{"op", "inspect"}, {"id", options.devInspectNode}});
    initializeWorkspaces(app, st);
    bool devSfxAutoPlayStarted = false;
    bool devAnimationAutoPlayStarted = false;
    ordered_json animationSamples=ordered_json::array();
    int animationBenchmarkPass=-1;
    auto benchmarkLastPresent=std::chrono::steady_clock::now();
    const double firstPreviewCpuMs=st.preview.previewCpuMs;
    if (!options.animationBenchmark.empty()) {
        ShowWindow(hwnd,SW_SHOWNOACTIVATE);
        UpdateWindow(hwnd);
    }
    double loadingWaitStarted = 0;
    bool startupFrameRecorded = false;
    for (int frame = 0; frame < options.shotFrames;) {
        const double renderFrameStarted = workspaceLoadClockMs();
        auto* waitTarget = app.waitWorkspace ? workspaceById(app, app.waitWorkspace) : nullptr;
        if (app.waitWorkspace && (!waitTarget || waitTarget->workspaceReady || waitTarget->loading.status == "failed")) {
            if (!waitTarget || waitTarget->loading.status == "failed") {
                std::fprintf(stderr, "workspace readiness wait failed\n"); return 3;
            }
            app.waitWorkspace = 0;
        }
        bool controlFrame = false, waitingAi = false;
        unsigned aiWaitMs = 180000;
        for (const auto& action : editActions) if (action.value("frame", 0) == frame) {
            const std::string op = action.value("op", "");
            if (op == "ai-wait" && app.ai.active) {
                waitingAi = true; aiWaitMs = action.value("timeoutMs", 180000u);
            }
            if (op == "activate-tab" || op == "close-tab" || op == "retry-workspace-load" ||
                op == "external-write" || op == "workspace-load-invalidate" || op == "wait-workspace-ready") controlFrame = true;
        }
        const auto& activeLoading = activeWorkspace(app, st);
        if (app.waitWorkspaceIndex && workspaceIndexIdle(app, activeLoading)) app.waitWorkspaceIndex = false;
        if (app.waitDirectoryRefresh.is_object()) {
            const auto& wait = app.waitDirectoryRefresh;
            auto* target = workspaceById(app, wait.value("tab", uint64_t(0)));
            bool satisfied = target && target->workspaceReady;
            if(wait.contains("document")) satisfied &= target && target->editDocument->doc.arr==wait["document"] && target->preview.renderedRevision==target->editDocument->revision;
            if(wait.contains("externalReloads") || wait.contains("externalChecks") || wait.contains("externalError")) {
                const auto report=prefabDirectoryRefreshReport(app);
                satisfied &= report.value("externalReloads",uint64_t(0))>=wait.value("externalReloads",uint64_t(0)) && report.value("externalChecks",uint64_t(0))>=wait.value("externalChecks",uint64_t(0));
                if(wait.contains("externalError")) satisfied &= (!report.value("externalErrors",ordered_json::object()).empty())==wait["externalError"].get<bool>();
            }
            std::set<std::string> paths;
            if (target) for (const auto& row : target->search.results) paths.insert(workspacePathKey(row.path));
            for (const auto& path : wait.value("contains", std::vector<std::string>{})) satisfied &= paths.count(workspacePathKey(path)) != 0;
            for (const auto& path : wait.value("excludes", std::vector<std::string>{})) satisfied &= paths.count(workspacePathKey(path)) == 0;
            if (wait.contains("expectedCount")) satisfied &= paths.size() == wait["expectedCount"].get<size_t>();
            if (wait.value("idle", false)) satisfied &= prefabDirectoryRefreshIdle(app);
            if (wait.contains("failedScans")) satisfied &= prefabDirectoryRefreshReport(app)["failedScans"].get<uint64_t>() >= wait["failedScans"].get<uint64_t>();
            if (wait.contains("dxErrors"))
                satisfied &= prefabDirectoryRefreshReport(app)["dxErrors"].size() == wait["dxErrors"].get<size_t>();
            if (wait.contains("dxParsedMetas"))
                satisfied &= prefabDirectoryRefreshReport(app).value("dxParsedMetas", uint64_t(0)) >= wait["dxParsedMetas"].get<uint64_t>();
            if (wait.contains("dxTextureBatches"))
                satisfied &= prefabDirectoryRefreshReport(app).value("dxTextureBatches", uint64_t(0)) >= wait["dxTextureBatches"].get<uint64_t>();
            if (wait.contains("legacyResourceRefreshes"))
                satisfied &= prefabDirectoryRefreshReport(app).value("legacyResourceRefreshes", uint64_t(0)) >=
                    wait["legacyResourceRefreshes"].get<uint64_t>();
            if (wait.contains("fileExists")) {
                std::error_code ec;
                satisfied &= fs::is_regular_file(u8path(wait["fileExists"].get<std::string>()), ec);
            }
            if (wait.contains("previewPending"))
                satisfied &= target && (target->loading.previewPath.empty() != wait["previewPending"].get<bool>());
            if (wait.contains("dxPreparing") || wait.contains("resourceEventsPending")) {
                const auto resources = prefabDirectoryRefreshReport(app);
                for (const auto key : {"dxPreparing", "resourceEventsPending"})
                    if (wait.contains(key)) satisfied &= resources.value(key, false) == wait[key].get<bool>();
            }
            if (wait.contains("resourceRefreshes") || wait.contains("atlasMetaSyncs")) {
                const auto resources = prefabDirectoryRefreshReport(app);
                satisfied &= resources.value("resourceRefreshes", uint64_t(0)) >= wait.value("resourceRefreshes", uint64_t(0)) &&
                    resources.value("atlasMetaSyncs", uint64_t(0)) >= wait.value("atlasMetaSyncs", uint64_t(0)) &&
                    resources.value("resourcesIdle", false) && target && !target->preview.previewInvalidated;
            }
            for (const auto& control : wait.value("controls", std::vector<std::string>{}))
                satisfied &= target && target->panels.inspectorUi.controlRects.count(control) != 0;
            // Newly imported frames have random UUIDs. Wait for their displayed
            // names rather than inventing an identity before the importer runs.
            for (const auto& name : wait.value("spriteNames", std::vector<std::string>{})) {
                bool found = false;
                if (target) for (const auto& label : target->panels.inspectorUi.propertyLabels)
                    if (label.first.rfind("asset-frame-name:", 0) == 0 && label.second == name) { found = true; break; }
                satisfied &= found;
            }
            if (satisfied) app.waitDirectoryRefresh = nullptr;
        }
        const bool holdingFrame = waitingAi || app.waitWorkspace || app.waitWorkspaceIndex || app.waitDirectoryRefresh.is_object() ||
            (!controlFrame && workspaceLoading(activeLoading) && activeLoading.loading.status != "failed");
        if (holdingFrame) {
            if (!loadingWaitStarted) loadingWaitStarted = workspaceLoadClockMs();
            if (workspaceLoadClockMs() - loadingWaitStarted > (waitingAi ? aiWaitMs : 30000)) {
                std::fprintf(stderr, "%s readiness wait timed out at frame %d: %s\n", waitingAi ? "AI" : "workspace", frame, app.waitDirectoryRefresh.dump().c_str());
                writeInspectorTestReport(app, st, options.devEditReport, runningDummy);
                return 3;
            }
        } else loadingWaitStarted = 0;
        if (!options.animationBenchmark.empty()) {
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                TranslateMessage(&msg); DispatchMessageW(&msg);
                if (msg.message==WM_QUIT) runningDummy=false;
            }
            if (!runningDummy) break;
        }
        // SFX 预览：--sfx-play 在选中特效节点后的第一帧起播，随后按定步长推进（脚本可复现）
        if (options.devSfxAutoPlay && !devSfxAutoPlayStarted && st.playback.sfxSelectedId >= 0) {
            st.playback.sfxPlaying = true;
            st.playback.sfxRequested = true;
            st.playback.sfxRequestDirty = true;
            st.playback.sfxNodeTimes[st.playback.sfxSelectedId] = 0.0f;
            devSfxAutoPlayStarted = true;
        }
        tickSfxPlayback(app, st, /*fixedStep=*/true);
        if (!options.animationBenchmark.empty() && devAnimationAutoPlayStarted && !st.playback.animationPlaying)
            devAnimationAutoPlayStarted=false;
        if (options.devAnimationAutoPlay && !devAnimationAutoPlayStarted && !st.playback.animationClips.empty()) {
            for (const auto& clip : st.playback.animationClips) {
                if (clip.available) { playAnimationClip(st, clip.ref); break; }
            }
            devAnimationAutoPlayStarted = true;
            ++animationBenchmarkPass;
        }
        tickAnimationPlayback(app, st, /*fixedStep=*/options.animationBenchmark.empty());
        // 缩放快捷键改了窗口尺寸：在帧间处理（换后备缓冲不能在帧中途）
        if (app.platform.pendingWindowFit) {
            app.platform.pendingWindowFit = false;
            fitWindowToUiScale(app);
        }
        ImGui_ImplDX11_NewFrame();
        app.platform.nodeDragCursor.newFrame();
        // 注入开发用输入（--key / --hover / --click）必须在 Win32 后端 NewFrame **之后**：
        // 该后端每帧会按真实光标补一个 MousePos 事件（`UpdateMouseData` 的 MouseTracked
        // 回落分支），先注入就会被它盖掉，脚本化验证会静默失效（图与不注入时逐像素相同）。
        const int k = frame - keyStart;
        if (!holdingFrame && k >= 0 && k < keyActions) injectShotKey(keySeq[k / 2], (k % 2) == 0);
        // --shift-wheel：前 wheelTicks 帧按住 Shift 每帧滚一格（横向滚动），
        // 下一帧松开 Shift，最后两帧再照常点一下——复现「按住 Shift 滚完、松手再点」的真实操作。
        // 滚轮要落在节点树上，故这些帧同时把位置（phase 0）也注入一遍。
        if (!holdingFrame && wheelTicks > 0) {
            if (frame < wheelTicks) {
                injectShotShift(true);
                injectShotMouse(mouseSpec(mouseSeq.front()), 0);   // 只给位置
                injectShotWheel(-1.0f);         // 负 = 向右滚
            } else if (frame == wheelTicks) {
                injectShotShift(false);
                injectShotMouse(mouseSpec(mouseSeq.front()), 0);
            }
        }
        // --ctrl-wheel：前 ctrlWheelTicks 帧按住 Ctrl 每帧滚一格（画布缩放），
        // 下一帧松开 Ctrl，最后两帧再照常悬停/点击。
        if (!holdingFrame && ctrlWheelTicks > 0) {
            if (frame < ctrlWheelTicks) {
                injectShotCtrl(true);
                injectShotMouse(mouseSpec(mouseSeq.front()), 0);
                injectShotWheel(1.0f);          // 正 = 向上滚，放大预览
            } else if (frame == ctrlWheelTicks) {
                injectShotCtrl(false);
                injectShotMouse(mouseSpec(mouseSeq.front()), 0);
            }
        }
        // --hover-move：倒数第二帧先悬停在画面内，最后一帧把鼠标移走，
        // 用来核对「鼠标离开预览图后悬停态被清掉」
        if (!holdingFrame && !options.devMouseMove.empty()) {
            if (frame == options.shotFrames - 2 && !mouseSeq.empty()) injectShotMouse(mouseSpec(mouseSeq.front()));
            if (frame == options.shotFrames - 1) injectShotMouse("hover:" + options.devMouseMove);
        } else if (!holdingFrame && !mouseSeq.empty()) {
            // 位置给对应两帧；左/右键的「按下」给前一帧、「抬起」给后一帧
            // （见 injectShotMouse 的说明：同帧按下+抬起，ImGui 会当成没按下过）
            const int mouseActions = static_cast<int>(mouseSeq.size()) * 2;
            const int mouseStart = std::max(0, options.shotFrames - mouseActions);
            const int mk = frame - mouseStart;
            if (mk >= 0 && mk < mouseActions) {
                injectShotMouse(mouseSpec(mouseSeq[mk / 2]), (mk % 2) == 0 ? 1 : 2);
            }
        }
        for (const auto& action : editActions) if (!holdingFrame && action.value("frame", 0) == frame) applyInspectorTestAction(app, st, action);
        auto& wheelWorkspace = activeWorkspace(app, st);
        wheelWorkspace.panels.inspectorUi.prepareWheel(wheelWorkspace.panels.showInspector && !wheelWorkspace.panels.nodePanelCollapsed && !aiDocumentBusy(app, wheelWorkspace));
        ui::prepareModalEscapeFrame();
        ImGui::NewFrame();
        drawSessionUi(app, st, runningDummy);
        ImGui::Render();
        const float clear[4] = {0x1e / 255.0f, 0x1e / 255.0f, 0x24 / 255.0f, 1.0f};
        app.platform.context->OMSetRenderTargets(1, &app.platform.renderTarget, nullptr);
        app.platform.context->ClearRenderTargetView(app.platform.renderTarget, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        app.platform.swapChain->Present(options.animationBenchmark.empty()?0:1, 0);
        app.workspaceFrameTimings.push_back(workspaceLoadClockMs() - renderFrameStarted);
        if (!options.animationBenchmark.empty()) {
            const auto now=std::chrono::steady_clock::now();
            animationSamples.push_back({{"pass",animationBenchmarkPass},
                {"intervalMs",std::chrono::duration<double,std::milli>(now-benchmarkLastPresent).count()},
                {"cpuMs",st.preview.previewCpuMs},{"gpuMs",st.preview.gpuPreview?st.preview.gpuPreview->gpuMilliseconds():0},
                {"cacheBytes",st.preview.gpuPreview?st.preview.gpuPreview->cacheBytes():0},
                {"renderer",st.preview.gpuFrame?"gpu":"cpu"},{"fallback",st.preview.gpuFallbackReason},
                {"time",st.playback.animationNodeTimes[st.playback.animationNode]}});
            benchmarkLastPresent=now;
        }
        if (!session.firstFrameMs) session.firstFrameMs = GetTickCount64() - guiStartedAt;
        if (!session.sfxBackgroundStarted && !skipSfxWarmup)
            startBackgroundSfx(app, activeWorkspace(app, st));
        if (options.startupShot && !startupFrameRecorded) {
            startupFrameRecorded = true;
            const auto& first = activeWorkspace(app, st);
            std::printf("startup-first-frame ready=%d loading=%d worker=%d renders=%llu rows=%zu\n",
                first.workspaceReady, workspaceLoading(first), app.workspaceLoader.started(),
                static_cast<unsigned long long>(first.loading.synchronousRenders), first.search.results.size());
        }
        app.workspaceLoader.presented(app);
        if (!holdingFrame) ++frame;
        else Sleep(1); // Keep rendering/polling; script time alone is paused.
    }
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(app.platform.swapChain->GetBuffer(0, IID_PPV_ARGS(&back))) && back != nullptr) {
        D3D11_TEXTURE2D_DESC bd{};
        back->GetDesc(&bd);
        D3D11_TEXTURE2D_DESC sd2 = bd;
        sd2.Usage = D3D11_USAGE_STAGING;
        sd2.BindFlags = 0;
        sd2.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        sd2.MiscFlags = 0;
        ID3D11Texture2D* staging = nullptr;
        if (SUCCEEDED(app.platform.device->CreateTexture2D(&sd2, nullptr, &staging)) && staging != nullptr) {
            app.platform.context->CopyResource(staging, back);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(app.platform.context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
                pr::Image img(static_cast<int>(bd.Width), static_cast<int>(bd.Height));
                for (UINT y = 0; y < bd.Height; y++) {
                    std::memcpy(img.pixels.data() + static_cast<size_t>(y) * bd.Width * 4,
                                static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                                static_cast<size_t>(bd.Width) * 4);
                }
                app.platform.context->Unmap(staging, 0);
                std::string werr;
                const bool wrote = pr::writePngRgba(options.shotPath, img, werr);
                const ImVec4 wb = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
                std::printf("shot wrote=%d %ux%u uiScale=%.2f windowBg=(%.3f,%.3f,%.3f,%.3f) mode=%s count=%d current=%s\n",
                            wrote ? 1 : 0, bd.Width, bd.Height, static_cast<double>(app.theme.scale), wb.x, wb.y, wb.z, wb.w,
                            st.search.resultMode.empty() ? "-" : st.search.resultMode.c_str(),
                            static_cast<int>(st.search.results.size()),
                            st.currentName.empty() ? "-" : st.currentName.c_str());
                std::fflush(stdout);
            }
            staging->Release();
        }
        back->Release();
    }
    if (!options.animationBenchmark.empty()) {
        ordered_json report={{"firstPreviewCpuMs",firstPreviewCpuMs},{"samples",animationSamples}};
        std::string error;
        if (!writeFileBin(u8path(options.animationBenchmark),report.dump(2),error)) std::fprintf(stderr,"%s\n",error.c_str());
    }
    writeInspectorTestReport(app, st, options.devEditReport, runningDummy);
    if (!options.devMouse.empty()) {
        const SelectionState::HitNode* selNode =
            (st.selection.selHit >= 0 && st.selection.selHit < static_cast<int>(st.selection.hits.size()))
                ? &st.selection.hits[st.selection.selHit] : nullptr;
        std::printf("mouse spec=%s move=%s pos=%.0f,%.0f hover=%s selHit=%s selPathLen=%d"
                    " treeSelected=%d treeScroll=%d treeScrollX=%.1f treeScrollMaxX=%.1f\n",
                    (options.devMouseKind + ":" + options.devMouse).c_str(), options.devMouseMove.empty() ? "-" : options.devMouseMove.c_str(),
                    static_cast<double>(ImGui::GetIO().MousePos.x),
                    static_cast<double>(ImGui::GetIO().MousePos.y),
                    st.automation.lastHoverName.c_str(),
                    selNode != nullptr ? selNode->name.c_str() : "-",
                    static_cast<int>(st.selection.selPath.size()),
                    st.automation.treeSelectedRowSeen ? 1 : 0, 0,
                    static_cast<double>(st.automation.treeScrollX), static_cast<double>(st.automation.treeScrollMaxX));
        std::fflush(stdout);
    }
    if (!options.devKey.empty()) {
        // 快捷键验证出口：打印焦点面板/选中行/剪贴板内容（GetClipboardText 直接读系统剪贴板）
        const char* clip = ImGui::GetClipboardText();
        std::printf("shortcut key=%s focus=%d selResult=%d clipboard=%s"
                    " uiScale=%.2f fontScaleMain=%.2f status=%s\n",
                    options.devKey.c_str(), st.panels.focusPanel, st.search.selResult,
                    clip == nullptr ? "" : clip, static_cast<double>(app.theme.scale),
                    static_cast<double>(ImGui::GetStyle().FontScaleMain), st.logging.status.c_str());
        std::fflush(stdout);
    }
    return 0;
}

}
