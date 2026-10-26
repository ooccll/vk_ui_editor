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
    bool ok = false;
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
    std::shared_ptr<SvnProgress> progress = std::make_shared<SvnProgress>();
    std::future<SvnResult> pending;
    SvnResult result;
#ifdef EDITOR_ENABLE_GUI_TESTS
    bool testNoLaunch = false;
#endif
};
bool canRequestSvn(Application&, WorkspaceState&, bool all);
void requestSvn(Application&, WorkspaceState&, bool all);
void pollSvn(Application&);
void drawSvn(Application&, WorkspaceState&);
}
