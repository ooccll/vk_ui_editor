#include "editor_directory_refresh.h"
#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_search.h"
#include "editor_index_jobs.h"
#include "editor_log.h"
#include "directory_monitor.h"

namespace editor {
namespace {
struct ScanResult {
    std::atomic<bool> done{false};
    bool ok = false;
    std::vector<ResultRow> rows;
    std::string fingerprint, error;
    double elapsed = 0;
};
struct RootRefresh {
    std::string path, fingerprint, error;
    std::shared_ptr<ScanResult> scan;
    std::vector<ResultRow> rows;
    uint64_t revision = 0, retryAt = 0, indexRetryAt = 0;
    unsigned indexRetries = 0;
    bool requested = false;
};
std::string searchIdentity(const WorkspaceState& st) {
    return ordered_json::array({st.search.resultMode, st.search.executedQuery, st.search.similarSource,
        st.search.selStructure, st.search.selFunction, st.search.indexPath,
        st.search.resultMode == "similar" ? std::to_string(st.editDocument->revision) : ""}).dump();
}
struct SearchRefresh {
    std::atomic<bool> done{false};
    std::shared_ptr<WorkspaceState> staging = std::make_shared<WorkspaceState>();
    std::string root, identity, error;
    uint64_t directoryGeneration = 0, rootRevision = 0, indexVersion = 0;
    bool ok = false;
};
struct ViewRefresh {
    std::string root;
    uint64_t directoryGeneration = 0, loadGeneration = 0, revision = 0, indexVersion = 0, retryAt = 0;
    std::shared_ptr<SearchRefresh> search;
};
void decorateRows(const WorkspaceState& st, std::vector<ResultRow>& rows) {
    const auto& descriptions = searchDescriptions(st);
    for (auto& row : rows) {
        const auto found = descriptions.find(descKeyFor(st, u8path(row.path)));
        row.desc = found == descriptions.end() ? "" : found->second;
    }
}
bool containsPath(const std::string& root, const std::string& path) {
    const auto r = DirectoryMonitor::normalizeRoot(root), p = DirectoryMonitor::normalizeRoot(path);
    if (r.empty()) return false;
    return p == r || (p.size() > r.size() && p.compare(0, r.size(), r) == 0 &&
        (r.back() == '/' || p[r.size()] == '/'));
}
}

struct PrefabRefreshService {
    DirectoryMonitor monitor;
    std::map<std::string, RootRefresh> roots;
    std::map<uint64_t, ViewRefresh> views;
    std::map<std::string, uint64_t> indexes;
    uint64_t serial = 0, scans = 0, failedScans = 0;
    double scanMs = 0;
};

static PrefabRefreshService& service(Application& app) {
    if (!app.prefabRefresh) app.prefabRefresh = std::make_shared<PrefabRefreshService>();
    return *app.prefabRefresh;
}

void requestPrefabDirectoryRefresh(Application& app, const std::string& path) {
    if (!app.sessionReady) return;
    auto& state = service(app);
    for (const auto& view : app.session.workspaces)
        if (path.empty() || containsPath(view->prefabRoot, path)) state.monitor.request(view->prefabRoot);
}

void prefabRefreshIndexUpdated(Application& app, const std::string& output) {
    auto& state = service(app);
    state.indexes[DirectoryMonitor::normalizeRoot(output)] = ++state.serial;
}

void prefabRefreshIndexFailed(Application& app, const std::string& output) {
    auto& state = service(app);
    for (const auto& view : app.session.workspaces) {
        if (DirectoryMonitor::normalizeRoot(view->search.indexPath) != DirectoryMonitor::normalizeRoot(output)) continue;
        auto found = state.roots.find(DirectoryMonitor::normalizeRoot(view->prefabRoot));
        if (found != state.roots.end() && !found->second.indexRetryAt && found->second.indexRetries < 3) {
            ++found->second.indexRetries;
            found->second.indexRetryAt = GetTickCount64() + 5000;
        }
    }
}

void pollPrefabDirectoryRefresh(Application& app) {
    if (!app.sessionReady) return;
    auto& state = service(app);
    const auto now = GetTickCount64();
    std::vector<std::string> roots;
    std::set<std::string> activeRoots;
    std::set<uint64_t> activeViews;
    for (const auto& view : app.session.workspaces) {
        if (view->prefabRoot.empty()) continue;
        const auto key = DirectoryMonitor::normalizeRoot(view->prefabRoot);
        if (activeRoots.insert(key).second) {
            roots.push_back(key);
            state.roots[key].path = view->prefabRoot;
        }
        activeViews.insert(view->workspaceId);
    }
    state.monitor.setRoots(roots);
    for (auto it = state.roots.begin(); it != state.roots.end();)
        if (!activeRoots.count(it->first)) it = state.roots.erase(it); else ++it;
    for (auto it = state.views.begin(); it != state.views.end();)
        if (!activeViews.count(it->first)) it = state.views.erase(it); else ++it;
    for (const auto& key : state.monitor.poll()) {
        auto found = state.roots.find(key);
        if (found != state.roots.end()) found->second.requested = true;
    }

    for (auto& entry : state.roots) {
        auto& root = entry.second;
        if (root.scan && root.scan->done.load()) {
            const auto result = std::move(root.scan);
            ++state.scans; state.scanMs = result->elapsed;
            if (!result->ok) {
                ++state.failedScans;
                if (root.error != result->error) for (const auto& view : app.session.workspaces)
                    if (DirectoryMonitor::normalizeRoot(view->prefabRoot) == entry.first)
                        logLine(*view, "[警告] 预制列表自动刷新失败，将自动重试：" + result->error);
                root.error = result->error; root.retryAt = now + 5000;
            } else {
                root.error.clear(); root.retryAt = 0;
                if (!root.revision || root.fingerprint != result->fingerprint) {
                    root.fingerprint = result->fingerprint;
                    root.rows = std::move(result->rows);
                    root.revision = ++state.serial;
                    root.indexRetries = 0; root.indexRetryAt = now;
                    invalidateDirectoryCatalog(root.path);
                }
            }
        }
        if (root.indexRetryAt && now >= root.indexRetryAt) {
            bool hasReadyView = false;
            std::set<std::string> outputs;
            for (const auto& view : app.session.workspaces) {
                if (DirectoryMonitor::normalizeRoot(view->prefabRoot) != entry.first ||
                    !view->search.autoIndex || !view->workspaceReady) continue;
                hasReadyView = true;
                configureWorkspaceIndex(*view);
                if (!outputs.insert(DirectoryMonitor::normalizeRoot(view->search.indexPath)).second) continue;
                auto& rebuild = rebuildState(app);
                if (rebuild.running.load() || rebuild.done.load()) {
                    const auto queued = std::find_if(app.jobs.indexRequests.begin(), app.jobs.indexRequests.end(),
                        [&](const auto& request) { return DirectoryMonitor::normalizeRoot(request.output) == DirectoryMonitor::normalizeRoot(view->search.indexPath); });
                    if (queued == app.jobs.indexRequests.end()) app.jobs.indexRequests.push_back(
                        {view->workspaceId, view->search.directoryGeneration, view->prefabRoot, view->search.indexPath, true});
                } else startRebuildIndex(app, *view, true);
            }
            // Disabled or still-loading views need no per-frame index work.
            root.indexRetryAt = hasReadyView ? 0 : now + 5000;
        }
        if (!root.scan && (root.requested || (root.retryAt && now >= root.retryAt))) {
            root.requested = false; root.retryAt = 0;
            auto result = root.scan = std::make_shared<ScanResult>();
            app.jobs.launch([result, path = root.path] {
                const auto started = GetTickCount64();
                try { result->ok = scanDirectoryRows(path, result->rows, result->error, &result->fingerprint); }
                catch (const std::exception& e) { result->error = e.what(); }
                result->elapsed = static_cast<double>(GetTickCount64() - started);
                result->done.store(true);
            });
        }
    }

    for (const auto& view : app.session.workspaces) {
        auto& st = *view;
        if (!st.workspaceReady) continue;
        const auto key = DirectoryMonitor::normalizeRoot(st.prefabRoot);
        auto found = state.roots.find(key);
        if (found == state.roots.end()) continue;
        auto& root = found->second;
        auto& applied = state.views[st.workspaceId];
        if (applied.root != key || applied.directoryGeneration != st.search.directoryGeneration ||
            applied.loadGeneration != st.loading.generation) {
            applied = ViewRefresh{}; applied.root = key; applied.directoryGeneration = st.search.directoryGeneration;
            applied.loadGeneration = st.loading.generation;
        }
        if (root.revision && applied.revision != root.revision) {
            applied.revision = root.revision;
            if (st.search.resultMode == "directory") {
                // Preserve known descriptions without resolving thousands of paths
                // on the UI thread. Fresh index descriptions are prepared below.
                std::unordered_map<std::string, std::string> descriptions;
                for (const auto& row : st.search.results)
                    if (!row.desc.empty()) descriptions.emplace(DirectoryMonitor::normalizeRoot(row.path), row.desc);
                auto rows = root.rows;
                for (auto& row : rows) {
                    const auto description = descriptions.find(DirectoryMonitor::normalizeRoot(row.path));
                    if (description != descriptions.end()) row.desc = description->second;
                }
                const auto info = "目录列表：" + std::to_string(rows.size()) + " 个 prefab";
                applyRefreshedRows(st, std::move(rows), "directory", info);
            }
        }
        const auto indexVersion = state.indexes[DirectoryMonitor::normalizeRoot(st.search.indexPath)];
        if (applied.search && applied.search->done.load()) {
            auto task = std::move(applied.search);
            if (task->root == key && task->directoryGeneration == st.search.directoryGeneration &&
                task->rootRevision == root.revision && task->identity == searchIdentity(st) && task->indexVersion == indexVersion) {
                if (task->ok) {
                    auto& prepared = task->staging->search;
                    st.search.sharedIndex = prepared.sharedIndex; st.search.index = std::move(prepared.index);
                    st.search.indexLoaded = prepared.indexLoaded;
                    st.search.sharedDescByRel = prepared.sharedDescByRel;
                    st.search.descByRel = std::move(prepared.descByRel);
                    st.search.descKeyRoot = prepared.descKeyRoot; st.search.descByRelBuilt = prepared.descByRelBuilt;
                    applyRefreshedRows(st, std::move(prepared.results), prepared.resultMode, prepared.resultInfo);
                    applied.indexVersion = indexVersion; applied.retryAt = 0;
                } else applied.retryAt = now + 5000;
            }
        }
        if (!applied.search && indexVersion > applied.indexVersion && now >= applied.retryAt) {
            auto task = applied.search = std::make_shared<SearchRefresh>();
            task->root = key; task->directoryGeneration = st.search.directoryGeneration;
            task->rootRevision = root.revision; task->identity = searchIdentity(st); task->indexVersion = indexVersion;
            auto& copy = *task->staging;
            copy.prefabRoot = st.prefabRoot; copy.currentAbs = st.currentAbs;
            copy.search.indexPath = st.search.indexPath; copy.search.indexExplicit = st.search.indexExplicit;
            copy.search.resultMode = st.search.resultMode; copy.search.executedQuery = st.search.executedQuery;
            copy.search.similarSource = st.search.similarSource;
            copy.search.selStructure = st.search.selStructure; copy.search.selFunction = st.search.selFunction;
            if (st.search.resultMode == "similar") copy.editDocument = st.editDocument->previewSnapshot();
            if (st.search.resultMode == "directory") {
                copy.search.results = root.revision ? root.rows : st.search.results;
                copy.search.resultInfo = "目录列表：" + std::to_string(copy.search.results.size()) + " 个 prefab";
            }
            app.jobs.launch([task] {
                try {
                    auto& copy = *task->staging;
                    if (copy.search.resultMode == "directory") {
                        buildDescByRel(copy); decorateRows(copy, copy.search.results); task->ok = true;
                    } else task->ok = prepareAutoSearch(copy, task->error);
                } catch (const std::exception& e) { task->error = e.what(); }
                task->done.store(true);
            });
        }
    }
}

void shutdownPrefabDirectoryRefresh(Application& app) { app.prefabRefresh.reset(); }

bool prefabDirectoryRefreshIdle(Application& app) {
    if (!app.prefabRefresh || app.prefabRefresh->roots.empty()) return false;
    for (const auto& entry : app.prefabRefresh->roots)
        if (!entry.second.revision || entry.second.scan || entry.second.requested) return false;
    for (const auto& entry : app.prefabRefresh->views) if (entry.second.search) return false;
    return !rebuildState(app).running.load() && !rebuildState(app).done.load() &&
        app.jobs.indexRequests.empty() && app.pendingWorkspaceIndexes.empty();
}

ordered_json prefabDirectoryRefreshReport(Application& app) {
    ordered_json result = {{"scans", 0}, {"failedScans", 0}, {"scanMs", 0}, {"workspaces", ordered_json::array()}};
    if (app.prefabRefresh) {
        result["scans"] = app.prefabRefresh->scans; result["failedScans"] = app.prefabRefresh->failedScans;
        result["scanMs"] = app.prefabRefresh->scanMs;
    }
    for (const auto& view : app.session.workspaces) {
        ordered_json paths = ordered_json::array();
        for (const auto& row : view->search.results) paths.push_back(row.path);
        result["workspaces"].push_back({{"id", view->workspaceId}, {"results", paths},
            {"listSelection", view->search.selResult}, {"listScroll", view->search.resultsScrollY},
            {"expandedDirectories", view->search.expandedDirectories}, {"query", view->search.searchBuf},
            {"executedQuery", view->search.executedQuery}, {"current", view->currentAbs}, {"dirty", view->editDocument->dirty()}});
    }
    return result;
}
}
