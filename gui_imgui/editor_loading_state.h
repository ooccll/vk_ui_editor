#pragma once
#include <cstdint>
#include <string>

namespace editor {
struct WorkspaceLoadingState {
    uint64_t generation = 0, resourceGeneration = 0;
    uint64_t synchronousRenders = 0;
    std::string status = "idle", error;
    bool requested = false, speculative = false;
    double requestedAt = 0, switchRequestedAt = 0;
    bool feedbackRecorded = false, visibleRecorded = false;
};
}
