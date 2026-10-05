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
    std::string clear();
    const std::vector<NodeSnapshot>& entries() const { return entries_; }
    const std::optional<NodeSnapshot>& latest() const { return latest_; }
private:
    std::string path_;
    std::vector<NodeSnapshot> entries_;
    std::optional<NodeSnapshot> latest_;
    std::string transact(const NodeSnapshot* snapshot, bool clearHistory);
};

} // namespace inspector
