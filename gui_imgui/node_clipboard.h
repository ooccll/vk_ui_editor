#pragma once
#include "prefab_edit.h"
#include <optional>

namespace inspector {

// All views and processes share the on-disk store. Clearing history deliberately keeps latest.
class NodeClipboard {
public:
    void setPath(const std::string& path) { path_ = path; }
    std::string path() const;
    std::string refresh();
    std::string store(NodeSnapshot snapshot);
    std::string storeBatch(const std::vector<NodeSnapshot>& snapshots);
    std::string clear();
    const std::vector<NodeSnapshot>& entries() const { return entries_; }
    const std::optional<NodeSnapshot>& latest() const { return latest_; }
    const std::vector<NodeSnapshot>& latestBatch() const { return latestBatch_; }
private:
    std::string path_;
    std::vector<NodeSnapshot> entries_;
    std::optional<NodeSnapshot> latest_;
    std::vector<NodeSnapshot> latestBatch_;
    std::string transact(const std::vector<NodeSnapshot>* snapshots, bool clearHistory);
};

} // namespace inspector
