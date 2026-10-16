#pragma once
#include "editor_common.h"

namespace editor {

struct NodeMoveRequest {
    inspector::NodeDragPayload source;
    int target = -1;
    uint64_t targetToken = 0;
    inspector::NodeMovePlacement placement = inspector::NodeMovePlacement::AsChild;
    std::map<int, uint64_t> nodes;
    int step = 0;
};

struct EditingState {
    bool deferOpen = false;
    bool pendingAction = false;
    bool pendingClose = false;
    bool actionApproved = false;
    bool unsavedPopup = false;
    bool saveErrorPopup = false;
    bool saveRequested = false;
    bool ccreatorRequested = false;
    int historyRequested = 0;  // -1 撤销，+1 重做；在当前帧属性提交后执行。
    NodeMoveRequest nodeMoveRequest;
    // 列表落点只记录请求；属性提交后再保存，避免绘制列表时弹框/切换分页。
    inspector::NodeDragPayload nodeSaveSource;
    std::string nodeSaveDirectory;
    std::string pendingOpenPath;
    std::string saveError;

    // 节点右键菜单（对应 gui.py._show_preview_node_context_menu）
    std::vector<int> ctxPath;      // 菜单目标节点路径
    std::vector<int> ctxRequest;   // 本帧请求打开菜单的节点路径
    bool nodePasteRequest = false;
    int nodePasteParent = -1;
    uint64_t nodePasteParentToken = 0;
    std::weak_ptr<inspector::EditDocument> nodePasteDocument;
    std::set<std::string> nodePasteSelection;
    std::string nodePasteError, nodeClipboardError;
    ULONGLONG nodePasteRefreshAt = 0;
};

using inspector::NodeDragPayload;

using inspector::kNodeDragType;

struct ReferenceDrop {
    std::vector<int> order;
    int parent = -1, target = -1;
    inspector::NodeMovePlacement placement = inspector::NodeMovePlacement::AsChild;
    std::string error;
};

}
