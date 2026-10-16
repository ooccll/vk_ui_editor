#pragma once
#include "editor_common.h"

namespace editor {
// ---- 切图导出（后台线程；对应 gui.py 的 daemon 线程 + 状态栏反馈）----
struct SliceExportState {
    uint64_t ownerId = 0;
    std::atomic<bool> running{false};
    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
    std::mutex m;
    std::string msg;
};

struct CcreatorExportState {
    uint64_t ownerId = 0;
    std::string prefab;
    std::future<ordered_json> pending;
    ordered_json lastResult;
    int starts = 0;
};
}
