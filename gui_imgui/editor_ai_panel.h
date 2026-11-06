#pragma once
#include "editor_types.h"
namespace editor {

void drawAiPanel(Application& app, WorkspaceState& st);

// 由 Win32 窗口过程转发的文件拖放。point 使用客户区坐标。
bool aiHandleDropFiles(Application& app, HDROP drop, POINT point);
// Consumes file lists, pure path lists and images; ordinary text continues through ImGui.
bool aiHandlePaste(Application& app);
bool freezeAiAttachment(AiAttachment& attachment, std::string& error);
bool validateAiAttachments(const std::vector<AiAttachment>& attachments, std::string& error);
bool reuseAiAttachment(AiConversation& conversation, const AiAttachment& attachment);
void drawAiAttachmentPreview(Application& app, WorkspaceState& st);
void releaseAiAttachmentTextures(Application& app);
}
