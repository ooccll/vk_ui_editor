#include "atlas_jobs.h"
#include "svn_commit.h"
#include <algorithm>
#include <array>
#include <map>
#include <windows.h>

namespace atlas {
namespace {
std::string key(const fs::path& path) { return svn_commit::pathKey(path); }
std::string pathText(const fs::path& path) { return path.u8string(); }
void cancelled(const std::atomic<bool>& cancel) { if (cancel.load()) throw std::runtime_error("已取消变更检查"); }
bool png(const fs::path& path) {
    auto extension = path.extension().wstring();
    if (!extension.empty()) CharLowerBuffW(extension.data(), DWORD(extension.size()));
    return extension == L".png";
}
std::array<fs::path, 4> textureFiles(const fs::path& path) {
    auto ktx = path; ktx.replace_extension(".ktx");
    return {path, ktx, u8path(path.u8string() + ".meta"), u8path(ktx.u8string() + ".meta")};
}
bool blockedTextureStatus(const svn_commit::FileStatus& status) {
    return status.treeConflict || status.props == "conflicted" || status.item == "conflicted" ||
        status.item == "obstructed" || status.item == "deleted" || status.item == "incomplete";
}
}
ordered_json textureChanges(const std::string& projectRoot, const std::string& directory,
                            const std::shared_ptr<std::atomic<bool>>& cancel) {
    ordered_json result{{"ok", false}, {"files", ordered_json::array()}, {"errors", ordered_json::array()},
        {"warnings", ordered_json::array()}, {"skipped", 0}, {"scanned", 0}, {"mode", "svn"}};
    try {
        if (!isTextureDirectory(projectRoot, directory)) throw std::runtime_error("目标目录不在当前工程 Texture 根目录内");
        cancelled(*cancel);
        std::map<std::string, svn_commit::FileStatus> statuses;
        bool useSvn = true;
        try {
            svn_commit::Tools tools; tools.cancel = cancel; tools.svn = svn_commit::findSvn();
            for (const auto& status : svn_commit::directoryStatus(tools, u8path(directory)))
                statuses.emplace(key(status.path), status);
        } catch (const std::exception& e) {
            cancelled(*cancel); useSvn = false; result["mode"] = "records";
            result["warnings"].push_back(std::string("SVN 不可用，已采用本地转换记录（无记录的图片需要转换）：") + e.what());
        }
        const auto rootStatus = statuses.find(key(u8path(directory)));
        if (useSvn && rootStatus != statuses.end() && blockedTextureStatus(rootStatus->second))
            throw std::runtime_error("当前目录存在 SVN 冲突、阻塞或计划删除，请先处理：" + directory);
        std::vector<fs::path> inputs;
        for (const auto& entry : fs::directory_iterator(u8path(directory))) {
            cancelled(*cancel);
            if (entry.is_regular_file() && png(entry.path())) inputs.push_back(entry.path());
        }
        std::sort(inputs.begin(), inputs.end());
        result["scanned"] = inputs.size();
        for (const auto& input : inputs) {
            cancelled(*cancel);
            bool changed = false, blocked = false;
            for (const auto& file : textureFiles(input)) {
                const auto found = statuses.find(key(file));
                if (useSvn && found != statuses.end() && blockedTextureStatus(found->second)) {
                    result["errors"].push_back("跳过 SVN 冲突、阻塞或计划删除的资源组：" + pathText(file));
                    blocked = true; break;
                }
                if (!fs::is_regular_file(file)) changed = true;
                if (useSvn && (found == statuses.end() || found->second.item != "normal" ||
                    (found->second.props != "normal" && found->second.props != "none"))) changed = true;
            }
            if (blocked) continue;
            if (!useSvn) changed = !textureConversionMatches(projectRoot, pathText(input), *cancel);
            if (changed) result["files"].push_back(pathText(input));
            else result["skipped"] = result["skipped"].get<int>() + 1;
        }
        result["ok"] = true;
    } catch (const std::exception& e) { result["error"] = e.what(); result["cancelled"] = cancel->load(); }
    return result;
}
}
