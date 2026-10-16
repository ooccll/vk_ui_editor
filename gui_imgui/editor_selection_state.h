#pragma once
#include "editor_common.h"

namespace editor {

struct SelectionState {
    int selectedNodeId = -1;
    std::map<int, uint64_t> selectedNodes;
    int selectionAnchor = -1;
    uint64_t selectionAnchorToken = 0;
    int pendingSelectionClick = -1;
    uint64_t pendingSelectionToken = 0;
    bool pendingSelectionCtrl = false, pendingSelectionShift = false, pendingSelectionDouble = false;
    std::map<int, uint64_t> draggedNodes;
    uint64_t nodeDragBatch = 0;
    int nodeSelectionAfterRemoval = -1;

    // 命中测试（由骨架 bounds 构建；支持小包围盒优先与渲染组件优先）
    struct HitNode {
        std::vector<int> path;
        std::string name, kind, type;
        float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;
        int order = 0;       // 预序序号（= 绘制顺序，越大越晚画）
        int depth = 0;       // 层级深度（对应 _preview_node_depth）
        int itemIndex = -1;  // 节点 idx（末位并列时按 id 字符串比较，同原版）
        float area = 0.0f;   // 面积（越小越优先）
        int priority = 1;    // 3=可渲染组件 2=可交互组件 1=其他（对应 _preview_node_hit_priority）
    };
    std::vector<HitNode> hits;
    int selHit = -1;                    // hits 下标
    std::vector<int> selPath;           // 选中节点路径（树/画布同步）
    std::vector<int> hoverCands;        // 当前悬停点候选（自上而下排序）
    int hoverIdx = 0;
    // 本帧节点树悬停的节点路径（由 drawNodePanel 填充，每帧重建）。与画布悬停互斥：
    // 鼠标在节点树上时画布悬停已被清空，测距叠加据此选择数据源。
    std::vector<int> treeHoverPath;
    // 按节点隐藏 / 强制显示（对应原版的 _hidden_preview_nodes / _forced_visible_preview_nodes）
    std::set<int> hiddenNodes;          // 键 = Node::idx
    std::set<int> forcedVisibleNodes;
    // 预览渲染开关（对应原版 chk_* 与 _current_render_options）
    bool preferVisibleRenderable = false; // 画布默认优先小包围盒、深层节点
};

// ---------------- 节点树绘制 ----------------
// 仅在本帧保存树悬停区域；不依赖会过滤隐藏节点的画布命中列表。
struct TreeHover {
    std::vector<int> path;
    ImVec4 bounds{};
};

}
