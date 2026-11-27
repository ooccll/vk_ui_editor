#pragma once
#include "editor_common.h"
#include "editor_ai_text.h"
#include "ai_progress.h"
#include <set>

namespace editor {
struct CommandHostState;
// 会话持有通信对象；文档编辑操作始终在 GUI 线程执行。
struct AiPreference {
    std::string executable, model, effort, discoveredFor, discoveryError;
    std::vector<prefab_ai::Model> models;
    std::unique_ptr<prefab_ai::AiSession> discovery;
    std::vector<prefab_ai::Completion> completions;
    std::string completionError;
    bool completionsLoaded = false;
    ULONGLONG completionUpdatedAt = 0;
};

// Immutable encoded image shared by drafts, submitted messages and recovery.
struct AiImageData {
    uint64_t identity = 0;
    std::string decodeError;
    std::string mime = "application/octet-stream";
    std::vector<uint8_t> data;
    std::vector<uint8_t> thumbnailData;
    int width = 0, height = 0;
    int thumbnailWidth = 0, thumbnailHeight = 0;
};
struct AiAttachment {
    uint64_t id = 0;
    std::string name, path, mime = "application/octet-stream";
    // Nonempty path means a file draft: re-read it when freezing the send.
    std::shared_ptr<const AiImageData> image;
    std::shared_ptr<const std::string> text; // UTF-8 immutable snapshot; non-null also represents an empty text file.
};
struct AiThumbnailTexture {
    std::weak_ptr<const AiImageData> image;
    ID3D11ShaderResourceView* srv = nullptr;
    size_t bytes = 0;
    int lastFrame = -1;
    std::string error;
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
    std::vector<AiAttachment> attachments;
    AiTextLayout textLayout;
    std::vector<AiDocumentChanges> documents;
    bool canRestore = false;
    std::string restoreText;
    std::vector<AiAttachment> restoreAttachments;
};

// One command-button interaction; positions are UTF-8 byte offsets in text.
struct AiCommandCaret {
    int cursor = -1, selectionStart = 0, selectionEnd = 0;
    int tokenBegin = -1, tokenEnd = -1, frame = -1;
    std::string text;
    bool waitForModel = false;
    explicit operator bool() const { return cursor >= 0; }
    void replace(int begin, int end, int inserted) {
        const auto map = [=](int position) {
            return position < begin ? position : position >= end ? position + inserted - (end - begin) : begin + inserted;
        };
        cursor = map(cursor); selectionStart = map(selectionStart); selectionEnd = map(selectionEnd);
    }
};

struct AiConversation {
    // Destroy the session/MCP children before the bridge.
    std::unique_ptr<prefab_ai::EditorBridge> bridge;
    prefab_ai::AiSession session;
    std::weak_ptr<inspector::EditDocument> document;
    std::string base, key, title = "新对话", input, connection, submitted;
    // 输入框中的草稿附件与已提交到最近一轮的附件分开保存，便于失败后恢复。
    std::vector<AiAttachment> draftAttachments, submittedAttachments;
    bool includePrefabContext = true, includeSelectionContext = true;
    std::string attachmentNotice;
    std::vector<AiMessage> messages;
    AiTextSelection textSelection;
    prefab_ai::CompletionToken completionToken;
    std::vector<prefab_ai::Completion> completionItems, selectedSkillReferences;
    std::string completionDismissed;
    int completionIndex = 0;
    bool completionOpen = false, completionApply = false;
    bool requestSlashCommand = false;
    AiCommandCaret commandCaret;
    bool completionExecute = false, completionScroll = false, openModelMenu = false;
    float completionScrollY = 0, completionScrollMaxY = 0;
    std::string pendingLocalCommand;
    prefab_ai::InteractionMode mode = prefab_ai::InteractionMode::Execute;
    prefab_ai::ContextUsage contextUsage;
    uint64_t nextMessage = 1;
    uint64_t nextAttachment = 1;
    ImGuiID inputId = 0;
    int inputHistoryPosition = -1; // -1 means the composer is editing a normal draft.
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

enum class ExternalMcpAccess { Disabled, ReadOnly, Edit };

struct ExternalMcpState {
    ExternalMcpAccess access = ExternalMcpAccess::Disabled;
    std::unique_ptr<prefab_ai::EditorBridge> bridge;
    std::unique_ptr<AiConversation> conversation;
    std::unique_ptr<void, decltype(&CloseHandle)> launcher{nullptr, CloseHandle};
    std::unique_ptr<void, decltype(&CloseHandle)> client{nullptr, CloseHandle};
};

struct AiUiState {
    ExternalMcpState external;
    std::shared_ptr<CommandHostState> commandHost;
    int commandDepth = 0;
    int provider = 0;
    prefab_ai::Permission permission = prefab_ai::Permission::AutoEdit, activePermission = prefab_ai::Permission::AutoEdit;
    bool ctrlEnter = false;
    std::vector<std::string> inputHistory; // Oldest first; shared across conversations and saved with preferences.
    AiPreference preferences[3];
    std::map<std::string, std::unique_ptr<AiConversation>> conversations;
    std::map<std::string, std::string> selectedConversations;
    std::string latestConnection[3];
    uint64_t nextConversation = 1, nextTurn = 1;
    prefab_ai::EditorCommands commands;
    AiConversation* active = nullptr;
    std::shared_ptr<inspector::EditDocument> target;
    std::string targetName, cwd, activeKey, turnId, status;
    // 本轮通过 prefab_search_resources(type=cc.Prefab) 返回的真实路径。
    // prefab_open_document 只能打开这里登记过的路径，避免模型猜目录。
    std::set<std::string> searchedPrefabPaths;
    AiToolPerformance performance;
    prefab_ai::AiProgressState progress;
    std::map<std::string, std::string> progressLoads;
#ifdef EDITOR_ENABLE_GUI_TESTS
    double progressTestOffsetMs = 0;
    std::string lastTestPrompt;
    std::string lastTestInstructions;
    ordered_json lastTestInitialContext;
    size_t lastTestImageCount = 0;
#endif
    ULONGLONG nextToolPollAt = 0;
    int activeProvider = 0;
    uint64_t targetWorkspace = 0;
    bool cancelling = false, simulated = false, simulatedDone = false, simulatedSuccess = true;
    bool cliDone = false, cliSuccess = false;
    std::shared_ptr<prefab_ai::BridgeRequest> waiting, approvalRequest, questionRequest;
    bool completionAnnounced = false;
    // ImGui 客户区坐标；窗口过程用它把 WM_DROPFILES 路由到聊天附件。
    ImVec4 composerBounds{};
    uint64_t composerWorkspace = 0;
    std::map<uint64_t, AiThumbnailTexture> thumbnailTextures;
    size_t thumbnailTextureBytes = 0;
    size_t thumbnailTextureBudget = 16 * 1024 * 1024;
    uint64_t thumbnailUploads = 0;
    AiConversation* attachmentPreviewConversation = nullptr;
    std::shared_ptr<const AiImageData> attachmentPreviewImage;
    std::shared_ptr<const std::string> attachmentPreviewText;
    std::string attachmentPreviewName, attachmentPreviewError;
    uint64_t attachmentPreviewWorkspace = 0;
    bool attachmentPreviewRequested = false, attachmentPreviewFit = true;
    float attachmentPreviewZoom = 1, attachmentPreviewFitZoom = 1;
    ImVec2 attachmentPreviewPan{}, attachmentPreviewArea{};
    std::vector<std::pair<int, ID3D11ShaderResourceView*>> retiredAttachmentTextures;
    ID3D11ShaderResourceView* attachmentPreviewSrv = nullptr;
    int attachmentPreviewWidth = 0, attachmentPreviewHeight = 0;
    bool attachmentPreviewLoaded = false;
    int pasteConsumedFrame = -1;
    ordered_json approval, question;
    std::map<std::string, std::string> answers;
    std::string nativeQuestionId;
};
}
