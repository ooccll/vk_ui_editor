#pragma once
#include <cstdint>

namespace inspector {
class EditDocument;
struct NodeDragPayload {
    uint64_t workspace = 0;
    const EditDocument* document = nullptr;
    uint64_t token = 0;
    int node = -1;
    uint64_t batch = 0;
};
inline constexpr const char* kNodeDragType = "PREFAB_TREE_NODE";
} // namespace inspector
