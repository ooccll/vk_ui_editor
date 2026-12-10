#include "editor_context.h"
#include "editor_log.h"
#include "editor_workspace.h"
#include "editor_playback.h"

namespace editor {
namespace {
void preloadVisibleSfx(Application& app, WorkspaceState& st) {
    if (app.session.sfxEngines.empty() || !app.session.sfxBackgroundStarted || !st.workspaceReady || !st.editDocument) return;
    std::string context = std::to_string(st.workspaceId) + ":" + st.currentAbs + ":" +
        st.playback.sfxRoot + ":" + app.session.explicitSfxRoot + ":" +
        std::to_string(st.editDocument->revision) + ":" + std::to_string(st.selection.selectedNodeId) +
        (st.panels.inspectorUi.pssPicker().isOpen() ? ":picker" : ":canvas");
    for (int id : st.selection.hiddenNodes) context += ":h" + std::to_string(id);
    for (int id : st.selection.forcedVisibleNodes) context += ":v" + std::to_string(id);
    if (context != app.session.sfxPreloadContext) {
        for (auto& entry : app.session.sfxEngines) entry.second.service->preload({});
        app.session.sfxPreloadContext = std::move(context); app.session.sfxPreloadQueued = false;
    }
    if (app.session.sfxPreloadQueued || st.panels.inspectorUi.pssPicker().isOpen() ||
        st.playback.sfxPlaying || st.playback.sfxRequested || st.playback.sfxPreparePending ||
        !st.preview.previewTree || !st.preview.previewTree->root) return;
    const auto root = resolveSfxRoot(app, st);
    const auto found = app.session.sfxEngines.find(root);
    if (found == app.session.sfxEngines.end() || !found->second.service->engineReady() ||
        found->second.service->state() != pr::SfxPreviewState::ready) return;
    std::vector<pr::SfxFrameRequest> candidates;
    std::set<std::string> paths;
    std::function<void(pr::Node*, double)> visit = [&](pr::Node* node, double opacity) {
        if (!node || candidates.size() == 2 || st.selection.hiddenNodes.count(node->idx) ||
            (!node->active && !st.selection.forcedVisibleNodes.count(node->idx))) return;
        opacity *= std::clamp(node->opacity / 255.0, 0.0, 1.0);
        if (opacity <= .002) return;
        auto* component = node->getEnabledComponent("cc.SFX");
        // Only nearby, actually visible candidates; never force a hidden subtree or scan assets.
        if (component && node->idx != st.selection.selectedNodeId &&
            node->worldAnchorX >= -256 && node->worldAnchorX <= st.preview.imgW + 256 &&
            node->worldAnchorY >= -256 && node->worldAnchorY <= st.preview.imgH + 256) {
            const auto& data = component->json();
            const auto path = pr::strOr(pr::member(data, "pssPath"), "");
            if (!path.empty() && !pr::truthy(pr::member(data, "isPerspective")) && paths.insert(path).second) {
                pr::SfxFrameRequest request;
                request.operation = "prepare"; request.clientRoot = root; request.pssPath = path;
                request.workspace = st.workspaceId; request.node = node->idx;
                request.width = request.height = 512; request.anchorX = request.anchorY = 256;
                candidates.push_back(std::move(request));
            }
        }
        for (auto* child : node->children) visit(child, opacity);
    };
    visit(st.preview.previewTree->root, 1.0);
    found->second.service->preload(candidates);
    app.session.sfxPreloadQueued = true;
}
}

std::string normalizeSfxRoot(const std::string& root) {
    std::error_code ec;
    auto path = std::filesystem::weakly_canonical(u8path(root), ec);
    if (ec) path = std::filesystem::absolute(u8path(root), ec).lexically_normal();
    auto wide = path.wstring();
    if (!wide.empty()) CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
    return std::filesystem::path(wide).u8string();
}

std::string resolveSfxRoot(Application& app, const WorkspaceState& st) {
    if (st.playback.sfxRootOverride && !st.playback.sfxRoot.empty()) return normalizeSfxRoot(st.playback.sfxRoot);
    if (app.sessionReady && !app.session.explicitSfxRoot.empty()) return normalizeSfxRoot(app.session.explicitSfxRoot);
    const auto context = documentContextPath(st);
    const auto derived = pr::detectSfxRootFromPrefab(context.empty() ? st.prefabRoot : context);
    if (!derived.empty()) return normalizeSfxRoot(derived);
    if (app.sessionReady && !app.session.lastSfxRoot.empty()) return normalizeSfxRoot(app.session.lastSfxRoot);
    return normalizeSfxRoot("G:/HD/sword3-products/client");
}

std::shared_ptr<pr::SfxPreview> sessionSfxEngine(Application& app, const std::string& root) {
    auto& entry = app.session.sfxEngines[normalizeSfxRoot(root)];
    if (!entry.service) {
        entry.service = std::make_shared<pr::SfxPreview>();
        pr::SfxFrameRequest r; r.clientRoot = normalizeSfxRoot(root); r.operation = "warmup";
        entry.service->request(r);
    }
    return entry.service;
}

static void resetSfxFrame(WorkspaceState& st, bool cancelWork) {
    if (st.playback.sfxWasRequested || !st.playback.sfxFrame.empty()) st.playback.sfxPixelsDirty = true;
    ++st.playback.sfxGeneration;
    if (cancelWork && st.playback.sfxService) st.playback.sfxService->cancel(st.workspaceId, st.playback.sfxGeneration);
    st.playback.sfxFrame = pr::Image();
    st.playback.sfxRequestKey.clear();
}

void invalidateSfxPreview(WorkspaceState& st) {
    resetSfxFrame(st, true);
    st.playback.sfxPrepared = false;
    st.playback.sfxPreparePending = false;
}

void updateSfxPlaybackRequest(WorkspaceState& st) {
    auto& playback = st.playback;
    playback.sfxRequestDirty = false;
    const bool restart = playback.sfxRetry;
    const bool stopping = playback.sfxWasRequested && !playback.sfxRequested;
    if (stopping || restart) {
        // 归零和重播改变采样帧，同一素材仍然就绪。
        resetSfxFrame(st, !restart);
        playback.sfxPreparePending = stopping && !playback.sfxPrepared;
        playback.sfxBackendError.clear();
        playback.sfxBackendWarnings.clear();
        playback.sfxWarnings.clear();
        playback.sfxRetry = false;
    }
    if (playback.sfxRequested != playback.sfxWasRequested) playback.sfxPixelsDirty = true;
    playback.sfxWasRequested = playback.sfxRequested;
    auto& request = playback.sfxCandidate;
    request.generation = playback.sfxGeneration; // 选中后预热与后续回图使用同一代。
    if (!playback.sfxRequested || playback.sfxSelectedId < 0 || request.node != playback.sfxSelectedId ||
        playback.sfxRoot.empty() || !playback.sfxService || !playback.sfxBackendError.empty() ||
        st.panels.inspectorUi.pssPicker().isOpen()) return;
    request.time = playback.sfxNodeTimes[playback.sfxSelectedId];
    const std::string key = pr::sfxRequestJson(request).dump();
    if (key == playback.sfxRequestKey) return;
    if (restart && playback.sfxService->state() == pr::SfxPreviewState::failed) playback.sfxService->retry(request);
    else playback.sfxService->request(request);
    playback.sfxPreparePending = false;
    playback.sfxRequestKey = key;
}

static void publishSfxBackendWarnings(WorkspaceState& st) {
    auto& playback = st.playback;
    playback.sfxWarnings = playback.sfxBackendWarnings;
    if (!playback.sfxBackendError.empty()) playback.sfxWarnings.push_back(playback.sfxBackendError);
    for (const auto& warning : playback.sfxWarnings) {
        if (playback.sfxLoggedWarnings.insert(warning).second) logLine(st, "[特效] " + warning);
    }
}

bool selectedSfxReferenceRect(const WorkspaceState& st, ImVec4& rect) {
    if (st.playback.sfxPlaying || !st.preview.previewTree || st.playback.sfxReferenceBounds.size() != 4 ||
        st.playback.sfxBoundsNode != st.selection.selectedNodeId || st.playback.sfxBoundsDocument != st.currentAbs ||
        st.playback.sfxBoundsRoot != st.playback.sfxCandidate.clientRoot || st.playback.sfxBoundsPath != st.playback.sfxCandidate.pssPath) return false;
    const auto it = st.preview.previewTree->byIdx.find(st.selection.selectedNodeId);
    if (it == st.preview.previewTree->byIdx.end() || !it->second->getEnabledComponent("cc.SFX")) return false;
    const auto& node = *it->second;
    const auto [originX, originY] = pr::sfxWorldOrigin(node);
    const double angle = node.worldRotationZ * 3.14159265358979323846 / 180.0;
    const double c = std::cos(angle), s = std::sin(angle);
    double left = INFINITY, top = INFINITY, right = -INFINITY, bottom = -INFINITY;
    for (int i = 0; i < 4; ++i) {
        const double x = st.playback.sfxReferenceBounds[(i & 1) ? 2 : 0] * node.worldScaleX;
        const double y = st.playback.sfxReferenceBounds[(i & 2) ? 3 : 1] * node.worldScaleY;
        const double px = originX + x*c - y*s;
        const double py = st.preview.imgH - (originY + x*s + y*c);
        left = std::min(left, px); right = std::max(right, px);
        top = std::min(top, py); bottom = std::max(bottom, py);
    }
    if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) || !std::isfinite(bottom)) return false;
    rect = ImVec4(float(left), float(top), float(right), float(bottom));
    return true;
}

static void requestSfxPreparation(WorkspaceState& st, bool retry) {
    auto& playback = st.playback;
    auto request = playback.sfxCandidate;
    request.operation = "prepare";
    request.generation = playback.sfxGeneration;
    playback.sfxPreparePending = false;
    if (retry && playback.sfxService->state() == pr::SfxPreviewState::failed)
        playback.sfxService->retry(request);
    else
        playback.sfxService->request(request);
}

void retrySfxPreparation(WorkspaceState& st) {
    auto& playback = st.playback;
    if (!playback.sfxService || playback.sfxCandidate.pssPath.empty() ||
        playback.sfxCandidate.node != st.selection.selectedNodeId) return;
    resetSfxFrame(st, false);
    playback.sfxPlaying = playback.sfxRequested = playback.sfxWasRequested = playback.sfxRetry = false;
    playback.sfxPrepared = false;
    playback.sfxBackendError.clear();
    playback.sfxBackendWarnings.clear();
    playback.sfxWarnings.clear();
    requestSfxPreparation(st, true);
}

static void preparePendingSfx(Application& app, WorkspaceState& selected) {
    auto& playback = selected.playback;
    if (selected.panels.inspectorUi.pssPicker().isOpen() || !playback.sfxPreparePending ||
        playback.sfxRequested || playback.sfxSelectedId < 0 || playback.sfxCandidate.node != playback.sfxSelectedId ||
        playback.sfxCandidate.pssPath.empty() || playback.sfxCandidate.clientRoot.empty()) return;
    playback.sfxService = sessionSfxEngine(app, playback.sfxCandidate.clientRoot);
    requestSfxPreparation(selected, false);
}

void startBackgroundSfx(Application& app, WorkspaceState& selected) {
    app.session.sfxBackgroundStarted = true;
    if (!selected.hdProject) sessionSfxEngine(app, resolveSfxRoot(app, selected));
    // 隐藏窗口期间发布的分页尚未绑定特效服务，首帧后立即接上并预热。
    bindPreparedPlayback(app, selected);
    preparePendingSfx(app, selected);
    if (!selected.hdProject || selected.playback.sfxDevForceAll) selected.preview.previewInvalidated = true;
}

void prepareStaticAnimationMetadata(WorkspaceState& st, const std::string& prefabPath, int selectedNode) {
    auto& playback = st.playback;
    playback.animationNode = selectedNode;
    const auto refs = animationClipRefs(st.editDocument->doc.arr, selectedNode, st.hdProject);
    playback.animationClipListKey = animationClipListKey(refs);
    rebuildAnimationClipList(st, prefabPath, refs);
    playback.animationNodeTimes[selectedNode] = 0;
}

void prepareStaticPlaybackMetadata(WorkspaceState& st, const std::string& prefabPath, int selectedNode) {
    prepareStaticAnimationMetadata(st, prefabPath, selectedNode);
    auto& playback = st.playback;
    playback.sfxLastSelected = selectedNode;
    playback.sfxOwnerDocument = prefabPath;
    if (!st.preview.previewTree) return;
    auto found = st.preview.previewTree->byIdx.find(selectedNode);
    auto* node = found == st.preview.previewTree->byIdx.end() ? nullptr : found->second;
    auto* component = node ? node->getEnabledComponent("cc.SFX") : nullptr;
    playback.sfxEnabled = component != nullptr;
    playback.sfxSelectedId = playback.sfxOwnerNode = component ? selectedNode : -1;
    if (!component) return;
    const auto& data = component->json();
    playback.sfxLoop = pr::member(data, "loop").is_null() || pr::truthy(pr::member(data, "loop"));
    playback.sfxRoot = pr::detectSfxRootFromPrefab(prefabPath);
    if (!playback.sfxRoot.empty()) playback.sfxRoot = normalizeSfxRoot(playback.sfxRoot);
    playback.sfxRootAbs = prefabPath;
    auto& request = playback.sfxCandidate;
    request.pssPath = pr::strOr(pr::member(data, "pssPath"), "");
    request.width = st.preview.imgW; request.height = st.preview.imgH;
    std::tie(request.anchorX, request.anchorY) = pr::sfxWorldOrigin(*node);
    request.scaleX = node->worldScaleX; request.scaleY = node->worldScaleY;
    request.rotation = node->worldRotationZ; request.opacity = node->opacity;
    for (pr::Node* parent = node->parent; parent; parent = parent->parent) request.opacity *= parent->opacity / 255.0;
    request.red = node->colorR; request.green = node->colorG; request.blue = node->colorB;
    request.z = pr::numOr(pr::member(data, "z"), .5);
    request.perspective = pr::truthy(pr::member(data, "isPerspective")); request.loop = playback.sfxLoop;
    request.workspace = st.workspaceId; request.node = selectedNode;
}

void bindPreparedPlayback(Application& app, WorkspaceState& st, bool prepareImmediately) {
    auto& playback = st.playback;
    if (!st.workspaceReady || st.workspaceId != app.session.activeId || !app.session.sfxBackgroundStarted ||
        playback.sfxService || !playback.sfxEnabled || playback.sfxCandidate.pssPath.empty() ||
        playback.sfxCandidate.node != st.selection.selectedNodeId || playback.sfxOwnerDocument != st.currentAbs) return;
    if (playback.sfxRootOverride && !playback.sfxRoot.empty()) playback.sfxRoot = normalizeSfxRoot(playback.sfxRoot);
    else if (!app.session.explicitSfxRoot.empty()) playback.sfxRoot = normalizeSfxRoot(app.session.explicitSfxRoot);
    else if (playback.sfxRoot.empty()) playback.sfxRoot = normalizeSfxRoot(
        app.session.lastSfxRoot.empty() ? "G:/HD/sword3-products/client" : app.session.lastSfxRoot);
    auto& request = playback.sfxCandidate;
    request.clientRoot = playback.sfxRoot;
    auto identity = pr::sfxRequestJson(request); identity.erase("time"); identity.erase("generation");
    playback.sfxIdentityKey = identity.dump();
    ++playback.sfxGeneration; request.generation = playback.sfxGeneration;
    playback.sfxService = sessionSfxEngine(app, request.clientRoot);
    playback.sfxPreparePending = true; playback.sfxPrepareAt = GetTickCount64() + 150;
    if (prepareImmediately) preparePendingSfx(app, st);
}

std::vector<std::string> animationClipRefs(const ordered_json& prefab, int nodeId, bool dxProject) {
    std::vector<std::string> refs;
    if (nodeId < 0 || nodeId >= static_cast<int>(prefab.size()) || !prefab[nodeId].is_object()) return refs;
    for (const int componentId : compIds(prefab, nodeId)) {
        if (componentId < 0 || componentId >= static_cast<int>(prefab.size())) continue;
        const std::string type = prefab[componentId].value("__type__", "");
        if (type != "cc.Animation" && (dxProject || type != "cc.SkeletonAnimation")) continue;
        const auto clips = prefab[componentId].value("_clips", ordered_json::array());
        if (dxProject) {
            const auto& defaultClip = pr::member(prefab[componentId], "_defaultClip");
            const auto uuid = pr::strOr(pr::member(defaultClip, "__uuid__"), "");
            if (!uuid.empty() && (!clips.is_array() || std::find(clips.begin(), clips.end(), defaultClip) == clips.end()))
                refs.push_back(uuid);
        }
        if (!clips.is_array()) continue;
        for (const auto& value : clips) {
            if (!value.is_object()) { refs.emplace_back(); continue; }
            refs.push_back(value.value("__uuid__", ""));
        }
    }
    return refs;
}

std::string animationClipListKey(const std::vector<std::string>& refs) {
    std::string key;
    for (const auto& ref : refs) {
        key += std::to_string(ref.size());
        key.push_back(':');
        key += ref;
        key.push_back('|');
    }
    return key;
}

void rebuildAnimationClipList(WorkspaceState& st, const std::string& prefabPath,
                              const std::vector<std::string>& refs) {
    st.playback.animationClips.clear();
    st.playback.animationClips.reserve(refs.size());
    std::map<std::string, std::string> clipFiles;
    if (st.hdProject && !refs.empty() && st.preview.visualProbeIndex) {
        for (const auto& ref : refs) clipFiles.emplace(ref, "");
        for (const auto& asset : st.preview.visualProbeIndex->dxChoices()) {
            if (asset.type != "cc.AnimationClip") continue;
            const auto wanted = clipFiles.find(asset.uuid);
            if (wanted != clipFiles.end()) wanted->second = asset.path;
        }
    }
    for (const auto& ref : refs) {
        AnimationClipEntry entry;
        entry.ref = ref;
        if (ref.empty()) {
            entry.name = "None";
            entry.error = "动画片段引用为空";
            st.playback.animationClips.push_back(std::move(entry));
            continue;
        }
        std::string error;
        const auto& file = clipFiles.empty() ? ref : clipFiles.at(ref);
        if (file.empty()) error = "找不到 AnimationClip: " + ref;
        if (file.empty() || !pr::loadAnimationClip(prefabPath, file, entry.clip, entry.info, error)) {
            entry.name = ref;
            entry.error = error;
        } else {
            entry.name = entry.info.name.empty() ? ref : entry.info.name;
            entry.path = entry.info.path;
            entry.available = entry.info.duration > 0.0 && entry.clip.is_object();
            if (!entry.available) entry.error = "AnimationClip 时长无效";
        }
        st.playback.animationClips.push_back(std::move(entry));
    }
}

AnimationClipEntry* findAnimationClip(WorkspaceState& st, const std::string& ref) {
    for (auto& entry : st.playback.animationClips) if (entry.ref == ref) return &entry;
    return nullptr;
}

void playAnimationClip(WorkspaceState& st, const std::string& ref) {
    AnimationClipEntry* entry = findAnimationClip(st, ref);
    if (entry == nullptr || !entry->available) return;
    st.playback.animationRef = ref;
    st.playback.animationPath = entry->path;
    st.playback.animationError = entry->error;
    st.playback.animationInfo = entry->info;
    st.playback.animationClip = entry->clip;
    st.playback.animationEnabled = true;
    st.playback.animationPlaying = true;
    st.playback.animationLastTick = std::chrono::steady_clock::now();
    st.playback.animationNodeTimes[st.playback.animationNode] = 0.0f;
    st.preview.previewInvalidated = true;
}

void stopAnimationClip(WorkspaceState& st, const std::string& ref) {
    if (st.playback.animationRef != ref) return;
    st.playback.animationPlaying = false;
    st.playback.animationLastTick = std::chrono::steady_clock::now();
    st.playback.animationNodeTimes[st.playback.animationNode] = 0.0f;
    st.preview.previewInvalidated = true;
}

// SFX 播放时钟：对当前选中特效按约 12fps 推进；loop=true 时回绕到 0。
// fixedStep=true 用于 --shot 的定步长脚本帧。
void tickSfxPlayback(Application& app, WorkspaceState& startup, bool fixedStep) {
    WorkspaceState& st = activeWorkspace(app, startup);
    bindPreparedPlayback(app, st);

    const auto now = std::chrono::steady_clock::now();
    // Anchor at the first tick, as before extraction; startup loading time is not playback time.
    if (!app.session.sfxClockStarted) {
        app.session.sfxLastTick = now;
        app.session.sfxClockStarted = true;
    }
    // Dispatch once per GUI tick; shared engines are not owned by a selected node or tab.
    if (app.sessionReady && app.session.sfxBackgroundStarted) {
        for (auto& pair : app.session.sfxEngines) {
            auto& entry = pair.second;
            if (entry.service->engineReady()) app.session.lastSfxRoot = pair.first;
            pr::SfxFrameResult result;
            if (!entry.service->poll(result)) continue;
            auto timing = ordered_json::parse(result.timings.dump());
            timing["operation"] = result.request.operation; timing["elapsedMs"] = result.elapsedMs;
            timing["workspace"] = result.request.workspace; timing["generation"] = result.request.generation; timing["target"] = result.request.target;
            app.session.sfxTimings.push_back(timing);
            if (app.session.sfxTimings.size() > 128) app.session.sfxTimings.erase(app.session.sfxTimings.begin());
            if (result.workerStopped || result.sourceChanged) {
                entry.error = result.error;
                for (auto& owner : app.session.workspaces) {
                    auto& view = *owner;
                    view.panels.inspectorUi.pssPicker().receive(result, entry.service);
                    if (view.playback.sfxService != entry.service) continue;
                    ++view.playback.sfxGeneration;
                    view.playback.sfxPlaying = view.playback.sfxRequested = false;
                    view.playback.sfxWasRequested = view.playback.sfxRetry = false;
                    view.playback.sfxPrepared = view.playback.sfxPreparePending = false;
                    view.playback.sfxFrame = pr::Image();
                    view.playback.sfxRequestKey.clear();
                    view.playback.sfxBackendError = result.error;
                    view.playback.sfxPixelsDirty = true;
                    publishSfxBackendWarnings(view);
                }
                continue;
            }
            if (result.request.operation == "warmup") {
                entry.error = result.error; entry.warmupMs = result.elapsedMs;
            }
            for (auto& owner : app.session.workspaces) {
                auto& target = *owner;
                if(result.request.target != 0) {
                    target.panels.inspectorUi.pssPicker().receive(result,entry.service);
                    continue;
                }
                if (result.request.workspace != target.workspaceId || result.request.generation != target.playback.sfxGeneration ||
                    result.request.node != target.playback.sfxSelectedId || target.playback.sfxService != entry.service) continue;
                if (result.request.operation == "cancel") continue;
                target.playback.sfxLastRequestMs = result.elapsedMs;
                target.playback.sfxBackendError = result.error;
                target.playback.sfxBackendWarnings = std::move(result.warnings);
                publishSfxBackendWarnings(target);
                target.playback.sfxReferenceBounds = result.referenceBounds;
                target.playback.sfxBoundsNode = result.request.node;
                target.playback.sfxBoundsDocument = target.currentAbs;
                target.playback.sfxBoundsRoot = result.request.clientRoot;
                target.playback.sfxBoundsPath = result.request.pssPath;
                target.playback.sfxPrepared = result.error.empty();
                if (result.request.operation == "render" && target.playback.sfxRequested) target.playback.sfxFrame = std::move(result.image);
                if (std::isfinite(result.duration) && result.duration > 0.0) target.playback.sfxDuration = float(result.duration);
                if (!result.error.empty()) target.playback.sfxPlaying = false;
                // Preparation only updates metadata and the canvas reference outline.
                // Pixels change only when a requested render result arrives.
                if (result.request.operation == "render" && target.playback.sfxRequested)
                    target.playback.sfxPixelsDirty = true;
            }
        }
        // Only the active tab may enqueue speculative preparation.
        auto& selected = activeWorkspace(app, st);
        if (selected.playback.sfxPreparePending && GetTickCount64() >= selected.playback.sfxPrepareAt)
            preparePendingSfx(app, selected);
    }
    preloadVisibleSfx(app, activeWorkspace(app, st));
    st.panels.inspectorUi.pssPicker().tick();
    const bool playing = !st.panels.inspectorUi.pssPicker().isOpen() && st.playback.sfxPlaying && st.playback.sfxSelectedId >= 0 && st.editDocument->hasDocument()
        && st.playback.sfxEnabled && !st.playback.sfxRoot.empty();
    const bool awaitingFirstFrame = st.playback.sfxService && st.playback.sfxFrame.empty() && st.playback.sfxBackendError.empty();
    if (playing && !awaitingFirstFrame) {
        constexpr float kSfxFrame = 1.0f / 12.0f;
        bool advance = false;
        if (fixedStep) {
            advance = true;
        } else {
            st.playback.sfxPlayAccum += std::chrono::duration<float>(now - app.session.sfxLastTick).count();
            if (st.playback.sfxPlayAccum >= kSfxFrame) {
                st.playback.sfxPlayAccum = 0.0f;
                advance = true;
            }
        }
        if (advance) {
            float& t = st.playback.sfxNodeTimes[st.playback.sfxSelectedId];
            t += kSfxFrame;
            if (t >= st.playback.sfxDuration) {
                if (st.playback.sfxLoop && st.playback.sfxDuration > 0.0f) {
                    t = std::fmod(t, st.playback.sfxDuration);
                } else {
                    t = st.playback.sfxDuration;
                    st.playback.sfxPlaying = false;   // 播完停住
                }
            }
            st.playback.sfxRequestDirty = true;
        }
    }
    app.session.sfxLastTick = now;
}

// AnimationClip 播放时钟：时间推进后只让当前工作区重新采样并重绘，源 Prefab
// 文档保持不变。固定步长用于 --shot，真实时间用于交互式 GUI。
void tickAnimationPlayback(Application& app, WorkspaceState& startup, bool fixedStep) {
    WorkspaceState& st = activeWorkspace(app, startup);
    auto& lastTick = st.playback.animationLastTick;
    const auto now = std::chrono::steady_clock::now();
    // Keep the clock anchored while stopped. Otherwise a later replay would
    // consume the whole idle interval as one giant frame and finish at once.
    if (!st.playback.animationPlaying || !st.playback.animationEnabled || st.playback.animationNode < 0 ||
        st.playback.animationInfo.duration <= 0.0) {
        lastTick = now;
        return;
    }
    const float step = fixedStep ? static_cast<float>(1.0 / std::max(1.0, st.playback.animationInfo.sample))
                                 : std::chrono::duration<float>(now - lastTick).count();
    if (step <= 0.0f) { lastTick = now; return; }
    float& time = st.playback.animationNodeTimes[st.playback.animationNode];
    time += step;
    const float duration = static_cast<float>(st.playback.animationInfo.duration);
    const float playbackDuration = duration / static_cast<float>(std::max(0.0001, st.playback.animationInfo.speed));
    if (playbackDuration > 0.0f && time >= playbackDuration) {
        time = playbackDuration;
        st.playback.animationPlaying = false;
    }
    st.preview.previewInvalidated = true;
    lastTick = now;
}
}
