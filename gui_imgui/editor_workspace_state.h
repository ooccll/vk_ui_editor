#pragma once
#include "editor_search_state.h"
#include "editor_selection_state.h"
#include "editor_panels_state.h"
#include "editor_editing_state.h"
#include "editor_canvas_state.h"
#include "editor_preview_state.h"
#include "editor_reference_state.h"
#include "editor_automation_state.h"
#include "editor_playback_state.h"
#include "editor_logging_state.h"
#include "editor_loading_state.h"
#include "editor_localization.h"

namespace editor {
inline constexpr const char* kDefaultPrefabRoot =
    "G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab";

struct WorkspaceState {
    WorkspaceLoadingState loading;

    uint64_t workspaceId = 1;
    bool workspaceReady = false;
    bool pendingTabClose = false;
    // AI 跨文档读取创建的后台分页不切换当前页；轮次结束时按所有权回收。
    bool aiOwned = false, aiUserVisited = false;
    std::string aiTurnId;
    ordered_json restoreWorkspace;
    std::string prefabRoot = kDefaultPrefabRoot;
    bool hdProject = false;

    // 已落盘 prefab 的绝对路径；未命名文档保持为空，资源解析另用 documentContextPath。
    std::string currentAbs;
    std::shared_ptr<inspector::EditDocument> editDocument = std::make_shared<inspector::EditDocument>();
    std::string currentRel;
    std::string currentName;
    std::string pendingRestore;   // 启动时从 gui_state.json 恢复的「上次打开的 prefab」
    std::string statePath;        // gui_state.json 位置覆盖（测试用）
    bool disableState = false;    // 关闭状态读写（测试/出图用；子实例也会带上）

    SearchState search;
    SelectionState selection;
    PanelState panels;
    EditingState editing;
    CanvasState canvas;
    PreviewState preview;
    ReferenceState reference;
    AutomationState automation;
    PlaybackState playback;
    LogState logging;
    DxLocalizationPanel dxLocalization;
};

}
