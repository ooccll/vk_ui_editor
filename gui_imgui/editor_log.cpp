#include "editor_context.h"
#include "editor_log.h"

namespace editor {
void updatePreviewLog(WorkspaceState& st, const pr::RenderStats& stats, uint64_t elapsedMs, bool animationOnly) {
    auto& preview = st.preview;
    const auto& documentId = st.editDocument->identity();
    const auto& path = st.currentAbs.empty() ? st.currentName : st.currentAbs;
    char buf[256];
    std::snprintf(buf, sizeof(buf), "渲染 %dx%d，%llu ms", preview.imgW, preview.imgH,
                  static_cast<unsigned long long>(elapsedMs));
    const std::string summary = buf;
    // 状态栏仍显示每次渲染的完整统计；日志只记录打开和缺失变化。
    st.logging.status = summary + "，缺失精灵帧 " + std::to_string(stats.missingSpriteFrames) + "：" + path;
    const bool opening = preview.openSummaryPending || preview.loggedDocumentId != documentId;
    if (animationOnly && !opening) return;

    std::set<std::string> missing;
    for (const auto& diagnostic : stats.diagnostics) {
        if (diagnostic.code != "sprite-frame-unresolved") continue;
        const auto uuid = pr::strOr(pr::member(diagnostic.details, "uuid"), "");
        if (!uuid.empty()) missing.insert(uuid);
    }
    if (opening) {
        logLine(st, summary + (stats.missingSpriteFrames > 0
            ? "，缺失精灵帧 " + std::to_string(stats.missingSpriteFrames) + "：" : " ：") + path);
    } else if (stats.missingSpriteFrames > 0 &&
               (stats.missingSpriteFrames != preview.loggedMissingSpriteFrames || missing != preview.loggedMissingSpriteUuids)) {
        logLine(st, "[警告] 缺失精灵帧 " + std::to_string(stats.missingSpriteFrames) + "：" + path);
    } else if (stats.missingSpriteFrames == 0 && preview.loggedMissingSpriteFrames > 0) {
        logLine(st, "精灵帧缺失已恢复：" + path);
    }
    preview.openSummaryPending = false;
    preview.loggedDocumentId = documentId;
    preview.loggedMissingSpriteFrames = stats.missingSpriteFrames;
    preview.loggedMissingSpriteUuids = std::move(missing);
}

void logLine(WorkspaceState& st, const std::string& s) {
    st.logging.log.push_back(s);
    if (st.logging.log.size() > 200) st.logging.log.erase(st.logging.log.begin(), st.logging.log.begin() + 50);
    st.logging.logScrollToEnd = 2;   // 连请求两帧贴底（见日志绘制处的说明）
    st.logging.logTextDirty = true;
}

// 把日志行拼成整块文本：行间 '\n'，末尾 '\0'（输入框要求以 null 结尾；buf_size 取 size()）
void buildLogText(WorkspaceState& st) {
    std::string t;
    for (size_t i = 0; i < st.logging.log.size(); i++) {
        if (i != 0) t.push_back('\n');
        t += st.logging.log[i];
    }
    t.push_back('\0');
    st.logging.logText.swap(t);
    st.logging.logTextDirty = false;
}

// 只读多行输入框用 std::string 当缓冲时，ImGui 变长会走这个回调扩容（本面板只读，实际用不到）
int logTextResizeCb(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        std::string* s = static_cast<std::string*>(data->UserData);
        s->resize(data->BufSize);
        data->Buf = s->data();
    }
    return 0;
}
}
