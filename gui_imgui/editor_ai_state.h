#pragma once
#include "editor_common.h"
#include "editor_ai_text.h"
#include <set>

namespace editor {
// 会话持有通信对象；文档编辑操作始终在 GUI 线程执行。
struct AiPreference {
    std::string executable, model, effort, discoveredFor, discoveryError;
    std::vector<prefab_ai::Model> models;
    std::unique_ptr<prefab_ai::AiSession> discovery;
};

// 聊天输入附件。文件附件只保存路径，发送时由会话控制器读取；截图/剪贴板
// 附件直接携带 PNG 数据，避免临时文件生命周期影响草稿恢复。
struct AiAttachment {
    uint64_t id = 0;
    std::string name;
    std::string path;
    std::string mime = "application/octet-stream";
    std::vector<uint8_t> data;
    std::vector<uint8_t> thumbnailData;
    int width = 0, height = 0;
    int thumbnailWidth = 0, thumbnailHeight = 0;
    bool image = false;
};

struct AiDocumentChanges {
    std::weak_ptr<inspector::EditDocument> document;
    std::string documentId, name, label;
    bool dirty = false; // Snapshot at completion, not the current save state.
    ordered_json batches = ordered_json::array();
};

struct AiMessage {
    uint64_t id = 0;
    std::string role, text, turnId, displayed;
    std::vector<std::string> attachments;
    AiTextLayout textLayout;
    std::vector<AiDocumentChanges> documents;
    bool canRestore = false;
    std::string restoreText;
    std::vector<AiAttachment> restoreAttachments;
};

struct AiConversation {
    // Destroy the session/MCP children before the bridge.
    std::unique_ptr<prefab_ai::EditorBridge> bridge;
    prefab_ai::AiSession session;
    std::weak_ptr<inspector::EditDocument> document;
    std::string base, key, title = "新对话", input, connection, submitted;
    // 输入框中的草稿附件与已提交到最近一轮的附件分开保存，便于失败后恢复。
    std::vector<AiAttachment> draftAttachments, submittedAttachments;
    // GUI-thread-only thumbnail textures; the attachment vectors remain copyable
    // when a turn is frozen for the provider request.
    std::map<uint64_t, ID3D11ShaderResourceView*> attachmentTextures;
    std::vector<AiMessage> messages;
    AiTextSelection textSelection;
    std::vector<std::string> skills;
    prefab_ai::ContextUsage contextUsage;
    uint64_t nextMessage = 1;
    uint64_t nextAttachment = 1;
    ImGuiID inputId = 0;
    bool reopenModelMenu = false;
    ImVec2 modelMenuPosition;
    int provider = 0;
    bool scroll = false, follow = true, unread = false, focusInput = false;
    bool deferredText = false; // New streaming text held by the history selection.
    float inputHeight = 0, historyScrollY = 0, historyScrollMaxY = 0;
};

struct AiVisualCacheEntry {
    std::weak_ptr<inspector::EditDocument> document;
    uint64_t revision = 0, frameSerial = 0, resourceGeneration = 0;
    ordered_json result;
    size_t bytes = 0;
};

struct AiToolPerformance {
    ordered_json rows = ordered_json::array(), session = ordered_json::object();
    ordered_json localPhases = ordered_json::object();
    double startedAt = 0, lastToolReturnedAt = 0;
    double editorMs = 0;
    uint64_t calls = 0, cacheHits = 0, cacheMisses = 0;
    size_t cacheBytes = 0;
    std::map<std::string, AiVisualCacheEntry> visuals;
    // Full-reference exact color statistics are shared by native region requests.
    std::weak_ptr<const pr::Image> colorSource;
    ordered_json sourceColors;
    struct Delivery { std::shared_ptr<prefab_ai::BridgeRequest> request; size_t row; uint64_t readyAt; };
    std::vector<Delivery> deliveries;
};

struct AiUiState {
    int provider = 0;
    prefab_ai::Permission permission = prefab_ai::Permission::AutoEdit, activePermission = prefab_ai::Permission::AutoEdit;
    bool ctrlEnter = false;
    AiPreference preferences[3];
    std::map<std::string, std::unique_ptr<AiConversation>> conversations;
    std::map<std::string, std::string> selectedConversations;
    std::string latestConnection[3];
    uint64_t nextConversation = 1, nextTurn = 1;
    std::vector<std::string> skillDirectories;
    prefab_ai::SkillCatalog catalog;
    std::vector<prefab_ai::SkillEntry> skills;
    bool skillsDirty = true;
    std::string skillSearch, directoryInput;
    prefab_ai::EditorCommands commands;
    AiConversation* active = nullptr;
    std::shared_ptr<inspector::EditDocument> target;
    std::string targetName, cwd, activeKey, turnId, status;
    // 本轮通过 prefab_search_resources(type=cc.Prefab) 返回的真实路径。
    // prefab_open_document 只能打开这里登记过的路径，避免模型猜目录。
    std::set<std::string> searchedPrefabPaths;
    AiToolPerformance performance;
    ULONGLONG nextToolPollAt = 0;
    int activeProvider = 0;
    uint64_t targetWorkspace = 0;
    bool cancelling = false, simulated = false, simulatedDone = false, simulatedSuccess = true;
    std::shared_ptr<prefab_ai::BridgeRequest> waiting, finishingReply, approvalRequest, questionRequest;
    bool completionAnnounced = false, finishStopSent = false;
    // ImGui 客户区坐标；窗口过程用它把 WM_DROPFILES 路由到聊天附件。
    ImVec4 composerBounds{};
    uint64_t composerWorkspace = 0;
    AiConversation* attachmentPreviewConversation = nullptr;
    uint64_t attachmentPreviewId = 0;
    ID3D11ShaderResourceView* attachmentPreviewSrv = nullptr;
    int attachmentPreviewWidth = 0, attachmentPreviewHeight = 0;
    bool attachmentPreviewLoaded = false;
    int pasteConsumedFrame = -1;
    ULONGLONG finishAt = 0;
    ordered_json approval, question;
    std::map<std::string, std::string> answers;
    std::string nativeQuestionId;
};
}
