#pragma once
#include "editor_types.h"
#include <functional>
#include "editor_workspace_load.h"
#include "editor_game_font.h"
#include "editor_resource_audit.h"
#include "editor_prefab_usage.h"
#include "dx_resource_scan.h"
#include "editor_svn.h"
#include "app_update.h"

namespace editor {
struct PrefabRefreshService;
struct PlatformState {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swapChain = nullptr;
    ID3D11RenderTargetView* renderTarget = nullptr;
    HWND window = nullptr;
    bool gpuPreviewEnabled = true, closeRequested = false, pendingWindowFit = false;
    std::string previewTextBackend = "native";
    bool wasMinimized = false;
    ui::NodeDragCursor nodeDragCursor;
    bool imeComposing = false, imeEnterHeld = false;
    ULONGLONG imeEnterBlockedUntil = 0;
};
struct ThemeState {
    float scale = 1.0f, baseScale = 1.0f, userScale = 1.0f;
    ImGuiStyle baseStyle;
    bool baseStyleReady = false;
};
struct BackgroundJobs {
    std::shared_ptr<RebuildState> rebuild = std::make_shared<RebuildState>();
    std::shared_ptr<SliceExportState> slices = std::make_shared<SliceExportState>();
    CcreatorExportState ccreator;
    std::deque<IndexRequest> indexRequests;
    std::shared_ptr<std::atomic<int>> fontWarmQueried = std::make_shared<std::atomic<int>>(0);
    std::mutex warmMutex;
    std::set<std::string> warmedProjects;
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<Worker> threads;
    // Called on the GUI thread; workers capture their result state, never a view.
    void launch(std::function<void()> work);
    void reap();
    void finish();
    ~BackgroundJobs();
};
// One owner per GUI process. Modules receive it explicitly; no service locator.
struct Application {
    update::Service updater;
    bool updateExitRequested = false;
    bool aboutUpdateChecked = false;
    SvnState svn;
    PlatformState platform;
    ThemeState theme;
    GameFontSettings gameFont;
    std::string gameFontError;
    uint64_t gameFontGeneration = 0;
    SessionState session;
    bool sessionReady = false;
    AiUiState ai;
    BackgroundJobs jobs;
    ResourceAuditState resourceAudit;
    PrefabUsagePanel prefabUsage;
    DxFontCatalogPanel dxFontCatalog;
    struct {
        pr::ProjectPaths paths;
        pr::DxResourceScanStatus status;
        std::string message;
    } resourceScan;
    std::shared_ptr<PrefabRefreshService> prefabRefresh;
    // The restored preview may use last session's index until the first
    // background resource inventory has checked the current project.
    struct StartupAssets {
        std::shared_ptr<const pr::AssetIndex> index;
        std::string prefab;
        uint64_t workspace = 0, generation = 0;
        bool presented = false;
    } startupAssets;
    ordered_json waitDirectoryRefresh;
    WorkspaceLoader workspaceLoader;
    ordered_json workspaceLoadTimings = ordered_json::array();
    ordered_json workspaceSwitchTimings = ordered_json::array();
    ordered_json workspaceFrameTimings = ordered_json::array();
    uint64_t waitWorkspace = 0;
    bool waitWorkspaceIndex = false;
    double waitWorkspaceStarted = 0;
    ReferenceDropSurface referenceDropSurface;
    std::deque<PendingReferenceDrop> referenceDrops;
    std::deque<PrefabSaveChoice> testPrefabSaveChoices;
    int testSerial = 0;
};
}
