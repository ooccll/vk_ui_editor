#pragma once
#include <cstdint>
#include <set>
#include <string>

namespace editor {
enum class WorkspaceLoadPhase { Queued, Document, Directory, AssetIndex, Layout, Resources, Pixels, Uploading };

struct WorkspaceLoadingState {
    uint64_t generation = 0, resourceGeneration = 0, resourceRevision = 0;
    uint64_t synchronousRenders = 0;
    std::string status = "idle", error;
    std::string previewPath;
    bool keepDisplayedFrame = false; // Same-document replacement after background resource validation.
    // 仅 GUI 线程记录本次加载入队后发布的 DX 贴图变动。
    std::set<std::string> pendingTextureChanges;
    WorkspaceLoadPhase phase = WorkspaceLoadPhase::Queued;
    bool requested = false, speculative = false;
    bool startupRestore = false; // 资源变化导致重新排队时也保留启动恢复语义。
    bool retryWithCheckedAssets = false;
    double requestedAt = 0, switchRequestedAt = 0;
    bool feedbackRecorded = false, visibleRecorded = false;
};
}
