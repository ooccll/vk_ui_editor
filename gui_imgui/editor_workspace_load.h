#pragma once
#include <memory>
#include <cstdint>
#include <string>

namespace editor {
struct Application;
struct WorkspaceState;
class WorkspaceLoader {
public:
    WorkspaceLoader();
    ~WorkspaceLoader();
    WorkspaceLoader(const WorkspaceLoader&) = delete;
    WorkspaceLoader& operator=(const WorkspaceLoader&) = delete;
    bool started() const;
    void request(Application&, WorkspaceState&, bool foreground);
    void requestPreview(Application&, WorkspaceState&, const std::string& path);
    bool requestResourcePreview(Application&, WorkspaceState&);
    void prioritize(uint64_t workspace);
    void cancel(uint64_t workspace);
    void poll(Application&);
    // 启动 worker；HD 预制在可见窗口中继续等待资源。
    void finishStartup(Application&, WorkspaceState&);
    void presented(Application&);
    void shutdown();
    size_t retainedBytes() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
double workspaceLoadClockMs();
bool workspaceLoading(const WorkspaceState&);
bool workspaceLoadProgressVisible(const WorkspaceState&);
void drawWorkspaceLoading(Application&, WorkspaceState&);
void drawPreviewLoadProgress(WorkspaceState&);
}
