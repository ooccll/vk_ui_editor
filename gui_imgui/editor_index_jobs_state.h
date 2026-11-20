#pragma once
#include "editor_common.h"

namespace editor {
// ---- 索引重建（后台线程，避免阻塞界面；对应原版「重建索引」）----
// Application 的后台任务服务持有状态，退出时等待任务结束。
struct RebuildState {
    uint64_t ownerId = 0, generation = 0;
    std::string root, output;
    uint64_t directoryRevision = 0; // Watcher snapshot covered by this job, if any.
    bool listRefresh = false; // Manual rebuilds also refresh the preview.
    std::atomic<bool> running{false};
    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
    std::atomic<bool> reloaded{false};   // 索引文件确实被回写了才需要重新加载
    std::atomic<bool> incomplete{false};
    std::mutex m;
    std::string msg;
};

struct IndexRequest {
    uint64_t ownerId, generation;
    std::string root, output;
    bool listRefresh;
    uint64_t directoryRevision;
};
}
