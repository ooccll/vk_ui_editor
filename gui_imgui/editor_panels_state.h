#pragma once
#include "editor_common.h"

namespace editor {
constexpr float kFooterBaseH = 82.0f;

struct PanelState {
    float appliedUiScale = 0;
    inspector::Inspector inspectorUi;
    bool showInspector = false;
    bool inspectorDocked = false; // 标题开关：右侧并排常驻；关闭时沿用双击切换
    bool inspectorConflictClick = false;
    bool inspectorOpenRequested = false;
    bool focusInspectorPending = false;
    bool nodePanelCollapsed = false;
    bool listPanelCollapsed = false;
    bool aiPanelSelected = false;
    bool focusCanvasPending = false;
    bool restoreInspectorScroll = false;
    float inspectorScrollY = 0;
    std::weak_ptr<inspector::EditDocument> treeStateDocument;
    std::map<uint64_t, bool> treeNodeOpen;
    struct ReferenceReveal {
        std::weak_ptr<inspector::EditDocument> document;
        int node = -1;
        uint64_t token = 0;
        bool requested = false;
        std::vector<int> path;
        double flashStarted = -1;
        float flashAlpha = 0;
    } referenceReveal;
    char nodeSearchBuf[512] = {};
    std::set<int> nodeSearchVisible; // 仅名称命中的节点，保持骨架原始路径。
    ImGuiID nodeSearchInputId = 0;
    bool treeFocused = false;
    bool canvasFocused = false;
    bool inspectorFocused = false;
    bool navigationTextInputBlocked = false;
    bool focusTreePending = false;
    ImGuiID treeKeyOwner = 0;
    ImGuiID canvasKeyOwner = 0;
    std::vector<std::vector<int>> treeVisiblePaths;
    bool treeKeyboardBlocked = false;
    int ensureTreeSelectionVisibleFrames = 0; // 预览选中保留两帧，等待祖先展开后的滚动范围更新。
    // 节点树内联改名：按对象令牌锁定目标，避免树重建或文档切换后误写其他节点。
    std::weak_ptr<inspector::EditDocument> renameDocument;
    int renameNodeId = -1;
    uint64_t renameNodeToken = 0;
    ImGuiID renameInputId = 0;
    std::string renameOriginal;
    std::string renameBuffer;
    bool renameFocusPending = false;
    bool revealTreeSelection = false, scrollTreeSelection = false;
    uint64_t nodeDragHoverToken = 0;
    double nodeDragHoverStarted = 0;
    bool nodeDragHoverSeen = false, nodeDragCancelledUntilRelease = false;
    bool restoreTreeScroll = false;
    float treeScrollY = 0;

    // 快捷键：焦点面板（0=无 1=结果列表 2=画布 3=节点树）与结果列表滚动请求
    int focusPanel = 0;
    // 只在一次选择动作后展开到目标；消费后允许用户手动收起祖先节点。
    std::vector<int> expandTreePath;
    bool expandTreePending = false;

    float leftW = 300.0f, rightW = 300.0f; // 比例对应的偏好宽度，兼容旧会话
    float inspectorWidthBase = 360.0f; // 属性栏偏好宽度（96 DPI）
    float leftRatio = 0.0f, rightRatio = 0.0f, inspectorRatio = 0.0f; // 0：等待旧宽度初始化
    float layoutReferenceW = 0.0f; // 标准展开布局扣除间距、内边距后的净宽度
    float listLayoutW = 0.0f, nodeLayoutW = 0.0f, inspectorLayoutW = 0.0f, canvasLayoutW = 0.0f;
    float listMinW = 0.0f, nodeMinW = 0.0f, inspectorMinW = 0.0f, canvasMinW = 0.0f;
    bool logVisible = true;
    float logHeightBase = kFooterBaseH; // 用户指定的底部高度（96 DPI），小窗口临时夹取不覆盖偏好
    float logLayoutH = 0.0f;    // 本帧实际底部预留高度（测试报告）
};

// ---------------- 左列布局基准尺寸（96 DPI 下的物理像素；实际用时乘 theme.scale）----------------
// 这几个值原先是不随界面缩放的裸字面量：预留高度固定、而行高/字高随缩放一起变大，
// 于是同一块预留区在高缩放档（4K 常见）能装的行数更少——实测日志区 uiScale 1 显示 4 行、
// 1.5 与 2 只显示 3 行。统一乘 theme.scale 后，各屏幕与各缩放档下的行数、占比都一致。
constexpr float kDynPanelBaseH = 160.0f;

// 动态 Widget 面板展开时的预留高度
constexpr float kResultsMinBaseH = 60.0f;

}
