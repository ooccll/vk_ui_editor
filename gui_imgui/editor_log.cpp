#include "editor_context.h"
#include "editor_log.h"

namespace editor {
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
