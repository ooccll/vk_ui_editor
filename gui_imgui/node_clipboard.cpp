#include "node_clipboard.h"
#include "cocos_clipboard.h"
#include <algorithm>
#include <stdexcept>
#include <windows.h>

namespace inspector {
namespace {
class HistoryLock {
public:
    explicit HistoryLock(const fs::path& path) {
        auto lockPath = path; lockPath += ".lock";
        handle_ = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) throw std::runtime_error("无法打开复制历史锁：Win32 " + std::to_string(GetLastError()));
        const auto started = GetTickCount64();
        while (!LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &overlap_)) {
            const auto error = GetLastError();
            if (error != ERROR_LOCK_VIOLATION || GetTickCount64() - started >= 2000) {
                CloseHandle(handle_); handle_ = INVALID_HANDLE_VALUE;
                throw std::runtime_error("复制历史暂时无法访问：Win32 " + std::to_string(error));
            }
            Sleep(10);
        }
    }
    ~HistoryLock() {
        if (handle_ != INVALID_HANDLE_VALUE) { UnlockFileEx(handle_, 0, 1, 0, &overlap_); CloseHandle(handle_); }
    }
    HistoryLock(const HistoryLock&) = delete;
    HistoryLock& operator=(const HistoryLock&) = delete;
private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    OVERLAPPED overlap_{};
};
std::string pathKey(const std::string& source) {
    std::error_code ec;
    auto normalized = fs::weakly_canonical(u8path(source), ec);
    if (ec) normalized = fs::absolute(u8path(source), ec).lexically_normal();
    // Windows path comparison is case-insensitive, including non-ASCII letters.
    auto wide = normalized.generic_wstring();
    if (!wide.empty()) CharLowerBuffW(wide.data(), DWORD(wide.size()));
    return fs::path(wide).generic_u8string();
}
bool sameSource(const NodeSnapshot& a, const NodeSnapshot& b) {
    return a.sourceNode == b.sourceNode && pathKey(a.sourcePath) == pathKey(b.sourcePath);
}
ordered_json encode(const NodeSnapshot& entry) {
    return {{"entryId", entry.entryId}, {"sourcePath", entry.sourcePath}, {"sourceNode", entry.sourceNode},
        {"sourceNodePath", entry.sourceNodePath}, {"nodeName", entry.nodeName}, {"copiedAt", entry.copiedAt}, {"objects", entry.objects}};
}
NodeSnapshot decode(const ordered_json& value) {
    NodeSnapshot entry;
    entry.entryId = value.at("entryId").get<std::string>();
    entry.sourcePath = value.at("sourcePath").get<std::string>();
    entry.sourceNode = value.at("sourceNode").get<int>();
    entry.sourceNodePath = value.at("sourceNodePath").get<std::string>();
    entry.nodeName = value.at("nodeName").get<std::string>();
    entry.copiedAt = value.at("copiedAt").get<std::string>();
    entry.objects = value.at("objects");
    const auto error = validateNodeSnapshot(entry);
    if (!error.empty() || entry.entryId.empty() || entry.sourcePath.empty() || entry.sourceNode < 0)
        throw std::runtime_error(error.empty() ? "复制历史条目无效" : error);
    return entry;
}
}

std::string NodeClipboard::path() const {
    if (!path_.empty()) return path_;
    const DWORD length = GetEnvironmentVariableW(L"PREFAB_PREVIEW_NODE_CLIPBOARD_FILE", nullptr, 0);
    if (length > 1) {
        std::wstring configured(length, L'\0');
        const DWORD got = GetEnvironmentVariableW(L"PREFAB_PREVIEW_NODE_CLIPBOARD_FILE", configured.data(), length);
        if (got > 0 && got < length) { configured.resize(got); return fs::path(configured).u8string(); }
    }
    const auto directory = userDataDir();
    if (directory.empty()) throw std::runtime_error("无法定位用户复制历史目录");
    return directory + "/node_clipboard.json";
}
std::string NodeClipboard::refresh() { return transact(nullptr, false); }
std::string NodeClipboard::clear() { return transact(nullptr, true); }
std::string NodeClipboard::store(NodeSnapshot snapshot) {
    return storeBatch({std::move(snapshot)});
}
std::string NodeClipboard::storeBatch(const std::vector<NodeSnapshot>& snapshots) {
    if (snapshots.empty()) return "没有选中要复制的节点";
    for (const auto& snapshot : snapshots) {
        if (snapshot.sourceNode < 0 || snapshot.sourcePath.empty()) return "复制节点的来源无效";
        const auto error = validateNodeSnapshot(snapshot);
        if (!error.empty()) return error;
    }
    return transact(&snapshots, false);
}
std::string NodeClipboard::transact(const std::vector<NodeSnapshot>* copied, bool clearHistory) {
    try {
        const auto file = u8path(path());
        std::error_code ec;
        if (!file.parent_path().empty()) fs::create_directories(file.parent_path(), ec);
        if (ec) return "无法创建复制历史目录：" + ec.message();
        HistoryLock lock(file);
        std::vector<NodeSnapshot> entries;
        std::optional<NodeSnapshot> latest;
        std::vector<NodeSnapshot> batch;
        bool changed = !fs::exists(file);
        if (!changed) {
            std::string bytes, error;
            if (!readFileBin(file, bytes, error)) return error;
            const auto data = ordered_json::parse(bytes);
            if (data.at("version") != 1 || data.at("legacyImported") != true || !data.at("entries").is_array())
                return "复制历史格式无效或版本不支持";
            if (!data.at("latest").is_null()) latest = decode(data.at("latest"));
            if (data.contains("latestBatch")) {
                if (!data.at("latestBatch").is_array()) return "复制批次格式无效";
                for (const auto& value : data.at("latestBatch")) batch.push_back(decode(value));
                // 老版本程序会重写 latest 并移除扩展字段；缺少字段时按单节点读取。
            } else if (latest) batch.push_back(*latest);
            std::set<std::string> ids;
            for (const auto& value : data.at("entries")) {
                auto entry = decode(value);
                if (!ids.insert(entry.entryId).second) return "复制历史包含重复条目编号";
                entries.push_back(std::move(entry));
            }
        } else {
            // One-time migration: old tools retained only the last pending bridge snapshot.
            const auto legacy = u8path(pr::bridgePayloadPath());
            if (fs::exists(legacy)) {
                std::string bytes, error;
                if (!readFileBin(legacy, bytes, error)) return "旧复制记录读取失败：" + error;
                const auto value = ordered_json::parse(bytes);
                if (value.value("source", "") != "prefab_preview" || value.value("version", 0) != 1)
                    return "旧复制记录格式无效";
                NodeSnapshot entry;
                entry.entryId = genFileId(); entry.sourcePath = value.at("prefabPath").get<std::string>();
                if (!parseIntStrict(value.at("nodeId").get<std::string>(), entry.sourceNode, 0)) return "旧复制记录节点编号无效";
                entry.nodeName = value.value("nodeName", ""); entry.sourceNodePath = entry.nodeName;
                entry.copiedAt = value.value("createdAt", ""); entry.objects = value.at("objects");
                error = validateNodeSnapshot(entry);
                if (!error.empty()) return "旧复制记录无效：" + error;
                latest = entry; entries.push_back(std::move(entry));
                batch.push_back(*latest);
            }
        }
        if (copied) {
            batch.clear();
            for (auto entry : *copied) {
                entry.entryId = latest && sameSource(*latest, entry) ? latest->entryId : genFileId();
                const auto found = std::find_if(entries.begin(), entries.end(), [&](const NodeSnapshot& other) { return sameSource(other, entry); });
                if (found != entries.end()) { entry.entryId = found->entryId; entries.erase(found); }
                batch.push_back(std::move(entry));
            }
            entries.insert(entries.begin(), batch.begin(), batch.end());
            // 多节点批次不伪装成单节点，旧版本也不会只粘贴其中一项。
            latest = batch.size() == 1 ? std::optional<NodeSnapshot>(batch.front()) : std::nullopt;
            changed = true;
        }
        if (clearHistory) { entries.clear(); changed = true; }
        if (changed) {
            auto list = ordered_json::array();
            for (const auto& entry : entries) list.push_back(encode(entry));
            auto encodedBatch = ordered_json::array();
            for (const auto& entry : batch) encodedBatch.push_back(encode(entry));
            const ordered_json data = {{"version", 1}, {"legacyImported", true},
                {"latest", latest ? encode(*latest) : ordered_json()}, {"latestBatch", std::move(encodedBatch)}, {"entries", std::move(list)}};
            std::string error;
            if (!writeFileAtomic(file, data.dump(), error)) return error;
        }
        entries_ = std::move(entries); latest_ = std::move(latest);
        latestBatch_ = std::move(batch);
        if (copied && latest_) {
            const ordered_json bridge = {{"version", 1}, {"source", "prefab_preview"}, {"prefabPath", latest_->sourcePath},
                {"nodeId", std::to_string(latest_->sourceNode)}, {"nodeName", latest_->nodeName},
                {"createdAt", latest_->copiedAt}, {"objects", latest_->objects}};
            try { pr::writeNodeSubtreeBridgePayload(bridge); }
            catch (const std::exception& e) { return "节点已存入复制历史，但 UI 编辑器桥接写入失败：" + std::string(e.what()); }
        } else if (copied) {
            // 取消待消费的旧单节点桥接，避免外部编辑器粘贴过期节点。
            fs::remove(u8path(pr::bridgePayloadPath()), ec);
            if (ec) return "节点已存入复制历史，但清除旧 UI 编辑器桥接失败：" + ec.message();
        }
        return {};
    } catch (const std::exception& e) {
        // Never overwrite an unreadable store with a stale in-memory list.
        entries_.clear(); latest_.reset(); latestBatch_.clear();
        return "复制历史访问失败：" + std::string(e.what());
    }
}
} // namespace inspector
