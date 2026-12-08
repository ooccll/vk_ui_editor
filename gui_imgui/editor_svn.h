#pragma once
#include "svn_commit.h"
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <cstdint>

namespace editor {
struct Application;
struct WorkspaceState;
struct SvnProgress { std::mutex mutex; std::string text; };
struct SvnResult {
    std::string message;
    bool ok = false, cancelled = false;
    std::vector<std::string> log;
    std::vector<svn_commit::CommitGroup> groups;
};
struct SvnState {
    bool active = false, visible = false, saving = false, generating = false;
    uint64_t owner = 0;
    size_t cursor = 0;
    std::vector<uint64_t> workspaces;
    std::vector<std::filesystem::path> prefabs;
    std::set<std::string> saved;
    svn_commit::Tools tools;
    svn_commit::Cancellation cancel = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<SvnProgress> progress = std::make_shared<SvnProgress>();
    std::future<SvnResult> pending;
    SvnResult result;
#ifdef EDITOR_ENABLE_GUI_TESTS
    bool testNoLaunch = false;
    std::string testPauseAt;
    int testLaunchRequests = 0;
    int testUpdateRequests = 0;
    std::vector<std::string> testUpdatePaths;
    int testCommitRequests = 0;
    std::vector<std::string> testCommitPaths;
    std::string testCommitTooltip;
#endif
};
bool canRequestDirectorySvn(Application&);
void requestSvnUpdate(Application&, WorkspaceState&, bool all = false);
void requestSvnCommit(Application&, WorkspaceState&);
bool canRequestSvn(Application&, WorkspaceState&, bool all);
void requestSvn(Application&, WorkspaceState&, bool all);
void stopSvn(Application&);
void pollSvn(Application&);
void drawSvn(Application&, WorkspaceState&);
}
