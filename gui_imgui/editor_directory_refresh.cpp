#include "editor_directory_refresh.h"
#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_search.h"
#include "editor_index_jobs.h"
#include "editor_log.h"
#include "editor_preview.h"
#include "directory_monitor.h"
#include "dx_resource_scan.h"
#include "bmfont.h"
#include "atlas_jobs.h"
#include "editor_selection.h"
#include "editor_canvas.h"
#include "editor_ai_controller.h"
#include <thread>
#include <chrono>

namespace editor {
namespace {
struct ScanResult {
    std::atomic<bool> done{false};
    bool ok = false;
    std::vector<ResultRow> rows;
    std::vector<std::string> directories;
    std::string fingerprint, error;
    double elapsed = 0;
};
using ResourceStamp = std::pair<uintmax_t, fs::file_time_type>;
static bool metaPath(const std::string& path) {
    return path.size() >= 5 && path.compare(path.size() - 5, 5, ".meta") == 0;
}
struct ResourceInventory : pr::DxFileInventory {
    std::vector<std::string> roots;
    std::set<std::string> pendingFiles, pendingTextures;
    std::set<std::string> writesDuringBaseline;
    pr::AssetIndex::DxUpdate staged;
    bool retryFull = false, remounted = false;
};
struct DxRefresh {
    pr::ProjectPaths paths;
    DirectoryMonitor::Changes request;
    ResourceInventory inventory;
    std::set<std::string> textures;
    std::set<std::string> changedFiles;
    std::vector<std::string> roots;
    pr::AssetIndex::DxUpdate update;
    std::string error;
    bool inventoryComplete = false;
    bool initialized = false, wasInitialized = false;
};
struct LegacyInventory {
    std::vector<std::string> roots;
    std::string fingerprint;
    bool retry = false, changed = false;
};
struct LegacyRefresh {
    std::string contextPrefab;
    LegacyInventory inventory;
    std::vector<std::string> atlasRoots;
    std::shared_ptr<const pr::AssetIndex> verifiedIndex;
    std::string error;
    bool needsMetaRetry = false, checked = false;
};
struct ResourceScan {
    std::atomic<bool> done{false};
    std::atomic<bool> cancel{false};
    double cancelAt = 0, finishedAt = 0;
    std::vector<std::string> roots;
    std::map<std::string, DxRefresh> dx;
    std::map<std::string, LegacyRefresh> legacy;
    std::atomic<bool> preparingDx{false};
    unsigned dxScans = 0;
    size_t dxParsed = 0;
    std::string error;
    std::map<std::string, atlas::MetaSyncState> metaStates;
    atlas::MetaSyncBatch metaResult;
    Application::StartupAssets startup;
    std::shared_ptr<const pr::AssetIndex> verifiedIndex;
    std::set<std::string> startupChanges;
    double validationMs = 0;
    std::string validationError;
};

// File stats run in a worker, never on each UI frame. Sorting also coalesces
// overlapping roots. Ignore unrelated files and empty-directory notifications.
std::string resourceFingerprint(const std::vector<std::string>& roots, const std::atomic<bool>& cancel) {
    std::map<std::string, std::pair<uintmax_t, int64_t>> files;
    const auto addResource = [&](const fs::path& path) {
        if (cancel.load() || !DirectoryMonitor::resourceName(path.filename().wstring())) return;
        std::error_code ec;
        const auto size = fs::file_size(path, ec);
        if (ec) return;
        const auto time = fs::last_write_time(path, ec);
        if (!ec) files[path.generic_u8string()] = {size, time.time_since_epoch().count()};
    };
    for (const auto& root : roots) {
        if (cancel.load()) return {};
        std::error_code ec;
        const auto path = u8path(root);
        if (!fs::exists(path, ec) && !ec) continue;
        if (ec) throw fs::filesystem_error("resource root", path, ec);
        for (const auto& entry : fs::recursive_directory_iterator(path)) {
            if (cancel.load()) return {};
            if (entry.is_regular_file()) addResource(entry.path());
        }
    }
    std::string bytes;
    for (const auto& file : files) {
        if (cancel.load()) return {};
        bytes += file.first; bytes += '\0';
        bytes += std::to_string(file.second.first); bytes += ':';
        bytes += std::to_string(file.second.second); bytes += '\0';
    }
    return pr::sha256Hex(bytes);
}
// The worker owns the inventory until its batch is published. Use the same case-folded
// physical paths for Windows notifications and the initial junction-aware traversal.
static void refreshDxInventory(DxRefresh& dx, ResourceScan& scan) {
    const auto stamp = [](const fs::path& file) -> std::optional<ResourceStamp> {
        std::error_code ec;
        const auto size = fs::file_size(file, ec);
        if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) return {};
        if (ec) throw fs::filesystem_error("resource size", file, ec);
        const auto time = fs::last_write_time(file, ec);
        if (ec) throw fs::filesystem_error("resource timestamp", file, ec);
        return ResourceStamp{size, time};
    };
    const auto hash = [](const std::string& path, const ResourceStamp& stamp) {
        return pr::dxFileSignature(path, stamp.first, stamp.second.time_since_epoch().count());
    };
    auto record = [&](const std::string& path, bool existed, bool exists) {
        if (existed && exists && u8path(path).extension() == ".png") dx.textures.insert(path);
        else dx.changedFiles.insert(path);
    };
    if (!dx.initialized || dx.request.full) {
        ++scan.dxScans;
        ResourceInventory next;
        pr::visitHdAssetFiles(dx.paths, [&](const fs::path&, const fs::path& file) {
            if (scan.cancel || !DirectoryMonitor::resourceName(file.filename().wstring())) return;
            if (const auto value = stamp(file)) {
                auto path = DirectoryMonitor::normalizeRoot(file.u8string());
                if (next.files.emplace(path, *value).second) next.signature ^= hash(path, *value);
                if (metaPath(path)) next.metaPaths.emplace(path, file.u8string());
            }
        });
        if (dx.initialized) {
            for (const auto& file : next.files) {
                const auto old = dx.inventory.files.find(file.first);
                const auto spelling = next.metaPaths.find(file.first);
                const auto previous = dx.inventory.metaPaths.find(file.first);
                const bool renamed = spelling != next.metaPaths.end() && previous != dx.inventory.metaPaths.end() &&
                    spelling->second != previous->second;
                if (old == dx.inventory.files.end() || old->second != file.second || renamed)
                    record(file.first, old != dx.inventory.files.end(), true);
            }
            // A write may preserve both size and modification time.
            for (const auto& path : dx.request.files) {
                const auto key = DirectoryMonitor::normalizeRoot(path);
                const bool existed = dx.inventory.files.count(key) != 0;
                const bool exists = next.files.count(key) != 0;
                if (existed || exists) record(key, existed, exists);
            }
            for (const auto& file : dx.inventory.files)
                if (!next.files.count(file.first)) record(file.first, true, false);
        }
        dx.inventory.files.swap(next.files);
        dx.inventory.metaPaths.swap(next.metaPaths);
        dx.inventory.signature = next.signature;
        dx.initialized = true;
    } else {
        const auto excluded = pr::dxResourceFileFilter(dx.paths);
        for (const auto& file : dx.request.files) {
            if (scan.cancel) return;
            const auto path = DirectoryMonitor::normalizeRoot(file);
            const auto found = dx.inventory.files.find(path);
            const auto physical = u8path(file);
            const auto value = excluded && excluded(physical) ? std::nullopt : stamp(physical);
            if (!value && found == dx.inventory.files.end()) continue;
            // An explicit write can preserve both size and mtime.
            record(path, found != dx.inventory.files.end(), value.has_value());
            if (found != dx.inventory.files.end()) dx.inventory.signature ^= hash(path, found->second);
            if (value) {
                dx.inventory.files[path] = *value;
                dx.inventory.signature ^= hash(path, *value);
                if (metaPath(path)) dx.inventory.metaPaths[path] = fs::canonical(u8path(file)).u8string();
            } else {
                dx.inventory.files.erase(found);
                dx.inventory.metaPaths.erase(path);
            }
        }
    }
}
static void prepareDxBatch(DxRefresh& dx, ResourceScan& scan, bool checkStartup) {
    refreshDxInventory(dx, scan);
    dx.inventoryComplete = true;
    if (scan.cancel || checkStartup) return;
    if (!dx.changedFiles.empty() || !dx.inventory.pendingFiles.empty() || dx.inventory.remounted) {
        scan.preparingDx = true;
#ifdef EDITOR_ENABLE_GUI_TESTS
        if (const char* marker = std::getenv("PREFAB_TEST_DX_REFRESH_WAIT_FILE"); marker && *marker) {
            for (unsigned i = 0; i < 3000 && !scan.cancel && fs::is_regular_file(u8path(marker)); ++i)
                Sleep(10);
        }
#endif
        if (scan.cancel) return;
        dx.update = pr::AssetIndex::prepareDx(dx.paths, dx.changedFiles, dx.inventory.signature,
                                              scan.dxParsed, dx.inventory.remounted,
                                              dx.inventory.staged, dx.inventory.pendingFiles, &dx.inventory);
        scan.preparingDx = false;
    } else if (!dx.wasInitialized && !scan.startup.index)
        pr::AssetIndex::validateStartupPreview((u8path(dx.paths.prefabRoot) / "__resource_context.prefab").u8string(), true, &dx.inventory);
}

static void syncLegacyAtlasMetadata(ResourceScan& scan, const std::string& project,
                                    const std::vector<std::string>& roots, const std::string& dataDirectory) {
    atlas::MetaSyncOptions options;
    options.cancel = &scan.cancel;
    options.projectRoot = project;
    if (!dataDirectory.empty()) options.cacheDirectory = dataDirectory + "/atlas_sync";
    const auto batch = atlas::syncCreatorMetas(roots, scan.metaStates[project], options);
    auto& total = scan.metaResult;
    total.synced += batch.synced;
    total.cancelled |= batch.cancelled;
    total.stats.visited += batch.stats.visited;
    total.stats.cacheHits += batch.stats.cacheHits;
    total.stats.checked += batch.stats.checked;
    total.elapsedMs += batch.elapsedMs;
    total.errors.insert(batch.errors.begin(), batch.errors.end());
    if (!batch.cacheError.empty()) total.cacheError += batch.cacheError + "\n";
    if (batch.retryMs && (!total.retryMs || batch.retryMs < total.retryMs)) total.retryMs = batch.retryMs;
    auto& legacy = scan.legacy.at(project);
    legacy.needsMetaRetry = batch.retryMs != 0;
    legacy.inventory.changed |= batch.synced != 0;
}

struct IndexCheck {
    unsigned retries = 0;
    uint64_t retryAt = 0;
};
struct RootRefresh {
    std::string path, fingerprint, error;
    std::shared_ptr<ScanResult> scan;
    std::vector<ResultRow> rows;
    std::vector<std::string> directories;
    uint64_t revision = 0, retryAt = 0;
    std::map<std::string, IndexCheck> indexChecks; // Outputs scheduled for this directory revision.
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
    std::string indexPath, outputKey;
    uint64_t directoryGeneration = 0, loadGeneration = 0, revision = 0, indexVersion = 0, retryAt = 0;
    std::shared_ptr<SearchRefresh> search;
};
struct ExternalRead {
    std::atomic<bool> done{false};
    std::string path, baseline, bytes, error;
    PrefabDoc parsed;
    bool changed = false;
};
struct ExternalDocument {
    std::weak_ptr<inspector::EditDocument> document;
    std::shared_ptr<ExternalRead> read;
    std::string error;
    uint64_t nextCheck = 0;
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

struct ResourceContext {
    pr::ProjectPaths paths;
    std::string contextPrefab;
    std::vector<std::string> watched, atlasRoots, missing;
    uint64_t refreshAt = 0;
};

struct PrefabRefreshService {
    DirectoryMonitor monitor;
    DirectoryMonitor resourceMonitor{DirectoryMonitor::Mode::Resources};
    std::map<std::string, ResourceContext> resourceContexts;
    std::vector<std::string> resourceRoots;
    std::shared_ptr<ResourceScan> resourceScan;
    std::map<std::string, DirectoryMonitor::Changes> resourceChanges;
    std::map<std::string, ResourceInventory> dxInventories;
    std::map<std::string, LegacyInventory> legacyInventories;
    std::map<std::string, std::string> legacyErrors;
    uint64_t legacyScans = 0, legacyResourceRefreshes = 0, dxDeferred = 0;
    bool resourcesInitialized = false;
    uint64_t dxScans = 0, dxTextureBatches = 0, dxIndexBatches = 0, dxParsed = 0;
    std::map<std::string, std::string> dxErrors;
    std::string resourceError;
    std::map<std::string, atlas::MetaSyncState> metaStates;
    atlas::MetaSyncStats metaStats;
    double metaMs = 0;
    std::string cacheError;
    std::map<std::string, std::string> metaErrors;
    uint64_t atlasMetaSyncs = 0;
    bool resourcesRequested = false;
    uint64_t resourceRetryAt = 0, resourceScans = 0, resourceRefreshes = 0;
    std::map<std::string, RootRefresh> roots;
    std::map<uint64_t, ViewRefresh> views;
    std::map<std::string, ExternalDocument> externalDocuments;
    uint64_t externalReloads = 0, externalChecks = 0;
    std::map<std::string, uint64_t> indexes;
    uint64_t serial = 0, scans = 0, failedScans = 0;
    double scanMs = 0;
};

static std::string stableNodeId(const inspector::EditDocument& doc,int id) {
    if(!doc.validObject(id) || !isNode(doc.doc.arr[id])) return {};
    const auto& node=doc.doc.arr[id];
    if(node.contains("_id") && node["_id"].is_string() && !node["_id"].get<std::string>().empty()) return "id:"+node["_id"].get<std::string>();
    const int info=refId(node.value("_prefab",ordered_json()));
    if(doc.validObject(info)) {
        const auto& value=doc.doc.arr[info];
        if(value.contains("fileId") && value["fileId"].is_string() && !value["fileId"].get<std::string>().empty()) return "prefab:"+value["fileId"].get<std::string>();
    }
    return {};
}

static void pollExternalDocuments(Application& app,PrefabRefreshService& state,uint64_t now) {
    std::map<std::string,std::shared_ptr<inspector::EditDocument>> live;
    for(const auto& view:app.session.workspaces) {
        auto doc=view->editDocument;
        if(doc && doc->hasDocument() && !doc->isUntitled()) live[workspacePathKey(doc->doc.path.u8string())]=doc;
    }
    for(auto it=state.externalDocuments.begin();it!=state.externalDocuments.end();)
        if(!live.count(it->first)) it=state.externalDocuments.erase(it); else ++it;
    for(const auto& entry:live) {
        auto doc=entry.second;
        auto& tracked=state.externalDocuments[entry.first];
        if(tracked.document.lock()!=doc) {tracked={};tracked.document=doc;}
        if(tracked.read && tracked.read->done.load()) {
            auto read=tracked.read;
            if(doc->historyBusy()) continue;
            ++state.externalChecks;
            tracked.read.reset(); tracked.nextCheck=now+1500;
            // A save or a newer accepted version supersedes this background read.
            if(read->baseline!=doc->sourceBytes) {tracked.nextCheck=0;continue;}
            if(!read->error.empty()) {
                if(tracked.error!=read->error) for(const auto& view:app.session.workspaces) if(view->editDocument==doc) {
                    view->logging.status="外部预制暂未加载："+read->error;
                    logLine(*view,view->logging.status);
                }
                tracked.error=read->error;
            } else if(read->changed) {
                std::vector<std::pair<WorkspaceState*,std::string>> selections;
                for(const auto& view:app.session.workspaces) if(view->editDocument==doc) {
                    finishMoveDrag(*view);
                    view->panels.inspectorUi.commitAll(*doc);
                    selections.push_back({view.get(),stableNodeId(*doc,view->selection.selectedNodeId)});
                }
                const auto error=doc->applyExternalSnapshot(std::move(read->parsed),std::move(read->bytes));
                if(!error.empty()) {tracked.error=error;tracked.nextCheck=0;continue;}
                tracked.error.clear(); ++state.externalReloads;
                for(const auto& selection:selections) {
                    auto& view=*selection.first;
                    int selected=-1;
                    if(!selection.second.empty()) for(int id=0;id<int(doc->doc.arr.size());++id)
                        if(stableNodeId(*doc,id)==selection.second) {if(selected>=0){selected=-1;break;}selected=id;}
                    singleNodeSelection(view,selected);
                    view.selection.selHit=-1; view.selection.selPath.clear(); view.selection.treeHoverPath.clear();
                    view.selection.hoverCands.clear(); view.selection.hiddenNodes.clear(); view.selection.forcedVisibleNodes.clear();
                    view.editing.nodeMoveRequest={}; view.editing.ctxPath.clear(); view.editing.ctxRequest.clear();
                    view.playback.sfxPlaying=false; view.playback.sfxNodeTimes.clear();
                    view.panels.inspectorUi.externalReloaded();
                    view.preview.previewInvalidated=true;
                    // The document revision rejects stale frames and lets the loader retry the request.
                    view.logging.status="已自动加载外部预制修改，可撤销恢复加载前内容";
                    logLine(view,view.logging.status);
                }
                app.ai.performance.visuals.clear();
                if(app.ai.active && app.ai.commands.documentBindings().count(doc->identity()))
                    app.ai.commands.externalDocumentChanged(doc->identity());
                broadcastDocumentChanges(app);
            } else tracked.error.clear();
        }
        if(!tracked.read && now>=tracked.nextCheck) {
            auto read=tracked.read=std::make_shared<ExternalRead>();
            read->path=doc->doc.path.u8string(); read->baseline=doc->sourceBytes;
            app.jobs.launch([read] {
                try {
                    std::string first;
                    if(!readFileBin(u8path(read->path),first,read->error)) {read->done=true;return;}
                    if(first!=read->baseline) {
                        // Atomic-renames and multi-write saves may report several events.
                        std::this_thread::sleep_for(std::chrono::milliseconds(200));
                        if(!readFileBin(u8path(read->path),read->bytes,read->error)) {read->done=true;return;}
                        if(first!=read->bytes) read->error="文件仍在写入，将自动重试";
                        else {
                            read->error=read->parsed.loadBytes(read->bytes,u8path(read->path));
                            if(read->error.empty()) {
                                pr::PrefabTree tree;
                                if(pr::parsePrefabTreeData(read->parsed.arr,tree,read->error)) read->changed=true;
                            }
                        }
                    }
                } catch(const std::exception& e) {read->error=e.what();}
                read->done.store(true);
            });
        }
    }
}

static PrefabRefreshService& service(Application& app) {
    if (!app.prefabRefresh) app.prefabRefresh = std::make_shared<PrefabRefreshService>();
    return *app.prefabRefresh;
}

void invalidatePrefabFileOperations(Application& app) {
    auto& state = service(app);
    // Workers own their snapshots. Dropping them prevents old results from
    // publishing after an editor-initiated rename/create/delete.
    state.views.clear();
    for (auto& entry : state.roots) {
        entry.second.scan.reset();
        entry.second.revision = 0;
        entry.second.requested = true;
    }
    invalidateWorkspaceSearchCatalog();
}

void requestPrefabDirectoryRefresh(Application& app, const std::string& path) {
    if (!app.sessionReady) return;
    auto& state = service(app);
    for (const auto& view : app.session.workspaces)
        if (path.empty() || containsPath(view->prefabRoot, path)) state.monitor.request(view->prefabRoot);
    if (path.empty()) for (const auto& root : state.resourceRoots) state.resourceMonitor.request(root);
}

static void publishDxResources(Application& app, PrefabRefreshService& state, const std::string& key,
                               DxRefresh& dx, bool firstInventory) {
    const bool indexChanged = dx.update.next || !dx.wasInitialized;
    if (!indexChanged && dx.textures.empty()) return;
    ++state.resourceRefreshes;
    if (indexChanged) ++state.dxIndexBatches; else ++state.dxTextureBatches;
    auto files = std::move(dx.changedFiles);
    files.insert(dx.textures.begin(), dx.textures.end());
    const auto changedTexture = [&](const std::string& path) {
        return files.count(DirectoryMonitor::normalizeRoot(path)) != 0;
    };
    if (!files.empty()) pr::invalidateBmFontTextures(changedTexture);
    for (const auto& view : app.session.workspaces) {
        const auto context = state.resourceContexts.find(DirectoryMonitor::normalizeRoot(view->prefabRoot));
        if (context == state.resourceContexts.end() ||
            DirectoryMonitor::normalizeRoot(context->second.paths.projectRoot) != key) continue;
        const auto& used = view->preview.visualProbeIndex;
        if (indexChanged) {
            const auto index = dx.update.next ? dx.update.next :
                pr::AssetIndex::peekReadyForPrefab(documentContextPath(*view));
            if (firstInventory && (!used || !index || used == index)) continue;
            ++view->loading.resourceRevision;
            if (index) view->panels.inspectorUi.refreshDxAssets(files, used, index);
            invalidateViewResourcePreview(*view, index != nullptr);
            view->preview.visualProbeIndex = index;
        } else {
            // The visible frame and the incoming frame may reference different PNGs.
            // The loader checks the completed incoming frame before publishing it.
            if (view->loading.requested && view->loading.status != "failed" &&
                (!view->workspaceReady || !view->loading.previewPath.empty())) {
                view->loading.pendingTextureChanges.insert(dx.textures.begin(), dx.textures.end());
            }
            view->panels.inspectorUi.invalidateTextures(dx.textures, used);
            if (!view->preview.visualProbeAtlas ||
                view->preview.visualProbeAtlas->invalidateTextures(changedTexture) ||
                !view->reference.references.nodes.empty()) invalidateViewTexturePreview(*view);
        }
        if (!files.empty()) {
            logLine(*view, "DX 资源已刷新：" + std::to_string(files.size()) + " 个文件" +
                (indexChanged ? "，资源索引与选择器已更新" : "，已复用资源索引"));
        }
    }
}

static void pollResourceRefresh(Application& app, PrefabRefreshService& state) {
    const auto now = GetTickCount64();
    std::set<std::string> contexts, roots;
    std::map<std::string, const ResourceContext*> legacyProjects, hdProjects;
    for (const auto& view : app.session.workspaces) {
        if (view->prefabRoot.empty()) continue;
        const auto key = DirectoryMonitor::normalizeRoot(view->prefabRoot);
        contexts.insert(key);
        auto found = state.resourceContexts.find(key);
        if (found == state.resourceContexts.end() || (found->second.refreshAt && now >= found->second.refreshAt)) {
            ResourceContext context;
            context.contextPrefab = (u8path(view->prefabRoot) / "__resource_context.prefab").u8string();
            context.paths = pr::detectProjectPaths(context.contextPrefab);
            // An external junction can disappear or retarget while its workspace remains open.
            context.refreshAt = now + 5000;
            const auto& paths = context.paths;
            const auto assets = u8path(paths.assetsRoot);
            if (paths.isHd) {
                for (const auto& path : pr::projectAssetRoots(paths))
                    context.watched.push_back(DirectoryMonitor::normalizeRoot(path.u8string()));
                for (const auto& path : {paths.atlasRoot, paths.textureRoot, paths.fontRoot}) {
                    std::error_code ec;
                    if (!path.empty() && fs::is_directory(u8path(path), ec)) continue;
                    context.missing.push_back(path);
                }
                if (!context.missing.empty() &&
                    (found == state.resourceContexts.end() || context.missing != found->second.missing)) {
                    for (const auto& path : context.missing)
                        logLine(*view, "[资源] HD 目录不可用：" + path);
                }
            } else {
                // A recursive assets handle doesn't see changes in an external junction target.
                for (const auto& path : {assets, assets / "UIAtlas", assets / "UIAtlas2", assets / "Texture",
                                        u8path(paths.atlasRoot), u8path(paths.textureRoot)}) {
                    std::error_code ec;
                    const auto physical = fs::canonical(path, ec);
                    context.watched.push_back(DirectoryMonitor::normalizeRoot((ec ? path : physical).u8string()));
                }
                std::sort(context.watched.begin(), context.watched.end());
                context.watched.erase(std::unique(context.watched.begin(), context.watched.end()), context.watched.end());
                for (const auto& path : {assets / "UIAtlas", assets / "UIAtlas2", u8path(paths.atlasRoot)})
                    context.atlasRoots.push_back(DirectoryMonitor::normalizeRoot(path.u8string()));
            }
            found = state.resourceContexts.insert_or_assign(key, std::move(context)).first;
        }
        const auto& context = found->second;
        const auto project = DirectoryMonitor::normalizeRoot(context.paths.projectRoot);
        roots.insert(context.watched.begin(), context.watched.end());
        auto& projects = context.paths.isHd ? hdProjects : legacyProjects;
        projects.try_emplace(project, &context);
    }
    for (auto it = state.resourceContexts.begin(); it != state.resourceContexts.end();)
        if (!contexts.count(it->first)) it = state.resourceContexts.erase(it); else ++it;
    for (auto it = state.legacyInventories.begin(); it != state.legacyInventories.end();) {
        if (legacyProjects.count(it->first)) { ++it; continue; }
        state.legacyErrors.erase(it->first);
        it = state.legacyInventories.erase(it);
    }
    std::vector<std::string> next(roots.begin(), roots.end());
    if (state.resourceRoots != next) {
        state.resourceRoots = std::move(next);
        state.resourcesRequested = true;
    }
    state.resourceMonitor.setRoots(state.resourceRoots);
    for (const auto& item : state.resourceMonitor.pollChanges()) {
        state.resourcesRequested = true;
        state.resourceChanges[item.first].merge(item.second);
    }
    if (state.resourceScan && state.resourceScan->done.load()) {
        auto result = std::move(state.resourceScan);
        const bool checkingStartup = result->startup.index && result->startup.index == app.startupAssets.index &&
            result->startup.generation == pr::AssetIndex::cacheGeneration();
        const bool firstInventory = !state.resourcesInitialized;
        const auto startupProject = checkingStartup && result->startup.index->paths().isHd
            ? DirectoryMonitor::normalizeRoot(result->startup.index->paths().projectRoot) : std::string();
        ++state.resourceScans;
        state.dxScans += result->dxScans;
        state.dxParsed += result->dxParsed;
        state.metaStates = std::move(result->metaStates);
        state.metaStats.visited += result->metaResult.stats.visited;
        state.metaStats.cacheHits += result->metaResult.stats.cacheHits;
        state.metaStats.checked += result->metaResult.stats.checked;
        state.metaMs += result->metaResult.elapsedMs;
        if (!result->metaResult.cacheError.empty() && result->metaResult.cacheError != state.cacheError && !app.session.workspaces.empty())
            logLine(*app.session.workspaces.front(), "[警告] " + result->metaResult.cacheError);
        state.cacheError = result->metaResult.cacheError;
        state.atlasMetaSyncs += result->metaResult.synced;
        for (const auto& error : result->metaResult.errors) {
            const auto old = state.metaErrors.find(error.first);
            if ((old == state.metaErrors.end() || old->second != error.second) && !app.session.workspaces.empty())
                logLine(*app.session.workspaces.front(), "[警告] 图集元数据同步失败，将自动重试：" + error.second);
        }
        state.metaErrors = std::move(result->metaResult.errors);
        if (result->metaResult.synced && !app.session.workspaces.empty())
            logLine(*app.session.workspaces.front(), "已自动同步 " + std::to_string(result->metaResult.synced) + " 个图集的 Creator 元数据");
        const bool rootsChanged = result->roots != state.resourceRoots;
        if (rootsChanged) state.resourcesRequested = true;
        if (!result->error.empty()) {
            if (state.resourceError != result->error && !app.session.workspaces.empty())
                logLine(*app.session.workspaces.front(), "[警告] 资源自动检查失败，将自动重试：" + result->error);
            state.resourceError = result->error;
            state.resourceRetryAt = now + 5000;
        } else {
            state.resourceError.clear();
            state.resourceRetryAt = result->metaResult.retryMs ? now + result->metaResult.retryMs : 0;
        }
        if (!rootsChanged && result->error.empty() && !result->cancel) state.resourcesInitialized = true;
        if (!result->legacy.empty()) ++state.legacyScans;
        bool legacyRefreshed = false;
        for (auto& project : result->legacy) {
            const auto active = legacyProjects.find(project.first);
            auto& legacy = project.second;
            if (active == legacyProjects.end()) continue;
            if (legacy.inventory.roots != active->second->watched) {
                auto& stored = state.legacyInventories[project.first];
                stored.changed |= legacy.inventory.changed;
                state.resourcesRequested = true;
                continue;
            }
            if (!legacy.checked) {
                legacy.inventory.retry = true;
                state.legacyInventories[project.first] = std::move(legacy.inventory);
                continue;
            }
            if (!legacy.error.empty()) {
                if (state.legacyErrors[project.first] != legacy.error && !app.session.workspaces.empty())
                    logLine(*app.session.workspaces.front(), "[警告] VK 资源自动检查失败，将自动重试：" + legacy.error);
                state.legacyErrors[project.first] = legacy.error;
                if (!state.resourceRetryAt || state.resourceRetryAt > now + 5000) state.resourceRetryAt = now + 5000;
            } else state.legacyErrors.erase(project.first);
            const bool changed = legacy.inventory.changed;
            if (legacy.error.empty()) legacy.inventory.changed = false;
            state.legacyInventories[project.first] = std::move(legacy.inventory);
            if (!legacy.error.empty()) continue;
            for (const auto& view : app.session.workspaces) {
                const auto context = state.resourceContexts.find(DirectoryMonitor::normalizeRoot(view->prefabRoot));
                if (context == state.resourceContexts.end() || context->second.paths.isHd ||
                    DirectoryMonitor::normalizeRoot(context->second.paths.projectRoot) != project.first) continue;
                const auto& used = view->preview.visualProbeIndex;
                // The strict request may have been running during validation. An actual
                // published old frame still needs replacing even on the first inventory.
                if (!changed && (!used || !legacy.verifiedIndex || used == legacy.verifiedIndex)) continue;
                legacyRefreshed = true;
                ++view->loading.resourceRevision;
                invalidateViewResourcePreview(*view);
                view->preview.visualProbeIndex = legacy.verifiedIndex;
                logLine(*view, "检测到 VK 资源目录更新，预览将自动重绘");
            }
        }
        if (legacyRefreshed) {
            ++state.legacyResourceRefreshes;
            ++state.resourceRefreshes;
        }
        for (auto& project : result->dx) {
            auto& dx = project.second;
            dx.changedFiles.merge(dx.inventory.pendingFiles);
            dx.textures.merge(dx.inventory.pendingTextures);
            dx.inventory.pendingFiles.clear();
            dx.inventory.pendingTextures.clear();
            dx.inventory.staged = {};
            const bool more = dx.wasInitialized && std::any_of(dx.roots.begin(), dx.roots.end(),
                [&](const auto& root) { return state.resourceChanges.count(root) != 0; });
            if (!dx.error.empty()) {
                if (state.dxErrors[project.first] != dx.error && !app.session.workspaces.empty())
                    logLine(*app.session.workspaces.front(), "[资源] DX 更新尚未完成，将自动重试：" + dx.error);
                state.dxErrors[project.first] = dx.error;
                if (!state.resourceRetryAt || state.resourceRetryAt > now + 5000) state.resourceRetryAt = now + 5000;
            } else state.dxErrors.erase(project.first);
            const bool startupValidationFailed = project.first == startupProject && !result->verifiedIndex;
            const bool startupIndexChanged = project.first == startupProject &&
                result->verifiedIndex && result->verifiedIndex != result->startup.index;
            if (rootsChanged || !result->error.empty() || !dx.error.empty() || more ||
                startupValidationFailed || !pr::AssetIndex::publishDx(dx.update)) {
                // Keep all changes relative to the last displayed version, including removals.
                dx.inventory.pendingFiles = std::move(dx.changedFiles);
                dx.inventory.pendingTextures = std::move(dx.textures);
                if (more && !rootsChanged && result->error.empty() && dx.error.empty()) dx.inventory.staged = dx.update;
                dx.inventory.retryFull = rootsChanged || !dx.inventoryComplete || (dx.error.empty() && !more);
                if (result->error.empty() && dx.error.empty() && !startupValidationFailed) state.resourcesRequested = true;
                if (more) ++state.dxDeferred;
            } else {
                dx.inventory.retryFull = false;
                dx.inventory.remounted = false;
                if (startupIndexChanged) {
                    result->startupChanges = std::move(dx.changedFiles);
                    result->startupChanges.merge(dx.textures);
                } else if (project.first != startupProject || dx.wasInitialized) {
                    publishDxResources(app, state, project.first, dx, firstInventory);
                }
                if (dx.update.next && dx.update.next != dx.update.base)
                    app.jobs.launch([update = dx.update] { pr::AssetIndex::persistDx(update.next); });
            }
        }
        if (checkingStartup && app.startupAssets.index) {
            if (result->verifiedIndex) {
                const bool changed = result->verifiedIndex != result->startup.index;
                const auto& paths = result->startup.index->paths();
                const auto key = DirectoryMonitor::normalizeRoot(paths.projectRoot);
                const auto& changedFiles = result->startupChanges;
                bool refreshed = false;
                if (!changedFiles.empty()) pr::invalidateBmFontTextures([&](const std::string& path) {
                    return changedFiles.count(DirectoryMonitor::normalizeRoot(path)) != 0;
                });
                for (const auto& view : app.session.workspaces) {
                    const auto context = state.resourceContexts.find(DirectoryMonitor::normalizeRoot(view->prefabRoot));
                    if (context == state.resourceContexts.end() || context->second.paths.isHd != paths.isHd ||
                        DirectoryMonitor::normalizeRoot(context->second.paths.projectRoot) != key) continue;
                    const auto& used = view->preview.visualProbeIndex;
                    if (!used || used == result->verifiedIndex) continue;
                    refreshed = true;
                    ++view->loading.resourceRevision;
                    if (paths.isHd) {
                        if (changedFiles.empty()) view->panels.inspectorUi.invalidateAssets(true);
                        else view->panels.inspectorUi.refreshDxAssets(changedFiles, used, result->verifiedIndex);
                        if (!app.workspaceLoader.requestResourcePreview(app, *view))
                            view->preview.previewInvalidated = true;
                        logLine(*view, "DX 启动资源索引校验发现变化，耗时 " +
                            std::to_string(static_cast<uint64_t>(result->validationMs)) + " 毫秒，预览将自动更新");
                    } else {
                        invalidateViewResourcePreview(*view);
                        view->preview.visualProbeIndex = result->verifiedIndex;
                    }
                }
                if (refreshed) ++state.resourceRefreshes;
                warmFontNamesInBackground(app, result->verifiedIndex);
                app.workspaceLoadTimings.push_back({{"workspace", result->startup.workspace}, {"phase", "asset-cache-validated"},
                    {"ms", result->validationMs}, {"changed", changed}});
                app.startupAssets = {};
            } else {
                if (auto* view = workspaceById(app, result->startup.workspace))
                    logLine(*view, "[警告] 启动资源索引校验失败，将自动重试：" + result->validationError);
                state.resourceRetryAt = now + 5000;
            }
        }
        for (auto& project : result->dx) {
            auto& dx = project.second;
            if (!dx.initialized) continue;
            if ((!dx.wasInitialized || project.first == startupProject) && !dx.request.files.empty()) {
                // Once the baseline is installed, replay writes observed while opening the
                // watches. PNG pixel changes do not alter the UUID index signature.
                dx.inventory.writesDuringBaseline = std::move(dx.request.files);
                if (!state.resourceRetryAt) state.resourcesRequested = true;
            }
            state.dxInventories[project.first] = std::move(dx.inventory);
        }
    }
    if (app.startupAssets.index && !app.startupAssets.presented) return;
    // The DX restore will provide a disk snapshot for the first validation batch.
    // Watch roots immediately, but don't run an inventory twice or compete with that restore.
    if (const auto* active = workspaceById(app, app.session.activeId);
        active && active->hdProject && active->loading.startupRestore && workspaceLoading(*active) &&
        active->loading.status != "failed" && !active->pendingRestore.empty()) return;
    const bool pendingStartup = app.startupAssets.index && !state.resourceRetryAt;
    if (!state.resourceScan && (!state.resourceRoots.empty() || app.startupAssets.index) &&
        (pendingStartup || state.resourcesRequested || (state.resourceRetryAt && now >= state.resourceRetryAt))) {
        state.resourcesRequested = false; state.resourceRetryAt = 0;
        auto result = state.resourceScan = std::make_shared<ResourceScan>();
        result->roots = state.resourceRoots;
        result->startup = app.startupAssets;
        const auto startupProject = result->startup.index
            ? DirectoryMonitor::normalizeRoot(result->startup.index->paths().projectRoot) : std::string();
        for (const auto& project : legacyProjects) {
            const auto previous = state.legacyInventories.find(project.first);
            const auto& context = *project.second;
            if (previous != state.legacyInventories.end() && !previous->second.retry && !previous->second.changed &&
                project.first != startupProject && previous->second.roots == context.watched &&
                std::none_of(context.watched.begin(), context.watched.end(),
                    [&](const auto& root) { return state.resourceChanges.count(root) != 0; })) continue;
            auto& legacy = result->legacy[project.first];
            legacy.contextPrefab = context.contextPrefab;
            if (previous != state.legacyInventories.end()) legacy.inventory = previous->second;
            legacy.inventory.roots = context.watched;
            legacy.atlasRoots = context.atlasRoots;
        }
        for (auto& project : hdProjects) {
            auto& dx = result->dx[project.first];
            dx.paths = project.second->paths;
            const auto previous = state.dxInventories.find(project.first);
            dx.wasInitialized = dx.initialized = previous != state.dxInventories.end();
            if (dx.initialized) dx.inventory = std::move(previous->second);

            dx.request.full = !dx.initialized || project.first == startupProject || dx.inventory.retryFull;
            dx.request.files.swap(dx.inventory.writesDuringBaseline);
            dx.roots = project.second->watched;
            for (const auto& root : dx.roots) {
                const auto event = state.resourceChanges.find(root);
                if (event != state.resourceChanges.end()) dx.request.merge(event->second);
            }
            dx.inventory.remounted |= dx.wasInitialized && dx.inventory.roots != dx.roots;
            dx.request.full |= dx.inventory.remounted;
            dx.inventory.roots = dx.roots;
        }
        state.dxInventories.clear();
        state.resourceChanges.clear();
        result->metaStates = std::move(state.metaStates);
        app.jobs.launch([result, startupProject] {
            try {
                const auto dataDirectory = userDataDir();
                for (const auto& project : result->legacy) {
                    if (result->cancel.load()) break;
                    syncLegacyAtlasMetadata(*result, project.first, project.second.atlasRoots, dataDirectory);
                }
                for (auto& project : result->legacy) {
                    if (result->cancel.load()) break;
                    auto& legacy = project.second;
                    try {
                        const auto fingerprint = resourceFingerprint(legacy.inventory.roots, result->cancel);
                        if (result->cancel.load()) break;
                        const bool first = legacy.inventory.fingerprint.empty();
                        legacy.inventory.changed |= !first && fingerprint != legacy.inventory.fingerprint;
                        if (project.first != startupProject &&
                            (first || legacy.inventory.changed || legacy.inventory.retry || legacy.needsMetaRetry))
                            legacy.verifiedIndex = pr::AssetIndex::validateStartupPreview(legacy.contextPrefab, true);
                        legacy.inventory.fingerprint = fingerprint;
                        legacy.inventory.retry = legacy.needsMetaRetry;
                    } catch (const std::exception& e) {
                        legacy.error = e.what();
                        legacy.inventory.retry = true;
                    }
                    legacy.checked = true;
                }
                for (auto& project : result->dx) {
                    auto& dx = project.second;
                    try { prepareDxBatch(dx, *result, project.first == startupProject); }
                    catch (const std::exception& e) { dx.error = e.what(); }
                }
            }
            catch (const std::exception& e) { result->error = e.what(); }
            // Inventory failures on unrelated watch roots must not strand the displayed
            // snapshot. Validation also covers the interval while watchers were attached.
            if (result->startup.index && !result->cancel.load()) {
                const auto before = workspaceLoadClockMs();
#ifdef EDITOR_ENABLE_GUI_TESTS
                if (result->startup.index->paths().isHd) {
                    if (const char* marker = std::getenv("PREFAB_TEST_DX_STARTUP_CHECK_WAIT_FILE"); marker && *marker) {
                        std::error_code ec;
                        if (fs::is_regular_file(u8path(marker), ec) &&
                            writeFileBin(u8path(std::string(marker) + ".ready"), "ready", result->validationError)) {
                            for (unsigned i = 0; i < 3000 && !result->cancel.load(); ++i) {
                                if (!fs::is_regular_file(u8path(marker), ec)) break;
                                Sleep(10);
                            }
                        }
                    }
                }
#endif
                const auto dx = result->dx.find(startupProject);
                const auto* inventory = dx != result->dx.end() && dx->second.inventoryComplete &&
                    dx->second.request.full && dx->second.error.empty() ? &dx->second.inventory : nullptr;
                if (!result->cancel.load()) {
                    try { result->verifiedIndex = pr::AssetIndex::validateStartupPreview(result->startup.prefab, false, inventory); }
                    catch (const std::exception& e) { result->validationError = e.what(); }
                }
                result->validationMs = workspaceLoadClockMs() - before;
            }
            result->finishedAt = workspaceLoadClockMs();
            result->done.store(true);
        });
    }
}

void prefabRefreshIndexUpdated(Application& app, const std::string& output) {
    auto& state = service(app);
    state.indexes[DirectoryMonitor::normalizeRoot(output)] = ++state.serial;
}

void prefabRefreshIndexFailed(Application& app, const std::string& rootPath, const std::string& output, uint64_t directoryRevision) {
    auto& roots = service(app).roots;
    const auto root = roots.find(DirectoryMonitor::normalizeRoot(rootPath));
    if (root == roots.end() || root->second.revision != directoryRevision) return;
    const auto it = root->second.indexChecks.find(DirectoryMonitor::normalizeRoot(output));
    if (it != root->second.indexChecks.end() && !it->second.retryAt && it->second.retries < 3) {
        ++it->second.retries;
        it->second.retryAt = GetTickCount64() + 5000;
    }
}

void forgetPrefabIndexCheck(Application& app, const std::string& rootPath, const std::string& output) {
    if (!app.prefabRefresh) return;
    auto& roots = app.prefabRefresh->roots;
    const auto root = roots.find(DirectoryMonitor::normalizeRoot(rootPath));
    if (root != roots.end()) root->second.indexChecks.erase(DirectoryMonitor::normalizeRoot(output));
}

void pollPrefabDirectoryRefresh(Application& app) {
    if (!app.sessionReady) return;
    auto& state = service(app);
    const auto now = GetTickCount64();
    pollResourceRefresh(app, state);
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
        for(auto& document:state.externalDocuments) if(containsPath(key,document.first)) document.second.nextCheck=0;
    }
    pollExternalDocuments(app,state,now);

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
                    root.directories = std::move(result->directories);
                    root.revision = ++state.serial;
                    root.indexChecks.clear();
                    invalidateDirectoryCatalog(root.path);
                }
            }
        }
        if (!root.scan && (root.requested || (root.retryAt && now >= root.retryAt))) {
            root.requested = false; root.retryAt = 0;
            auto result = root.scan = std::make_shared<ScanResult>();
            app.jobs.launch([result, path = root.path] {
                const auto started = GetTickCount64();
                try { result->ok = scanDirectoryRows(path, result->rows, result->error, &result->fingerprint, &result->directories); }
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
        if (root.revision && st.search.autoIndex) {
            if (applied.outputKey.empty() || applied.indexPath != st.search.indexPath) {
                selectWorkspaceIndexOutput(st);
                applied.indexPath = st.search.indexPath;
                applied.outputKey = DirectoryMonitor::normalizeRoot(applied.indexPath);
            }
            auto [entry, first] = root.indexChecks.try_emplace(applied.outputKey);
            auto& check = entry->second;
            if (first || (check.retryAt && now >= check.retryAt)) {
                check.retryAt = 0;
                startRebuildIndex(app, st, /*listRefresh=*/true, root.revision);
            }
        }
        if (root.revision && applied.revision != root.revision) {
            applied.revision = root.revision;
            st.search.directories = root.directories;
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

void cancelPrefabDirectoryRefresh(Application& app) {
    if (app.prefabRefresh && app.prefabRefresh->resourceScan) {
        auto& scan = *app.prefabRefresh->resourceScan;
        scan.cancelAt = workspaceLoadClockMs(); scan.cancel.store(true);
    }
}
void shutdownPrefabDirectoryRefresh(Application& app) { cancelPrefabDirectoryRefresh(app); app.prefabRefresh.reset(); }

bool workspaceIndexIdle(Application& app, const WorkspaceState& st) {
    if (rebuildState(app).running.load() || rebuildState(app).done.load() || !app.jobs.indexRequests.empty()) return false;
    if (!st.search.autoIndex) return true;
    if (!app.prefabRefresh) return false;
    const auto& state = *app.prefabRefresh;
    const auto root = state.roots.find(DirectoryMonitor::normalizeRoot(st.prefabRoot));
    const auto view = state.views.find(st.workspaceId);
    if (root == state.roots.end() || root->second.scan || root->second.requested || view == state.views.end()) return false;
    const auto check = root->second.indexChecks.find(view->second.outputKey);
    return check != root->second.indexChecks.end() && !check->second.retryAt;
}

bool prefabDirectoryRefreshIdle(Application& app) {
    if (!app.prefabRefresh || app.prefabRefresh->roots.empty()) return false;
    for (const auto& entry : app.prefabRefresh->roots)
        if (!entry.second.revision || entry.second.scan || entry.second.requested) return false;
    for (const auto& entry : app.prefabRefresh->views) if (entry.second.search) return false;
    return !rebuildState(app).running.load() && !rebuildState(app).done.load() &&
        app.jobs.indexRequests.empty();
}

ordered_json prefabDirectoryRefreshReport(Application& app) {
    ordered_json result = {{"scans", 0}, {"failedScans", 0}, {"scanMs", 0}, {"workspaces", ordered_json::array()}};
    if (app.prefabRefresh) {
        result["scans"] = app.prefabRefresh->scans; result["failedScans"] = app.prefabRefresh->failedScans;
        result["scanMs"] = app.prefabRefresh->scanMs;
        result["externalReloads"] = app.prefabRefresh->externalReloads;
        result["externalChecks"] = app.prefabRefresh->externalChecks;
        result["externalErrors"] = ordered_json::object();
        for(const auto& entry:app.prefabRefresh->externalDocuments) if(!entry.second.error.empty()) result["externalErrors"][entry.first]=entry.second.error;
        result["resourceScans"] = app.prefabRefresh->resourceScans;
        result["legacyInventoryScans"] = app.prefabRefresh->legacyScans;
        result["legacyResourceRefreshes"] = app.prefabRefresh->legacyResourceRefreshes;
        result["dxErrors"] = app.prefabRefresh->dxErrors;
        result["dxPreparing"] = app.prefabRefresh->resourceScan && app.prefabRefresh->resourceScan->preparingDx.load();
        result["resourceEventsPending"] = !app.prefabRefresh->resourceChanges.empty();
        result["dxDeferredBatches"] = app.prefabRefresh->dxDeferred;
        result["dxIndexBatches"] = app.prefabRefresh->dxIndexBatches;
        result["dxParsedMetas"] = app.prefabRefresh->dxParsed;
        result["dxInventoryScans"] = app.prefabRefresh->dxScans;
        result["dxTextureBatches"] = app.prefabRefresh->dxTextureBatches;
        result["resourceRefreshes"] = app.prefabRefresh->resourceRefreshes;
        result["atlasMetaSyncs"] = app.prefabRefresh->atlasMetaSyncs;
        auto stats = app.prefabRefresh->metaStats;
        double elapsed = app.prefabRefresh->metaMs, cancelMs = 0;
        const auto& scan = app.prefabRefresh->resourceScan;
        if (scan && scan->done.load()) {
            stats.visited += scan->metaResult.stats.visited; stats.cacheHits += scan->metaResult.stats.cacheHits;
            stats.checked += scan->metaResult.stats.checked; elapsed += scan->metaResult.elapsedMs;
            if (scan->cancelAt > 0) cancelMs = std::max(0.0, scan->finishedAt - scan->cancelAt);
        }
        result["atlasVisited"] = stats.visited; result["atlasCacheHits"] = stats.cacheHits;
        result["atlasChecked"] = stats.checked; result["atlasCheckMs"] = elapsed;
        result["resourceCancelMs"] = cancelMs;
        result["resourcesIdle"] = !app.prefabRefresh->resourceScan && !app.prefabRefresh->resourcesRequested &&
            !app.prefabRefresh->resourceRetryAt && app.prefabRefresh->resourcesInitialized && !app.startupAssets.index;
    }
    for (const auto& view : app.session.workspaces) {
        ordered_json paths = ordered_json::array();
        for (const auto& row : view->search.results) paths.push_back(row.path);
        result["workspaces"].push_back({{"id", view->workspaceId}, {"results", paths}, {"resourceRevision", view->loading.resourceRevision},
            {"listSelection", view->search.selResult}, {"listScroll", view->search.resultsScrollY},
            {"directorySelection", view->search.selDirectory},
            {"expandedDirectories", view->search.expandedDirectories}, {"query", view->search.searchBuf},
            {"executedQuery", view->search.executedQuery}, {"current", view->currentAbs}, {"dirty", view->editDocument->dirty()}, {"document",view->editDocument->doc.arr},{"canUndo",view->editDocument->canUndo()},{"canRedo",view->editDocument->canRedo()}});
    }
    return result;
}
}
