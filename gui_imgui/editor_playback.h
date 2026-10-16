#pragma once
#include "editor_types.h"
namespace editor {
std::string normalizeSfxRoot(const std::string& root);
std::string resolveSfxRoot(Application& app, const WorkspaceState& st);
std::shared_ptr<pr::SfxPreview> sessionSfxEngine(Application& app, const std::string& root);
void invalidateSfxPreview(WorkspaceState& st, bool cancelWork = true);
bool selectedSfxReferenceRect(const WorkspaceState& st, ImVec4& rect);
void startBackgroundSfx(Application& app, WorkspaceState& selected);
std::vector<std::string> animationClipRefs(const ordered_json& prefab, int nodeId);
std::string animationClipListKey(const std::vector<std::string>& refs);
void rebuildAnimationClipList(WorkspaceState& st, const std::string& prefabPath,
                              const std::vector<std::string>& refs);
AnimationClipEntry* findAnimationClip(WorkspaceState& st, const std::string& ref);
void playAnimationClip(WorkspaceState& st, const std::string& ref);
void stopAnimationClip(WorkspaceState& st, const std::string& ref);
void tickSfxPlayback(Application& app, WorkspaceState& startup, bool fixedStep);
void tickAnimationPlayback(Application& app, WorkspaceState& startup, bool fixedStep);
}
