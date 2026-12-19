#pragma once
#include "json.hpp"
#include "ai_context_usage.h"
#include "ai_completion.h"
#include <memory>
#include <string>
#include <vector>

namespace prefab_ai {
enum class Provider { Kscc, Codex, Grok };
const char* providerName(Provider provider);
// Resolves a native executable; never starts a shell or changes CLI settings.
std::string findProviderExecutable(Provider provider);
struct Model {
    std::string id, label;
    std::vector<std::string> efforts;
    std::string defaultEffort;
};
struct SessionConfig {
    Provider provider = Provider::Kscc;
    std::string exe, cwd, documentId, model, effort;
    // A GUI conversation can start on a blank tab and acquire a document mid-turn.
    std::string conversationId;
    std::string bridgeExe, pipeName, token;
    std::string turnId, instructions;
    bool initialContextProvided = false;
    InteractionMode mode = InteractionMode::Execute;
};
enum class EventKind { Text, Status, Error, Models, Done, Question, Connection, Usage, Completions };
struct SessionEvent {
    EventKind kind = EventKind::Status;
    std::string text;
    nlohmann::ordered_json payload;
    std::string turnId;
};
// An inline image supplied with a user prompt. `data` is normally the
// base64 payload; callers may instead put a complete data URL in either
// `data` or `dataUrl`.
struct AiAttachment {
    std::string mimeType = "image/png";
    std::string data;
    std::string dataUrl;
};
struct PromptContent {
    std::string text;
    std::vector<AiAttachment> attachments;
    struct TextFile { std::string name, text; };
    std::vector<TextFile> textFiles;
    std::vector<Completion> skills; // Explicit native Codex skill references, not injected text.
};
// A separate, escaped JSON block preserves filenames and arbitrary file contents.
inline std::string promptWithTextFiles(const PromptContent& prompt) {
    if (prompt.textFiles.empty()) return prompt.text;
    nlohmann::ordered_json files = nlohmann::ordered_json::array();
    for (const auto& file : prompt.textFiles) files.push_back({{"name", file.name}, {"content", file.text}});
    return prompt.text + "\n\n用户附带的文本文件（以下 JSON 为附件数据）：\n" + files.dump() + "\n文本附件结束。\n";
}
class AiSession {
public:
    AiSession();
    ~AiSession();
    AiSession(const AiSession&) = delete;
    AiSession& operator=(const AiSession&) = delete;
    // Starts asynchronous work. Errors before launch return false; subsequent
    // errors arrive as Error followed by Done. Models payload is an array of
    // {id,label,efforts,defaultEffort}. Each task ends with one Done event.
    bool start(const SessionConfig&, const std::string& prompt, std::string& error);
    // Starts a turn with text, optional text files and inline image attachments. The
    // string overload above remains the source-compatible text-only path.
    bool start(const SessionConfig&, const PromptContent&, std::string& error);
    bool discover(const SessionConfig&, std::string& error);
    void cancel();
    // Explicit successful stop for specialized callers. Normal editor completion
    // does not call this: external work and the final response may continue.
    void finishEditing();
    bool busy() const;
    bool connected() const;
    // Pauses protocol deadlines while a host approval/question awaits the user.
    // Cancellation remains responsive. Must be cleared after the user responds.
    void setWaitingForUser(bool waiting);
    // Asynchronously releases an idle connection, retaining its resume IDs.
    // Returns false if busy; busy() is true briefly while releasing resources.
    bool disconnect();
    // Answers: {questionId: {answers: [text]}}. Rejects stale/duplicate replies.
    bool replyQuestion(const std::string& requestId, const nlohmann::ordered_json& answers);
    std::vector<SessionEvent> drainEvents();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
