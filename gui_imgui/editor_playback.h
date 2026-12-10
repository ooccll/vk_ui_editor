#pragma once
#include "editor_types.h"
namespace editor {
std::string normalizeSfxRoot(const std::string& root);
std::string resolveSfxRoot(Application& app, const WorkspaceState& st);
std::shared_ptr<pr::SfxPreview> sessionSfxEngine(Application& app, const std::string& root);
void invalidateSfxPreview(WorkspaceState& st);
void retrySfxPreparation(WorkspaceState& st);
void updateSfxPlaybackRequest(WorkspaceState& st);
bool selectedSfxReferenceRect(const WorkspaceState& st, ImVec4& rect);
void startBackgroundSfx(Application& app, WorkspaceState& selected);
// Worker-owned state only; reads clip metadata without starting native playback.
void prepareStaticPlaybackMetadata(WorkspaceState&, const std::string& prefabPath, int selectedNode);
void prepareStaticAnimationMetadata(WorkspaceState&, const std::string& prefabPath, int selectedNode);
// UI thread; connects prepared SFX metadata only for the active ready workspace.
void bindPreparedPlayback(Application&, WorkspaceState&, bool prepareImmediately = false);
std::vector<std::string> animationClipRefs(const ordered_json& prefab, int nodeId, bool dxProject);
std::string animationClipListKey(const std::vector<std::string>& refs);
void rebuildAnimationClipList(WorkspaceState& st, const std::string& prefabPath,
                              const std::vector<std::string>& refs);
AnimationClipEntry* findAnimationClip(WorkspaceState& st, const std::string& ref);
void playAnimationClip(WorkspaceState& st, const std::string& ref);
void stopAnimationClip(WorkspaceState& st, const std::string& ref);
void tickSfxPlayback(Application& app, WorkspaceState& startup, bool fixedStep);
void tickAnimationPlayback(Application& app, WorkspaceState& startup, bool fixedStep);
}
