#pragma once

#include <filesystem>
#include <string>
#include <windows.h>

namespace editor {

struct Application;
struct WorkspaceState;

struct ResourceAuditState {
    bool requested = false;
    std::filesystem::path scanner, report, log;
    std::string status;
    HANDLE process = nullptr;
    HANDLE job = nullptr;

    ResourceAuditState() = default;
    ResourceAuditState(const ResourceAuditState&) = delete;
    ResourceAuditState& operator=(const ResourceAuditState&) = delete;
    ~ResourceAuditState();
    void closeProcess();
};

void requestDxResourceAudit(Application& app, const WorkspaceState& st);
void drawDxResourceAudit(Application& app, WorkspaceState& st);

} // namespace editor
