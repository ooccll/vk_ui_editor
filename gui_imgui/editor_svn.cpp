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
        owner->logging.status = message; logLine(*owner, ok ? message : "[错误] " + message);
    }
}
}
bool canRequestSvn(Application& app, WorkspaceState& st, bool all) {
    if (app.svn.active || app.ai.active || commandJobsPending(app) || atlas::editorBusy() || ccreatorExportBusy(app)) return false;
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
    if (all && app.sessionReady) {
        for (const auto& ws : app.session.workspaces) if (hasPrefab(*ws)) job.workspaces.push_back(ws->workspaceId);
    } else job.workspaces.push_back(st.workspaceId);
    progress(job, "正在准备预制分页…");
    try { job.tools = svn_commit::findTools(); }
    catch (const std::exception& e) { finish(app, false, e.what()); }
}
void pollSvn(Application& app) {
    auto& job = app.svn;
    if (!job.active) return;
    try {
        if (job.pending.valid()) {
            if (job.pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
            job.result = job.pending.get(); finish(app, job.result.ok, job.result.message); return;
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
        bool noLaunch = false;
#ifdef EDITOR_ENABLE_GUI_TESTS
        noLaunch = job.testNoLaunch;
#endif
        job.pending = std::async(std::launch::async, [prefabs, tools, state, noLaunch] {
            SvnResult result;
            try {
                auto update = [state](const std::string& text) { std::lock_guard<std::mutex> lock(state->mutex); state->text = text; };
                const auto candidates = svn_commit::collect(prefabs, update); result.log = candidates.log;
                result.groups = svn_commit::prepare(tools, candidates, result.log, update);
                if (!result.groups.empty() && !noLaunch) svn_commit::launch(tools, result.groups);
                result.ok = true; result.message = result.groups.empty() ? "没有需要提交的文件" :
                    "已准备 " + std::to_string(result.groups.size()) + " 个仓库的提交" + (noLaunch ? "（测试未启动窗口）" : "，请在 TortoiseSVN 中确认");
            } catch (const std::exception& e) { result.message = e.what(); }
            return result;
        });
    } catch (const std::exception& e) { finish(app, false, e.what()); }
}
void drawSvn(Application& app, WorkspaceState& st) {
    auto& job = app.svn;
    if (!job.visible) return;
    const char* title = "SVN 提交###svn-progress";
    if (!ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
    ImGui::SetNextWindowSize(ImVec2(620 * app.theme.scale, 0), ImGuiCond_Appearing);
    ui::centerNextModal(title);
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ui::updateModalCenterState(title);
    std::string text;
    { std::lock_guard<std::mutex> lock(job.progress->mutex); text = job.active ? job.progress->text : job.result.message; }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 580 * app.theme.scale); ImGui::TextUnformatted(text.c_str()); ImGui::PopTextWrapPos();
    recordUiControl(st, "svn-progress");
    if (job.active) ImGui::TextUnformatted("正在准备提交，请稍候…");
    else if (ImGui::Button("关闭###svn-close")) { job.visible = false; ImGui::CloseCurrentPopup(); }
    if (!job.active) recordUiControl(st, "svn-close");
    ImGui::EndPopup();
}
}
