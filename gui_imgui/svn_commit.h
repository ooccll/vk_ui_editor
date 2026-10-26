#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace svn_commit {
namespace fs = std::filesystem;
using Progress = std::function<void(const std::string&)>;
struct Candidates {
    std::vector<fs::path> files, directories;
    std::vector<std::string> log;
};
struct CommitGroup {
    std::string repository;
    std::vector<fs::path> paths;
    std::string message;
};
struct Tools { fs::path svn, tortoise; unsigned timeoutMs = 180000; };
// These functions throw UTF-8 runtime_error messages. Collection never modifies files.
Candidates collect(const std::vector<fs::path>& prefabs, const Progress& progress = {});
Tools findTools();
// May schedule selected unversioned files/parents for addition; never commits.
std::vector<CommitGroup> prepare(const Tools&, const Candidates&, std::vector<std::string>& log,
                                 const Progress& progress = {});
// The user completes or cancels the commit in TortoiseSVN.
void launch(const Tools&, const std::vector<CommitGroup>&);
std::string pathKey(const fs::path&);
}
