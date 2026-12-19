#pragma once
#include "editor_workspace_state.h"

namespace editor {
struct WorkspaceRequest {
    std::string kind, path;
    uint64_t id = 0;
    std::string root;
    bool activate = true, aiOwned = false;
    std::string aiTurnId;
};

struct RecentModifiedPrefab {
    std::string path, root;
};

struct SessionState {
    std::chrono::steady_clock::time_point sfxLastTick{};
    bool sfxClockStarted = false;
    std::map<std::string, SfxSessionEngine> sfxEngines;
    std::string lastSfxRoot, explicitSfxRoot;
    ULONGLONG firstFrameMs = 0;
    bool sfxBackgroundStarted = false;
    std::string sfxPreloadContext;
    bool sfxPreloadQueued = false;
    ordered_json sfxTimings = ordered_json::array();
    inspector::ComponentClipboard componentClipboard;
    inspector::NodeClipboard nodeClipboard;
    inspector::InspectorLanguage inspectorLanguage = inspector::InspectorLanguage::English;
    std::vector<std::unique_ptr<WorkspaceState>> workspaces;
    std::unique_ptr<WorkspaceState> retiredInitial;
    WorkspaceState* startup = nullptr;
    std::unordered_map<std::string, std::weak_ptr<inspector::EditDocument>> documents;
    std::map<std::string, std::shared_ptr<PrefabGuides>> prefabGuides;
    std::deque<WorkspaceRequest> requests;
    std::vector<RecentModifiedPrefab> recentModified;
    std::vector<std::filesystem::path> recentOpenDirectories;
    std::string directoryOpenError;
    std::vector<ordered_json> events;
    std::vector<uint64_t> pendingOrder;
    ordered_json restoreState;
    std::string cliIndexPath;
    uint64_t activeId = 1, nextId = 2, approvedCloseId = 0;
    uint64_t selectPendingId = 1;
    uint64_t nextUntitled = 1;
    bool initialized = false, exitRequested = false, forceTabOrder = false;
};

constexpr size_t kRecentModifiedLimit = 20;
constexpr size_t kRecentOpenDirectoryLimit = 20;
}
