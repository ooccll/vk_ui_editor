#include "editor_svn.h"
#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_export.h"
#include "editor_edit_actions.h"
#include "editor_log.h"
#include "editor_layout.h"
#include "editor_test_driver.h"
#include "editor_command_host.h"

namespace editor {
namespace {
bool hasPrefab(const WorkspaceState& st) {
    return st.editDocument->hasDocument() || !st.currentAbs.empty() || !st.pendingRestore.empty();
}
void progress(SvnState& job, std::string message) {
    std::lock_guard<std::mutex> lock(job.progress->mutex); job.progress->text = std::move(message);
}
void finish(Application& app, bool ok, const std::string& message) {
    auto& job = app.svn; job.active = false; job.result.ok = ok; job.result.message = message;
    auto* owner = workspaceById(app, job.owner);
    if (!owner) owner = workspaceById(app, app.session.activeId);
    if (owner) {
        for (const auto& line : job.result.log) logLine(*owner, line);
        owner->logging.status = message; logLine(*owner, ok || job.result.cancelled ? message : "[错误] " + message);
    }
}
void finishStopped(Application& app) {
    app.svn.result.cancelled = true;
    finish(app, false, "已停止");
}
}
bool canRequestDirectorySvn(Application& app) {
    if (app.svn.active || app.ai.active || commandJobsPending(app) || atlas::editorBusy() || ccreatorExportBusy(app)) return false;
    return true;
}
static void requestDirectorySvn(Application& app, WorkspaceState& st, bool commit, bool updateAll = false) {
    if (!canRequestDirectorySvn(app)) return;
    const std::string action = commit ? "提交" : "更新";
    try {
        const auto project = fs::absolute(fs::u8path(atlasProjectRoot(st)));
        const bool dx = _wcsicmp(project.filename().c_str(), L"project_hd") == 0;
        if (project.empty() || (!dx && _wcsicmp(project.filename().c_str(), L"project") != 0) ||
            _wcsicmp(project.parent_path().filename().c_str(), L"CocosCreator") != 0 ||
            _wcsicmp(project.parent_path().parent_path().filename().c_str(), L"tools") != 0)
            throw std::runtime_error("无法定位游戏工程根目录，请先打开预制目录");
        const auto gameRoot = project.parent_path().parent_path().parent_path();
        const auto targets = updateAll ? std::vector<fs::path>{gameRoot} :
            commit ? svn_commit::commitTargets(gameRoot, dx) : svn_commit::updateTargets(gameRoot, dx);
#ifdef EDITOR_ENABLE_GUI_TESTS
        auto& requests = commit ? app.svn.testCommitRequests : app.svn.testUpdateRequests;
        auto& paths = commit ? app.svn.testCommitPaths : app.svn.testUpdatePaths;
        ++requests;
        paths.clear();
        for (const auto& target : targets) paths.push_back(target.u8string());
        if (app.svn.testNoLaunch) {
            st.logging.status = "已打开 TortoiseSVN " + action + "窗口（测试未启动）";
            logLine(st, st.logging.status);
            return;
        }
#endif
        svn_commit::Tools tools;
        tools.tortoise = svn_commit::findTortoise();
        if (commit) svn_commit::launchDirectoryCommit(tools, targets);
        else svn_commit::launchUpdate(tools, targets);
        st.logging.status = "已打开 TortoiseSVN " + action + "窗口";
        logLine(st, st.logging.status);
    } catch (const std::exception& e) {
        st.logging.status = "SVN " + action + "失败：" + e.what();
        logLine(st, "[错误] " + st.logging.status);
    }
}
void requestSvnUpdate(Application& app, WorkspaceState& st, bool all) { requestDirectorySvn(app, st, false, all); }
void requestSvnCommit(Application& app, WorkspaceState& st) { requestDirectorySvn(app, st, true); }
bool canRequestSvn(Application& app, WorkspaceState& st, bool all) {
    if (!canRequestDirectorySvn(app)) return false;
    if (!all || !app.sessionReady) return hasPrefab(st);
    for (const auto& ws : app.session.workspaces) if (hasPrefab(*ws)) return true;
    return false;
}
void requestSvn(Application& app, WorkspaceState& st, bool all) {
    if (!canRequestSvn(app, st, all)) return;
    auto& job = app.svn;
    job.result = {}; job.workspaces.clear(); job.prefabs.clear(); job.saved.clear();
    job.cursor = 0; job.owner = st.workspaceId; job.saving = job.generating = false;
    job.active = job.visible = true;
    job.cancel = std::make_shared<std::atomic<bool>>(false);
    if (all && app.sessionReady) {
        for (const auto& ws : app.session.workspaces) if (hasPrefab(*ws)) job.workspaces.push_back(ws->workspaceId);
    } else job.workspaces.push_back(st.workspaceId);
    progress(job, "正在准备预制分页…");
    try { job.tools = svn_commit::findTools(); job.tools.cancel = job.cancel; }
    catch (const std::exception& e) { finish(app, false, e.what()); }
}
void stopSvn(Application& app) {
    auto& job = app.svn;
    if (job.active) job.cancel->store(true);
}
void pollSvn(Application& app) {
    auto& job = app.svn;
    if (!job.active) return;
#ifdef EDITOR_ENABLE_GUI_TESTS
    if (!job.cancel->load() && (job.testPauseAt == "prepare" ||
        (job.testPauseAt == "generating" && job.generating) ||
        (job.testPauseAt == "result" && job.pending.valid()))) return;
#endif
    try {
        if (job.pending.valid()) {
            if (job.pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
            job.result = job.pending.get();
            if (job.cancel->load() || job.result.cancelled) { finishStopped(app); return; }
            if (job.result.ok && !job.result.groups.empty()) {
                // Launch only on the GUI thread after accepting/checking stop requests.
                bool noLaunch = false;
#ifdef EDITOR_ENABLE_GUI_TESTS
                noLaunch = job.testNoLaunch;
                ++job.testLaunchRequests;
#endif
                if (!noLaunch) svn_commit::launch(job.tools, job.result.groups);
                job.result.message = "已准备 " + std::to_string(job.result.groups.size()) + " 个仓库的提交" +
                    (noLaunch ? "（测试未启动窗口）" : "，请在 TortoiseSVN 中确认");
            }
            finish(app, job.result.ok, job.result.message); return;
        }
        if (job.cancel->load()) {
            // A running exporter owns its output files: let its current write finish.
            if (job.generating && ccreatorExportBusy(app)) return;
            finishStopped(app); return;
        }
        if (!job.saving) {
            // Flush drafts in every view before deduplicating shared documents.
            for (auto id : job.workspaces) {
                auto* st = workspaceById(app, id);
                if (!st) throw std::runtime_error("SVN 准备失败：目标分页已关闭");
                if (st->loading.status == "failed") throw std::runtime_error("分页加载失败：" + st->loading.error);
                if (!st->workspaceReady) {
                    progress(job, "正在加载分页：" + st->pendingRestore);
                    if (app.workspaceLoader.started()) app.workspaceLoader.request(app, *st, true);
                    else prepareWorkspace(app, *st);
                    return;
                }
                if (!st->editDocument->hasDocument()) throw std::runtime_error("分页未能加载预制：" + st->currentAbs);
                finishMoveDrag(*st);
                if (!st->panels.inspectorUi.commitAll(*st->editDocument))
                    throw std::runtime_error("请先修正分页属性：" + st->currentName + "；" + st->panels.inspectorUi.error);
            }
            job.saving = true;
        }
        if (job.generating) {
            if (ccreatorExportBusy(app)) return;
            const auto& result = ccreatorExportState(app).lastResult;
            if (!result.value("ok", false)) throw std::runtime_error("ccreator 生成失败：" + result.value("error", std::string("未知错误")));
            job.generating = false; ++job.cursor;
        }
        if (job.cursor < job.workspaces.size()) {
            auto* st = workspaceById(app, job.workspaces[job.cursor]);
            if (!st) throw std::runtime_error("目标分页已关闭");
            if (!st->currentAbs.empty() && job.saved.count(workspacePathKey(st->currentAbs))) { ++job.cursor; return; }
            progress(job, "保存并生成（" + std::to_string(job.cursor + 1) + "/" + std::to_string(job.workspaces.size()) + "）：" + st->currentName);
            const auto starts = ccreatorExportState(app).starts;
            saveAndGenerateCcreator(app, *st);
            if (ccreatorExportState(app).starts == starts) {
                if (!st->editing.saveError.empty()) throw std::runtime_error(st->editing.saveError);
                finish(app, false, "已取消 SVN 提交准备：预制未保存"); return;
            }
            job.saved.insert(workspacePathKey(st->currentAbs)); job.prefabs.push_back(fs::u8path(st->currentAbs));
            job.generating = true; return;
        }
        const auto prefabs = job.prefabs; const auto tools = job.tools; auto state = job.progress;
        job.pending = std::async(std::launch::async, [prefabs, tools, state] {
            SvnResult result;
            try {
                auto update = [state](const std::string& text) { std::lock_guard<std::mutex> lock(state->mutex); state->text = text; };
                const auto candidates = svn_commit::collect(prefabs, update, tools.cancel); result.log = candidates.log;
                result.groups = svn_commit::prepare(tools, candidates, result.log, update);
                result.ok = true; result.message = result.groups.empty() ? "没有需要提交的文件" : "提交准备完成";
            } catch (const svn_commit::Cancelled&) {
                result.cancelled = true; result.message = "已停止";
            } catch (const std::exception& e) { result.message = e.what(); }
            return result;
        });
    } catch (const svn_commit::Cancelled&) { finishStopped(app); }
      catch (const std::exception& e) { finish(app, false, e.what()); }
}
void drawSvn(Application& app, WorkspaceState& st) {
    auto& job = app.svn;
    if (!job.visible) return;
    const char* title = "SVN 提交###svn-progress";
    if (!ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
    ImGui::SetNextWindowSize(ImVec2(420 * app.theme.scale, 160 * app.theme.scale), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ui::modalCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar)) return;
#ifdef EDITOR_ENABLE_GUI_TESTS
    const auto pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    st.automation.testControls["svn-dialog"] = ImVec4(pos.x, pos.y, pos.x + size.x, pos.y + size.y);
#endif
    const bool stopping = job.active && job.cancel->load();
    const bool titleClose = st.hdProject && ui::modalCloseButton(!stopping);
    if (st.hdProject) recordUiControl(st, "svn-title-close");
    std::string text;
    { std::lock_guard<std::mutex> lock(job.progress->mutex); text = job.active ? job.progress->text : job.result.message; }
    const float footer = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 2 + 1;
    ImGui::BeginChild("##svn-message", ImVec2(0, std::max(1.0f, ImGui::GetContentRegionAvail().y - footer)));
    if (job.active) ImGui::TextUnformatted(stopping ? "正在停止，等待当前操作结束…" : "正在准备提交，请稍候…");
    ImGui::PushTextWrapPos(0); ImGui::TextUnformatted(text.c_str()); ImGui::PopTextWrapPos();
    recordUiControl(st, "svn-progress");
    ImGui::EndChild();
    ImGui::Separator();
    const ui::DialogButton buttons[] = {{job.active ? (stopping ? "正在停止…" : "停止") : "关闭",
        job.active ? "svn-stop" : "svn-close", nullptr, !stopping, 112 * app.theme.scale}};
    const int clicked = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons,
        ui::DialogOptions{job.active ? -1 : 0, ui::DialogEnterPolicy::RespectInput, job.active ? -1 : 0});
    if (titleClose || clicked == 0) {
        if (job.active) stopSvn(app);
        else { job.visible = false; ImGui::CloseCurrentPopup(); }
    }
    ImGui::EndPopup();
}
}
