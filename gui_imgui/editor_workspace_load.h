#pragma once
#include <memory>
#include <cstdint>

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
    void prioritize(uint64_t workspace);
    void cancel(uint64_t workspace);
    void poll(Application&);
    // 启动时保持窗口隐藏，等待当前分页的资源及 GPU 上传完成。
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
void drawWorkspaceLoading(Application&, WorkspaceState&);
}
