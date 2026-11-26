#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_log.h"
#include "editor_search.h"
#include "editor_index_jobs.h"
#include "directory_monitor.h"

namespace editor {
RebuildState& rebuildState(Application& app) {
    return *app.jobs.rebuild;
}

void startRebuildIndex(Application& app, WorkspaceState& st, bool listRefresh, uint64_t directoryRevision) {
    RebuildState& rb = rebuildState(app);
    selectWorkspaceIndexOutput(st);
    const auto out = st.search.indexPath;
    if (out.empty()) { logLine(st, "[错误] 无法确定索引输出路径（可用 --index 指定）"); return; }
    if (inspector::isReadOnlyProjectDestination(u8path(out))) {
        logLine(st, inspector::kReadOnlyProjectError);
        return;
    }
    if (rb.running.load() || rb.done.load()) {
        const auto rootKey = DirectoryMonitor::normalizeRoot(st.prefabRoot);
        const auto outputKey = DirectoryMonitor::normalizeRoot(out);
        // A new directory revision can arrive after the running job took its snapshot.
        if ((!directoryRevision || rb.directoryRevision == directoryRevision) &&
            DirectoryMonitor::normalizeRoot(rb.root) == rootKey && DirectoryMonitor::normalizeRoot(rb.output) == outputKey) return;
        for (auto& request : app.jobs.indexRequests) {
            if (DirectoryMonitor::normalizeRoot(request.root) != rootKey || DirectoryMonitor::normalizeRoot(request.output) != outputKey) continue;
            // One queued run can satisfy both a manual rebuild and the latest watcher snapshot.
            if (directoryRevision) request.directoryRevision = directoryRevision;
            request.listRefresh = request.listRefresh && listRefresh;
            return;
        }
        app.jobs.indexRequests.push_back({st.workspaceId, st.search.directoryGeneration, st.prefabRoot, out, listRefresh, directoryRevision});
        if (!listRefresh) logLine(st, "索引重建已排队");
        return;
    }
    std::string root = st.prefabRoot;
    if (st.search.indexExplicit) {
        pr::BinaryIndex binary;
        std::string error;
        if (pr::isBinaryIndex(u8path(out)) && binary.open(u8path(out), error)) root = binary.prefabRoot();
        else if (ensureIndex(st)) root = searchIndex(st).value("prefab_root", root);
    }
    rb.ownerId = st.workspaceId; rb.generation = st.search.directoryGeneration;
    rb.directoryRevision = directoryRevision;
    rb.listRefresh = listRefresh;
    rb.root = st.prefabRoot; rb.output = out;
    {
        std::lock_guard<std::mutex> lk(rb.m);
        rb.msg = "正在重建索引：" + root;
    }
    rb.ok.store(false);
    rb.done.store(false);
    rb.running.store(true);
    logLine(st, (listRefresh ? "开始检查搜索索引（后台）→ " : "开始重建索引（后台）→ ") + out);
    app.jobs.launch([state = app.jobs.rebuild, root, out]() {
        ordered_json built;
        std::string err;
        pr::BuildStats stats;
        // 增量重建：以目标索引上已有的 PBIX 为基线，只重算变化的 prefab；
        // 内容完全没变时不回写文件（此时 rebuiltPaths 为空，轮询方不需要重新加载）
        bool o = false;
        try { o = pr::buildSearchIndexIncremental(u8path(root), u8path(out), built, &stats, err); }
        catch (const std::filesystem::filesystem_error& exception) {
            err = "索引文件访问失败，错误码 " + std::to_string(exception.code().value());
        }
        catch (const std::exception& exception) { err = exception.what(); }
        RebuildState& r = *state;
        r.incomplete.store(o && pr::intOr(pr::member(built, "failed_count"), 0) != 0);
        {
            std::lock_guard<std::mutex> lk(r.m);
            if (o) {
                char buf[256];
                if (!stats.wroteIndex) {
                    std::snprintf(buf, sizeof(buf), "索引无需重建（%d 个 prefab 均未变化）",
                                  stats.reused);
                } else {
                    std::snprintf(buf, sizeof(buf),
                                  "重建完成：%d 个 prefab（复用 %d / 重算 %d / 移除 %d，失败 %d）",
                                  pr::intOr(pr::member(built, "total_prefabs"), 0), stats.reused,
                                  stats.analyzed, stats.removed,
                                  pr::intOr(pr::member(built, "failed_count"), 0));
                }
                r.msg = buf;
                r.reloaded = stats.wroteIndex;
            } else {
                r.msg = err;
                r.reloaded = false;
            }
        }
        r.ok.store(o);
        r.done.store(true);
        r.running.store(false);
    });
}

// 索引重建/重载后，就地把目录列表每行的描述补上。只改行的描述字段、不重建列表
// （refreshList 会清掉 selResult），因此启动时刚恢复并渲染的那条选中不会被取消。
void applyIndexDescsToRows(WorkspaceState& st) {
    if (st.search.resultMode != "directory" || st.search.results.empty()) return;
    if (!st.search.descByRelBuilt) buildDescByRel(st);
    for (ResultRow& r : st.search.results) {
        const std::string key =
            r.path.empty() ? toSlashPath(r.relPath) : descKeyFor(st, u8path(r.path));
        const auto& descriptions = searchDescriptions(st);
        const auto it = descriptions.find(key);
        r.desc = (it != descriptions.end()) ? it->second : std::string();
    }
}

// 每帧轮询重建结果；完成后重新加载索引
void pollRebuild(Application& app, WorkspaceState& st) {
    RebuildState& rb = rebuildState(app);
    if (rb.ownerId != st.workspaceId || rb.generation != st.search.directoryGeneration) return;
    if (!rb.done.exchange(false)) return;
    std::string msg;
    {
        std::lock_guard<std::mutex> lk(rb.m);
        msg = rb.msg;
    }
    if (rb.ok.load()) {
        if (rb.reloaded.load()) {
            st.search.indexLoaded = false;
            st.search.descByRelBuilt = false;      // 描述表也要跟着新索引重建
            st.search.descByRel.clear();
            if (!rb.listRefresh) {
                ensureIndex(st);
                applyIndexDescsToRows(st);
                invalidateResourcePreviews(app, st);
            }
            logLine(st, msg);
        } else {
            logLine(st, msg);               // 索引没变，不必重新加载
        }
    } else {
        st.search.indexMsg = "索引重建失败：" + msg;
        logLine(st, "[错误] " + st.search.indexMsg);
    }
}

// 启动预热：把该工程里所有字体的显示名在后台查好并落盘。字体名要起 PowerShell 查（约 220ms/个），
// 落盘缓存只在「该字体首次被用到」时才建立，于是新环境/换工程时每开到一个用新字体的界面都要现等
// 一次。这里在索引就绪后一次性补全，之后任何界面打开都直接命中缓存。
// 每个工程只跑一次；线程持有 indexRef 保证索引在预热期间不被释放。
void warmFontNamesInBackground(Application& app, const std::shared_ptr<const pr::AssetIndex>& indexRef) {
    if (indexRef == nullptr) return;

    const pr::ProjectPaths& paths = indexRef->paths();
    const std::string key = paths.projectRoot + "|" + paths.atlasRoot;
    {
        const std::lock_guard<std::mutex> lock(app.jobs.warmMutex);
        if (!app.jobs.warmedProjects.insert(key).second) return;   // 这个工程已经预热过
    }
    std::vector<std::string> fonts = indexRef->fontFiles();
    if (fonts.empty()) return;
    app.jobs.launch([queriedCount = app.jobs.fontWarmQueried, indexRef, fonts = std::move(fonts)] {
        const size_t queried = pr::warmFontDisplayNames(fonts);
        if (queried > 0) queriedCount->fetch_add(static_cast<int>(queried));
    });
}
}
