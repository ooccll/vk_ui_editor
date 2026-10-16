#pragma once
#include "editor_common.h"

namespace editor {

struct ReferenceState {
    reference::Scene references;
    std::map<std::string, reference::Scene> tempReferencePools;
    std::string tempReferencePath;
    int nextTempReferenceId = -2; // -1 is the no-selection sentinel
};

using TempReferenceNode = reference::Node;

struct ReferenceDropSurface {
    ImVec4 bounds{};
    uint64_t workspace = 0;
    std::weak_ptr<inspector::EditDocument> document;
};

struct PendingReferenceDrop {
    uint64_t workspace = 0, rootToken = 0;
    int root = -1;
    // 落点，客户区坐标：与 Application::referenceDropSurface.bounds（ImGui 坐标，本身即客户区坐标）同一空间。
    POINT clientPoint{};
    uint64_t receivedMs = 0;    // 入队时刻，用于画布迟迟未就绪时兜底丢弃
    std::weak_ptr<inspector::EditDocument> document;
    std::vector<std::string> paths;
};

// 等到这么久画布还没画出来（窗口/布局异常等），就把请求丢掉，免得队首永久阻塞后续拖入。
constexpr uint64_t kReferenceDropSurfaceWaitMs = 2000;

}
