#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace prefab_ai {
enum class ProgressPhase {
    Idle, Connecting, Reconnecting, WaitingAi, Replying, ReadingDocument,
    ReadingResources, LoadingDocument, Editing, WaitingAnswer, WaitingApproval,
    Stopping, Finishing, Completed, Stopped, Failed
};
inline const char* progressPhaseName(ProgressPhase phase) {
    switch (phase) {
    case ProgressPhase::Connecting: return "连接中";
    case ProgressPhase::Reconnecting: return "重新连接";
    case ProgressPhase::WaitingAi: return "等待 AI 响应";
    case ProgressPhase::Replying: return "正在回复";
    case ProgressPhase::ReadingDocument: return "读取预制";
    case ProgressPhase::ReadingResources: return "读取资源";
    case ProgressPhase::LoadingDocument: return "加载预制";
    case ProgressPhase::Editing: return "修改中";
    case ProgressPhase::WaitingAnswer: return "等待回答";
    case ProgressPhase::WaitingApproval: return "等待确认";
    case ProgressPhase::Stopping: return "正在停止";
    case ProgressPhase::Finishing: return "正在结束本轮";
    case ProgressPhase::Completed: return "已完成";
    case ProgressPhase::Stopped: return "已停止";
    case ProgressPhase::Failed: return "未完成";
    default: return "空闲";
    }
}
inline ProgressPhase progressToolPhase(const std::string& name) {
    if (name.find("apply_operations") != std::string::npos) return ProgressPhase::Editing;
    if (name.find("search_resources") != std::string::npos) return ProgressPhase::ReadingResources;
    if (name.find("open_document") != std::string::npos || name.find("wait_document") != std::string::npos) return ProgressPhase::LoadingDocument;
    return ProgressPhase::ReadingDocument;
}
inline std::string progressDuration(double ms) {
    const auto seconds = static_cast<unsigned long long>(std::max(0.0, ms) / 1000);
    char text[64];
    if (seconds >= 3600) std::snprintf(text, sizeof(text), "%02llu:%02llu:%02llu", seconds / 3600, seconds / 60 % 60, seconds % 60);
    else std::snprintf(text, sizeof(text), "%02llu:%02llu", seconds / 60, seconds % 60);
    return text;
}
struct AiProgressView {
    std::string stage, document, activity, path;
    bool stalled = false;
};

// GUI-owned state; every timestamp is injected in monotonic milliseconds.
// No protocol deadlines are changed by this presentation model.
struct AiProgressState {
    ProgressPhase phase = ProgressPhase::Idle;
    std::string turnId, documentId, documentLabel, documentPath, tool, lastActivity;
    double startedAt = 0, lastActivityAt = 0, waitingSince = 0, humanWaitMs = 0, finishedAt = 0;
    bool frozen = false, humanWaiting = false, hostActive = false, hostSeen = false;
    std::string hostKey, loadState, cliTool;
    unsigned revision = 0;
    mutable long long viewSecond = -1;
    mutable unsigned viewRevision = 0;
    mutable AiProgressView cachedView;

    bool accepts(const std::string& turn) const { return !frozen && !turnId.empty() && turn == turnId; }
    bool protectedPhase() const { return humanWaiting || phase == ProgressPhase::Stopping || phase == ProgressPhase::Finishing || frozen; }
    void activity(const std::string& text, double now) {
        if (lastActivity != text) { lastActivity = text; ++revision; }
        lastActivityAt = now;
    }
    void change(ProgressPhase value, const std::string& text, double now) {
        if (phase != value) { phase = value; ++revision; }
        activity(text, now);
    }
    void start(const std::string& turn, double now, bool connected) {
        *this = AiProgressState{}; turnId = turn; startedAt = lastActivityAt = now;
        change(connected ? ProgressPhase::WaitingAi : ProgressPhase::Connecting, connected ? "正在发送需求" : "正在建立连接", now);
    }
    void document(const std::string& id, const std::string& label, const std::string& path) {
        if (documentId != id || documentLabel != label || documentPath != path) {
            documentId = id; documentLabel = label; documentPath = path; ++revision;
        }
    }
    void sessionPhase(const std::string& value, double now) {
        // Connection/setup notifications may still be queued when the main
        // thread has already serviced a tool. They must not rewind that turn.
        if (protectedPhase() || hostActive || hostSeen) return;
        if ((value == "sending" || value == "waiting_ai") && phase == ProgressPhase::Replying) return;
        const std::string note = value == "connecting" ? "正在建立连接" : value == "reconnecting" ? "正在恢复连接" : value == "sending" ? "正在发送需求" : "需求已发送";
        if (lastActivity == note) return;
        if (value == "connecting") change(ProgressPhase::Connecting, "正在建立连接", now);
        else if (value == "reconnecting") change(ProgressPhase::Reconnecting, "正在恢复连接", now);
        else if (value == "sending" || value == "waiting_ai") change(ProgressPhase::WaitingAi, value == "sending" ? "正在发送需求" : "需求已发送", now);
    }
    void text(const std::string& value, double now) {
        if (protectedPhase() || value.find_first_not_of(" \r\n\t") == std::string::npos) return;
        if (hostActive) activity("收到 AI 回复", now);
        else change(ProgressPhase::Replying, "收到 AI 回复", now);
    }
    void advisoryTool(const std::string& name, const std::string& state, const std::string& label, double now) {
        // Host dispatch is authoritative once observed. In particular, a queued
        // CLI 'started' event cannot reopen a tool already completed by the host.
        if (protectedPhase() || hostSeen) return;
        if (state == "running" || state == "in_progress" || state == "pending") {
            if (cliTool == name && phase == progressToolPhase(name)) return;
            cliTool = name; tool = name; change(progressToolPhase(name), label + "开始", now);
        } else if (state == "completed" || state == "error" || state == "failed") {
            if (cliTool.empty()) return;
            cliTool.clear(); change(ProgressPhase::WaitingAi, label + (state == "completed" ? "已完成" : "失败"), now);
        }
    }
    bool beginTool(const std::string& key, const std::string& name, const std::string& label, double now) {
        if (protectedPhase()) return false;
        if (hostActive && hostKey == key) return true;
        hostSeen = hostActive = true; hostKey = key; tool = name; loadState.clear(); cliTool.clear();
        change(progressToolPhase(name), label + "开始", now); return true;
    }
    void loading(const std::string& state, double now) {
        if (!hostActive || protectedPhase() || state.empty() || loadState == state) return;
        loadState = state; activity(state, now);
    }
    void endTool(const std::string& label, bool ok, double now) {
        if (!hostActive) return;
        hostActive = false; hostKey.clear(); loadState.clear(); ++revision;
        if (!protectedPhase()) change(ProgressPhase::WaitingAi, label + (ok ? "已完成" : "失败"), now);
    }
    void closeHumanWait(double now) {
        if (!humanWaiting) return;
        humanWaitMs += std::max(0.0, now - waitingSince); humanWaiting = false; ++revision;
    }
    void humanWait(bool answer, bool approval, double now, const std::string& ended = "人工等待已结束") {
        if (frozen || phase == ProgressPhase::Stopping || phase == ProgressPhase::Finishing) return;
        if (answer || approval) {
            const auto next = answer ? ProgressPhase::WaitingAnswer : ProgressPhase::WaitingApproval;
            if (!humanWaiting) { humanWaiting = true; waitingSince = now; }
            if (phase != next) change(next, answer ? "需要补充信息" : "需要确认修改", now);
        } else if (humanWaiting) {
            closeHumanWait(now); hostActive = false; change(ProgressPhase::WaitingAi, ended, now);
        }
    }
    void stopping(double now) { if (!frozen) { closeHumanWait(now); hostActive = false; change(ProgressPhase::Stopping, "已请求停止", now); } }
    void finishing(double now) {
        if (!frozen && phase != ProgressPhase::Stopping && phase != ProgressPhase::Finishing) {
            closeHumanWait(now); hostActive = false; change(ProgressPhase::Finishing, "编辑已完成，正在结束本轮", now);
        }
    }
    void finish(double now, bool success, bool cancelled) {
        if (frozen) return;
        closeHumanWait(now); hostActive = false; finishedAt = now;
        change(cancelled ? ProgressPhase::Stopped : success ? ProgressPhase::Completed : ProgressPhase::Failed,
            cancelled ? "任务已停止" : success ? "本轮已结束" : "本轮未完成", now); frozen = true;
    }
    double elapsed(double now) const { return turnId.empty() ? 0 : std::max(0.0, (frozen ? finishedAt : now) - startedAt); }
    double currentWait(double now) const { return humanWaiting ? std::max(0.0, now - waitingSince) : 0; }
    double totalWait(double now) const { return humanWaitMs + currentWait(now); }
    const AiProgressView& view(double now) const {
        const auto second = static_cast<long long>((frozen ? finishedAt : now) / 1000);
        if (viewSecond == second && viewRevision == revision) return cachedView;
        viewSecond = second; viewRevision = revision;
        cachedView.stage = std::string(progressPhaseName(phase)) + " · 已耗时 " + progressDuration(elapsed(now));
        const bool current = hostActive || humanWaiting || (!hostSeen && !cliTool.empty());
        cachedView.document = std::string(current ? "当前文档：" : hostSeen ? "最近处理：" : "任务文档：") + documentLabel;
        cachedView.path = documentPath;
        const auto idle = static_cast<unsigned long long>(std::max(0.0, (frozen ? finishedAt : now) - lastActivityAt) / 1000);
        cachedView.stalled = !turnId.empty() && !humanWaiting && !frozen && phase != ProgressPhase::Stopping && phase != ProgressPhase::Finishing && idle >= 30;
        cachedView.activity = humanWaiting ? "本次等待 " + progressDuration(currentWait(now)) + " · 累计等待 " + progressDuration(totalWait(now)) :
            cachedView.stalled ? std::to_string(idle) + " 秒未收到新进展；最近活动：" + lastActivity : lastActivity + " · " + std::to_string(idle) + " 秒前";
        return cachedView;
    }
};
}
