#pragma once
#include "editor_types.h"
namespace editor {

enum class ExternalMcpAccess;
bool setExternalMcpAccess(Application& app, ExternalMcpAccess access, uint32_t launcherPid, std::string& error);
bool aiEditingCompleted(Application& app);
double aiProgressNow(Application& app);
void aiObserveProgressEvent(Application& app, const prefab_ai::SessionEvent& event);
bool aiDocumentBusy(Application& app, const WorkspaceState& st);
void aiMessage(Application& app, AiConversation& conversation, const std::string& role, const std::string& text, bool delta = false);

void aiSetDraft(AiConversation& conversation, std::string text);
bool aiRestoreFailedDraft(Application& app, AiConversation& conversation, const AiMessage& message);
// Empty means the target is valid. navigate=false only checks availability.
std::string aiLocateChange(Application& app, const AiDocumentChanges& document, const ordered_json& change, bool navigate);
std::string aiConversationBase(Application& app, const WorkspaceState& st);
AiConversation& aiNewConversation(Application& app, const WorkspaceState& st);
AiConversation& aiConversation(Application& app, const WorkspaceState& st);
std::vector<int> aiSelectedNodes(const WorkspaceState& st);
void aiRunLocalCommand(Application& app, WorkspaceState& st, AiConversation& conversation, const std::string& name);
ordered_json aiPreferences(Application& app);
void loadAiPreferences(Application& app, const ordered_json& value);
WorkspaceState* aiTargetView(Application& app);

void aiRepairViews(Application& app);

void cancelAiTask(Application& app);
void announceAiCompletion(Application& app);

ordered_json aiApprove(Application& app, bool allow);
void aiAnswerQuestion(Application& app);
bool aiPauseTool(Application& app, const std::string& name, const ordered_json& args, const ordered_json& result, const std::shared_ptr<prefab_ai::BridgeRequest>& request = nullptr);
void aiUpdateModels(AiPreference& pref, const ordered_json& payload);
void aiDiscover(Application& app, WorkspaceState& st, bool force = false);

void pollAiTasks(Application& app);
// Production dispatch, also used by GUI fixtures so timing and caching are tested.
ordered_json callAiTool(Application& app, const std::string& name, const ordered_json& args,
                       const std::shared_ptr<prefab_ai::BridgeRequest>& request = nullptr);
bool startAi(Application& app, WorkspaceState& st, bool discover, bool simulate = false);
void shutdownAi(Application& app);
ordered_json aiCommandImage(Application& app, const pr::Image& image);
}
