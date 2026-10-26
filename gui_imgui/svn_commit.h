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
// May schedule selected unversioned files/parents for addition; never commits.
std::vector<CommitGroup> prepare(const Tools&, const Candidates&, std::vector<std::string>& log,
                                 const Progress& progress = {});
// The user completes or cancels the commit in TortoiseSVN.
void launch(const Tools&, const std::vector<CommitGroup>&);
std::string pathKey(const fs::path&);
}
