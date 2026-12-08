#include "editor_workspace_load.h"
#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_search.h"
#include "editor_selection.h"
#include "editor_persistence.h"
#include "editor_playback.h"
#include "editor_preview.h"
#include "editor_reference.h"
#include "editor_log.h"
#include "editor_index_jobs.h"
#include "editor_test_driver.h"
#include "background_blur.h"
#include "directory_monitor.h"
#include <condition_variable>

namespace editor {
double workspaceLoadClockMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
bool workspaceLoading(const WorkspaceState& st) { return st.loading.requested && !st.workspaceReady; }
bool workspaceLoadProgressVisible(const WorkspaceState& st) {
    constexpr double kProgressDelayMs = 250;
    const auto since = std::max(st.loading.requestedAt, st.loading.switchRequestedAt);
    return st.loading.requestedAt > 0 && workspaceLoadClockMs() - since >= kProgressDelayMs;
}

namespace {
constexpr size_t kPreparationBudget = 256ull * 1024 * 1024;
struct SnapshotLease {
    std::weak_ptr<inspector::EditDocument> owner;
    std::shared_ptr<inspector::EditDocument> document;
    std::shared_ptr<std::atomic<size_t>> retained;
    size_t bytes = 0;
    ~SnapshotLease() { if (retained) retained->fetch_sub(bytes); }
};
struct LoadTask {
    uint64_t id = 0, generation = 0, resourceRevision = 0, resourceGeneration = 0, revision = 0, directoryGeneration = 0, searchGeneration = 0;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> foreground{false};
    std::atomic<WorkspaceLoadPhase> phase{WorkspaceLoadPhase::Queued};
    bool gpu = true, memoryDeferred = false;
    bool startup = false, skipDocument = false;
    bool previewOnly = false, sameDocument = false;
    std::shared_ptr<const pr::AssetIndex> startupDisplayIndex;
    bool validateStartupIndex = false, retryWithCheckedAssets = false;
    std::string startupWarning;
    std::string textBackend = "native";
    GameFontSettings gameFont;
    uint64_t gameFontGeneration = 0;
    int stage = 0;
    std::string path, root, inputIndexPath, expectedIdentity, error, fallback;
    pr::RenderStats renderStats;
    std::vector<pr::Diagnostic> layoutDiagnostics;
    std::weak_ptr<inspector::EditDocument> expectedDocument;
    std::shared_ptr<SnapshotLease> snapshotLease;
    std::shared_ptr<std::atomic<size_t>> snapshotRetained;
    std::shared_ptr<inspector::EditDocument> snapshot;
    std::unique_ptr<WorkspaceState> prepared = std::make_unique<WorkspaceState>();
    std::shared_ptr<const GpuPreview::PreparedFrame> packet;
    std::unique_ptr<GpuPreview> renderer;
    ordered_json timings = ordered_json::array();
    // Nonzero also serializes empty/error results until the UI consumes them.
    size_t bytes = 1;
    double started = 0, gpuMs = 0;
    bool gpuStarted = false;
    bool diskStampValid = false, changedDuringRead = false;
    uintmax_t diskSize = 0;
    std::filesystem::file_time_type diskTime{};
    ID3D11Texture2D* cpuTexture = nullptr;
    ID3D11ShaderResourceView* cpuView = nullptr;
    int cpuRow = 0;
    ~LoadTask() { if (cpuView) cpuView->Release(); if (cpuTexture) cpuTexture->Release(); }
};

void skipStartupDocument(LoadTask& task) {
    task.skipDocument = true;
    if (!task.startupWarning.empty()) task.startupWarning += "\n";
    task.startupWarning += "无法恢复上次打开的 prefab：" + task.path + "；" + task.error;
    task.error.clear();
}

void prepareDocument(LoadTask& task) {
    auto& st = *task.prepared;
    if (task.path.empty()) return;
    if (task.startup && !task.snapshot) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(u8path(task.path), ec)) {
            task.skipDocument = true;
            task.startupWarning = "上次打开的 prefab 不可用，跳过恢复：" + task.path;
            return;
        }
    }
    if (task.snapshot) st.editDocument = task.snapshot;
    else {
        std::error_code ec;
        const auto beforeTime = std::filesystem::last_write_time(u8path(task.path), ec);
        const auto beforeSize = std::filesystem::file_size(u8path(task.path), ec);
        task.error = st.editDocument->load(u8path(task.path));
        if (!task.error.empty()) return;
        task.diskTime = std::filesystem::last_write_time(u8path(task.path), ec);
        task.diskSize = std::filesystem::file_size(u8path(task.path), ec);
        task.diskStampValid = !ec;
        task.changedDuringRead = ec || beforeTime != task.diskTime || beforeSize != task.diskSize;
        if (task.changedDuringRead) { task.error = "加载期间文件已更新"; return; }
    }
    st.currentAbs = task.path;
    st.currentName = u8path(task.path).stem().u8string();
    st.preview.renderedRevision = st.editDocument->revision;
}

void prepareLayout(LoadTask& task) {
    auto& st = *task.prepared;
    if (task.path.empty() || task.skipDocument) return;
    st.preview.previewTree = std::make_unique<pr::PrefabTree>();
    auto& tree = *st.preview.previewTree;
    if (!pr::parsePrefabTreeData(st.editDocument->doc.arr, tree, task.error)) return;
    pr::PipelineOptions options;
    if (st.hdProject) options.diagnostics = &task.layoutDiagnostics;
    if (!resolveGameFont(task.gameFont, task.path, options.previewFont, task.error)) return;
    task.phase = WorkspaceLoadPhase::AssetIndex;
#ifdef EDITOR_ENABLE_GUI_TESTS
    if (task.previewOnly) {
        if (const char* marker = std::getenv("PREFAB_TEST_WORKSPACE_ASSET_WAIT_FILE"); marker && *marker) {
            for (unsigned i = 0; i < 3000 && !task.cancelled.load(); ++i) {
                std::error_code ec;
                if (!fs::is_regular_file(u8path(marker), ec)) break;
                Sleep(10);
            }
        }
        if (task.cancelled.load()) return;
    }
#endif
    const double beforeAssets = workspaceLoadClockMs();
    if (task.retryWithCheckedAssets) {
        st.preview.visualProbeIndex = pr::AssetIndex::validateStartupPreview(task.path);
    } else if (task.startup) {
        st.preview.visualProbeIndex = pr::AssetIndex::forStartupPreview(task.path, task.validateStartupIndex);
    } else {
        // A second DX prefab can use the displayed startup snapshot while its project is being
        // checked. Prefer a completed correction if the watcher has not yet published it to the UI.
        auto display = task.startupDisplayIndex;
        if (display) {
            if (auto checked = pr::AssetIndex::peekReadyForProject(display->paths())) display = std::move(checked);
        }
        pr::AssetIndex::PreviewScope scope(display);
        st.preview.visualProbeIndex = pr::AssetIndex::forPrefab(task.path);
    }
    task.timings.push_back({{"phase", task.validateStartupIndex ? "asset-cache-preview" : "asset-index"},
                            {"ms", workspaceLoadClockMs() - beforeAssets}});
    task.phase = WorkspaceLoadPhase::Layout;
    pr::AssetIndex::PreviewScope previewAssets(st.preview.visualProbeIndex);
    st.preview.visualProbeAtlas = std::make_unique<pr::AtlasCache>(*st.preview.visualProbeIndex);
    if (st.hdProject) options.textureDependencies = st.preview.visualProbeAtlas.get();
    options.dxLocale = st.preview.dxLocale;
    options.dxFontSizeOffset = st.preview.dxFontSizeOffset;
    options.dxLocalizationDependencies = &st.preview.dxLocalizationDependencies;
    options.dxDesignViewport = st.hdProject;
    options.canvasW = st.canvas.previewCanvasWidth;
    options.canvasH = st.canvas.previewCanvasHeight;
    options.cocosCanvas = st.preview.cocosCanvas;
    options.centerContentByBounds = st.preview.centerContentByBounds;
    if (st.canvas.movePlacementReady) options.previewPlacement = &st.canvas.movePlacement;
    pr::preparePrefabLayout(tree, task.path, options);
    if (st.canvas.moveToolEnabled && !st.canvas.movePlacementReady) {
        const double x = tree.root->worldAnchorX, y = tree.root->worldAnchorY;
        if (!pr::parsePrefabTreeData(st.editDocument->doc.arr, tree, task.error)) return;
        options.previewPlacement = &st.canvas.movePlacement;
        pr::preparePrefabLayout(tree, task.path, options);
        st.canvas.movePlacement.x = x - tree.root->worldAnchorX;
        st.canvas.movePlacement.y = y - tree.root->worldAnchorY;
        pr::translateTree(tree.root, st.canvas.movePlacement.x, st.canvas.movePlacement.y);
        st.canvas.movePlacementReady = true;
    }
    st.canvas.movePlacementPath = task.path;
    if (st.preview.injectLua) {
        pr::InjectOptions inject; inject.showConditional = true;
        inject.previewFont = options.previewFont;
        inject.dxLocale = options.dxLocale;
        inject.dxFontSizeOffset = options.dxFontSizeOffset;
        inject.dxLocalizationDependencies = options.dxLocalizationDependencies;
        inject.hiddenPreviewNodes = st.selection.hiddenNodes;
        inject.forcedVisiblePreviewNodes = st.selection.forcedVisibleNodes;
        pr::injectDynamicWidgetsRecursive(tree.root, tree, task.path, inject);
        buildDynamicRows(st, pr::collectDynamicWidgetRecords(tree.root), task.path);
        const auto canvasHeight = st.hdProject && pr::usesDxFullscreen(tree.root)
            ? pr::dxDesignHeight : st.canvas.previewCanvasHeight;
        buildDynamicGeometry(st, pr::collectDynamicWidgetGeometry(tree.root, st.selection.hiddenNodes,
                            st.selection.forcedVisibleNodes), canvasHeight);
    }
}

void prepareResources(LoadTask& task) {
    auto& st = *task.prepared;
    if (task.path.empty() || task.skipDocument) return;
    st.preview.previewTextRaster = pr::createTextRaster(task.textBackend, task.error);
    if (!st.preview.previewTextRaster) return;
    auto& ro = st.preview.previewRenderOptions;
    const bool fullscreen = st.hdProject && pr::usesDxFullscreen(st.preview.previewTree->root);
    ro.canvasWidth = fullscreen ? pr::dxDesignWidth : st.canvas.previewCanvasWidth;
    ro.canvasHeight = fullscreen ? pr::dxDesignHeight : st.canvas.previewCanvasHeight;
    ro.showBackground = st.preview.showBackground; ro.showText = !st.preview.noText;
    ro.sprites = st.preview.sprites;
    ro.lua = st.preview.injectLua;
    ro.dynamicOverlay = st.preview.dynamicOverlay;
    ro.textRasterBackend = task.textBackend; ro.textRaster = st.preview.previewTextRaster.get();
    ro.hiddenNodes = st.selection.hiddenNodes; ro.forcedVisibleNodes = st.selection.forcedVisibleNodes;
    st.preview.hasBackgroundBlur = st.hdProject && pr::backgroundBlurCount(*st.preview.previewTree->root, ro);
    // Prewarming never starts a native SFX process or advances an animation.
    ro.sfxExternalFrame = true;
    st.preview.skeleton = pr::collectSliceSkeleton(st.preview.previewTree->root,
        ro.canvasHeight, st.preview.visualProbeIndex.get());
    int order = 0; std::vector<int> path{0};
    collectHits(st.preview.skeleton, path, order, st.selection.hits, st, true);
    st.preview.imgW = ro.canvasWidth;
    st.preview.imgH = ro.canvasHeight;
    pr::Viewport viewport;
    viewport.imgW = ro.canvasWidth;
    viewport.imgH = ro.canvasHeight;
    collectPreviewRects(*st.preview.previewTree->root, viewport, st.preview.previewTree->byIdx,
                        *st.preview.visualProbeIndex, st.preview.lastNodeRects, st.preview.contentBounds);
    int selected = st.restoreWorkspace.is_object() ? st.restoreWorkspace.value("selected", -1) : -1;
    std::vector<int> selectedPath{0};
    if (selected < 0 || !findPathByItemIndex(st.preview.skeleton, selectedPath, selected)) selected = -1;
    prepareStaticPlaybackMetadata(st, task.path, selected);
    std::error_code ec;
    st.currentRel = std::filesystem::relative(u8path(task.path), u8path(st.prefabRoot), ec).u8string();
}

void preparePixels(LoadTask& task) {
    auto& st = *task.prepared;
    auto& stats = task.renderStats;
    stats = {};
    auto& p = st.preview;
    if (!task.path.empty() && !task.skipDocument) {
        if (task.gpu) {
            bool budgetExceeded = false;
            const size_t snapshotBytes = task.snapshotRetained ? task.snapshotRetained->load() : 0;
            const size_t available = snapshotBytes >= kPreparationBudget ? 0 : kPreparationBudget - snapshotBytes;
            if (!task.foreground.load() && !available) { task.memoryDeferred = true; return; }
            task.packet = GpuPreview::prepare(p.previewTree->root, *p.visualProbeIndex, *p.visualProbeAtlas,
                p.previewRenderOptions, stats, task.fallback,
                task.foreground.load() ? size_t(-1) : available, &budgetExceeded);
            if (budgetExceeded) {
                // An oversized speculative frame is retried only when selected.
                // Drop all partial decoded images while it waits in the queue.
                p.visualProbeAtlas->releaseDecoded();
                task.memoryDeferred = true; task.fallback.clear(); return;
            }
            if (task.packet) {
                const auto timing = GpuPreview::preparationTimings(*task.packet);
                task.timings.push_back({{"phase", "sprite-decode"}, {"ms", timing.spriteDecodeMs}});
                task.timings.push_back({{"phase", "text-raster"}, {"ms", timing.textRasterMs}});
            }
        }
        if (!task.packet) {
            if(!cpuPreviewSizeSupported(p.previewRenderOptions)) {
                task.error=task.fallback.empty()?"CPU 模式不支持此大画布，请使用 GPU 预览":"大画布 GPU 渲染失败: "+task.fallback;
                return;
            }
            stats = {};
            if (!pr::renderPreview(p.previewTree->root, *p.visualProbeIndex, *p.visualProbeAtlas,
                                  p.previewRenderOptions, p.lastImage, stats, task.error)) return;
        }
        // Recorded packets own every upload pixel; a CPU fallback owns lastImage.
        // Do not retain a second decoded atlas (textures_ was not in surfaceBytes).
        if (task.packet || p.visualProbeAtlas->cacheBytes() > kPreparationBudget / 2)
            p.visualProbeAtlas->releaseDecoded();
    }
    task.bytes = sizeof(LoadTask) + sizeof(WorkspaceState);
    task.bytes += task.packet ? GpuPreview::preparedBytes(*task.packet) : p.lastImage.pixels.capacity();
    if (p.visualProbeAtlas) task.bytes += p.visualProbeAtlas->cacheBytes();
    task.bytes += st.editDocument->sourceBytes.capacity() + st.search.results.capacity() * sizeof(ResultRow);
    task.bytes += st.search.resultByPath.bucket_count() * sizeof(void*);
    for (const auto& entry : st.search.resultByPath)
        task.bytes += sizeof(entry) + entry.first.capacity() + 2 * sizeof(void*);
    if (!task.snapshotLease) task.bytes += 2 * st.editDocument->previewSnapshotBytes();
    for (const auto& row : st.search.results)
        task.bytes += row.name.capacity() + row.scoreText.capacity() + row.relPath.capacity() +
            row.fileName.capacity() + row.relShow.capacity() + row.reasons.capacity() + row.desc.capacity() + row.path.capacity();
    const size_t snapshots = task.snapshotRetained ? task.snapshotRetained->load() : 0;
    if (!task.foreground.load() && (task.bytes > kPreparationBudget || snapshots > kPreparationBudget - task.bytes)) {
        task.packet.reset(); p.lastImage = pr::Image{};
        if (p.visualProbeAtlas) p.visualProbeAtlas->releaseDecoded();
        task.bytes = 0; task.memoryDeferred = true;
    }
}

bool uploadCpu(Application& app, LoadTask& task, double deadline) {
    const auto& image = task.prepared->preview.lastImage;
    if (image.empty()) { task.error = "CPU 预览画面为空"; return true; }
    if (!task.cpuTexture) {
        D3D11_TEXTURE2D_DESC desc{}; desc.Width = image.width; desc.Height = image.height;
        desc.MipLevels = desc.ArraySize = 1; desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(app.platform.device->CreateTexture2D(&desc, nullptr, &task.cpuTexture)) ||
            FAILED(app.platform.device->CreateShaderResourceView(task.cpuTexture, nullptr, &task.cpuView))) {
            task.error = "预览纹理创建失败"; return true;
        }
        if (workspaceLoadClockMs() >= deadline) return false;
    }
    do {
        const int count = std::min(image.height - task.cpuRow, std::max(1, 262144 / std::max(4, image.width * 4)));
        D3D11_BOX box{0, UINT(task.cpuRow), 0, UINT(image.width), UINT(task.cpuRow + count), 1};
        app.platform.context->UpdateSubresource(task.cpuTexture, 0, &box,
            image.pixels.data() + size_t(task.cpuRow) * image.width * 4, image.width * 4, 0);
        task.cpuRow += count;
    } while (task.cpuRow < image.height && workspaceLoadClockMs() < deadline);
    if (FAILED(app.platform.device->GetDeviceRemovedReason())) {
        task.error = "预览设备已移除"; return true;
    }
    return task.cpuRow == image.height;
}
}

struct WorkspaceLoader::Impl {
    std::mutex mutex;
    std::condition_variable wake;
    std::thread worker;
    bool started = false, stopping = false;
    std::deque<std::shared_ptr<LoadTask>> queue, complete;
    std::shared_ptr<LoadTask> running;
    std::vector<std::shared_ptr<LoadTask>> uploading;
    std::atomic<size_t> retained{0};
    // UI-thread-only immutable snapshot sharing: never copy undo history per view.
    std::shared_ptr<std::atomic<size_t>> snapshotRetained = std::make_shared<std::atomic<size_t>>(0);
    std::map<std::pair<std::string, uint64_t>, std::weak_ptr<SnapshotLease>> snapshots;

    void start() {
        if (started) return;
        started = true;
        worker = std::thread([this] { run(); });
    }

    void run() {
        for (;;) {
            std::shared_ptr<LoadTask> task;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [&] {
                    return stopping || std::any_of(queue.begin(), queue.end(),
                        [](const auto& p) { return !p->memoryDeferred || p->foreground.load(); });
                });
                if (stopping) return;
                auto chosen = std::find_if(queue.begin(), queue.end(), [](const auto& p) { return p->foreground.load(); });
                if (chosen == queue.end()) chosen = std::find_if(queue.begin(), queue.end(),
                    [](const auto& p) { return !p->memoryDeferred; });
                // One decoded packet at a time. A foreground request can still
                // preempt document/search/layout stages, but waits before pixel
                // preparation until the UI has consumed the prior packet.
                if (retained.load() > 0 && (!(*chosen)->foreground || (*chosen)->stage >= 4)) {
                    wake.wait_for(lock, std::chrono::milliseconds(10)); continue;
                }
                task = *chosen; task->memoryDeferred = false; queue.erase(chosen); running = task;
            }
            if (!task->cancelled.load()) {
                SetThreadPriority(GetCurrentThread(), task->foreground.load() ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_BELOW_NORMAL);
                const auto before = workspaceLoadClockMs();
                const char* phase = "document";
                try {
                    switch (task->stage) {
                    case 0: task->phase = WorkspaceLoadPhase::Document; prepareDocument(*task); break;
                    case 1: phase = "directory-search";
                        task->phase = WorkspaceLoadPhase::Directory;
                        if (!prepareWorkspaceSearch(*task->prepared, task->prepared->restoreWorkspace, task->error) && task->startup) {
                            // 首次安装的默认目录可能不存在，仍让用户进入界面选择目录。
                            if (!task->startupWarning.empty()) task->startupWarning += "\n";
                            task->startupWarning += task->error;
                            task->error.clear();
                        }
                        break;
                    case 2: phase = "layout"; task->phase = WorkspaceLoadPhase::Layout; prepareLayout(*task); break;
                    case 3: phase = "resources"; task->phase = WorkspaceLoadPhase::Resources; prepareResources(*task); break;
                    case 4: phase = "decode-raster"; task->phase = WorkspaceLoadPhase::Pixels; preparePixels(*task); break;
                    }
                } catch (const std::exception& e) { task->error = e.what(); }
#ifdef EDITOR_ENABLE_GUI_TESTS
                if (task->stage == 4 && task->previewOnly && !task->memoryDeferred && task->error.empty()) {
                    if (const char* marker = std::getenv("PREFAB_TEST_WORKSPACE_PIXELS_WAIT_FILE"); marker && *marker) {
                        std::error_code ec;
                        if (fs::is_regular_file(u8path(marker), ec) &&
                            writeFileBin(u8path(std::string(marker) + ".ready"), "ready", task->error)) {
                            for (unsigned i = 0; i < 3000 && !task->cancelled.load(); ++i) {
                                if (!fs::is_regular_file(u8path(marker), ec)) break;
                                Sleep(10);
                            }
                        }
                    }
                }
#endif
                // 启动恢复失败不能把整个工具锁在重试页；目录阶段仍继续执行。
                // 读入期间发生的文件修改保留原有的失效重试逻辑。
                if (task->startup && task->stage != 1 && !task->error.empty() && !task->changedDuringRead)
                    skipStartupDocument(*task);
                task->timings.push_back({{"phase", phase}, {"ms", workspaceLoadClockMs() - before}});
                ++task->stage;
                if (task->previewOnly && task->stage == 1) ++task->stage;
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                running.reset();
                if (stopping) return;
                if (task->cancelled.load()) continue;
                if (task->memoryDeferred) {
                    task->stage = 4; queue.push_back(task);
                } else if (task->stage >= 5 || !task->error.empty()) {
                    retained.fetch_add(task->bytes); complete.push_back(task);
                } else queue.push_front(task);
            }
        }
    }
};

WorkspaceLoader::WorkspaceLoader() : impl_(std::make_unique<Impl>()) {}
WorkspaceLoader::~WorkspaceLoader() { shutdown(); }
bool WorkspaceLoader::started() const { return impl_->started; }
size_t WorkspaceLoader::retainedBytes() const { return impl_->retained.load() + impl_->snapshotRetained->load(); }

void WorkspaceLoader::cancel(uint64_t id) {
    auto& p = *impl_;
    std::lock_guard<std::mutex> lock(p.mutex);
    if (p.running && p.running->id == id) p.running->cancelled = true;
    for (auto& t : p.queue) if (t->id == id) t->cancelled = true;
    p.queue.erase(std::remove_if(p.queue.begin(), p.queue.end(), [id](const auto& t) { return t->id == id; }), p.queue.end());
    for (auto it = p.complete.begin(); it != p.complete.end();) {
        if ((*it)->id == id) { p.retained.fetch_sub((*it)->bytes); it = p.complete.erase(it); } else ++it;
    }
    for (auto it = p.uploading.begin(); it != p.uploading.end();) {
        if ((*it)->id == id) { p.retained.fetch_sub((*it)->bytes); it = p.uploading.erase(it); } else ++it;
    }
    p.wake.notify_one();
}

void WorkspaceLoader::requestPreview(Application& app, WorkspaceState& st, const std::string& path) {
    if (path.empty() || (st.loading.requested && st.loading.previewPath == path)) return;
    st.loading.keepDisplayedFrame = false;
    st.loading.previewPath = path;
    st.loading.requested = false;
    st.loading.requestedAt = 0;
    impl_->start();
    request(app, st, st.workspaceId == app.session.activeId);
}

bool WorkspaceLoader::requestResourcePreview(Application& app, WorkspaceState& st) {
    // A user-initiated switch takes priority; its own task checks the latest resource snapshot.
    if (!st.workspaceReady || !st.loading.previewPath.empty() || st.currentAbs.empty()) return false;
    st.preview.previewInvalidated = true;
    requestPreview(app, st, st.currentAbs);
    st.loading.keepDisplayedFrame = st.preview.hasImage;
    return true;
}

void WorkspaceLoader::request(Application& app, WorkspaceState& st, bool foreground) {
    if (foreground) prioritize(st.workspaceId);
    // 启动任务先排队，再由隐藏窗口阶段的 finishStartup() 启动 worker。
    const bool previewOnly = !st.loading.previewPath.empty();
    if (st.workspaceReady && !previewOnly) return;
    if (st.loading.requested && st.loading.status != "failed") {
        if (foreground) {
            st.loading.speculative = false;
            std::lock_guard<std::mutex> lock(impl_->mutex);
            for (auto& t : impl_->queue) if (t->id == st.workspaceId) t->foreground = true;
            if (impl_->running && impl_->running->id == st.workspaceId) impl_->running->foreground = true;
            impl_->wake.notify_one();
        }
        return;
    }
    cancel(st.workspaceId);
    st.loading.pendingTextureChanges.clear();
    auto task = std::make_shared<LoadTask>();
    st.loading.startupRestore = !previewOnly && (st.loading.startupRestore || !impl_->started);
    task->startup = st.loading.startupRestore;
    task->retryWithCheckedAssets = task->startup && st.loading.retryWithCheckedAssets;
    task->snapshotRetained = impl_->snapshotRetained;
    task->id = st.workspaceId; task->generation = ++st.loading.generation;
    task->resourceRevision = st.loading.resourceRevision;
    task->resourceGeneration = pr::AssetIndex::cacheGeneration();
    task->previewOnly = previewOnly;
    if (!task->startup && st.hdProject) task->startupDisplayIndex = app.startupAssets.index;
    task->path = previewOnly ? st.loading.previewPath : st.pendingRestore;
    task->root = st.prefabRoot;
    task->sameDocument = previewOnly && samePrefabPath(task->path, st.currentAbs);
    task->inputIndexPath = st.search.indexPath; task->directoryGeneration = st.search.directoryGeneration;
    task->searchGeneration = workspaceSearchCatalogGeneration();
    task->foreground = foreground; task->gpu = app.platform.gpuPreviewEnabled;
    task->textBackend = app.platform.previewTextBackend;
    task->gameFont = app.gameFont;
    task->gameFontGeneration = app.gameFontGeneration;
    task->started = workspaceLoadClockMs();
    auto& copy = *task->prepared;
    copy.workspaceId = st.workspaceId; copy.prefabRoot = st.prefabRoot; copy.hdProject = st.hdProject;
    copy.pendingRestore = st.pendingRestore; copy.restoreWorkspace = st.restoreWorkspace;
    copy.search.indexPath = st.search.indexPath; copy.search.indexExplicit = st.search.indexExplicit;
    copy.search.executedQuery = st.search.executedQuery; copy.search.similarSource = st.search.similarSource;
    copy.search.selStructure = st.search.selStructure; copy.search.selFunction = st.search.selFunction;
    std::memcpy(copy.search.searchBuf, st.search.searchBuf, sizeof(copy.search.searchBuf));
    copy.search.directoryView = st.search.directoryView; copy.search.autoIndex = st.search.autoIndex;
    copy.search.directoryGeneration = st.search.directoryGeneration;
    copy.canvas.previewCanvasWidth = st.canvas.previewCanvasWidth;
    copy.canvas.previewCanvasHeight = st.canvas.previewCanvasHeight;
    copy.canvas.previewCanvasWidthDraft = st.canvas.previewCanvasWidthDraft;
    copy.canvas.previewCanvasHeightDraft = st.canvas.previewCanvasHeightDraft;
    applyPreviewState(copy, buildPreviewStateJson(st));
    if (!previewOnly || task->sameDocument) copy.preview.dxFontSizeOffset = st.preview.dxFontSizeOffset;
    copy.preview.centerContentByBounds = st.preview.centerContentByBounds;
    copy.canvas.moveToolEnabled = st.canvas.moveToolEnabled;
    copy.canvas.movePlacementReady = st.canvas.movePlacementReady && samePrefabPath(task->path, st.canvas.movePlacementPath);
    if (copy.canvas.movePlacementReady) copy.canvas.movePlacement = st.canvas.movePlacement;
    if (!previewOnly || task->sameDocument) {
        copy.selection.hiddenNodes = st.selection.hiddenNodes;
        copy.selection.forcedVisibleNodes = st.selection.forcedVisibleNodes;
    }
    auto shared = app.session.documents.find(workspacePathKey(task->path));
    auto document = shared == app.session.documents.end() ? nullptr : shared->second.lock();
    if (document && document->hasDocument()) {
        if (!previewOnly) st.editDocument = document;
        task->expectedDocument = document; task->revision = document->revision; task->expectedIdentity = document->identity();
        auto& cached = impl_->snapshots[{document->identity(), document->revision}];
        task->snapshotLease = cached.lock();
        // File-backed document identity is a path; a reopened document may have
        // the same revision but different bytes. Also validate the live owner.
        if (task->snapshotLease && task->snapshotLease->owner.lock() != document) task->snapshotLease.reset();
        if (!task->snapshotLease) {
            const size_t bytes = document->previewSnapshotBytes();
            const size_t retained = retainedBytes();
            if (!foreground && (bytes > kPreparationBudget || retained > kPreparationBudget - bytes)) {
                st.loading.requested = false; st.loading.speculative = true;
                st.loading.status = "deferred"; st.loading.error.clear();
                return; // Metadata only: selecting this page admits its necessary snapshot.
            }
            auto lease = std::make_shared<SnapshotLease>();
            lease->owner = document;
            lease->document = document->previewSnapshot();
            lease->bytes = lease->document->previewSnapshotBytes();
            lease->retained = impl_->snapshotRetained;
            lease->retained->fetch_add(lease->bytes);
            task->snapshotLease = std::move(lease); cached = task->snapshotLease;
        }
        task->snapshot = task->snapshotLease->document;
        for (auto it = impl_->snapshots.begin(); it != impl_->snapshots.end();)
            if (it->second.expired()) it = impl_->snapshots.erase(it); else ++it;
    }
    st.loading.requested = true; st.loading.speculative = !foreground;
    st.loading.phase = WorkspaceLoadPhase::Queued;
    st.loading.resourceGeneration = task->resourceGeneration;
    st.loading.status = "queued"; st.loading.error.clear();
    // Requeuing after a resource change must not restart the visible wait.
    if (!st.loading.requestedAt) st.loading.requestedAt = task->started;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->queue.push_back(std::move(task));
    }
    impl_->wake.notify_one();
}

struct LoadRetryReason {
    const char* code = nullptr;
    const char* description = nullptr;
    explicit operator bool() const { return code != nullptr; }
};

static LoadRetryReason taskRetryReason(Application& app, const WorkspaceState& st, const LoadTask& task) {
    const auto& path = task.previewOnly ? st.loading.previewPath : st.pendingRestore;
    if (st.loading.generation != task.generation || path != task.path || st.prefabRoot != task.root)
        return {"workspace-target", "工作区目标已变化"};
    if (task.resourceGeneration != pr::AssetIndex::cacheGeneration())
        return {"asset-index-invalidated", "资源索引缓存已全局失效"};
    if (task.resourceRevision != st.loading.resourceRevision)
        return st.hdProject ? LoadRetryReason{"dx-resource-index", "DX 工程资源索引已刷新"}
                            : LoadRetryReason{"vk-resource-index", "VK 工程资源已刷新"};
    if (task.gameFontGeneration != app.gameFontGeneration)
        return {"game-font", "游戏字体设置已变化"};
    if (st.preview.dxLocale != task.prepared->preview.dxLocale)
        return {"preview-locale", "预览语言已变化"};
    if ((!task.previewOnly || task.sameDocument) && st.preview.dxFontSizeOffset != task.prepared->preview.dxFontSizeOffset)
        return {"preview-font-size", "预览字号档位已变化"};
    if (!task.previewOnly && (st.search.directoryGeneration != task.directoryGeneration ||
        st.search.indexPath != task.inputIndexPath || workspaceSearchCatalogGeneration() != task.searchGeneration))
        return {"workspace-search", "预制目录或搜索索引已变化"};
    if (task.previewOnly) {
        const auto& prepared = *task.prepared;
        if (st.canvas.previewCanvasWidth != prepared.canvas.previewCanvasWidth ||
            st.canvas.previewCanvasHeight != prepared.canvas.previewCanvasHeight ||
            st.preview.sprites != prepared.preview.sprites ||
            st.preview.noText != prepared.preview.noText ||
            st.preview.showBackground != prepared.preview.showBackground ||
            st.preview.cocosCanvas != prepared.preview.cocosCanvas ||
            st.preview.centerContentByBounds != prepared.preview.centerContentByBounds)
            return {"preview-options", "预览设置已变化"};
        if (task.sameDocument && (st.selection.hiddenNodes != prepared.selection.hiddenNodes ||
            st.selection.forcedVisibleNodes != prepared.selection.forcedVisibleNodes))
            return {"preview-visibility", "节点显隐设置已变化"};
    }
    if (!task.startup && task.prepared->preview.visualProbeIndex) {
        const auto latest = pr::AssetIndex::peekReadyForPrefab(task.path);
        if (latest && latest != task.prepared->preview.visualProbeIndex)
            return {"asset-index-snapshot", "资源索引快照已切换"};
    }
    auto found = app.session.documents.find(workspacePathKey(task.path));
    auto live = found == app.session.documents.end() ? nullptr : found->second.lock();
    const LoadRetryReason documentChanged{"document-edited", "预制编辑内容已变化"};
    const LoadRetryReason fileChanged{"prefab-file-changed", "磁盘上的预制文件已变化"};
    if (auto expected = task.expectedDocument.lock()) {
        if (live != expected || live->identity() != task.expectedIdentity || live->revision != task.revision)
            return documentChanged;
        return {};
    }
    if (task.changedDuringRead) return fileChanged;
    if (task.diskStampValid) {
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(u8path(task.path), ec);
        const auto size = std::filesystem::file_size(u8path(task.path), ec);
        if (ec || stamp != task.diskTime || size != task.diskSize) return fileChanged;
    }
    if (live && (live->revision != task.prepared->editDocument->revision ||
                 live->sourceBytes != task.prepared->editDocument->sourceBytes)) return documentChanged;
    return {};
}

static void addWorkspaceLoadTiming(Application& app, ordered_json timing) {
    app.workspaceLoadTimings.push_back(std::move(timing));
    while (app.workspaceLoadTimings.size() > 512) app.workspaceLoadTimings.erase(app.workspaceLoadTimings.begin());
}

static void recordLoadRetry(Application& app, WorkspaceState& st, const LoadTask& task,
                            LoadRetryReason reason, const std::string& texture = {}) {
    const auto prefab = u8path(task.path).filename().u8string();
    ordered_json timing = {{"workspace", task.id}, {"generation", task.generation}, {"phase", "requeue"},
                           {"ms", workspaceLoadClockMs() - task.started}, {"reason", reason.code}, {"prefab", prefab}};
    std::string message = "预览重新排队";
    if (!prefab.empty()) message += "（" + prefab + "）";
    message += "：";
    message += reason.description;
    if (!texture.empty()) {
        timing["texture"] = texture;
        message += "，" + texture;
    }
    addWorkspaceLoadTiming(app, std::move(timing));
    logLine(st, message);
}

static LoadRetryReason checkPendingTextures(Application& app, WorkspaceState& st, const LoadTask& task,
                                            std::string& texture) {
    auto& pending = st.loading.pendingTextureChanges;
    if (pending.empty()) return {};
    const auto& atlas = task.prepared->preview.visualProbeAtlas;
    if (!task.path.empty()) {
        if (!atlas || task.skipDocument || !task.error.empty())
            return {"dx-texture-dependencies-unavailable", "DX 贴图已更新，无法确认预览引用的贴图"};
        for (const auto& path : atlas->usedTextures()) {
            auto normalized = DirectoryMonitor::normalizeRoot(path);
            if (normalized.empty())
                return {"dx-texture-dependencies-unavailable", "DX 贴图已更新，无法确认预览引用的贴图"};
            if (!pending.count(normalized)) continue;
            texture = std::move(normalized);
            return {"dx-textures", "预览引用的 DX 贴图已更新"};
        }
    }
#ifdef EDITOR_ENABLE_GUI_TESTS
    addWorkspaceLoadTiming(app, {{"workspace", task.id}, {"generation", task.generation},
        {"phase", "dx-textures-unrelated"}, {"ms", 0.0}, {"files", pending.size()},
        {"prefab", u8path(task.path).filename().u8string()}});
#else
    (void)app;
#endif
    pending.clear();
    return {};
}

void WorkspaceLoader::prioritize(uint64_t id) {
    auto& p = *impl_;
    std::lock_guard<std::mutex> lock(p.mutex);
    if (p.running) p.running->foreground = p.running->id == id;
    for (auto& task : p.queue) task->foreground = task->id == id;
    for (auto& task : p.complete) task->foreground = task->id == id;
    for (auto& task : p.uploading) task->foreground = task->id == id;
    p.wake.notify_one();
}

static void publishWorkspace(Application& app, WorkspaceState& st, LoadTask& task) {
    auto& source = *task.prepared;
    if (!task.path.empty() && !task.skipDocument) {
        auto& reference = app.session.documents[workspacePathKey(task.path)];
        auto document = reference.lock();
        if (!document) {
            document = source.editDocument;
            document->clearDirty(); // New document: the prepared frame is its initial render baseline.
            document->onEdited = [&app](const inspector::EditDocument& d) { recordRecentlyModified(app, d); };
            reference = document;
        }
        if (task.previewOnly && !task.sameDocument) {
            finishGuideDrag(app, st);
            clearSelection(st);
            singleNodeSelection(st, -1);
            if (ImGui::GetActiveID() == st.panels.nodeSearchInputId) ImGui::ClearActiveID();
            st.panels.nodeSearchBuf[0] = '\0';
            st.panels.nodeSearchVisible.clear();
            st.panels.inspectorUi.reset();
            if (!st.panels.inspectorDocked) st.panels.showInspector = false;
            st.automation.treeScrollX = st.panels.treeScrollY = 0;
        }
        st.editDocument = document;
        releaseTexture(st);
        bindPrefabGuides(app, st, task.path);
        switchTempReferenceDocument(st, task.path);
        const auto previousFrameSerial = st.preview.frameSerial;
        st.preview = std::move(source.preview);
        st.preview.frameSerial = previousFrameSerial + 1;
        st.preview.gpuPreview = std::move(task.renderer);
        if (st.preview.gpuPreview) {
            st.preview.tex = st.preview.gpuPreview->texture(); st.preview.srv = st.preview.gpuPreview->view();
            st.preview.tex->AddRef(); st.preview.srv->AddRef();
            st.preview.gpuFrame = true; st.preview.previewPixelsStale = true;
        } else {
            st.preview.tex = task.cpuTexture; task.cpuTexture = nullptr;
            st.preview.srv = task.cpuView; task.cpuView = nullptr;
            st.preview.gpuFallbackReason = task.fallback;
        }
        // 预热帧在参考图池切回之前就渲染完成，不能当作含参考图的最终画面。
        st.preview.hasImage = true; st.preview.previewInvalidated = !st.reference.references.nodes.empty();
        st.preview.previewRenderOptions.textRaster = st.preview.previewTextRaster.get();
        const bool rootOverride = st.playback.sfxRootOverride, forceAll = st.playback.sfxDevForceAll;
        const float devTime = st.playback.sfxDevTime;
        const auto explicitRoot = st.playback.sfxRoot;
        st.playback = std::move(source.playback);
        st.playback.sfxRootOverride = rootOverride; st.playback.sfxDevForceAll = forceAll; st.playback.sfxDevTime = devTime;
        if (rootOverride) st.playback.sfxRoot = explicitRoot;
        st.currentAbs = task.path; st.currentName = source.currentName; st.currentRel = source.currentRel;
        st.selection.hits = std::move(source.selection.hits);
        st.selection.hiddenNodes = std::move(source.selection.hiddenNodes);
        st.selection.forcedVisibleNodes = std::move(source.selection.forcedVisibleNodes);
        st.canvas.movePlacement = source.canvas.movePlacement;
        st.canvas.movePlacementReady = source.canvas.movePlacementReady; st.canvas.movePlacementPath = task.path;
        st.canvas.dynGeom = std::move(source.canvas.dynGeom);
    }
    if (task.previewOnly) {
        if (task.sameDocument) {
            const int selected = st.selection.selectedNodeId;
            std::vector<int> path{0};
            if (selected != -1 && (findPathByItemIndex(st.preview.skeleton, path, selected) ||
                isTempReference(st, selected)))
                selectPrimaryNode(st, selected, false);
            else clearSelection(st);
        } else {
            st.canvas.fitPending = true;
            selectLoadedResult(st, currentPrefabResult(st));
        }
        st.loading.previewPath.clear();
        st.loading.requested = false;
    } else {
        st.search = std::move(source.search);
        st.search.selResult = currentPrefabResult(st);
        const auto config = st.restoreWorkspace;
        if (config.is_object()) {
            restoreWorkspaceCanvas(st, config);
            const int selected = config.value("selected", -1);
            std::vector<int> path{0};
            if (selected >= 0 && findPathByItemIndex(st.preview.skeleton, path, selected)) selectByPath(st, path, true, false);
            st.panels.showInspector = st.panels.inspectorDocked ||
                (config.value("inspector", false) && st.editDocument->validObject(st.selection.selectedNodeId));
        }
        st.search.directoryRevealFrames = 0;
        st.search.expandedDirectories.clear();
        st.canvas.fitPending = !config.is_object();
        st.search.directoryExpansionInitialized = false;
        if (st.search.directoryView) initializeDirectoryExpansion(st);
        st.pendingRestore.clear(); st.restoreWorkspace = ordered_json(); st.workspaceReady = true;
    }
    st.loading.status = "ready"; st.loading.error.clear();
    st.loading.requestedAt = 0;
    bindPreparedPlayback(app, st, /*prepareImmediately=*/task.startup);
    st.loading.startupRestore = false;
    st.loading.retryWithCheckedAssets = false;
    if (task.validateStartupIndex && !task.skipDocument) {
        app.startupAssets = {st.preview.visualProbeIndex, task.path, task.id, task.resourceGeneration};
    } else if (st.preview.visualProbeIndex) warmFontNamesInBackground(app, st.preview.visualProbeIndex);
    st.panels.restoreTreeScroll = st.panels.restoreInspectorScroll = true;
    for (const auto& t : task.timings) {
        addWorkspaceLoadTiming(app, {{"workspace", task.id}, {"generation", task.generation},
            {"phase", t["phase"]}, {"ms", t["ms"]}});
        if ((t["phase"] == "asset-index" || t["phase"] == "asset-cache-preview") && t["ms"].get<double>() >= 1000.0)
            logLine(st, "准备资源索引耗时 " + std::to_string(static_cast<uint64_t>(t["ms"].get<double>())) +
                        " ms：" + u8path(task.path).filename().u8string());
    }
    addWorkspaceLoadTiming(app, {{"workspace", task.id}, {"generation", task.generation},
        {"phase", "gpu-upload-render"}, {"ms", task.gpuMs}, {"bytes", task.bytes}});
    if (!task.previewOnly) logLine(st, "分页加载完成：" + st.currentName);
    if (!task.startupWarning.empty()) logLine(st, task.startupWarning);
    if (!task.path.empty() && !task.skipDocument) updatePreviewLog(st, task.renderStats,
        static_cast<uint64_t>(std::max(0.0, workspaceLoadClockMs() - task.started)), false, task.layoutDiagnostics);
}

void WorkspaceLoader::poll(Application& app) {
    auto& p = *impl_;
    if (!p.started) return;
    {
        std::lock_guard<std::mutex> lock(p.mutex);
        while (!p.complete.empty()) { p.uploading.push_back(std::move(p.complete.front())); p.complete.pop_front(); }
        for (const auto& t : p.queue) if (auto* st = workspaceById(app, t->id)) {
            st->loading.status = t->memoryDeferred ? "deferred" : "queued";
            st->loading.phase = t->phase.load();
        }
        if (p.running) if (auto* st = workspaceById(app, p.running->id);
            st && st->loading.generation == p.running->generation) {
            st->loading.status = "preparing";
            st->loading.phase = p.running->phase.load();
        }
    }
    if (p.uploading.empty()) return;
    auto it = std::find_if(p.uploading.begin(), p.uploading.end(), [&](const auto& t) { return t->id == app.session.activeId; });
    if (it == p.uploading.end()) it = p.uploading.begin();
    auto task = *it;
    auto* st = workspaceById(app, task->id);
    LoadRetryReason retry;
    std::string texture;
    const bool cancelled = task->cancelled.load();
    if (st && !cancelled) {
        retry = taskRetryReason(app, *st, *task);
        if (!retry) retry = checkPendingTextures(app, *st, *task, texture);
    }
    if (!st || cancelled || retry) {
        p.retained.fetch_sub(task->bytes); p.uploading.erase(it);
        if (st && st->loading.generation == task->generation) {
            if (retry) recordLoadRetry(app, *st, *task, retry, texture);
            st->loading.requested = false;
            request(app, *st, st->workspaceId == app.session.activeId);
        }
        p.wake.notify_one(); return;
    }
    const auto start = workspaceLoadClockMs();
    bool done = !task->error.empty() || task->path.empty() || task->skipDocument;
    st->loading.status = "uploading";
    st->loading.phase = WorkspaceLoadPhase::Uploading;
    if (!done && task->packet) {
        bool gpuFailed = false;
        if (!task->gpuStarted) {
            task->renderer = std::make_unique<GpuPreview>(app.platform.device, app.platform.context);
            task->gpuStarted = true;
            if (!task->renderer->beginPrepared(task->packet, task->error)) { done = true; gpuFailed = true; }
        }
        if (!done) {
            const auto result = task->renderer->stepPrepared(task->error, 4.0);
            done = result != GpuPreview::PrepareStep::Pending;
            gpuFailed = result == GpuPreview::PrepareStep::Failed;
        }
        if (gpuFailed) {
            task->gpuMs += workspaceLoadClockMs() - start;
            task->fallback = task->error.empty() ? "GPU 预览发布失败" : task->error;
            task->error.clear(); task->gpu = false; task->gpuStarted = false;
            // D3D ownership stays on this thread; only the CPU stage is retried.
            task->renderer.reset(); task->packet.reset();
            task->stage = 4;
            p.retained.fetch_sub(task->bytes); task->bytes = 1;
            p.uploading.erase(it);
            st->loading.status = "queued";
            const auto description = "GPU 预览失败，改用 CPU，" + task->fallback;
            recordLoadRetry(app, *st, *task, {"gpu-fallback", description.c_str()});
            {
                std::lock_guard<std::mutex> lock(p.mutex);
                task->foreground = task->id == app.session.activeId;
                p.queue.push_front(task);
            }
            p.wake.notify_one(); return;
        }
    } else if (!done) done = uploadCpu(app, *task, start + 4.0);
    task->gpuMs += workspaceLoadClockMs() - start;
    if (!done) return;
    if (task->validateStartupIndex && (task->skipDocument || !task->error.empty())) {
        // The snapshot may point to an atlas that no longer decodes. Release every
        // staging/GPU allocation via the normal task lifetime and retry the saved
        // document once with checked assets before treating it as unrestorable.
        p.retained.fetch_sub(task->bytes); p.uploading.erase(it);
        st->loading.requested = false;
        st->loading.retryWithCheckedAssets = true;
        recordLoadRetry(app, *st, *task, {"startup-cache-fallback", "缓存资源未能生成预览，正在校验资源索引"});
        request(app, *st, st->workspaceId == app.session.activeId);
        p.wake.notify_one();
        return;
    }
    if (task->startup && !task->error.empty()) skipStartupDocument(*task);
    if (!task->error.empty()) {
        st->loading.status = "failed"; st->loading.error = task->error;
        st->loading.requestedAt = 0;
        if (task->previewOnly) {
            st->loading.previewPath.clear();
            st->loading.requested = false;
            st->search.selResult = currentPrefabResult(*st);
            logLine(*st, "预制加载失败：" + task->path + "；" + task->error);
        } else logLine(*st, "分页加载失败：" + task->error);
    } else if (task->previewOnly && !task->sameDocument &&
        (st->editing.pendingAction || st->panels.inspectorUi.hasDrafts() ||
         (st->editDocument->dirty() && !hasOtherDocumentViews(app, *st)))) {
        // 后台加载期间的编辑也需要走正常的未保存确认。
        st->loading.status = "ready";
        st->loading.previewPath.clear(); st->loading.requested = false; st->loading.requestedAt = 0;
        st->search.selResult = currentPrefabResult(*st);
        if (!st->editing.pendingAction) {
            st->editing.pendingOpenPath = task->path; st->editing.pendingClose = false;
            st->editing.pendingAction = true; st->editing.actionApproved = false;
        }
    } else publishWorkspace(app, *st, *task);
    p.retained.fetch_sub(task->bytes); p.uploading.erase(it); p.wake.notify_one();
}

void WorkspaceLoader::finishStartup(Application& app, WorkspaceState& st) {
    if (!workspaceLoading(st)) return;
    impl_->start();
    if (st.hdProject && !st.pendingRestore.empty()) return;
    // poll 在主线程完成 GPU 上传；不提前调 presented，避免启动其他分页预热。
    // 失败同样结束等待，让已有错误界面能够显示。
    while (workspaceLoading(st) && st.loading.status != "failed") {
        poll(app);
        if (workspaceLoading(st) && st.loading.status != "failed") Sleep(1);
    }
}

void WorkspaceLoader::presented(Application& app) {
    auto& p = *impl_;
    app.startupAssets.presented = true;
    p.start();
    bool busy = false;
    {
        std::lock_guard<std::mutex> lock(p.mutex);
        busy = p.running || !p.complete.empty() || !p.uploading.empty() ||
            std::any_of(p.queue.begin(), p.queue.end(), [](const auto& task) { return !task->memoryDeferred; });
    }
    // Admit a single speculative view after the previous task is fully consumed.
    // Queued views must not eagerly clone every open document on the first frame.
    if (!busy && retainedBytes() < kPreparationBudget) {
        auto& views = app.session.workspaces;
        auto active = std::find_if(views.begin(), views.end(), [&](const auto& v) { return v->workspaceId == app.session.activeId; });
        const size_t offset = active == views.end() ? 0 : size_t(active - views.begin());
        for (size_t n = 1; n < views.size(); ++n) {
            auto& view = *views[(offset + n) % views.size()];
            if (!view.workspaceReady && !view.loading.requested && view.loading.status != "deferred" &&
                view.loading.status != "failed") {
                request(app, view, false);
                break;
            }
        }
    }
    for (auto& ptr : app.session.workspaces) {
        auto& st = *ptr;
        if (st.workspaceId != app.session.activeId || !st.loading.switchRequestedAt) continue;
        const auto elapsed = workspaceLoadClockMs() - st.loading.switchRequestedAt;
        if (!st.loading.feedbackRecorded) {
            app.workspaceSwitchTimings.push_back({{"workspace", st.workspaceId}, {"phase", "feedback"}, {"ms", elapsed}});
            st.loading.feedbackRecorded = true;
        }
        if (st.workspaceReady && !st.loading.visibleRecorded) {
            app.workspaceSwitchTimings.push_back({{"workspace", st.workspaceId}, {"phase", "visible"}, {"ms", elapsed}});
            st.loading.visibleRecorded = true;
        }
    }
    while (app.workspaceSwitchTimings.size() > 512) app.workspaceSwitchTimings.erase(app.workspaceSwitchTimings.begin());
}

void WorkspaceLoader::shutdown() {
    auto& p = *impl_;
    {
        std::lock_guard<std::mutex> lock(p.mutex);
        p.stopping = true;
        if (p.running) p.running->cancelled = true;
        for (auto& t : p.queue) t->cancelled = true;
        p.queue.clear();
    }
    p.wake.notify_all();
    if (p.worker.joinable()) p.worker.join();
    p.complete.clear(); p.uploading.clear(); p.retained = 0;
}

void drawWorkspaceLoading(Application& app, WorkspaceState& st) {
    ImGui::Spacing();
    if (st.loading.status != "failed") {
        if (!workspaceLoadProgressVisible(st)) return;
        drawPreviewLoadProgress(st);
    } else {
        ImGui::TextUnformatted("分页加载失败");
        ImGui::TextWrapped("%s", st.pendingRestore.empty() ? st.prefabRoot.c_str() : st.pendingRestore.c_str());
    }
    recordUiControl(st, "workspace-loading");
    if (!st.loading.error.empty()) {
        ImGui::TextWrapped("%s", st.loading.error.c_str());
        if (ImGui::Button("重试")) { st.loading.requested = false; app.workspaceLoader.request(app, st, true); }
        recordUiControl(st, "workspace-load-retry");
    }
}
}
