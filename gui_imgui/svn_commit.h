#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#include <atomic>
#include <memory>
#include <stdexcept>

namespace svn_commit {
namespace fs = std::filesystem;
using Progress = std::function<void(const std::string&)>;
using Cancellation = std::shared_ptr<std::atomic<bool>>;
struct Cancelled : std::runtime_error { Cancelled() : std::runtime_error("已停止") {} };
inline void checkCancelled(const Cancellation& cancel) {
    if (cancel && cancel->load()) throw Cancelled();
}
struct Candidates {
    std::vector<fs::path> files, directories;
    std::vector<std::string> log;
};
struct CommitGroup {
    std::string repository;
    std::vector<fs::path> paths;
    std::string message;
};
struct Tools {
    fs::path svn, tortoise;
    unsigned timeoutMs = 180000;
    Cancellation cancel;
    // Task-local failure signal. Kept separate from the user's Stop request.
    Cancellation abort;
};
// These functions throw UTF-8 runtime_error messages. Collection never modifies files.
Candidates collect(const std::vector<fs::path>& prefabs, const Progress& progress = {}, const Cancellation& cancel = {});
Tools findTools();
// Read-only local status. Does not require TortoiseProc or contact the server.
fs::path findSvn();
struct FileStatus {
    fs::path path;
    std::string item, props;
    bool treeConflict = false;
};
std::vector<FileStatus> directoryStatus(const Tools&, const fs::path& directory);
// TortoiseProc-only lookup for actions that do not need svn.exe.
fs::path findTortoise();
// Five game-relative update directories, in the same order as Cocos SVN/Update.
std::vector<fs::path> updateTargets(const fs::path& gameRoot, bool dx = false);
// Ten directories and modules.json, in the same order as Cocos SVN/Commit.
std::vector<fs::path> commitTargets(const fs::path& gameRoot, bool dx = false);
// May schedule selected unversioned files/parents for addition; never commits.
std::vector<CommitGroup> prepare(const Tools&, const Candidates&, std::vector<std::string>& log,
                                 const Progress& progress = {});
// The user completes or cancels the commit in TortoiseSVN.
void launch(const Tools&, const std::vector<CommitGroup>&);
// Opens the TortoiseSVN update dialog and returns immediately.
void launchUpdate(const Tools&, const std::vector<fs::path>& targets);
// Opens Cocos-style Commit with an empty message; no collection or SVN Add.
void launchDirectoryCommit(const Tools&, const std::vector<fs::path>& targets);
std::string pathKey(const fs::path&);
}
