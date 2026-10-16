#pragma once
#include "editor_common.h"

namespace editor {
// 会话持有通信对象；文档编辑操作始终在 GUI 线程执行。
struct AiPreference {
    std::string executable, model, effort, discoveredFor, discoveryError;
    std::vector<prefab_ai::Model> models;
    std::unique_ptr<prefab_ai::AiSession> discovery;
};

struct AiMessage {
    uint64_t id = 0;
    std::string role, text, turnId, displayed;
    std::vector<char> buffer;
};

struct AiConversation {
    // Destroy the session/MCP children before the bridge.
    std::unique_ptr<prefab_ai::EditorBridge> bridge;
    prefab_ai::AiSession session;
    std::weak_ptr<inspector::EditDocument> document;
    std::string base, key, title = "新对话", input, connection, submitted;
    std::vector<AiMessage> messages;
    std::vector<std::string> skills;
    uint64_t nextMessage = 1;
    ImGuiID inputId = 0;
    bool reopenModelMenu = false;
    ImVec2 modelMenuPosition;
    int provider = 0;
    bool scroll = false, follow = true, unread = false, focusInput = false;
    float inputHeight = 0, historyScrollY = 0, historyScrollMaxY = 0;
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
    int activeProvider = 0;
    uint64_t targetWorkspace = 0;
    bool cancelling = false, simulated = false, simulatedDone = false, simulatedSuccess = true;
    std::shared_ptr<prefab_ai::BridgeRequest> waiting, finishingReply, approvalRequest, questionRequest;
    bool completionAnnounced = false, finishStopSent = false;
    ULONGLONG finishAt = 0;
    ordered_json approval, question;
    std::map<std::string, std::string> answers;
    std::string nativeQuestionId;
};
}
