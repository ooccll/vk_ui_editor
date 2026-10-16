#pragma once
#include "editor_common.h"

namespace editor {

struct LogState {
    std::string status = "就绪";

    std::vector<std::string> log;
    // 有新日志行时置为要连续请求贴底的帧数（绘制日志时递减；见日志绘制处为什么不止一帧）
    int logScrollToEnd = 0;
    // 日志面板的整块文本（只读多行输入框的缓冲；选中/复制由它提供，见日志绘制处）。
    // 行有变动才重建（logLine 置脏），末尾多留一个 '\0' 作输入框的 null 终止符。
    std::string logText;
    bool logTextDirty = true;
};
}
