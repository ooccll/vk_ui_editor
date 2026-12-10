#include "atlas_tools.h"
#include "atlas_jobs.h"
#include "directory_monitor.h"
#include "imgui.h"
#include "imgui_internal.h" // ScrollToItem + ImGuiScrollFlags_KeepVisibleEdgeY
#include "ui_widgets.h"
#include <shobjidl.h>
#include <shellapi.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <future>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace atlas {
namespace {
struct ThumbnailJob {
    uint64_t generation = 0;
    uint64_t request = 0;
    std::string path;
    bool preview = false;
};
struct ThumbnailReady {
    uint64_t generation = 0;
    uint64_t request = 0;
    std::string path;
    bool preview = false;
    bool failed = false;
    pr::Image image;
    int sourceWidth = 0;
    int sourceHeight = 0;
};
struct BrowserJob {
    uint64_t generation = 0;
    bool selectFirstAtlas = false;
    std::string projectRoot;
    std::string atlasRoot;
    std::string textureRoot;
    std::string selectedDir;
    Request request;
};
struct BrowserReady {
    uint64_t generation = 0;
    bool metadataReady = false;
    std::string atlasRoot;
    std::string selectedDir;
    std::vector<std::string> dirs;
    std::vector<std::string> images;
    ordered_json inputFiles;
    ordered_json preview;
    std::string error;
};
struct TreeRow {
    std::string path;
    std::string relative;
    std::string relativeLower;
    std::string label;
    int parent = -1;
    int depth = 0;
    bool hasChild = false;
    bool matches = true;
    bool branch = true;
};
struct State {
    Request request;
    bool open = false, openRequested = false, overwriteRequested = false;
    bool notified = true, refreshing = false;
    std::string refreshProject;
    bool indexOnly = false;
    std::string sourceDir, packDir, ktxDir, stage, error;
    std::string footerTooltipText;
    std::string projectRoot, atlasRoot, selectedDir, deletePath, renamePath, newDirectoryParent, pendingCopySource, pendingCopyTarget;
    std::string textureRoot;
    Request pendingTextureImport;
    ordered_json textureImportPreview;
    bool textureOverwriteRequested = false, textureTask = false;
    bool textureScanning = false;
    Request textureScanRequest;
    ordered_json textureSelection;
    std::string textureNotice;
    Request pendingTextureCopy;
    std::vector<std::string> textureCopyExisting;
    bool textureCopyRequested = false;
    std::string pendingSelectedDir;
    bool pendingSelectedDirReveal = false;
    bool selectFirstAtlas = false;
    bool browserPreloadRequested = false;
    bool browserCacheReady = false;
    bool browserPreloadActive = false;
    bool browserDirty = false;
    bool browserSuspended = false;
    uint64_t browserScansQueued = 0;
    std::string browserCacheProject;
    std::string selectedImage;
    std::unordered_set<std::string> selectedImages;
    std::string selectionAnchor;
    // Inline rename of a directory row in the tree (Windows Explorer style).
    bool dirRenameActive = false, dirRenameFocusPending = false;
    bool dirRenameCommitPending = false, dirRenameCommitOnBlur = false;
    std::string dirRenamePath;
    std::array<char, 512> dirRenameName{};
    bool inlineRenameActive = false, inlineRenameFocusPending = false;
    bool inlineRenameDirectory = false;
    bool inlineRenameCommitPending = false;
    // True when the pending commit came from losing focus (clicking another
    // thumbnail or the canvas) instead of Enter. A blur always ends the edit.
    bool inlineRenameCommitOnBlur = false;
    std::string inlineRenamePath;
    std::array<char, 1024> inlineRenameName{};
    ImGuiID inlineRenameInputId = 0;
    std::array<char, 1024> name{};
    std::array<char, 1024> renameName{};
    std::array<char, 1024> newDirectoryName{};
    ordered_json preview = ordered_json::object(), inputFiles = ordered_json::object();
    ordered_json result = ordered_json::object(), config = ordered_json::object();
    std::vector<std::string> atlasDirs;
    std::vector<std::string> atlasImages;
    // Direct subdirectories of selectedDir, listed as folder tiles above the images
    // (Windows Explorer style). Double-clicking one enters it.
    std::vector<std::string> atlasSubdirs;
    std::string selectedSubdir;
    std::vector<TreeRow> treeRows;
    std::vector<int> visibleTreeRows;
    bool atlasBrowserLoading = false;
    std::unordered_map<std::string, Texture> textures;
    std::unordered_set<std::string> thumbnailPending;
    std::unordered_set<std::string> thumbnailFailed;
    std::unordered_map<std::string, std::pair<int, int>> textureSizes;
    Texture previewTexture = nullptr;
    std::string previewPath;
    int previewWidth = 0, previewHeight = 0;
    TextureUpload upload;
    TextureRelease release;
    bool deleteRequested = false, renameRequested = false, newDirectoryRequested = false, overwriteSourceRequested = false;
    std::vector<std::string> deletePaths;
    bool atlasBrowserReady = false;
    ImVec4 dropBounds{};
    ImVec2 dialogWorkSize{};
    ImVec2 dialogMin{}, dialogMax{};
    std::string lastEdit;
    std::array<char, 256> treeSearch{};
    std::string treeSearchKey;
    std::unordered_map<std::string, bool> treeOpen;
    bool treeShown = false;
    bool treeScrollTop = false;
    bool gridView = true;
    float thumbnailSize = 96.0f;
    float thumbnailScrollY = 0, thumbnailScrollMaxY = 0, thumbnailPaneScrollY = 0;
    int previewMode = 0;
    bool previewModeAutomatic = true;
    float treeScrollY = 0.0f;
    bool ensureDirVisible = false;
    struct Reveal {
        std::string path;
        int requestedFrame = -1, appliedFrame = -1;
        bool anchor = false;
        float viewportY = 0, contentY = 0, viewportHeight = 0;
        uint64_t generation = 0;
    } reveal;
    struct RetiredTexture { Texture texture; int frame; };
    std::vector<RetiredTexture> retiredTextures;
#ifdef EDITOR_ENABLE_GUI_TESTS
    std::unordered_map<Texture, int> textureDrawFrames;
    int texturesReleased = 0, textureReleaseViolations = 0, releasedDrawnTextures = 0;
    int retiredDrawnThisFrame = 0;
    std::string lastExplorerPath;
    bool lastExplorerSelect = false;
    std::string testCancelAtStage;
    std::shared_ptr<std::atomic<bool>> testRefreshHold = std::make_shared<std::atomic<bool>>(false);
    ordered_json progressHistory = ordered_json::array();
#endif
    // Diagnostics for the automated tests: how many times the editor really
    // reloaded the selected directory, and how many times it asked the tree to
    // reveal it (centered for programmatic selection, edge-aligned otherwise).
    int directoryLoads = 0;
    // Counts a populated directory tree being discarded. A selection change must not.
    int treeResets = 0;
    bool browserHold = false;
    bool scanError = false;
    int selectionReveals = 0;
    int edgeReveals = 0;
    // Diagnostics for the directory context menu: how many frames the popup
    // stayed open. Used by the GUI test to assert right-click opens a menu.
    int dirMenuOpenFrames = 0;
    // Directory context menus are opened from the modal's window level rather
    // than from the tree child window. Keeping the target separately avoids
    // nesting one popup per tree row in the modal popup stack.
    std::string contextMenuDir;
    bool contextMenuRequested = false;
    std::array<char, 4096> pathBuffer{};
    std::string pathBufferKey;
    std::array<char, 4096> pathBuffer2{};
    std::string pathBufferKey2;
    std::unordered_map<std::string, std::array<char, 4096>> pathBuffers;
    int done = 0, total = 0, starts = 0;
    std::mutex mutex;
    std::mutex thumbnailMutex;
    std::condition_variable thumbnailCondition;
    std::deque<ThumbnailJob> thumbnailJobs;
    std::deque<ThumbnailReady> thumbnailReady;
    std::thread thumbnailWorker;
    bool thumbnailStop = false;
    uint64_t thumbnailGeneration = 0;
    uint64_t previewRequest = 0;
    std::mutex browserMutex;
    std::condition_variable browserCondition;
    std::deque<BrowserJob> browserJobs;
    std::deque<BrowserReady> browserReady;
    std::thread browserWorker;
    bool browserStop = false;
    uint64_t browserGeneration = 0;
    std::unique_ptr<DirectoryMonitor> browserMonitor;
    std::unordered_set<std::string> browserMonitorRoots;
    std::unordered_set<std::string> browserMonitorInitialRoots;
    std::string browserContextInput, browserMonitorProject;
    std::atomic<uint64_t> browserLatestGeneration{0};
    std::shared_ptr<std::atomic<bool>> cancel;
    std::future<ordered_json> pending;
    std::deque<std::vector<std::string>> choices;
    bool layoutTest = false, layoutRunning = false;
    ordered_json layoutSamples = ordered_json::array();
    ~State() {
        if (cancel) cancel->store(true);
        if (pending.valid()) pending.wait();
        {
            std::lock_guard<std::mutex> lock(thumbnailMutex);
            thumbnailStop = true;
        }
        thumbnailCondition.notify_all();
        if (thumbnailWorker.joinable()) thumbnailWorker.join();
        {
            std::lock_guard<std::mutex> lock(browserMutex);
            browserStop = true;
        }
        browserCondition.notify_all();
        if (browserWorker.joinable()) browserWorker.join();
    }
};
State& state() { static State s; return s; }
bool externallyBusy = false;
bool busy() { return state().pending.valid() || externallyBusy; }
bool refreshRunning(const State& s) { return s.refreshing && (s.pending.valid() || (s.layoutTest && s.layoutRunning)); }
const char* refreshTitle(const State& s) { return s.indexOnly ? "生成图集映射表" : "刷新所有 Atlas"; }
const char* refreshActionLabel(const State& s) { return refreshRunning(s) ? "取消刷新" : s.indexOnly ? "生成映射表" : "开始刷新"; }
void openExplorer(const std::string& path, bool selectInParent = false);
void refreshSubdirs(State& s);
bool atlasPathLess(const std::string& a, const std::string& b);
void clearDirRename(State& s);
bool beginDirRename(State& s, const std::string& path);
std::vector<std::string> picker(HWND owner, const std::string& initial, bool folder);
fs::path textPath(const std::string& text) {
    const int utf8Length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (utf8Length > 0) { std::wstring wide(utf8Length, L'\0'); MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), utf8Length); return fs::path(wide); }
    const int length = MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) return fs::path();
    std::wstring wide(length, L'\0'); MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), wide.data(), length); return fs::path(wide);
}
std::string pathText(const fs::path& path) {
    const auto wide = path.wstring(); const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {}; std::string text(length, '\0'); WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), text.data(), length, nullptr, nullptr); return text;
}
std::string norm(const fs::path& p) {
    std::error_code ec; auto q = fs::weakly_canonical(fs::absolute(p, ec), ec);
    return pathText(ec ? p : q);
}
bool isPng(const fs::path& p) {
    auto e = p.extension().wstring(); if (!e.empty()) CharLowerBuffW(e.data(), DWORD(e.size()));
    return e == L".png";
}
bool insideAtlasRoot(const std::string& path, const std::string& root) {
    if (path.empty() || root.empty()) return false;
    std::error_code ec; auto a = fs::weakly_canonical(textPath(path), ec).wstring(); auto b = fs::weakly_canonical(textPath(root), ec).wstring();
    if (ec) return false; CharLowerBuffW(a.data(), DWORD(a.size())); CharLowerBuffW(b.data(), DWORD(b.size()));
    return a == b || (a.size() > b.size() && a.compare(0, b.size(), b) == 0 && (a[b.size()] == L'\\' || a[b.size()] == L'/'));
}
bool normalizedPathWithin(const std::string& path, const std::string& root) {
    if (root.empty() || path.size() < root.size()) return false;
    for (size_t i = 0; i < root.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(path[i])) != std::tolower(static_cast<unsigned char>(root[i]))) return false;
    return path.size() == root.size() || path[root.size()] == '\\' || path[root.size()] == '/';
}
std::string normalizedBrowserRoot(const State& s, const std::string& path) {
    if (normalizedPathWithin(path, s.textureRoot)) return s.textureRoot;
    if (normalizedPathWithin(path, s.atlasRoot)) return s.atlasRoot;
    return {};
}
std::string browserRoot(const State& s, const std::string& path) {
    return path.empty() ? std::string() : normalizedBrowserRoot(s, norm(textPath(path)));
}
bool textureSelected(const State& s) { return s.request.pack && s.request.rightClick && normalizedPathWithin(s.selectedDir, s.textureRoot); }
bool isBrowserRoot(const State& s, const std::string& path) {
    if (path.empty()) return false;
    const auto normalized = norm(textPath(path));
    const auto root = normalizedBrowserRoot(s, normalized);
    return !root.empty() && normalized.size() == root.size();
}
void configureBrowserRoots(State& s, const std::string& projectRoot) {
    const auto root = norm(textPath(projectRoot));
    if (s.projectRoot != root) {
        ++s.browserGeneration;
        s.browserLatestGeneration.store(s.browserGeneration);
        s.atlasDirs.clear(); s.treeOpen.clear(); s.selectedDir.clear();
        s.treeShown = false;
        s.selectFirstAtlas = false;
        s.browserPreloadRequested = false;
        s.browserCacheReady = false;
        s.browserPreloadActive = false;
        s.browserDirty = false;
        s.browserCacheProject.clear();
        if (s.scanError) s.error.clear();
        s.scanError = false;
        s.atlasBrowserLoading = s.atlasBrowserReady = false;
        s.atlasImages.clear(); s.atlasSubdirs.clear();
        s.selectedImage.clear(); s.selectedImages.clear(); s.selectionAnchor.clear();
        s.preview = s.inputFiles = ordered_json::object();
        s.pendingSelectedDir.clear(); s.pendingSelectedDirReveal = false; s.reveal = {};
    }
    s.projectRoot = root;
    s.browserContextInput = projectRoot;
    s.request.projectRoot = root;
    s.atlasRoot = norm(textPath(root) / L"UIAtlas2");
    s.textureRoot = textureRoot(root);
}
bool browserPathLess(const std::string& a, const std::string& b, const std::string& atlasRoot) {
    // Entries and roots are already canonical. Avoid filesystem I/O inside sort.
    const bool atlasA = normalizedPathWithin(a, atlasRoot), atlasB = normalizedPathWithin(b, atlasRoot);
    if (atlasA != atlasB) return !atlasA; // Texture subtree precedes UIAtlas2; selection is independent.
    return atlasPathLess(a, b);
}
void appendBrowserDirectory(State& s, const fs::directory_entry& entry, const std::string& root) {
    std::error_code ec;
    if (!entry.is_directory(ec)) return;
    const auto attributes = GetFileAttributesW(entry.path().c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return;
    const auto path = norm(entry.path());
    if (normalizedPathWithin(path, root)) s.atlasDirs.push_back(path);
}
void startThumbnailWorker(State& s) {
    if (s.thumbnailWorker.joinable()) return;
    s.thumbnailWorker = std::thread([&s] {
        for (;;) {
            ThumbnailJob job;
            {
                std::unique_lock<std::mutex> lock(s.thumbnailMutex);
                s.thumbnailCondition.wait(lock, [&] { return s.thumbnailStop || !s.thumbnailJobs.empty(); });
                if (s.thumbnailStop) return;
                job = std::move(s.thumbnailJobs.front());
                s.thumbnailJobs.pop_front();
            }
            ThumbnailReady ready;
            ready.generation = job.generation;
            ready.request = job.request;
            ready.path = job.path;
            ready.preview = job.preview;
            std::string error;
            pr::Image decoded;
            if (!pr::decodeImage(job.path, decoded, error) || decoded.empty()) {
                ready.failed = true;
            } else {
                ready.sourceWidth = decoded.width;
                ready.sourceHeight = decoded.height;
                if (job.preview) {
                    ready.image = std::move(decoded);
                } else {
                    const float side = 88.0f;
                    const float factor = std::min({1.0f, side / decoded.width, side / decoded.height});
                    ready.image = factor == 1.0f ? std::move(decoded) :
                        pr::resizeBilinear(decoded, std::max(1, int(decoded.width * factor)),
                                                  std::max(1, int(decoded.height * factor)));
                }
            }
            {
                std::lock_guard<std::mutex> lock(s.thumbnailMutex);
                if (s.thumbnailStop) return;
                s.thumbnailReady.push_back(std::move(ready));
            }
        }
    });
}
void startBrowserWorker(State& s) {
    if (s.browserWorker.joinable()) return;
    s.browserWorker = std::thread([&s] {
        for (;;) {
            BrowserJob job;
            {
                std::unique_lock<std::mutex> lock(s.browserMutex);
                s.browserCondition.wait(lock, [&] { return s.browserStop || !s.browserJobs.empty(); });
                if (s.browserStop) return;
                job = std::move(s.browserJobs.front());
                s.browserJobs.pop_front();
            }
            BrowserReady ready;
            const auto cancelled = [&] { return s.browserLatestGeneration.load() != job.generation; };
            if (cancelled()) continue;
            ready.generation = job.generation;
            ready.atlasRoot = job.atlasRoot;
            ready.selectedDir = job.selectedDir;
            try {
                std::error_code ec;
                std::unordered_set<std::string> atlasImageDirs;
                for (const auto& rootText : {job.atlasRoot, job.textureRoot}) {
                    if (rootText.empty()) continue;
                    const fs::path root = textPath(rootText);
                    if (!fs::is_directory(root, ec)) continue;
                    ready.dirs.push_back(norm(root));
                    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
                         it != end; it.increment(ec)) {
                        if (cancelled()) break;
                        if (ec) { ec.clear(); continue; }
                        const auto attributes = GetFileAttributesW(it->path().c_str());
                        if ((attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) ||
                            !normalizedPathWithin(norm(it->path()), rootText)) { it.disable_recursion_pending(); continue; }
                        if (it->is_directory(ec)) ready.dirs.push_back(norm(it->path()));
                        else if (job.selectFirstAtlas && rootText == job.atlasRoot &&
                                 it->is_regular_file(ec) && isPng(it->path()))
                            atlasImageDirs.insert(norm(it->path().parent_path()));
                    }
                }
                if (cancelled()) continue;
                std::sort(ready.dirs.begin(), ready.dirs.end(), [&](const auto& a, const auto& b) {
                    return browserPathLess(a, b, job.atlasRoot);
                });
                std::string selected = job.selectedDir;
                if (job.selectFirstAtlas) {
                    // Use the tree's order, excluding Texture, the root itself,
                    // and category/empty directories that have no direct PNGs.
                    for (const auto& dir : ready.dirs) {
                        if (dir != job.atlasRoot && atlasImageDirs.count(dir)) {
                            selected = dir;
                            break;
                        }
                    }
                }
                if (selected.empty() || !fs::is_directory(textPath(selected), ec) ||
                    (!insideAtlasRoot(selected, job.atlasRoot) && !insideAtlasRoot(selected, job.textureRoot))) {
                    selected = job.atlasRoot;
                    if (!fs::is_directory(textPath(selected), ec) && fs::is_directory(textPath(job.textureRoot), ec))
                        selected = job.textureRoot;
                }
                ready.selectedDir = selected = norm(textPath(selected));
                for (const auto& entry : fs::directory_iterator(textPath(selected), ec))
                    if (!ec && entry.is_regular_file(ec) && isPng(entry.path())) ready.images.push_back(norm(entry.path()));
                std::sort(ready.images.begin(), ready.images.end());
                ready.metadataReady = true;
                {
                    std::lock_guard<std::mutex> lock(s.browserMutex);
                    if (s.browserStop) return;
                    s.browserReady.push_back(ready);
                }
                Request request = job.request;
                if (cancelled()) continue;
                request.inputs = {selected};
                request.output = selected;
                if (insideAtlasRoot(selected, job.textureRoot)) {
                    // Browsing is independent of encoder availability and never starts a job.
                    ready.inputFiles = {{"ok", true}, {"count", ready.images.size()}, {"files", ready.images}};
                    ready.preview = {{"ok", true}, {"targets", ordered_json::array()}, {"existing", ordered_json::array()}};
                } else {
                    ready.inputFiles = inventory(request);
                    ready.preview = inspect(request);
                }
            } catch (const std::exception& e) {
                ready.error = e.what();
            }
            {
                std::lock_guard<std::mutex> lock(s.browserMutex);
                if (s.browserStop) return;
                s.browserReady.push_back(std::move(ready));
            }
        }
    });
}
void queueThumbnail(State& s, const std::string& path) {
    if (path.empty() || s.textures.find(path) != s.textures.end() || s.thumbnailFailed.count(path)) return;
    startThumbnailWorker(s);
    std::lock_guard<std::mutex> lock(s.thumbnailMutex);
    if (!s.thumbnailPending.insert(path).second) return;
    s.thumbnailJobs.push_back({s.thumbnailGeneration, 0, path, false});
    s.thumbnailCondition.notify_one();
}
void queuePreview(State& s, const std::string& path) {
    if (path.empty()) return;
    startThumbnailWorker(s);
    std::lock_guard<std::mutex> lock(s.thumbnailMutex);
    s.thumbnailJobs.push_back({s.thumbnailGeneration, ++s.previewRequest, path, true});
    s.thumbnailCondition.notify_one();
}
void scheduleBrowserScan(State& s, const std::string& projectRoot, const std::string& selectedDir,
                         bool reveal = true, bool backgroundOnly = false);
// ImDrawCmd holds a raw SRV: EndPopup is NOT a render submission boundary.
void retireTexture(State& s, Texture texture) {
    if (!texture) return;
#ifdef EDITOR_ENABLE_GUI_TESTS
    const auto drawn = s.textureDrawFrames.find(texture);
    if (drawn != s.textureDrawFrames.end() && drawn->second == ImGui::GetFrameCount())
        ++s.retiredDrawnThisFrame;
#endif
    s.retiredTextures.push_back({texture, ImGui::GetFrameCount()});
}
void drainRetiredTextures(State& s, bool shutdown = false) {
    const int frame = ImGui::GetFrameCount();
    for (auto it = s.retiredTextures.begin(); it != s.retiredTextures.end(); ) {
        if (!shutdown && it->frame >= frame) { ++it; continue; }
#ifdef EDITOR_ENABLE_GUI_TESTS
        const auto drawn = s.textureDrawFrames.find(it->texture);
        if (drawn != s.textureDrawFrames.end()) ++s.releasedDrawnTextures;
        if (!shutdown && drawn != s.textureDrawFrames.end() && drawn->second >= frame) {
            ++s.textureReleaseViolations;
            assert(false && "Atlas texture released before its draw commands were submitted");
        }
        s.textureDrawFrames.erase(it->texture);
        ++s.texturesReleased;
#endif
        if (s.release) s.release(it->texture);
        it = s.retiredTextures.erase(it);
    }
}
ImTextureID drawTextureId(State& s, Texture texture) {
#ifdef EDITOR_ENABLE_GUI_TESTS
    s.textureDrawFrames[texture] = ImGui::GetFrameCount();
#endif
    return reinterpret_cast<ImTextureID>(texture);
}
void releaseTextures(State& s) {
    {
        std::lock_guard<std::mutex> lock(s.thumbnailMutex);
        ++s.thumbnailGeneration;
        s.thumbnailJobs.clear();
        s.thumbnailReady.clear();
        s.thumbnailPending.clear();
        s.thumbnailFailed.clear();
    }
    for (auto& item : s.textures) retireTexture(s, item.second);
    s.textures.clear();
    s.textureSizes.clear();
    retireTexture(s, s.previewTexture);
    s.previewTexture = nullptr; s.previewPath.clear(); s.previewWidth = s.previewHeight = 0; ++s.previewRequest;
}
void expandSelectedPath(State& s, bool reveal = true);
void clearPendingFilteredReveal(State& s);
void repairThumbnailSelection(State& s);
void primeBrowserSnapshot(State& s, const std::string& selectedDir, bool reveal) {
    if (!s.atlasDirs.empty()) ++s.treeResets;
    s.atlasDirs.clear();
    s.atlasImages.clear();
    std::error_code ec;
    const fs::path root = textPath(browserRoot(s, selectedDir));
    for (const auto& rootText : {s.atlasRoot, s.textureRoot})
        if (!rootText.empty() && fs::is_directory(textPath(rootText), ec)) s.atlasDirs.push_back(rootText);
    if (root.empty() || !fs::is_directory(root, ec)) return;
    fs::path current = root;
    const fs::path selected = textPath(selectedDir);
    while (true) {
        for (const auto& entry : fs::directory_iterator(current, ec)) {
            if (ec) { ec.clear(); break; }
            appendBrowserDirectory(s, entry, pathText(root));
        }
        if (norm(current) == norm(selected)) break;
        const auto relative = selected.lexically_relative(current);
        if (relative.empty()) break;
        const auto next = current / relative.begin()->wstring();
        if (next == current || !insideAtlasRoot(norm(next), norm(root))) break;
        current = next;
        if (current.empty()) break;
    }
    const auto knownDirs = s.atlasDirs;
    for (const auto& known : knownDirs) {
        for (const auto& entry : fs::directory_iterator(textPath(known), ec)) {
            if (ec) { ec.clear(); break; }
            appendBrowserDirectory(s, entry, normalizedBrowserRoot(s, known));
        }
    }
    std::sort(s.atlasDirs.begin(), s.atlasDirs.end(), atlasPathLess);
    s.atlasDirs.erase(std::unique(s.atlasDirs.begin(), s.atlasDirs.end()), s.atlasDirs.end());
    for (const auto& entry : fs::directory_iterator(selected, ec))
        if (!ec && entry.is_regular_file(ec) && isPng(entry.path())) s.atlasImages.push_back(norm(entry.path()));
    std::sort(s.atlasDirs.begin(), s.atlasDirs.end(), [&](const auto& a, const auto& b) {
        return browserPathLess(a, b, s.atlasRoot);
    });
    std::sort(s.atlasImages.begin(), s.atlasImages.end());
    repairThumbnailSelection(s);
    refreshSubdirs(s);
    s.atlasBrowserReady = true;
    expandSelectedPath(s, reveal);
}
void loadDirectoryImages(State& s, const std::string& selectedDir) {
    s.atlasImages.clear();
    std::error_code ec;
    const fs::path dir = textPath(selectedDir);
    if (!dir.empty()) {
        for (const auto& entry : fs::directory_iterator(dir, ec))
            if (!ec && entry.is_regular_file(ec) && isPng(entry.path())) s.atlasImages.push_back(norm(entry.path()));
    }
    std::sort(s.atlasImages.begin(), s.atlasImages.end());
    repairThumbnailSelection(s);
    refreshSubdirs(s);
}
void clearInlineRename(State& s);
void clearThumbnailSelection(State& s) {
    clearInlineRename(s);
    s.selectedImage.clear();
    s.selectedImages.clear();
    s.selectionAnchor.clear();
    s.selectedSubdir.clear();
}
bool pathHasPrefixIgnoringCase(const std::string& path, const std::string& prefix) {
    if (path.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(path[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) return false;
    return true;
}
// The thumbnail pane lists the direct children of selectedDir the way Explorer does:
// folders first, then the PNG files. Directories come from the scanned atlas tree, so
// no extra filesystem walk is needed.
void refreshSubdirs(State& s) {
    s.atlasSubdirs.clear();
    if (s.selectedDir.empty()) { s.selectedSubdir.clear(); return; }
    const std::string prefix = s.selectedDir.back() == '\\' ? s.selectedDir : s.selectedDir + '\\';
    for (const auto& dir : s.atlasDirs) {
        if (dir.size() <= prefix.size() || !pathHasPrefixIgnoringCase(dir, prefix)) continue;
        if (dir.find('\\', prefix.size()) != std::string::npos) continue;  // nested deeper
        s.atlasSubdirs.push_back(dir);
    }
    std::sort(s.atlasSubdirs.begin(), s.atlasSubdirs.end(), atlasPathLess);
    if (!s.selectedSubdir.empty() &&
        std::find(s.atlasSubdirs.begin(), s.atlasSubdirs.end(), s.selectedSubdir) == s.atlasSubdirs.end())
        s.selectedSubdir.clear();
    if (s.inlineRenameActive && s.inlineRenameDirectory &&
        std::find(s.atlasSubdirs.begin(), s.atlasSubdirs.end(), s.inlineRenamePath) == s.atlasSubdirs.end())
        clearInlineRename(s);
}
void refreshAtlasImages();
bool renamePath(const std::string& path, const std::string& name);
void clearDirRename(State& s) {
    s.dirRenameActive = false;
    s.dirRenameFocusPending = false;
    s.dirRenameCommitPending = false;
    s.dirRenameCommitOnBlur = false;
    s.dirRenamePath.clear();
    s.dirRenameName.fill('\0');
}
void clearInlineRename(State& s) {
    s.inlineRenameActive = false;
    s.inlineRenameDirectory = false;
    s.inlineRenameFocusPending = false;
    s.inlineRenameCommitPending = false;
    s.inlineRenameCommitOnBlur = false;
    s.inlineRenamePath.clear();
    s.inlineRenameName.fill('\0');
    s.inlineRenameInputId = 0;
}
bool sameNameIgnoringCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}
bool beginDirRename(State& s, const std::string& path) {
    // The atlas root is fixed by the packer layout, so it cannot be renamed inline.
    if (path.empty() || isBrowserRoot(s, path)) return false;
    const auto name = pathText(textPath(path).filename());
    if (name.empty()) return false;
    clearInlineRename(s);
    s.dirRenamePath = path;
    std::snprintf(s.dirRenameName.data(), s.dirRenameName.size(), "%s", name.c_str());
    s.dirRenameActive = true;
    s.dirRenameFocusPending = true;
    s.dirRenameCommitPending = false;
    s.dirRenameCommitOnBlur = false;
    s.error.clear();
    return true;
}
bool commitDirRename(State& s) {
    if (!s.dirRenameActive || s.dirRenamePath.empty()) return true;
    // Like the thumbnail rename: losing focus always leaves the edit state, Enter keeps
    // the field open so a rejected name can be corrected in place.
    const bool commitOnBlur = s.dirRenameCommitOnBlur;
    s.dirRenameCommitOnBlur = false;
    auto fail = [&]() {
        if (commitOnBlur) clearDirRename(s);
        else s.dirRenameFocusPending = true;
        return false;
    };
    const std::string name = s.dirRenameName.data();
    if (name.empty()) { s.error = "名称无效"; return fail(); }
    if (sameNameIgnoringCase(name, pathText(textPath(s.dirRenamePath).filename()))) {
        clearDirRename(s);
        return true;
    }
    if (!renamePath(s.dirRenamePath, name)) return fail();
    clearDirRename(s);
    return true;
}
bool beginInlineRename(State& s, const std::string& path) {
    const bool directory = s.selectedSubdir == path;
    if (path.empty() || isBrowserRoot(s, path) || (!directory && !s.selectedImages.count(path))) return false;
    const auto stem = pathText(directory ? textPath(path).filename() : textPath(path).stem());
    if (stem.empty()) return false;
    clearDirRename(s);
    s.inlineRenamePath = path;
    s.inlineRenameDirectory = directory;
    std::snprintf(s.inlineRenameName.data(), s.inlineRenameName.size(), "%s", stem.c_str());
    s.inlineRenameActive = true;
    s.inlineRenameFocusPending = true;
    s.inlineRenameCommitPending = false;
    s.inlineRenameCommitOnBlur = false;
    s.inlineRenameInputId = 0;
    s.error.clear();
    return true;
}
bool commitInlineRename(State& s) {
    if (!s.inlineRenameActive || s.inlineRenamePath.empty()) return true;
    // Losing focus (clicking another thumbnail, the canvas, a directory, ...) must
    // always leave the edit state. Only Enter keeps the field open so an invalid
    // name can be corrected in place.
    const bool commitOnBlur = s.inlineRenameCommitOnBlur;
    s.inlineRenameCommitOnBlur = false;
    auto fail = [&]() {
        if (commitOnBlur) clearInlineRename(s);
        else s.inlineRenameFocusPending = true;
        return false;
    };
    const std::string stem = s.inlineRenameName.data();
    if (stem.empty()) { s.error = "名称无效"; return fail(); }
    const bool directory = s.inlineRenameDirectory;
    const std::string path = s.inlineRenamePath;
    const auto extension = pathText(textPath(path).extension());
    // Keeping the current name (or only changing its case) is not an error: a blur
    // used to report "目标名称已存在" and re-focus the field, so clicking another
    // thumbnail could never leave the edit state.
    if (sameNameIgnoringCase(stem, pathText(directory ? textPath(path).filename() : textPath(path).stem()))) {
        clearInlineRename(s);
        return true;
    }
    if (!renamePath(path, directory ? stem : stem + (extension.empty() ? ".png" : extension))) return fail();
    clearInlineRename(s);
    if (!directory) refreshAtlasImages();
    return true;
}
bool drawInlineRenameInput(State& s, const std::string& path, const ImVec2& pos, float width,
                           const Record& record) {
    if (!s.inlineRenameActive || s.inlineRenamePath != path) return false;
    ImGui::SetCursorScreenPos(pos);
    ImGui::SetNextItemWidth(std::max(1.0f, width));
    if (s.inlineRenameFocusPending) {
        ImGui::SetKeyboardFocusHere();
        s.inlineRenameFocusPending = false;
    }
    const bool submitted = ImGui::InputText("##atlas-inline-rename", s.inlineRenameName.data(),
        s.inlineRenameName.size(), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    s.inlineRenameInputId = ImGui::GetItemID();
    record("atlas-inline-rename");
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        clearInlineRename(s);
    } else if (submitted) {
        s.inlineRenameCommitPending = true;
        s.inlineRenameCommitOnBlur = false;
    } else if (ImGui::IsItemDeactivated()) {
        s.inlineRenameCommitPending = true;
        s.inlineRenameCommitOnBlur = true;
    }
    return true;
}
void repairThumbnailSelection(State& s) {
    const std::unordered_set<std::string> listed(s.atlasImages.begin(), s.atlasImages.end());
    if (s.inlineRenameActive && !s.inlineRenameDirectory && !listed.count(s.inlineRenamePath)) clearInlineRename(s);
    for (auto it = s.selectedImages.begin(); it != s.selectedImages.end(); ) {
        if (listed.count(*it)) ++it;
        else it = s.selectedImages.erase(it);
    }
    if (s.selectedImages.empty() && !s.selectedImage.empty() && listed.count(s.selectedImage))
        s.selectedImages.insert(s.selectedImage);
    if (!s.selectedImage.empty() && !s.selectedImages.count(s.selectedImage)) s.selectedImage.clear();
    if (s.selectedImage.empty()) {
        for (const auto& path : s.atlasImages) {
            if (s.selectedImages.count(path)) { s.selectedImage = path; break; }
        }
    }
    if (!s.selectionAnchor.empty() && !listed.count(s.selectionAnchor)) s.selectionAnchor.clear();
    if (s.selectionAnchor.empty()) s.selectionAnchor = s.selectedImage;
}
void selectThumbnail(State& s, const std::string& path, bool ctrl, bool shift) {
    const auto target = std::find(s.atlasImages.begin(), s.atlasImages.end(), path);
    if (target == s.atlasImages.end()) return;
    s.selectedSubdir.clear();
    const auto anchor = std::find(s.atlasImages.begin(), s.atlasImages.end(), s.selectionAnchor);
    if (shift && anchor != s.atlasImages.end()) {
        if (!ctrl) s.selectedImages.clear();
        const auto first = std::min(anchor, target), last = std::max(anchor, target);
        for (auto it = first; it <= last; ++it) s.selectedImages.insert(*it);
        s.selectedImage = path;
        return;
    }
    if (!ctrl) s.selectedImages.clear();
    if (ctrl && s.selectedImages.count(path)) s.selectedImages.erase(path);
    else s.selectedImages.insert(path);
    s.selectedImage = s.selectedImages.count(path) ? path : std::string();
    if (s.selectedImage.empty()) {
        for (const auto& item : s.atlasImages) {
            if (s.selectedImages.count(item)) { s.selectedImage = item; break; }
        }
    }
    s.selectionAnchor = path;
}
std::vector<std::string> selectedThumbnailPaths(const State& s) {
    std::vector<std::string> result;
    for (const auto& path : s.atlasImages)
        if (s.selectedImages.count(path)) result.push_back(path);
    if (result.empty() && !s.selectedImage.empty()) result.push_back(s.selectedImage);
    return result;
}
void retainListedThumbnails(State& s) {
    const std::unordered_set<std::string> keep(s.atlasImages.begin(), s.atlasImages.end());
    {
        std::lock_guard<std::mutex> lock(s.thumbnailMutex);
        std::deque<ThumbnailJob> jobs;
        for (auto& job : s.thumbnailJobs)
            if (job.preview || keep.count(job.path)) jobs.push_back(std::move(job));
        s.thumbnailJobs.swap(jobs);
        std::deque<ThumbnailReady> ready;
        for (auto& item : s.thumbnailReady)
            if (item.preview || keep.count(item.path)) ready.push_back(std::move(item));
        s.thumbnailReady.swap(ready);
        for (auto it = s.thumbnailPending.begin(); it != s.thumbnailPending.end(); ) {
            if (keep.count(*it)) ++it;
            else it = s.thumbnailPending.erase(it);
        }
        for (auto it = s.thumbnailFailed.begin(); it != s.thumbnailFailed.end(); ) {
            if (keep.count(*it)) ++it;
            else it = s.thumbnailFailed.erase(it);
        }
    }
    for (auto it = s.textures.begin(); it != s.textures.end(); ) {
        if (keep.count(it->first)) { ++it; continue; }
        retireTexture(s, it->second);
        s.textureSizes.erase(it->first);
        it = s.textures.erase(it);
    }
}
// Directories are ordered by path components, so a directory's subtree always stays
// directly after it. Raw byte order would place "...\Activity\ActivityItem" after
// "...\ActivityCalendar" because '\\' (0x5C) sorts after uppercase letters, which
// made expanded children look like they belonged to the next sibling.
bool atlasPathLess(const std::string& a, const std::string& b) {
    const size_t shared = std::min(a.size(), b.size());
    for (size_t i = 0; i < shared; ++i) {
        const auto key = [](char c) {
            return (c == '\\' || c == '/') ? static_cast<unsigned char>(0x01) : static_cast<unsigned char>(c);
        };
        const unsigned char x = key(a[i]), y = key(b[i]);
        if (x != y) return x < y;
    }
    return a.size() < b.size();
}
void sortAtlasDirs(State& s) {
    std::sort(s.atlasDirs.begin(), s.atlasDirs.end(), [&](const auto& a, const auto& b) {
        return browserPathLess(a, b, s.atlasRoot);
    });
    s.atlasDirs.erase(std::unique(s.atlasDirs.begin(), s.atlasDirs.end()), s.atlasDirs.end());
}
void scheduleBrowserScan(State& s, const std::string& projectRoot, const std::string& selectedDir,
                         bool reveal, bool backgroundOnly) {
    startBrowserWorker(s);
    const std::string selected = selectedDir.empty() ? (s.selectedDir.empty() ? s.atlasRoot : s.selectedDir) :
        backgroundOnly ? selectedDir : norm(textPath(selectedDir));
    s.atlasBrowserLoading = true;
    s.browserCacheReady = false;
    s.browserDirty = false;
    if (!backgroundOnly && s.atlasDirs.empty()) {
        s.atlasBrowserReady = false;
        s.treeRows.clear();
        s.visibleTreeRows.clear();
        s.atlasImages.clear();
        s.inputFiles = ordered_json::object();
        s.preview = ordered_json::object();
        releaseTextures(s);
        primeBrowserSnapshot(s, selected.empty() ? s.atlasRoot : selected, reveal);
    } else if (!backgroundOnly) {
        // Keep the populated tree. A shallow snapshot would hide open branches until the full scan returns.
        loadDirectoryImages(s, selected.empty() ? s.atlasRoot : selected);
        retainListedThumbnails(s);
    }
    BrowserJob job;
    job.generation = ++s.browserGeneration;
    s.browserLatestGeneration.store(job.generation);
    job.selectFirstAtlas = s.selectFirstAtlas;
    ++s.browserScansQueued;
    job.projectRoot = projectRoot;
    job.atlasRoot = s.atlasRoot;
    job.textureRoot = s.textureRoot;
    job.selectedDir = selected;
    job.request = s.request;
    if (backgroundOnly) {
        job.request = {};
        job.request.pack = job.request.rightClick = true;
        job.request.projectRoot = s.projectRoot;
    }
    {
        std::lock_guard<std::mutex> lock(s.browserMutex);
        s.browserJobs.clear();
        s.browserReady.clear();
        s.browserJobs.push_back(std::move(job));
    }
    s.browserCondition.notify_one();
}
void scanAtlasBrowser(const std::string& projectRoot) {
    auto& s = state();
    s.browserCacheReady = false;
    s.browserDirty = false;
    s.browserPreloadActive = false;
    s.browserPreloadRequested = false;
    if (!projectRoot.empty()) {
        configureBrowserRoots(s, projectRoot);
    }
    if (s.selectedDir.empty()) {
        std::error_code ec;
        s.selectedDir = fs::is_directory(textPath(s.atlasRoot), ec) ? s.atlasRoot : s.textureRoot;
    }
    expandSelectedPath(s);
    scheduleBrowserScan(s, projectRoot, s.selectedDir, true, false);
}
void preloadBrowserImpl(const std::string& projectRoot) {
    auto& s = state();
    if (projectRoot.empty() || busy() || s.refreshing || s.layoutTest || s.browserSuspended) return;
    if (s.browserContextInput != projectRoot) {
        configureBrowserRoots(s, projectRoot);
        releaseTextures(s);
    }
    if (!s.browserMonitor) s.browserMonitor = std::make_unique<DirectoryMonitor>(DirectoryMonitor::Mode::Resources);
    if (s.browserMonitorProject != s.projectRoot) {
        const std::vector<std::string> roots = {s.atlasRoot, s.textureRoot};
        std::unordered_set<std::string> nextRoots, waiting;
        for (const auto& root : roots) if (!root.empty())
            nextRoots.insert(DirectoryMonitor::normalizeRoot(root));
        for (const auto& root : nextRoots)
            if (!s.browserMonitorRoots.count(root) || s.browserMonitorInitialRoots.count(root)) waiting.insert(root);
        s.browserMonitorRoots = std::move(nextRoots);
        s.browserMonitorInitialRoots = std::move(waiting);
        s.browserMonitor->setRoots(roots);
        s.browserMonitorProject = s.projectRoot;
        s.browserPreloadRequested = true;
    }
    for (const auto& root : s.browserMonitor->poll()) {
        // Each newly attached root first requests its initial inventory. Wait for
        // those notifications before scanning so changes during startup are covered.
        if (!s.browserMonitorInitialRoots.erase(root)) s.browserDirty = true;
    }
    if (s.atlasBrowserLoading && !s.browserPreloadRequested) return;
    if (!s.browserMonitorInitialRoots.empty()) {
        if (!s.browserCacheReady) s.atlasBrowserLoading = true;
        return;
    }
    if (s.browserPreloadActive) return;
    if (s.browserCacheReady && !s.browserDirty && s.browserCacheProject == s.projectRoot) return;
    if (s.scanError && !s.browserDirty) return; // Opening the dialog retries a failed scan.
    if (s.selectedDir.empty()) {
        s.selectFirstAtlas = true;
        s.selectedDir = s.atlasRoot;
    }
    if (s.browserDirty) releaseTextures(s);
    s.browserPreloadRequested = false;
    s.browserPreloadActive = true;
    scheduleBrowserScan(s, s.projectRoot, s.selectedDir, false, true);
}
void setSelectedDir(const std::string& dir, bool reveal = true) {
    auto& s = state();
    if (browserRoot(s, dir).empty()) { s.error = "目录不在 UIAtlas2 或 Texture 根目录内"; return; }
    s.selectFirstAtlas = false;
    s.browserPreloadRequested = false;
    s.browserPreloadActive = false;
    s.browserCacheReady = false;
    s.browserDirty = false;
    if (norm(textPath(dir)) != s.reveal.path) clearPendingFilteredReveal(s);
    clearInlineRename(s);
    clearThumbnailSelection(s); s.selectedDir = norm(textPath(dir)); s.request.inputs = {s.selectedDir};
    s.sourceDir = s.selectedDir;
    expandSelectedPath(s, reveal);
    scheduleBrowserScan(s, {}, s.selectedDir, reveal, false);
}
// `reveal` asks the tree to scroll the selected directory into view. Clicks pass
// false so clicking a row never moves the tree; programmatic selection keeps the
// default and still locates the directory.
void expandPath(State& s, const std::string& path, bool reveal) {
    s.ensureDirVisible = reveal;
    const auto rootText = browserRoot(s, path);
    if (rootText.empty()) return;
    fs::path current = textPath(path).parent_path();
    const fs::path root = textPath(rootText);
    s.treeOpen[rootText] = true;
    if (norm(textPath(path)) == rootText) return;
    while (!current.empty() && current != root) {
        s.treeOpen[norm(current)] = true;
        if (current == current.parent_path()) break;
        current = current.parent_path();
    }
}
void expandSelectedPath(State& s, bool reveal) { expandPath(s, s.selectedDir, reveal); }
void clearPendingFilteredReveal(State& s) {
    s.reveal = {};
}
void clearTreeSearchKeepSelection(State& s, bool scrollTop = true, bool reveal = true) {
    clearPendingFilteredReveal(s);
    s.treeSearch[0] = '\0'; s.treeSearchKey.clear();
    if (scrollTop) s.treeScrollTop = true;
    expandSelectedPath(s, reveal);
}
void queueSelectedDir(State& s, const std::string& dir, bool reveal = false) {
    s.pendingSelectedDir = dir;
    s.pendingSelectedDirReveal = reveal;
}
bool recyclePath(const std::string& path) {
    std::wstring w = textPath(path).wstring(); w.push_back(L'\0');
    SHFILEOPSTRUCTW op{}; op.wFunc = FO_DELETE; op.pFrom = w.c_str(); op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}
bool copyPng(const std::string& source, const std::string& target, bool overwrite) {
    std::error_code ec; const fs::path dst = textPath(target), tmp = dst.parent_path() / (L"." + dst.filename().wstring() + L".tmp");
    if (isHdAtlasDestination(dst) || isHdAtlasDestination(tmp)) return false;
    fs::copy_file(textPath(source), tmp, overwrite ? fs::copy_options::overwrite_existing : fs::copy_options::none, ec);
    if (ec) return false;
    fs::rename(tmp, dst, ec); if (ec) { fs::remove(tmp); return false; } return true;
}
void refreshAtlasImages() {
    auto& s = state();
    if (s.selectedDir.empty()) return;
    s.request.inputs = {s.selectedDir};
    scheduleBrowserScan(s, {}, s.selectedDir, false);
}
void launchRequest(const Request& request, int count) {
    auto& s = state();
    s.textureTask = !request.textureProject.empty();
    s.cancel = std::make_shared<std::atomic<bool>>(false); auto cancel = s.cancel;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.stage = "准备处理"; s.done = 0; s.total = request.pack ? kPackProgressStages : count;
#ifdef EDITOR_ENABLE_GUI_TESTS
        s.progressHistory = ordered_json::array();
#endif
    }
    s.result = {}; s.error.clear(); s.notified = true; ++s.starts;
    Progress progress = [](const std::string& stage, int done, int total) {
        auto& s = state(); std::lock_guard<std::mutex> lock(s.mutex); s.stage = stage; s.done = done; s.total = total;
#ifdef EDITOR_ENABLE_GUI_TESTS
        s.progressHistory.push_back({{"stage", stage}, {"done", done}, {"total", total}});
#endif
    };
#ifdef EDITOR_ENABLE_GUI_TESTS
    const auto cancelAtStage = s.testCancelAtStage;
    s.testCancelAtStage.clear();
    progress = [publish = progress, cancel, cancelAtStage](const std::string& stage, int done, int total) {
        publish(stage, done, total);
        if (!cancelAtStage.empty() && stage == cancelAtStage) cancel->store(true);
    };
#endif
    s.pending = std::async(std::launch::async, [request, cancel, progress] {
        return run(request, *cancel, progress);
    });
}
bool startTextureImport(const Request& request, bool allowConfirmation) {
    auto& s = state();
    if (busy()) { s.error = "已有资源任务正在运行"; return false; }
    s.textureImportPreview = inspect(request);
    if (!s.textureImportPreview.value("ok", false)) { s.error = s.textureImportPreview.value("error", "无法导入图片"); return false; }
    if (!request.overwrite && !s.textureImportPreview["existing"].empty()) {
        if (allowConfirmation) { s.pendingTextureImport = request; s.textureOverwriteRequested = true; }
        else s.error = "目标 PNG、KTX 或 META 已存在，请确认覆盖后设置 overwrite=true";
        return false;
    }
    s.pendingTextureImport = {};
    s.lastEdit = "已启动 Texture 转换";
    launchRequest(request, s.textureImportPreview.value("count", 0));
    return true;
}
void addTextureImages(const Request& request) {
    auto& s = state();
    try {
        if (isHdAtlasDestination(textPath(request.output))) throw std::runtime_error(kHdAtlasUnsupported);
        if (!isTextureDirectory(request.textureProject, request.output))
            throw std::runtime_error("目标目录不在当前工程 Texture 根目录内");
        // Inventory validates the entire flattened batch without requiring an encoder.
        const auto files = inventory(request);
        if (!files.value("ok", false)) throw std::runtime_error(files.value("error", "无法添加图片"));
        std::vector<std::pair<std::string, std::string>> copies;
        std::vector<std::string> existing;
        for (const auto& item : files["files"]) {
            const auto source = textPath(item.get<std::string>());
            const auto target = textPath(request.output) / source.filename();
            if (!normalizedPathWithin(norm(target), textureRoot(request.textureProject)))
                throw std::runtime_error("目标图片超出 Texture 根目录：" + pathText(target));
            if (fs::exists(target)) {
                if (!fs::is_regular_file(target)) throw std::runtime_error("目标不是文件：" + pathText(target));
                if (fs::equivalent(source, target)) continue;
                existing.push_back(pathText(target));
            }
            copies.emplace_back(pathText(source), pathText(target));
        }
        s.error.clear();
        if (!request.overwrite && !existing.empty()) {
            s.pendingTextureCopy = request;
            s.textureCopyExisting = std::move(existing);
            s.textureCopyRequested = true;
            return;
        }
        for (const auto& [source, target] : copies)
            if (!copyPng(source, target, request.overwrite)) throw std::runtime_error("复制图片失败：" + target);
        s.lastEdit = "已添加图片，请点击转KTX";
    } catch (const std::exception& e) { s.error = e.what(); }
    refreshAtlasImages();
}
void importPaths(const std::vector<std::string>& paths, bool overwrite = false) {
    auto& s = state(); if (s.selectedDir.empty()) { s.error = "请先选择目标图集目录"; return; }
    if (isHdAtlasDestination(textPath(s.selectedDir))) { s.error = kHdAtlasUnsupported; return; }
    if (busy()) { s.error = "已有资源任务正在运行"; return; }
    if (textureSelected(s)) {
        try { addTextureImages(textureImportRequest(s.projectRoot, s.selectedDir, paths, overwrite)); }
        catch (const std::exception& e) { s.error = e.what(); }
        return;
    }
    for (const auto& raw : paths) {
        const fs::path source = textPath(raw); std::error_code ec;
        if (fs::is_directory(source, ec)) {
            for (fs::recursive_directory_iterator it(source, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec)) {
                if (ec) { ec.clear(); continue; }
                if (it->is_regular_file(ec) && isPng(it->path())) {
                    const auto target = pathText(textPath(s.selectedDir) / it->path().filename());
                    if (fs::exists(textPath(target), ec) && !overwrite) { s.pendingCopySource = pathText(it->path()); s.pendingCopyTarget = target; s.overwriteSourceRequested = true; return; }
                    if (!copyPng(pathText(it->path()), target, overwrite)) s.error = "复制图片失败：" + target;
                }
            }
        } else if (fs::is_regular_file(source, ec) && isPng(source)) {
            const auto target = pathText(textPath(s.selectedDir) / source.filename());
            if (fs::exists(textPath(target), ec) && !overwrite) { s.pendingCopySource = pathText(source); s.pendingCopyTarget = target; s.overwriteSourceRequested = true; return; }
            if (!copyPng(pathText(source), target, overwrite)) s.error = "复制图片失败：" + target;
        }
    }
    refreshAtlasImages(); s.lastEdit = "已添加图片";
}
std::vector<fs::path> resourceFiles(const State& s, const fs::path& path) {
    std::vector<fs::path> paths{path};
    if (!insideAtlasRoot(norm(path), s.textureRoot)) return paths;
    if (isPng(path) && fs::is_regular_file(path)) {
        auto ktx = path; ktx.replace_extension(".ktx");
        for (const auto& file : {u8path(pathText(path) + ".meta"), ktx, u8path(pathText(ktx) + ".meta")})
            if (fs::exists(file)) paths.push_back(file);
    } else if (fs::is_directory(path)) {
        const auto meta = u8path(pathText(path) + ".meta");
        if (fs::exists(meta)) paths.push_back(meta);
    }
    for (const auto& file : paths)
        if (!insideAtlasRoot(norm(file), s.textureRoot)) throw std::runtime_error("关联文件超出 Texture 根目录");
    return paths;
}
bool recycleResource(const std::string& path) {
    auto& s = state();
    if (browserRoot(s, path).empty() || isBrowserRoot(s, path)) { s.error = "不能删除资源根目录或根目录外的文件"; return false; }
    try {
        const auto paths = resourceFiles(s, textPath(path));
        std::wstring names;
        for (const auto& file : paths) {
    if (isHdAtlasDestination(file)) throw std::runtime_error(kHdAtlasUnsupported);
            names += file.wstring(); names.push_back(L'\0');
        }
        names.push_back(L'\0');
        SHFILEOPSTRUCTW op{}; op.wFunc = FO_DELETE; op.pFrom = names.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT;
        if (SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted) { s.error = "移入回收站失败：" + path; return false; }
        std::vector<std::pair<std::string, std::string>> identities;
        for (const auto& file : paths) if (file.extension() != L".meta") identities.emplace_back(pathText(file), std::string());
        relocateCreatorIdentities(identities);
        return true;
    } catch (const std::exception& e) { s.error = e.what(); return false; }
}
bool renamePath(const std::string& path, const std::string& name) {
    auto& s = state(); if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\:*?\"<>|") != std::string::npos) { s.error = "名称无效"; return false; }
    if (browserRoot(s, path).empty() || isBrowserRoot(s, path)) { s.error = "不能重命名资源根目录或根目录外的文件"; return false; }
    const fs::path source = textPath(path), target = source.parent_path() / textPath(name); std::error_code ec;
    if (fs::exists(target, ec)) { s.error = "目标名称已存在：" + pathText(target); return false; }
    std::vector<std::pair<fs::path, fs::path>> moves;
    try {
    if (isHdAtlasDestination(source) || isHdAtlasDestination(target))
        throw std::runtime_error(kHdAtlasUnsupported);
        if (insideAtlasRoot(path, s.textureRoot) && isPng(source) && !isPng(target)) throw std::runtime_error("图片必须保留 PNG 扩展名");
        const auto files = resourceFiles(s, source);
        for (const auto& file : files) {
            fs::path destination = target;
            if (file != source) {
                const auto oldPng = pathText(source), oldFile = pathText(file);
                if (oldFile == oldPng + ".meta") destination = textPath(pathText(target) + ".meta");
                else {
                    destination.replace_extension(".ktx");
                    if (file.extension() == L".meta") destination = textPath(pathText(destination) + ".meta");
                }
            }
            if (browserRoot(s, pathText(destination)) != browserRoot(s, path) || fs::exists(destination))
                throw std::runtime_error("目标已存在或超出资源目录：" + pathText(destination));
    if (isHdAtlasDestination(file) || isHdAtlasDestination(destination))
        throw std::runtime_error(kHdAtlasUnsupported);
            moves.emplace_back(file, destination);
        }
        // Also reject orphaned destination sidecars even when the source has none.
        if (insideAtlasRoot(path, s.textureRoot) && isPng(source)) {
            auto ktx = target; ktx.replace_extension(".ktx");
            for (const auto& file : {ktx, textPath(pathText(target) + ".meta"), textPath(pathText(ktx) + ".meta")})
                if (fs::exists(file)) throw std::runtime_error("目标名称已存在：" + pathText(file));
        }
        size_t done = 0;
        for (; done < moves.size(); ++done) {
            fs::rename(moves[done].first, moves[done].second, ec);
            if (ec) break;
        }
        if (ec) {
            std::string message = "重命名失败：" + ec.message();
            while (done > 0) {
                --done; fs::rename(moves[done].second, moves[done].first, ec);
                if (ec) message += "；恢复失败：" + pathText(moves[done].second) + "：" + ec.message();
            }
            throw std::runtime_error(message);
        }
        try {
            const auto textureMeta = textPath(pathText(target) + ".meta");
            std::string oldTextureMeta, readError;
            const bool renameFrame = insideAtlasRoot(path, s.textureRoot) && isPng(target) && fs::is_regular_file(textureMeta);
            if (renameFrame && !readFileBin(textureMeta, oldTextureMeta, readError)) throw std::runtime_error(readError);
            std::vector<std::pair<std::string, std::string>> identities;
            for (const auto& move : moves) if (move.first.extension() != L".meta") identities.emplace_back(pathText(move.first), pathText(move.second));
            try {
                if (renameFrame) renameCreatorTextureFrame(pathText(target));
                relocateCreatorIdentities(identities);
            } catch (const std::exception& e) {
                if (renameFrame) {
                    std::string restoreError;
                    if (!writeFileBin(textureMeta, oldTextureMeta, restoreError))
                        throw std::runtime_error(std::string(e.what()) + "；META 恢复失败：" + restoreError);
                }
                throw;
            }
        } catch (const std::exception& e) {
            std::string message = std::string("重命名元数据更新失败，恢复资源名称：") + e.what();
            while (done > 0) {
                --done; fs::rename(moves[done].second, moves[done].first, ec);
                if (ec) message += "；恢复失败：" + pathText(moves[done].second) + "：" + ec.message();
            }
            throw std::runtime_error(message);
        }
    } catch (const std::exception& e) { s.error = e.what(); return false; }
    if (s.selectedImages.erase(path)) s.selectedImages.insert(pathText(target));
    if (s.selectedImage == path) s.selectedImage = pathText(target);
    if (s.selectionAnchor == path) s.selectionAnchor = pathText(target);
    s.lastEdit = "已重命名"; s.error.clear();
    if (path == s.selectedDir) s.selectedDir = pathText(target);
    const bool selectedSubdir = s.selectedSubdir == path;
    if (!s.atlasRoot.empty()) scanAtlasBrowser({});
    if (selectedSubdir) s.selectedSubdir = pathText(target);
    return true;
}
void deletePath(const std::string& path) {
    auto& s = state();
    if (!recycleResource(path)) return;
    s.selectedImages.erase(path);
    if (s.selectedImage == path) s.selectedImage.clear();
    if (s.selectionAnchor == path) s.selectionAnchor.clear();
    if (s.selectedSubdir == path) s.selectedSubdir.clear();
    if (path == s.selectedDir) s.selectedDir = pathText(textPath(path).parent_path());
    s.lastEdit = "已移入回收站"; s.error.clear();
    if (!s.atlasRoot.empty()) scanAtlasBrowser({});
}
void openRename(const std::string& path) {
    auto& s = state(); clearInlineRename(s); s.renamePath = path; std::snprintf(s.renameName.data(), s.renameName.size(), "%s", u8path(path).filename().u8string().c_str()); s.renameRequested = true;
}
void openDelete(const std::string& path) { auto& s = state(); s.deletePaths.clear(); s.deletePath = path; s.deleteRequested = true; }
void openDeleteSelection(const std::vector<std::string>& paths) {
    auto& s = state();
    if (paths.empty()) return;
    s.deletePaths = paths;
    s.deletePath = paths.front();
    s.deleteRequested = true;
}
bool deleteSelectedPaths(const std::vector<std::string>& paths) {
    auto& s = state();
    if (paths.empty()) return false;
    bool ok = true;
    for (const auto& path : paths) {
        if (!recycleResource(path)) { ok = false; continue; }
        s.selectedImages.erase(path);
        if (s.selectedImage == path) s.selectedImage.clear();
        if (s.selectionAnchor == path) s.selectionAnchor.clear();
    }
    if (ok) { s.lastEdit = "已移入回收站"; s.error.clear(); }
    refreshAtlasImages();
    return ok;
}
bool validAtlasDirectoryName(const std::string& name) {
    if (name.empty()) return false;
    for (const unsigned char c : name)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    return true;
}
bool createAtlasDirectory(const std::string& parent, const std::string& name) {
    auto& s = state();
    if (!validAtlasDirectoryName(name)) {
        s.error = insideAtlasRoot(parent, s.textureRoot) ? "目录名称必须为英文字母或数字" : "图集名称必须为英文字母或数字";
        s.scanError = false;
        return false;
    }
    const fs::path parentPath = textPath(parent);
    if (browserRoot(s, parent).empty() || !fs::is_directory(parentPath)) {
        s.error = "目标目录不在 UIAtlas2 根目录或 Texture 根目录内";
        return false;
    }
    const fs::path target = parentPath / textPath(name);
    if (isHdAtlasDestination(target)) { s.error = kHdAtlasUnsupported; return false; }
    std::error_code ec;
    if (fs::exists(target, ec)) {
        s.error = "目标名称已存在：" + pathText(target);
        return false;
    }
    if (!fs::create_directory(target, ec)) {
        s.error = std::string(insideAtlasRoot(parent, s.textureRoot) ? "新建目录失败：" : "新建图集失败：") + (ec ? ec.message() : std::string("无法创建目录"));
        return false;
    }
    if (insideAtlasRoot(pathText(target), s.textureRoot)) {
        std::string metaError;
        if (!ensureCreatorFolderMetas(pathText(target), s.textureRoot, metaError)) {
            std::error_code removeError; fs::remove(target, removeError);
            s.error = "新建目录元数据失败：" + metaError;
            s.scanError = false;
            return false;
        }
    }
    const std::string targetText = norm(target);
    s.error.clear();
    s.lastEdit = insideAtlasRoot(parent, s.textureRoot) ? "已新建目录" : "已新建图集";
    if (std::find(s.atlasDirs.begin(), s.atlasDirs.end(), targetText) == s.atlasDirs.end())
        s.atlasDirs.push_back(targetText);
    sortAtlasDirs(s);
    setSelectedDir(targetText, true);
    s.treeOpen[targetText] = true;
    clearTreeSearchKeepSelection(s, true, true);
    return true;
}
void openNewDirectory(const std::string& parent) {
    auto& s = state();
    s.newDirectoryParent = parent;
    s.newDirectoryName.fill('\0');
    s.newDirectoryRequested = true;
    s.error.clear();
}
std::string lowerText(std::string value) {
    for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}
void rebuildTreeRows(State& s) {
    s.treeRows.clear();
    s.visibleTreeRows.clear();
    s.treeRows.reserve(s.atlasDirs.size());
    std::unordered_map<std::string, int> indexes;
    indexes.reserve(s.atlasDirs.size());
    for (const auto& dir : s.atlasDirs) {
        // Resolve defaults before computing visible rows. Drawing an arrow must
        // not turn an implicitly expanded branch into a collapsed one next frame.
        s.treeOpen.try_emplace(dir, dir == s.atlasRoot);
        TreeRow row;
        row.path = dir;
        const auto root = normalizedBrowserRoot(s, dir);
        row.relative = dir == s.atlasRoot ? "." : pathText(textPath(dir).lexically_relative(textPath(root)));
        if (root == s.textureRoot) row.relative = dir == root ? "Texture" : "Texture\\" + row.relative;
        row.relativeLower = lowerText(row.relative);
        row.label = pathText(textPath(dir).filename());
        s.treeRows.push_back(std::move(row));
        indexes[dir] = int(s.treeRows.size()) - 1;
    }
    for (auto& row : s.treeRows) {
        if (row.path == s.atlasRoot || row.path == s.textureRoot) continue;
        const auto parent = norm(textPath(row.path).parent_path());
        const auto it = indexes.find(parent);
        if (it != indexes.end()) {
            row.parent = it->second;
            row.depth = s.treeRows[row.parent].depth + 1;
            s.treeRows[row.parent].hasChild = true;
        }
    }
    const auto query = lowerText(s.treeSearch.data());
    for (auto& row : s.treeRows) row.matches = query.empty() || row.relativeLower.find(query) != std::string::npos;
    for (int i = int(s.treeRows.size()) - 1; i >= 0; --i) {
        auto& row = s.treeRows[i];
        row.branch = row.matches;
        if (row.parent >= 0 && row.branch) s.treeRows[row.parent].branch = true;
    }
    for (int i = 0; i < int(s.treeRows.size()); ++i) {
        if (s.treeRows[i].branch) continue;
        for (int child = 0; child < int(s.treeRows.size()); ++child) {
            if (!s.treeRows[child].matches) continue;
            for (int parent = s.treeRows[child].parent; parent >= 0; parent = s.treeRows[parent].parent) {
                if (parent == i) { s.treeRows[i].branch = true; break; }
            }
            if (s.treeRows[i].branch) break;
        }
    }
    for (int i = 0; i < int(s.treeRows.size()); ++i) {
        const auto& row = s.treeRows[i];
        if (!row.branch) continue;
        bool visible = true;
        for (int parent = row.parent; parent >= 0; parent = s.treeRows[parent].parent) {
            const auto it = s.treeOpen.find(s.treeRows[parent].path);
            if (it != s.treeOpen.end() && !it->second) { visible = false; break; }
        }
        if (visible) s.visibleTreeRows.push_back(i);
    }
}
void updateTreeSearch(State& s) {
    const std::string query = lowerText(s.treeSearch.data());
    if (query == s.treeSearchKey) return;
    s.treeSearchKey = query;
    s.treeScrollTop = true;
    // A new query cancels a pending reveal request (it belongs to the previous view).
    clearPendingFilteredReveal(s);
    rebuildTreeRows(s);
    if (query.empty()) { expandSelectedPath(s); return; }
    // Open every ancestor of a matching branch once when the query changes.
    // Users can still close a branch afterwards with its independent arrow.
    for (const auto& row : s.treeRows) {
        if (!row.matches) continue;
        expandPath(s, row.path, false);
    }
}
void syncPathBuffer(State& s, const std::string& id, const std::string& path) {
    auto& buffer = s.pathBuffers[id];
    if (std::string(buffer.data()) == path) return;
    std::snprintf(buffer.data(), buffer.size(), "%s", path.c_str());
}
void drawReadOnlyPath(State& s, const char* id, const std::string& path, const Record& record, bool = false, float reserveRight = 0.0f) {
    syncPathBuffer(s, id, path);
    const float width = reserveRight > 0.0f
        ? std::max(1.0f, ImGui::GetContentRegionAvail().x - reserveRight)
        : -1.0f;
    ImGui::SetNextItemWidth(width);
    auto& buffer = s.pathBuffers[id];
    ImGui::InputText(id, buffer.data(), buffer.size(), ImGuiInputTextFlags_ReadOnly);
    record(id);
}
// Folder outline matching the inspector button: icon only, no label.
bool folderIconButton(const char* id, const char* tooltip) {
    const float size = ImGui::GetFrameHeight();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    draw->AddRectFilled(origin, ImVec2(origin.x + size, origin.y + size),
        ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_Button), 2);
    draw->AddRect(ImVec2(origin.x + size * .20f, origin.y + size * .30f), ImVec2(origin.x + size * .46f, origin.y + size * .40f), color);
    draw->AddRect(ImVec2(origin.x + size * .20f, origin.y + size * .38f), ImVec2(origin.x + size * .80f, origin.y + size * .74f), color);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
    return pressed;
}
void ensurePreviewTexture(State& s, const std::string& path) {
    if (s.previewPath == path) return;
    retireTexture(s, s.previewTexture);
    s.previewTexture = nullptr; s.previewPath = path; s.previewWidth = s.previewHeight = 0;
    s.previewModeAutomatic = true;
    if (!path.empty()) queuePreview(s, path);
}
void updateAutomaticPreviewMode(State& s, ImVec2 canvasSize) {
    if (!s.previewModeAutomatic || s.previewWidth <= 0 || s.previewHeight <= 0) return;
    s.previewMode = s.previewWidth <= canvasSize.x && s.previewHeight <= canvasSize.y ? 1 : 0;
}
void drawCheckerboard(ImDrawList* draw, ImVec2 min, ImVec2 max, float cell) {
    const ImU32 a = IM_COL32(65, 65, 70, 255), b = IM_COL32(49, 49, 53, 255);
    draw->AddRectFilled(min, max, b);
    for (float y = min.y; y < max.y; y += cell) for (float x = min.x; x < max.x; x += cell) {
        const int ix = int((x - min.x) / cell), iy = int((y - min.y) / cell);
        if ((ix + iy) % 2 == 0) draw->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + cell, max.x), std::min(y + cell, max.y)), a);
    }
}
// Match the SpriteFrame reference picker without changing thumbnail sizing.
void drawThumbnailCard(ImDrawList* draw, ImVec2 min, ImVec2 max, bool hovered, bool selected, float scale) {
    draw->AddRectFilled(min, max,
        hovered ? IM_COL32(43, 44, 50, 255) : IM_COL32(29, 29, 33, 255), 2 * scale);
    draw->AddRect(min, max, IM_COL32(63, 63, 69, 255), 2 * scale);
    if (selected) draw->AddRect(min, max, IM_COL32(76, 142, 240, 255), 2 * scale, 0, 2 * scale);
}
void drawThumbnailImage(State& s, const std::string& path, ImVec2 min, ImVec2 max, float scale) {
    drawCheckerboard(ImGui::GetWindowDrawList(), min, max, 8 * scale);
    auto it = s.textures.find(path); if (it == s.textures.end() || !it->second) return;
    const auto sizeIt = s.textureSizes.find(path); if (sizeIt == s.textureSizes.end()) return;
    const float factor = std::min({1.0f, (max.x - min.x) / sizeIt->second.first, (max.y - min.y) / sizeIt->second.second});
    const ImVec2 size(sizeIt->second.first * factor, sizeIt->second.second * factor);
    ImVec2 origin(min.x + (max.x - min.x - size.x) * .5f, min.y + (max.y - min.y - size.y) * .5f);
    // Keep native-size pixels on pixel boundaries instead of blurring at half pixels.
    if (factor == 1.0f) { origin.x = std::round(origin.x); origin.y = std::round(origin.y); }
    ImGui::GetWindowDrawList()->AddImage(drawTextureId(s, it->second), origin, ImVec2(origin.x + size.x, origin.y + size.y));
}
// Folder tile for the subdirectory entries listed above the PNG thumbnails.
void drawFolderGlyph(ImDrawList* draw, ImVec2 min, ImVec2 max, ImU32 color) {
    const float w = max.x - min.x, h = max.y - min.y;
    if (w <= 2 || h <= 2) return;
    const ImVec2 tabMin(min.x, min.y + h * 0.10f);
    const ImVec2 tabMax(min.x + w * 0.46f, min.y + h * 0.40f);
    const ImVec2 bodyMin(min.x, min.y + h * 0.28f);
    const ImVec2 bodyMax(max.x, max.y - h * 0.04f);
    draw->AddRectFilled(tabMin, tabMax, color, 2.0f);
    draw->AddRectFilled(bodyMin, bodyMax, color, 2.0f);
}
void drawClippedText(ImDrawList* draw, ImVec2 pos, float width, const std::string& text, ImU32 color) {
    if (width <= 0) return;
    draw->PushClipRect(pos, ImVec2(pos.x + width, pos.y + ImGui::GetTextLineHeight()), true);
    draw->AddText(pos, color, text.c_str());
    draw->PopClipRect();
}
void drawThumbnailLabel(ImDrawList* draw, ImVec2 pos, float width, const std::string& text) {
    if (width <= 0) return;
    std::string label = text;
    if (ImGui::CalcTextSize(label.c_str()).x > width) {
        const float dots = ImGui::CalcTextSize("...").x;
        while (!label.empty() && ImGui::CalcTextSize(label.c_str()).x + dots > width) {
            size_t at = label.size() - 1;
            while (at > 0 && (static_cast<unsigned char>(label[at]) & 0xc0) == 0x80) --at;
            label.resize(at);
        }
        label += "...";
    }
    drawClippedText(draw, pos, width, label, ImGui::GetColorU32(ImGuiCol_Text));
}
bool drawAtlasTree(const Record& record) {
    auto& s = state(); bool changed = false;
    s.treeShown = true;
    auto* treeWindow = ImGui::GetCurrentWindow();
    if ((ImGui::IsWindowHovered() && (ImGui::GetIO().MouseWheel != 0 || ImGui::GetIO().MouseWheelH != 0)) ||
        ImGui::GetActiveID() == ImGui::GetWindowScrollbarID(treeWindow, ImGuiAxis_Y))
        clearPendingFilteredReveal(s);
    rebuildTreeRows(s);
    updateTreeSearch(s);
    rebuildTreeRows(s);
    if (!s.reveal.path.empty() && !s.atlasBrowserLoading &&
        std::none_of(s.treeRows.begin(), s.treeRows.end(), [&](const TreeRow& row) { return row.path == s.reveal.path; }))
        clearPendingFilteredReveal(s);
    if (s.treeScrollTop) { ImGui::SetScrollY(0); s.treeScrollTop = false; }
    for (const int rowIndex : s.visibleTreeRows) {
        const auto row = s.treeRows[rowIndex];
        const auto dir = row.path;
        const auto rel = row.relative;
        const int depth = row.depth;
        const bool selected = dir == s.selectedDir;
        ImGui::PushID(dir.c_str());
        const float indent = depth ? depth * ImGui::GetStyle().IndentSpacing : 0.0f;
        if (indent > 0.0f) ImGui::Indent(indent);
        const auto label = row.label;
        const bool hasChild = row.hasChild;
        if (hasChild) {
            bool& open = s.treeOpen.at(dir);
            if (ImGui::ArrowButton("##toggle", open ? ImGuiDir_Down : ImGuiDir_Right)) {
                open = !open; clearPendingFilteredReveal(s);
            }
            record((std::string("atlas-tree-toggle:") + rel).c_str()); ImGui::SameLine(0, 4.0f);
        } else ImGui::Dummy(ImVec2(ImGui::GetFrameHeight(), 0)), ImGui::SameLine(0, 4.0f);
        // 目录改名：输入框就地替换行标签，回车提交、Esc 取消、点别处失焦提交（与缩略图改名一致）。
        const bool renaming = s.dirRenameActive && s.dirRenamePath == dir;
        if (renaming) {
            ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x));
            if (s.dirRenameFocusPending) {
                ImGui::SetKeyboardFocusHere();
                s.dirRenameFocusPending = false;
            }
            const bool submitted = ImGui::InputText("##atlas-dir-rename", s.dirRenameName.data(),
                s.dirRenameName.size(), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            record("atlas-dir-rename");
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                clearDirRename(s);
            } else if (submitted) {
                s.dirRenameCommitPending = true;
                s.dirRenameCommitOnBlur = false;
            } else if (ImGui::IsItemDeactivated()) {
                s.dirRenameCommitPending = true;
                s.dirRenameCommitOnBlur = true;
            }
        } else {
            // AllowDoubleClick makes ImGui suppress the second release of a double-click
            // (ButtonBehavior's is_double_click_release), so the click action below runs
            // once per single click instead of once per release.
            const bool clicked = ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick);
            const bool doubleClicked = ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            if (clicked && !doubleClicked) {
                clearPendingFilteredReveal(s);
                // Re-clicking the current directory must not reload it (which releases
                // its textures, clears the selected image and rescans the directory),
                // and no click may move the tree: reveal only stays for callers that
                // locate a directory on purpose.
                if (dir != s.selectedDir) queueSelectedDir(s, dir);
                // Selecting a directory also opens its children; the arrow still owns collapsing.
                if (hasChild) s.treeOpen[dir] = true;
            }
            if (doubleClicked && s.treeSearch[0]) {
                // Capture a path and viewport offset, never a reference into treeRows.
                clearPendingFilteredReveal(s);
                queueSelectedDir(s, dir);
                s.treeSearch[0] = '\0'; s.treeSearchKey.clear();
                s.treeScrollTop = false; s.ensureDirVisible = false;
                expandPath(s, dir, false);
                const auto& viewport = ImGui::GetCurrentWindow()->InnerRect;
                s.reveal.path = dir;
                s.reveal.requestedFrame = ImGui::GetFrameCount();
                s.reveal.anchor = ImGui::GetItemRectMin().y >= viewport.Min.y &&
                                  ImGui::GetItemRectMax().y <= viewport.Max.y;
                s.reveal.viewportY = ImGui::GetItemRectMin().y - viewport.Min.y;
            }
        }
        if (selected && s.ensureDirVisible) {
            ImGui::SetScrollHereY(0.5f); s.ensureDirVisible = false; ++s.selectionReveals;
        }
        if (dir == s.reveal.path && ImGui::GetFrameCount() > s.reveal.requestedFrame) {
            auto* window = ImGui::GetCurrentWindow();
            const auto& viewport = window->InnerRect;
            const auto rowMin = ImGui::GetItemRectMin(), rowMax = ImGui::GetItemRectMax();
            const float contentY = rowMin.y - window->Pos.y + window->Scroll.y;
            const bool visible = rowMin.y >= viewport.Min.y && rowMax.y <= viewport.Max.y;
            const bool stable = s.reveal.appliedFrame >= 0 &&
                s.reveal.appliedFrame < ImGui::GetFrameCount() &&
                s.reveal.generation == s.browserGeneration &&
                std::abs(contentY - s.reveal.contentY) <= 1 &&
                std::abs(viewport.GetHeight() - s.reveal.viewportHeight) <= 1;
            if (stable && visible && !s.atlasBrowserLoading) {
                ++s.edgeReveals;
                clearPendingFilteredReveal(s);
            } else {
                // BeginChild applies last frame's scroll target. Verify on a later
                // frame, including after an asynchronous tree/metadata update.
                if (s.reveal.anchor && (!stable || !visible)) {
                    const float offset = std::clamp(s.reveal.viewportY, 0.0f,
                        std::max(0.0f, viewport.GetHeight() - (rowMax.y - rowMin.y)));
                    ImGui::SetScrollFromPosY(window,
                        rowMin.y - window->Pos.y - offset, 0.0f);
                } else if (!visible) {
                    ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY | ImGuiScrollFlags_NoScrollParent);
                }
                s.reveal.appliedFrame = ImGui::GetFrameCount();
                s.reveal.contentY = contentY;
                s.reveal.viewportHeight = viewport.GetHeight();
                s.reveal.generation = s.browserGeneration;
            }
        }
        record((std::string("atlas-dir:") + rel).c_str());
        // Do not begin a popup while the tree child window is active. A popup
        // opened here becomes a child of that window and repeated right-clicks
        // can make Dear ImGui trim the modal popup from the stack. Capture the
        // row target and open the shared menu after the table is closed.
        // IsMouseHoveringRect is clipped to the tree, but it does not know that
        // a modal is open. Require the release to belong to this row and to land
        // inside the atlas dialog, otherwise a right-click on the main window
        // behind the dialog is also treated as a directory click.
        const ImRect rowRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        if (!renaming && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
            rowRect.Contains(mouse) &&
            ImRect(s.dialogMin, s.dialogMax).Contains(mouse)) {
            s.contextMenuDir = dir;
            s.contextMenuRequested = true;
            // Windows Explorer also makes the right-clicked row the current one.
            // Select it exactly like a left click (no scroll, expand children) so
            // the menu target and the middle pane always show the same directory.
            clearPendingFilteredReveal(s);
            if (dir != s.selectedDir) queueSelectedDir(s, dir);
            if (hasChild) s.treeOpen[dir] = true;
        }
        if (indent > 0.0f) ImGui::Unindent(indent);
        ImGui::PopID();
    }
    if (s.dirRenameCommitPending) {
        s.dirRenameCommitPending = false;
        commitDirRename(s);
    }
    // F2 over the tree starts the Windows-style inline rename of the current directory.
    const auto& treeIo = ImGui::GetIO();
    if (!s.dirRenameActive && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && !treeIo.WantTextInput &&
        !ImGui::IsAnyItemActive() && !treeIo.KeyCtrl && !treeIo.KeyShift && !treeIo.KeyAlt && !treeIo.KeySuper &&
        ImGui::IsKeyPressed(ImGuiKey_F2, false))
        beginDirRename(s, s.selectedDir);
    if (s.atlasDirs.size() == 1) ImGui::TextDisabled("暂无图集子目录");
    return changed;
}
// Reclaim the former two message lines and progress/result row for output paths.
float reclaimedFooterHeight() {
    return 2 * ImGui::GetTextLineHeight() + ImGui::GetFrameHeight() +
        2 * ImGui::GetStyle().ItemSpacing.y;
}
float outputPathPanelHeight(const State& s) {
    if (!s.request.pack && !s.preview.value("ok", false)) return 0.0f;
    const auto& style = ImGui::GetStyle();
    return style.WindowPadding.y * 2 + ImGui::GetTextLineHeight() * 5.0f +
        (s.request.pack ? reclaimedFooterHeight() : 0.0f);
}
float wrappedTextHeight(const std::string& text, float width) {
    if (text.empty()) return 0.0f;
    return ImGui::CalcTextSize(text.c_str(), nullptr, false, std::max(1.0f, width)).y;
}
std::string footerMessage(State& s) {
    if (!s.error.empty()) return s.error;
    if (textureSelected(s)) {
        if (!s.textureSelection.is_object() || s.textureScanRequest.output != s.selectedDir) return {};
        std::string message;
        if (s.textureSelection.value("ok", false) && s.textureSelection["files"].empty() && s.textureSelection["errors"].empty())
            message = "当前目录没有需要转换的图片";
        else if (!s.textureSelection.value("errors", ordered_json::array()).empty())
            message = "部分资源存在 SVN 异常，已跳过；详情见保存目录说明。";
        if (s.textureSelection.value("mode", "") == "records") {
            if (!message.empty()) message += "\n";
            message += "SVN 不可用，已采用本地转换记录；详情见保存目录说明。";
        }
        return message;
    }
    if (!s.preview.value("ok", false)) {
        const auto previewError = s.preview.value("error", std::string());
        if (previewError != "请输入有效的图集名称，不要包含路径或文件扩展名" &&
            previewError != "没有找到待处理的PNG图片") return previewError;
    }
    return {};
}
struct FooterPresentation {
    bool running = false;
    bool phased = false;
    std::string message;
    std::string result;
    int done = 0, total = 0;
};
FooterPresentation footerPresentation(State& s, bool running) {
    FooterPresentation footer;
    footer.running = running;
    footer.phased = s.request.pack && !s.refreshing && !s.textureTask && !textureSelected(s);
    if (running) {
        std::lock_guard<std::mutex> lock(s.mutex);
        footer.message = s.stage; footer.done = s.done; footer.total = s.total;
        if (footer.phased && footer.total <= 0) footer.total = kPackProgressStages;
    } else {
        footer.message = footerMessage(s);
        if (s.result.is_object() && s.result.contains("completed"))
            footer.result = "上次结果：完成 " + std::to_string(s.result.value("completed", 0)) +
                "，失败 " + std::to_string(s.result.value("failed", 0)) +
                "，未处理 " + std::to_string(s.result.value("remaining", 0));
    }
    return footer;
}
// Browser footers always occupy one row, regardless of task state.
float atlasFooterHeight(bool pack, const FooterPresentation& footer, float width) {
    const auto& style = ImGui::GetStyle();
    float reserve = style.SeparatorSize + style.ItemSpacing.y;
    if (!pack && footer.running) {
        reserve += std::max(ImGui::GetTextLineHeight(), wrappedTextHeight(footer.message, width)) + style.ItemSpacing.y;
        reserve += ImGui::GetFrameHeight() + style.ItemSpacing.y;
    } else if (!pack) {
        if (!footer.message.empty()) reserve += wrappedTextHeight(footer.message, width) + style.ItemSpacing.y;
        if (!footer.result.empty()) reserve += ImGui::GetTextLineHeightWithSpacing();
    }
    reserve += ImGui::GetFrameHeight();
    return reserve + style.WindowPadding.y;
}
void drawCompactAtlasStatus(const FooterPresentation& footer, float width, float scale, const Record& record) {
    auto& s = state();
    const auto& style = ImGui::GetStyle();
    const float height = ImGui::GetFrameHeight();
    std::string details = footer.result;
    if (!footer.message.empty()) {
        if (!details.empty()) details += "\n";
        details += footer.message;
    }
    std::string line = details;
    std::replace(line.begin(), line.end(), '\n', ' ');
    std::replace(line.begin(), line.end(), '\r', ' ');
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("atlas-footer-message-area", ImVec2(width, height), ImGuiChildFlags_None,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
    std::string progressLabel;
    float progressFraction = 0;
    if (footer.running) {
        progressFraction = footer.total > 0 ? std::clamp(float(footer.done) / footer.total, 0.0f, 1.0f) : 0;
        progressLabel = footer.phased
            ? "阶段 " + std::to_string(std::clamp(footer.done + 1, 1, footer.total)) + "/" + std::to_string(footer.total)
            : std::to_string(footer.done) + " / " + std::to_string(footer.total);
        ImGui::ProgressBar(progressFraction,
            ImVec2(std::min(160 * scale, width * 0.35f), height), progressLabel.c_str());
        record("atlas-progress");
        ImGui::SameLine();
        details = progressLabel + (details.empty() ? "" : "\n" + details);
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float textWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 textSize = ImGui::CalcTextSize(line.c_str());
    const bool truncated = textSize.x > textWidth;
    ImGui::Dummy(ImVec2(textWidth, height));
    if (!footer.message.empty()) record("atlas-footer-message");
    if (!footer.result.empty()) record("atlas-footer-result");
    const ImVec2 textPos(pos.x, pos.y + style.FramePadding.y);
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), textPos,
        ImVec2(pos.x + textWidth, textPos.y + textSize.y), pos.x + textWidth,
        line.c_str(), nullptr, &textSize);
    ImGui::EndChild(); record("atlas-footer-message-area");
    ImGui::PopStyleVar();
    const ImVec2 statusMin = ImGui::GetItemRectMin();
    const bool hovered = ImGui::IsItemHovered();
    bool tooltipShown = false;
    float tooltipScrollY = 0, tooltipScrollMaxY = 0;
    if (hovered && !details.empty()) {
        const auto* viewport = ImGui::GetMainViewport();
        const float margin = 16 * scale;
        const float tipWidth = std::min(640 * scale, std::max(1.0f,
            viewport->WorkSize.x - margin * 2 - style.WindowPadding.x * 2 - style.ScrollbarSize));
        const float maxHeight = viewport->WorkSize.y * 0.6f;
        const bool scrollable = wrappedTextHeight(details, tipWidth) + style.WindowPadding.y * 2 > maxHeight;
        if (scrollable) {
            const float windowWidth = tipWidth + style.WindowPadding.x * 2 + style.ScrollbarSize;
            ImGui::SetNextWindowSize(ImVec2(windowWidth, maxHeight));
            ImGui::SetNextWindowPos(ImVec2(
                std::clamp(statusMin.x, viewport->WorkPos.x + margin,
                    viewport->WorkPos.x + viewport->WorkSize.x - margin - windowWidth),
                std::max(viewport->WorkPos.y + margin, statusMin.y - maxHeight - style.ItemSpacing.y)));
        }
        if (ImGui::BeginTooltip()) {
            if (s.footerTooltipText != details) ImGui::SetScrollY(0);
            s.footerTooltipText = details;
            if (scrollable) {
                ImGui::TextDisabled("悬停状态栏时滚动鼠标滚轮查看全文");
                // Tooltips do not accept mouse input. Forward wheel input from
                // the hovered status row so even very long errors stay readable.
                if (ImGui::GetIO().MouseWheel != 0)
                    ImGui::SetScrollY(ImGui::GetScrollY() - ImGui::GetIO().MouseWheel * ImGui::GetTextLineHeight() * 3);
            }
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + tipWidth);
            ImGui::TextUnformatted(details.c_str()); record("atlas-footer-tooltip");
            ImGui::PopTextWrapPos();
            tooltipScrollY = ImGui::GetScrollY(); tooltipScrollMaxY = ImGui::GetScrollMaxY();
            ImGui::EndTooltip();
            tooltipShown = true;
        }
    }
    if (s.layoutTest) s.layoutSamples.push_back({{"message", footer.message}, {"truncated", truncated},
        {"progressLabel", progressLabel}, {"progressFraction", progressFraction},
        {"tooltipText", tooltipShown ? details : ""}, {"frameHeight", height},
        {"tooltipScrollY", tooltipScrollY}, {"tooltipScrollMaxY", tooltipScrollMaxY},
        {"reclaimedHeight", reclaimedFooterHeight()}, {"basePathHeight",
            style.WindowPadding.y * 2 + ImGui::GetTextLineHeight() * 5.0f}});
    ImGui::SameLine();
}
// Thumbnail context menu. Del/F2 mirror the shortcuts of the thumbnail pane, so
// the right-click menu advertises them instead of the folder shortcut.
void drawThumbnailMenu(const std::string& imagePath, const Record& record) {
    if (!ImGui::BeginPopupContextItem("##atlas-image-menu")) return;
    if (ImGui::MenuItem("删除", "Del")) openDelete(imagePath);
    if (ImGui::MenuItem("重命名", "F2")) openRename(imagePath);
    ImGui::Separator();
    if (ImGui::MenuItem("打开所在目录")) openExplorer(imagePath);
    record("atlas-image-open-directory-menu");
    ImGui::EndPopup();
}
// Return an action for the caller to apply after the thumbnail traversal.
int drawFolderThumbnailMenu(const std::string& dir, const Record& record) {
    int action = 0;
    if (!ImGui::BeginPopupContextItem("##atlas-subdir-menu")) return action;
    if (ImGui::MenuItem("删除", "Del")) action = 1;
    record("atlas-subdir-delete-menu");
    if (ImGui::MenuItem("重命名", "F2")) action = 2;
    record("atlas-subdir-rename-menu");
    ImGui::Separator();
    if (ImGui::MenuItem("打开所在目录")) openExplorer(dir, true);
    record("atlas-subdir-open-directory-menu");
    ImGui::EndPopup();
    return action;
}
void drawAtlasEditor(HWND owner, float scale, const Record& record, bool& changed, float footerY) {
    auto& s = state();
    const std::string activePath = s.selectedImage.empty() ? s.selectedDir : s.selectedImage;
    const float openGap = ImGui::GetStyle().ItemSpacing.x;
    const float openSize = ImGui::GetFrameHeight();
    drawReadOnlyPath(s, "##atlas-active-path", activePath, record, false, openSize + openGap);
    ImGui::SameLine(0, openGap);
    ImGui::BeginDisabled(activePath.empty());
    if (folderIconButton("##atlas-open-active-path", "打开目录") && !activePath.empty()) openExplorer(activePath);
    ImGui::EndDisabled();
    record("atlas-open-active-path");
    ImGui::Separator();
    const float pathHeight = outputPathPanelHeight(s);
    const float bodyHeight = std::max(80.0f * scale,
        footerY - ImGui::GetCursorPosY() - pathHeight - ImGui::GetStyle().ItemSpacing.y * 2);
    if (ImGui::BeginTable("atlas-editor-columns", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("目录", ImGuiTableColumnFlags_WidthStretch, 0.22f);
        ImGui::TableSetupColumn("缩略图", ImGuiTableColumnFlags_WidthStretch, 0.52f);
        ImGui::TableSetupColumn("预览", ImGuiTableColumnFlags_WidthStretch, 0.26f);
        ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
        const float clearWidth = ImGui::GetFrameHeight();
        ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - clearWidth - ImGui::GetStyle().ItemSpacing.x));
        ImGui::InputTextWithHint("##atlas-tree-search", "搜索目录名或相对路径", s.treeSearch.data(), s.treeSearch.size()); record("atlas-tree-search");
        ImGui::SameLine(0, ImGui::GetStyle().ItemSpacing.x);
        if (ImGui::Button("×", ImVec2(clearWidth, 0))) clearTreeSearchKeepSelection(s);
        record("atlas-tree-clear");
        const float treeHeight = std::max(1.0f, bodyHeight - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.y);
        ImGui::BeginChild("atlas-directory-tree", ImVec2(0, treeHeight), ImGuiChildFlags_Borders);
        if (s.atlasBrowserLoading && !s.atlasBrowserReady) ImGui::TextDisabled("正在扫描图集目录…");
        else if (s.atlasBrowserReady) drawAtlasTree(record);
        else ImGui::TextDisabled("UIAtlas2 目录不存在");
        s.treeScrollY = ImGui::GetScrollY();
        ImGui::EndChild(); record("atlas-directory-tree");
        ImGui::TableSetColumnIndex(1);
        // Keep the toolbar outside the scrolling image area.
        ImGui::BeginChild("atlas-editor-thumbnails", ImVec2(0, bodyHeight), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        bool thumbnailPaneHovered = false;
        ImGui::BeginGroup();
        if (ui::viewButton("##atlas-grid-view", s.gridView, true)) s.gridView = true; record("atlas-view-grid");
        ImGui::SameLine(); if (ui::viewButton("##atlas-list-view", !s.gridView, false)) s.gridView = false; record("atlas-view-list");
        ImGui::SameLine(); if (ImGui::Button("-")) s.thumbnailSize = std::max(64.0f, s.thumbnailSize - 8.0f); record("atlas-thumbnail-minus");
        ImGui::SameLine(); ImGui::SetNextItemWidth(110 * scale); ImGui::SliderFloat("##atlas-thumb-size", &s.thumbnailSize, 64, 160, "%.0f px"); record("atlas-thumbnail-size");
        ImGui::SameLine(); if (ImGui::Button("+")) s.thumbnailSize = std::min(160.0f, s.thumbnailSize + 8.0f); record("atlas-thumbnail-plus");
        // Adding sources belongs to the thumbnail pane; keep the group flush right.
        const ImGuiStyle& style = ImGui::GetStyle();
        const char* addLabel = "添加图片";
        const float addWidth = ImGui::CalcTextSize(addLabel).x + style.FramePadding.x * 2;
        ImGui::SameLine();
        const float addAvail = ImGui::GetContentRegionAvail().x;
        if (addAvail >= addWidth) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + addAvail - addWidth);
        } else {
            // Wrap to a second toolbar row when the pane is too narrow to share one row.
            ImGui::NewLine();
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                std::max(0.0f, ImGui::GetContentRegionAvail().x - addWidth));
        }
        if (ImGui::Button(addLabel)) {
            const auto paths = picker(owner, s.selectedDir, false);
            if (!paths.empty()) {
                importPaths(paths);
                changed = true;
            }
        }
        record("atlas-add-files");
        ImGui::EndGroup(); record("atlas-thumbnail-toolbar"); ImGui::Separator();
        // Reserve the scrollbar even for short lists so adaptive tiles stay stable.
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild("atlas-thumbnail-content", ImVec2(0, std::max(1.0f, ImGui::GetContentRegionAvail().y)),
                          ImGuiChildFlags_None, ImGuiWindowFlags_AlwaysVerticalScrollbar);
        ImGui::PopStyleVar();
        const size_t entryCount = s.atlasSubdirs.size() + s.atlasImages.size();
        std::string clickedPath, renameDirectory, deleteDirectory;
        bool clickedDirectory = false, enterDirectory = false;
        const bool ctrlClick = ImGui::GetIO().KeyCtrl, shiftClick = ImGui::GetIO().KeyShift;
        if (entryCount == 0) ImGui::TextDisabled("当前目录没有图片或子目录");
        if (s.gridView) {
            const float available = std::max(1.0f, ImGui::GetContentRegionAvail().x);
            const float minimumCellWidth = (s.thumbnailSize + 18) * scale;
            const float columnGap = ImGui::GetStyle().CellPadding.x * 2;
            // Reserve all columns that fit, even in sparse rows, then share the remaining width.
            const int columns = std::max(1, int((available + columnGap) / (minimumCellWidth + columnGap)));
            if (ImGui::BeginTable("atlas-thumbnail-grid", columns,
                                  ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
                for (const auto& dir : s.atlasSubdirs) {
                    ImGui::TableNextColumn(); ImGui::PushID(dir.c_str());
                    const float cellWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
                    const float side = std::max(1.0f, cellWidth - 18 * scale);
                    const float labelHeight = ImGui::GetTextLineHeightWithSpacing() + 8 * scale;
                    const float cellHeight = side + labelHeight;
                    const ImVec2 cellMin = ImGui::GetCursorScreenPos();
                    ImGui::InvisibleButton("##subdir", ImVec2(cellWidth, cellHeight));
                    const ImVec2 cellMax = ImGui::GetItemRectMax();
                    const bool hovered = ImGui::IsItemHovered();
                    const bool itemClicked = ImGui::IsItemClicked();
                    // Double-click enters the folder, single click only highlights it.
                    const bool doubleClicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                    const bool selected = s.selectedSubdir == dir;
                    auto* draw = ImGui::GetWindowDrawList();
                    drawThumbnailCard(draw, cellMin, cellMax, hovered, selected, scale);
                    const float iconWidth = side * 0.8f;
                    const float iconHeight = iconWidth * 0.76f;
                    const ImVec2 iconMin(cellMin.x + (cellWidth - iconWidth) * 0.5f,
                                         cellMin.y + (side - iconHeight) * 0.5f);
                    const ImVec2 iconMax(iconMin.x + iconWidth, iconMin.y + iconHeight);
                    drawFolderGlyph(draw, iconMin, iconMax, ImGui::GetColorU32(ImGuiCol_TextDisabled));
                    const auto label = pathText(textPath(dir).filename());
                    const float labelWidth = ImGui::CalcTextSize(label.c_str()).x;
                    const float labelAvail = std::max(1.0f, cellWidth - 8 * scale);
                    const float labelX = labelWidth > labelAvail
                        ? cellMin.x + 4 * scale
                        : cellMin.x + (cellWidth - labelWidth) * 0.5f;
                    record("atlas-subdir");
                    record(("atlas-subdir:" + dir).c_str());
                    if (selected) record("atlas-subdir-selected");
                    if (itemClicked || doubleClicked || (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right))) {
                        clickedPath = dir; clickedDirectory = true; enterDirectory = doubleClicked;
                    }
                    const int menuAction = drawFolderThumbnailMenu(dir, record);
                    if (menuAction == 1) deleteDirectory = dir;
                    if (menuAction == 2) renameDirectory = dir;
                    const bool inlineEditing = drawInlineRenameInput(s, dir,
                        ImVec2(cellMin.x + 4 * scale, cellMin.y + side + 2 * scale), labelAvail, record);
                    if (inlineEditing) {
                        ImGui::SetCursorScreenPos(ImVec2(cellMin.x, cellMax.y));
                        ImGui::Dummy(ImVec2(0, 0));
                    }
                    if (!inlineEditing)
                        drawClippedText(draw, ImVec2(labelX, cellMin.y + side + 4 * scale), labelAvail,
                                        label, ImGui::GetColorU32(ImGuiCol_Text));
                    ImGui::PopID();
                }
                for (const auto& imagePath : s.atlasImages) {
                    ImGui::TableNextColumn(); ImGui::PushID(imagePath.c_str());
                    const float cellWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
                    const float side = std::max(1.0f, cellWidth - 18 * scale);
                    const float labelHeight = ImGui::GetTextLineHeightWithSpacing() + 8 * scale;
                    const float cellHeight = side + labelHeight;
                    const ImVec2 cellMin = ImGui::GetCursorScreenPos();
                    ImGui::InvisibleButton("##thumb", ImVec2(cellWidth, cellHeight));
                    const ImVec2 cellMax = ImGui::GetItemRectMax();
                    if (ImGui::IsRectVisible(cellMin, cellMax)) queueThumbnail(s, imagePath);
                    const bool hovered = ImGui::IsItemHovered();
                    const bool itemClicked = ImGui::IsItemClicked();
                    const bool selected = s.selectedImages.count(imagePath) > 0;
                    auto* draw = ImGui::GetWindowDrawList();
                    drawThumbnailCard(draw, cellMin, cellMax, hovered, selected, scale);
                    const ImVec2 imageMin(cellMin.x + (cellWidth - side) * 0.5f, cellMin.y + 4 * scale);
                    const ImVec2 imageMax(imageMin.x + side, imageMin.y + side);
                    drawThumbnailImage(s, imagePath, imageMin, imageMax, scale);
                    const auto label = pathText(textPath(imagePath).filename());
                    const float labelAvail = std::max(1.0f, cellWidth - 8 * scale);
                    const bool inlineEditing = drawInlineRenameInput(s, imagePath,
                        ImVec2(cellMin.x + 4 * scale, imageMax.y + 2 * scale), labelAvail, record);
                    if (!inlineEditing)
                        drawThumbnailLabel(draw, ImVec2(cellMin.x + 4 * scale, imageMax.y + 4 * scale),
                                           labelAvail, label);
                    if (itemClicked) {
                        clickedPath = imagePath; clickedDirectory = false;
                    }
                    record("atlas-thumbnail");
                    record(("atlas-thumbnail:" + imagePath).c_str());
                    if (selected) record("atlas-thumbnail-selected");
                    if (selected && s.selectedImages.size() > 1) record("atlas-thumbnail-multi-selected");
                    drawThumbnailMenu(imagePath, record);
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        } else {
            for (const auto& dir : s.atlasSubdirs) {
                ImGui::PushID(dir.c_str());
                const float rowWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
                const float rowHeight = std::max(48 * scale, ImGui::GetTextLineHeightWithSpacing() * 2 + 8 * scale);
                const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##subdir", ImVec2(rowWidth, rowHeight));
                const ImVec2 rowMax = ImGui::GetItemRectMax();
                const bool hovered = ImGui::IsItemHovered();
                const bool itemClicked = ImGui::IsItemClicked();
                const bool doubleClicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                const bool selected = s.selectedSubdir == dir;
                auto* draw = ImGui::GetWindowDrawList();
                drawThumbnailCard(draw, rowMin, rowMax, hovered, selected, scale);
                const float iconSide = std::min(48 * scale, rowHeight);
                drawFolderGlyph(draw, ImVec2(rowMin.x + iconSide * 0.16f, rowMin.y + iconSide * 0.16f),
                                ImVec2(rowMin.x + iconSide * 0.84f, rowMin.y + iconSide * 0.84f),
                                ImGui::GetColorU32(ImGuiCol_TextDisabled));
                const float textX = rowMin.x + iconSide + 8 * scale;
                const float textWidth = std::max(1.0f, rowWidth - iconSide - 12 * scale);
                drawClippedText(draw, ImVec2(textX, rowMin.y + 4 * scale + ImGui::GetTextLineHeightWithSpacing()),
                                textWidth, dir, ImGui::GetColorU32(ImGuiCol_TextDisabled));
                record("atlas-subdir");
                record(("atlas-subdir:" + dir).c_str());
                if (selected) record("atlas-subdir-selected");
                if (itemClicked || doubleClicked || (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right))) {
                    clickedPath = dir; clickedDirectory = true; enterDirectory = doubleClicked;
                }
                const int menuAction = drawFolderThumbnailMenu(dir, record);
                if (menuAction == 1) deleteDirectory = dir;
                if (menuAction == 2) renameDirectory = dir;
                const bool inlineEditing = drawInlineRenameInput(s, dir,
                    ImVec2(textX, rowMin.y + 2 * scale), textWidth, record);
                if (inlineEditing) {
                    ImGui::SetCursorScreenPos(ImVec2(rowMin.x, rowMax.y));
                    ImGui::Dummy(ImVec2(0, 0));
                }
                if (!inlineEditing)
                    drawClippedText(draw, ImVec2(textX, rowMin.y + 4 * scale), textWidth,
                                    pathText(textPath(dir).filename()), ImGui::GetColorU32(ImGuiCol_Text));
                ImGui::PopID();
            }
            for (const auto& imagePath : s.atlasImages) {
                ImGui::PushID(imagePath.c_str());
                const float rowWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
                const float rowHeight = std::max(56 * scale, ImGui::GetFrameHeight() + 8 * scale);
                const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##thumb", ImVec2(rowWidth, rowHeight));
                const ImVec2 rowMax = ImGui::GetItemRectMax();
                if (ImGui::IsRectVisible(rowMin, rowMax)) queueThumbnail(s, imagePath);
                const bool hovered = ImGui::IsItemHovered();
                const bool itemClicked = ImGui::IsItemClicked();
                const bool selected = s.selectedImages.count(imagePath) > 0;
                auto* draw = ImGui::GetWindowDrawList();
                drawThumbnailCard(draw, rowMin, rowMax, hovered, selected, scale);
                const float imageSide = 48 * scale;
                const ImVec2 imageMin(rowMin.x + 4 * scale, rowMin.y + (rowHeight - imageSide) * 0.5f);
                drawThumbnailImage(s, imagePath, imageMin, ImVec2(imageMin.x + imageSide, imageMin.y + imageSide), scale);
                const float textX = imageMin.x + imageSide + 8 * scale;
                const float textWidth = std::max(1.0f, rowMax.x - textX - 4 * scale);
                const auto label = pathText(textPath(imagePath).filename());
                const bool inlineEditing = drawInlineRenameInput(s, imagePath,
                    ImVec2(textX, rowMin.y + (rowHeight - ImGui::GetFrameHeight()) * 0.5f), textWidth, record);
                if (!inlineEditing)
                    drawThumbnailLabel(draw, ImVec2(textX, rowMin.y + (rowHeight - ImGui::GetTextLineHeight()) * 0.5f),
                                       textWidth, label);
                if (itemClicked) {
                    clickedPath = imagePath; clickedDirectory = false;
                }
                if (selected) record("atlas-thumbnail-selected");
                if (selected && s.selectedImages.size() > 1) record("atlas-thumbnail-multi-selected");
                drawThumbnailMenu(imagePath, record);
                ImGui::PopID(); record("atlas-thumbnail"); record(("atlas-thumbnail:" + imagePath).c_str());
            }
        }
        // Apply blur before selection changes, and never rename while iterating entries.
        if (s.inlineRenameActive && !clickedPath.empty() && clickedPath != s.inlineRenamePath) {
            s.inlineRenameCommitPending = true;
            s.inlineRenameCommitOnBlur = true;
        }
        if (s.inlineRenameCommitPending) {
            s.inlineRenameCommitPending = false;
            commitInlineRename(s);
        }
        if (!clickedPath.empty()) {
            if (clickedDirectory) {
                if (!s.inlineRenameActive || s.inlineRenamePath != clickedPath) {
                    clearThumbnailSelection(s);
                    s.selectedSubdir = clickedPath;
                }
                if (enterDirectory && !s.inlineRenameActive) queueSelectedDir(s, clickedPath, /*reveal=*/true);
            } else selectThumbnail(s, clickedPath, ctrlClick, shiftClick);
        }
        if (!renameDirectory.empty()) beginInlineRename(s, renameDirectory);
        if (!deleteDirectory.empty()) openDelete(deleteDirectory);
        s.thumbnailScrollY = ImGui::GetScrollY(); s.thumbnailScrollMaxY = ImGui::GetScrollMaxY();
        ImGui::EndChild(); record("atlas-thumbnail-content");
        thumbnailPaneHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        s.thumbnailPaneScrollY = ImGui::GetScrollY();
        ImGui::EndChild(); record("atlas-editor-thumbnails");
        const auto& thumbnailIo = ImGui::GetIO();
        const bool thumbnailShortcutReady = thumbnailPaneHovered && !thumbnailIo.WantTextInput &&
            !ImGui::IsAnyItemActive() && !thumbnailIo.KeyCtrl && !thumbnailIo.KeyShift &&
            !thumbnailIo.KeyAlt && !thumbnailIo.KeySuper;
        if (thumbnailShortcutReady && ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
            if (!s.selectedSubdir.empty()) openDelete(s.selectedSubdir);
            else openDeleteSelection(selectedThumbnailPaths(s));
        }
        if (thumbnailShortcutReady && ImGui::IsKeyPressed(ImGuiKey_F2, false))
            beginInlineRename(s, s.selectedSubdir.empty() ? s.selectedImage : s.selectedSubdir);
        const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax(); s.dropBounds = {min.x, min.y, max.x, max.y};
        ImGui::TableSetColumnIndex(2);
        ImGui::BeginChild("atlas-preview", ImVec2(0, bodyHeight), ImGuiChildFlags_Borders);
        ensurePreviewTexture(s, s.selectedImage);
        const ImVec2 panelAvail = ImGui::GetContentRegionAvail();
        const float previewInfoHeight = ImGui::GetTextLineHeightWithSpacing();
        const ImVec2 estimatedCanvasSize(panelAvail.x,
            std::max(80.0f, panelAvail.y - ImGui::GetFrameHeightWithSpacing() - previewInfoHeight));
        updateAutomaticPreviewMode(s, estimatedCanvasSize);
        ImGui::TextUnformatted("预览"); record("atlas-preview-title");
        const char* modes[] = {"适应", "1×", "2×", "4×"};
        for (int i = 0; i < 4; ++i) {
            ImGui::SameLine();
            const bool active = s.previewMode == i;
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(modes[i])) { s.previewMode = i; s.previewModeAutomatic = false; }
            record((std::string("atlas-preview-zoom:") + std::to_string(i)).c_str());
            if (active) record((std::string("atlas-preview-zoom-active:") + std::to_string(i)).c_str());
            if (active) ImGui::PopStyleColor();
        }
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        ImGui::BeginChild("atlas-preview-canvas", ImVec2(0, std::max(80.0f, avail.y - previewInfoHeight)), ImGuiChildFlags_Borders);
        const ImVec2 pmin = ImGui::GetCursorScreenPos(), pmax(pmin.x + ImGui::GetContentRegionAvail().x, pmin.y + ImGui::GetContentRegionAvail().y);
        drawCheckerboard(ImGui::GetWindowDrawList(), pmin, pmax, 10 * scale);
        if (s.previewTexture && s.previewWidth > 0 && s.previewHeight > 0) {
            const float factor = s.previewMode == 0 ? std::min((pmax.x - pmin.x) / s.previewWidth, (pmax.y - pmin.y) / s.previewHeight) : float(1 << (s.previewMode - 1));
            const ImVec2 size(s.previewWidth * factor, s.previewHeight * factor), origin(pmin.x + ((pmax.x - pmin.x) - size.x) * .5f, pmin.y + ((pmax.y - pmin.y) - size.y) * .5f);
            ImGui::GetWindowDrawList()->AddImage(drawTextureId(s, s.previewTexture), origin, ImVec2(origin.x + size.x, origin.y + size.y)); record("atlas-preview-image");
        } else if (s.selectedImage.empty()) {
            // Only the "nothing selected" state shows the hint. While a newly
            // selected image is still being decoded, keep the bare checkerboard
            // so switching images does not flash this text every frame.
            ImGui::TextDisabled("未选择图片");
        }
        ImGui::EndChild(); record("atlas-preview");
        if (s.previewWidth > 0) ImGui::TextDisabled("%d × %d px", s.previewWidth, s.previewHeight);
        ImGui::EndChild();
        ImGui::EndTable();
    }
    if (s.contextMenuRequested) {
        s.contextMenuRequested = false;
        ImGui::OpenPopup("##atlas-dir-menu");
    }
    if (ImGui::BeginPopup("##atlas-dir-menu")) {
        ++s.dirMenuOpenFrames;
        const std::string dir = s.contextMenuDir;
        if (ImGui::MenuItem("新建目录")) openNewDirectory(dir);
        record("atlas-new-directory");
        ImGui::Separator();
        if (ImGui::MenuItem("打开目录")) openExplorer(dir);
        if (ImGui::MenuItem("打开所在目录")) openExplorer(dir, true);
        record("atlas-dir-open-directory-menu");
        // Windows-style inline rename; the atlas root itself stays fixed.
        if (ImGui::MenuItem("改名", "F2", false, !dir.empty() && !isBrowserRoot(s, dir))) beginDirRename(s, dir);
        record("atlas-dir-rename-menu");
        if (ImGui::MenuItem("移入回收站", nullptr, false, !isBrowserRoot(s, dir))) openDelete(dir);
        ImGui::EndPopup();
    }
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::BeginDragDropTarget()) ImGui::EndDragDropTarget();
}

void drawPathTitle(const char* label, const char* titleId, const char* buttonId, const std::string& path, const Record& record) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    record(titleId);
    ImGui::SameLine(0, ImGui::GetStyle().ItemSpacing.x);
    ImGui::BeginDisabled(path.empty());
    const bool open = folderIconButton((std::string("##") + buttonId).c_str(), "打开目录并选中文件");
    ImGui::EndDisabled();
    record(buttonId);
    if (open && !path.empty()) openExplorer(path);
}
void openExplorer(const std::string& path, bool selectInParent) {
    const fs::path p = u8path(path);
    if (p.empty()) return;
    auto openDirectory = [](const fs::path& directory) {
#ifdef EDITOR_ENABLE_GUI_TESTS
        state().lastExplorerPath = pathText(directory);
        state().lastExplorerSelect = false;
#else
        // Open the folder itself. explorer.exe "<path>" treats a trailing backslash
        // as an escaped quote and opens nothing, so pass the folder path directly.
        ShellExecuteW(nullptr, L"open", directory.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
    };
    auto selectItem = [](const fs::path& item) {
#ifdef EDITOR_ENABLE_GUI_TESTS
        state().lastExplorerPath = pathText(item);
        state().lastExplorerSelect = true;
#else
        const auto args = L"/select,\"" + item.wstring() + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
#endif
    };
    std::error_code ec;
    if (fs::is_directory(p, ec) && !selectInParent) {
        openDirectory(p);
        return;
    }
    ec.clear();
    if (fs::exists(p, ec)) {
        selectItem(p);
        return;
    }
    // The output directory may not exist until the atlas is generated. Walk up
    // to the nearest existing directory so the user can still locate its
    // eventual parent instead of leaving the button disabled.
    for (fs::path parent = p; !parent.empty();) {
        ec.clear();
        if (fs::is_directory(parent, ec)) {
            openDirectory(parent);
            return;
        }
        const auto next = parent.parent_path();
        if (next == parent) break;
        parent = next;
    }
}
// Reserve exactly one text row regardless of path length (including embedded newlines).
void pathLine(const char* id, const std::string& text, const Record& record) {
    auto display = text;
    std::replace(display.begin(), display.end(), '\n', ' ');
    std::replace(display.begin(), display.end(), '\r', ' ');
    const auto pos = ImGui::GetCursorScreenPos();
    const ImVec2 size(std::max(1.0f, ImGui::GetContentRegionAvail().x), ImGui::GetTextLineHeight());
    ImGui::GetWindowDrawList()->PushClipRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), true);
    ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), display.c_str());
    ImGui::GetWindowDrawList()->PopClipRect();
    ImGui::Dummy(size); record(id);
    if (ImGui::IsItemHovered()) {
        const auto available = ImGui::GetMainViewport()->WorkSize;
        const float tooltipWidth = std::max(1.0f, std::min(720.0f, available.x - 16));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(tooltipWidth, std::max(1.0f, available.y - 16)));
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(1.0f, tooltipWidth - 2 * ImGui::GetStyle().WindowPadding.x));
        ImGui::TextUnformatted(text.c_str()); record((std::string(id) + "-tooltip").c_str());
        ImGui::PopTextWrapPos(); ImGui::EndTooltip();
    }
}
void poll() {
    auto& s = state();
    if (s.pending.valid() && s.pending.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        auto result = s.pending.get();
        if (!s.textureScanning && s.textureTask)
            for (const auto& warning : result.value("warnings", ordered_json::array()))
                s.textureNotice += warning.get<std::string>() + "\n";
        if (s.textureScanning) {
            s.textureScanning = false;
            s.textureSelection = result;
            s.textureNotice.clear();
            for (const auto& warning : result.value("warnings", ordered_json::array()))
                s.textureNotice += warning.get<std::string>() + "\n";
            for (const auto& error : result.value("errors", ordered_json::array()))
                s.textureNotice += error.get<std::string>() + "\n";
            if (s.cancel->load()) { result["ok"] = false; result["cancelled"] = true; result["error"] = "已取消变更检查"; }
            if (result.value("ok", false) && !result["files"].empty()) {
                try {
                    auto request = textureImportRequest(s.textureScanRequest.textureProject, s.textureScanRequest.output,
                        result["files"].get<std::vector<std::string>>(), s.textureScanRequest.overwrite);
                    startTextureImport(request, true);
                } catch (const std::exception& e) { s.error = e.what(); }
                return;
            }
            if (result.value("ok", false)) {
                result["completed"] = 0; result["remaining"] = 0;
                result["failed"] = result["errors"].size();
                result["ok"] = result["errors"].empty();
                s.textureNotice += result["errors"].empty() ? "当前目录没有需要转换的图片" : "部分资源存在 SVN 异常，未启动转换";
            }
        } else if (s.textureTask && s.textureSelection.is_object()) {
            result["selection"] = s.textureSelection;
            for (const auto& warning : s.textureSelection.value("warnings", ordered_json::array())) result["warnings"].push_back(warning);
            for (const auto& error : s.textureSelection.value("errors", ordered_json::array())) {
                result["errors"].push_back(error);
                result["failed"] = result.value("failed", 0) + 1;
                result["ok"] = false;
                result["error"] = "部分资源因 SVN 冲突、阻塞或计划删除已跳过";
            }
        }
        s.result = std::move(result); s.notified = false;
        s.error = s.result.value("error", std::string());
        if (s.textureTask && s.result.value("completed", 0) > 0) {
            releaseTextures(s);
            refreshAtlasImages();
        }
    }
}
void pollBrowser(State& s) {
    if (s.browserHold) return;
    std::deque<BrowserReady> ready;
    {
        std::lock_guard<std::mutex> lock(s.browserMutex);
        ready.swap(s.browserReady);
    }
    for (auto& result : ready) {
        if (result.generation != s.browserGeneration) continue;
        if (!result.error.empty()) {
            s.atlasBrowserLoading = false;
            s.atlasBrowserReady = false;
            if (s.browserPreloadActive) {
                s.browserPreloadActive = false;
                s.browserPreloadRequested = false;
                s.browserCacheReady = false;
                s.browserDirty = false;
            }
            s.error = result.error;
            s.scanError = true;
            clearPendingFilteredReveal(s);
            continue;
        }
        s.atlasRoot = result.atlasRoot;
        s.selectedDir = result.selectedDir;
        s.sourceDir = s.selectedDir;
        s.request.inputs = {s.selectedDir};
        s.atlasDirs = std::move(result.dirs);
        s.atlasImages = std::move(result.images);
        repairThumbnailSelection(s);
        retainListedThumbnails(s);
        refreshSubdirs(s);
        s.atlasBrowserReady = result.metadataReady;
        if (s.selectFirstAtlas && result.metadataReady) {
            s.selectFirstAtlas = false;
            expandSelectedPath(s, false);
        }
        if (result.metadataReady && result.inputFiles.is_null() && result.preview.is_null()) continue;
        s.atlasBrowserLoading = false;
        s.inputFiles = std::move(result.inputFiles);
        s.preview = std::move(result.preview);
        s.atlasBrowserReady = true;
        s.browserPreloadActive = false;
        s.browserPreloadRequested = false;
        s.browserCacheReady = true;
        s.browserCacheProject = s.projectRoot;
        if (s.scanError) { s.error.clear(); s.scanError = false; }
        ++s.directoryLoads;
    }
}
void drainTextureUploads(State& s) {
    if (!s.upload) return;
    size_t bytes = 0;
    int uploaded = 0;
    constexpr size_t kUploadBudget = 2 * 1024 * 1024;
    constexpr int kUploadCount = 3;
    for (;;) {
        ThumbnailReady result;
        {
            std::lock_guard<std::mutex> lock(s.thumbnailMutex);
            if (s.thumbnailReady.empty() || uploaded >= kUploadCount) break;
            if (!s.thumbnailReady.front().preview && bytes > 0 &&
                bytes + s.thumbnailReady.front().image.pixels.size() > kUploadBudget) break;
            result = std::move(s.thumbnailReady.front());
            s.thumbnailReady.pop_front();
        }
        if (!result.preview) {
            if (result.generation != s.thumbnailGeneration) continue;
            s.thumbnailPending.erase(result.path);
            // A worker may finish the previous directory's thumbnail after a switch.
            if (std::find(s.atlasImages.begin(), s.atlasImages.end(), result.path) == s.atlasImages.end()) continue;
            if (result.failed || result.image.empty()) { s.thumbnailFailed.insert(result.path); continue; }
            auto texture = s.upload(result.image);
            if (!texture) { s.thumbnailFailed.insert(result.path); continue; }
            retireTexture(s, s.textures[result.path]);
            s.textures[result.path] = texture;
            s.textureSizes[result.path] = {result.sourceWidth, result.sourceHeight};
            bytes += result.image.pixels.size();
            ++uploaded;
            continue;
        }
        if (result.generation != s.thumbnailGeneration || result.request != s.previewRequest ||
            result.path != s.previewPath) continue;
        if (result.failed || result.image.empty()) continue;
        s.previewWidth = result.sourceWidth;
        s.previewHeight = result.sourceHeight;
        retireTexture(s, s.previewTexture);
        s.previewTexture = s.upload(result.image);
        ++uploaded;
    }
}
std::vector<std::string> picker(HWND owner, const std::string& initial, bool folder) {
    auto& s = state();
    if (!s.choices.empty()) { auto choice = std::move(s.choices.front()); s.choices.pop_front(); return choice; }
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::vector<std::string> result; IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (SUCCEEDED(hr)) {
        DWORD options = 0; hr = dialog->GetOptions(&options);
        if (SUCCEEDED(hr)) hr = dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
            (folder ? FOS_PICKFOLDERS : FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST));
        const COMDLG_FILTERSPEC filters[] = {{L"PNG图片 (*.png)", L"*.png"}};
        if (!folder && SUCCEEDED(hr)) hr = dialog->SetFileTypes(1, filters);
        dialog->SetTitle(folder ? L"选择目录" : L"选择PNG图片（可多选）");
        if (!initial.empty()) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(u8path(initial).c_str(), nullptr, IID_PPV_ARGS(&item)))) { dialog->SetFolder(item); item->Release(); }
        }
        if (SUCCEEDED(hr)) hr = dialog->Show(owner);
        if (SUCCEEDED(hr)) {
            IShellItemArray* items = nullptr; hr = dialog->GetResults(&items);
            if (SUCCEEDED(hr)) {
                DWORD count = 0; items->GetCount(&count);
                for (DWORD i = 0; i < count; ++i) {
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(items->GetItemAt(i, &item))) {
                        PWSTR path = nullptr;
                        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) { result.push_back(fs::path(path).u8string()); CoTaskMemFree(path); }
                        item->Release();
                    }
                }
                items->Release();
            }
        }
        dialog->Release();
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) s.error = "选择窗口失败（HRESULT " + std::to_string(static_cast<long>(hr)) + "）";
    return result;
}
void refresh() {
    auto& s = state(); s.request.name = s.name.data(); s.inputFiles = inventory(s.request); s.preview = inspect(s.request); s.error.clear();
}
void suspendBrowser(State& s) {
    s.browserSuspended = true;
    s.browserLatestGeneration.store(++s.browserGeneration);
    s.browserPreloadRequested = s.browserPreloadActive = false;
    s.atlasBrowserLoading = false;
    s.browserCacheReady = false;
}
void open(bool pack, const std::string& projectRoot = {}) {
    auto& s = state();
    if (busy() && s.refreshing) return;
    if (busy() && s.request.pack != pack) return;
    if (!busy()) {
        if (s.refreshing) s.result = {};
        s.refreshing = false;
        if (s.request.pack != pack) { suspendBrowser(s); s.request = Request{}; s.request.pack = pack; s.preview = ordered_json::object(); s.result = ordered_json::object(); }
        if (!pack) suspendBrowser(s);
        else s.browserSuspended = false;
        if (!projectRoot.empty()) configureBrowserRoots(s, projectRoot);
        const bool firstTreeOpen = pack && !s.treeShown;
        s.request.projectRoot = s.projectRoot;
        if (pack) {
            s.request.rightClick = true;
            if (s.scanError) {
                s.scanError = false; s.error.clear(); s.browserDirty = true;
            }
            preloadBrowserImpl(projectRoot.empty() ? s.projectRoot : projectRoot);
            if (!s.selectedDir.empty()) s.request.inputs = {s.selectedDir};
        }
        auto& savedDirectory = pack ? s.packDir : s.ktxDir;
        s.config = configuration(pack, savedDirectory, s.request.projectRoot);
        s.request.output = s.config.value("output_directory", std::string());
        savedDirectory = s.request.output;
        if (!pack) refresh();
        if (firstTreeOpen) {
            // A normal first open starts at the top; the selected atlas's ancestors
            // are expanded when its scan arrives. Explicit selection can still reveal it.
            clearPendingFilteredReveal(s);
            s.ensureDirVisible = false;
            s.treeScrollTop = true;
        }
    }
    s.openRequested = true;
}
void start(bool overwrite) {
    auto& s = state(); if (busy()) return;
    if (textureSelected(s)) {
        if (s.atlasBrowserLoading) { s.error = "正在加载图片信息，请稍候"; return; }
        s.textureScanRequest = {};
        s.textureScanRequest.textureProject = s.projectRoot;
        s.textureScanRequest.output = s.selectedDir;
        s.textureScanRequest.overwrite = overwrite;
        s.textureSelection = {}; s.textureNotice.clear(); s.error.clear(); s.result = {};
        s.textureTask = s.textureScanning = s.notified = true;
        s.cancel = std::make_shared<std::atomic<bool>>(false);
        const auto cancel = s.cancel;
        const auto request = s.textureScanRequest;
        { std::lock_guard<std::mutex> lock(s.mutex); s.stage = "检查当前目录的 SVN 变更"; s.done = s.total = 0; }
        s.pending = std::async(std::launch::async, [request, cancel] {
            return textureChanges(request.textureProject, request.output, cancel);
        });
        refreshAtlasImages();
        return;
    }
    if (s.request.pack && s.request.rightClick && isBrowserRoot(s, s.selectedDir)) {
        s.error = "请选择 UIAtlas2 下的图集源目录";
        return;
    }
    if (s.request.pack && s.atlasBrowserLoading) {
        s.error = "正在加载图集信息，请稍候";
        return;
    }
    refresh(); if (!s.preview.value("ok", false)) { s.error = s.preview.value("error", "无法开始任务"); return; }
    if (!overwrite && !s.preview["existing"].empty()) { s.overwriteRequested = true; return; }
    auto request = s.request; request.overwrite = overwrite;
    launchRequest(request, s.preview.value("count", 0));
}
void openRefresh(const std::string& projectRoot, bool indexOnly = false) {
    auto& s = state();
    // A completed task must notify the UI before another job can replace its result.
    if (busy() || !s.notified) return;
    s.openRequested = !s.refreshing || !s.open;
    s.textureTask = false;
    s.refreshing = true; s.refreshProject = projectRoot; s.indexOnly = indexOnly;
    s.result = ordered_json::object(); s.error.clear(); s.notified = true;
    s.layoutTest = s.layoutRunning = false;
    s.cancel.reset();
    { std::lock_guard<std::mutex> lock(s.mutex); s.stage = "等待开始刷新"; s.done = s.total = 0; }
}
void startRefresh(const std::string& projectRoot, bool indexOnly = false) {
    auto& s = state();
    if (busy() || !s.notified) return;
    openRefresh(projectRoot, indexOnly);
    s.cancel = std::make_shared<std::atomic<bool>>(false); const auto cancel = s.cancel;
    { std::lock_guard<std::mutex> lock(s.mutex); s.stage = "扫描 Atlas"; s.done = s.total = 0; }
    ++s.starts;
    s.pending = std::async(std::launch::async, [projectRoot, cancel, indexOnly] {
#ifdef EDITOR_ENABLE_GUI_TESTS
        // Keep a real refresh alive across input frames so cancellation tests
        // do not depend on project size or machine speed. Shutdown cancels it.
        const auto hold = state().testRefreshHold;
        while (hold->load() && !cancel->load()) Sleep(5);
#endif
        return refreshAll(projectRoot, *cancel, [](const std::string& stage, int done, int total) {
            auto& s = state(); std::lock_guard<std::mutex> lock(s.mutex);
            s.stage = stage; s.done = done; s.total = total;
        }, indexOnly);
    });
}
void add(const std::vector<std::string>& paths) {
    auto& s = state();
    for (const auto& path : paths) {
        if (std::find(s.request.inputs.begin(), s.request.inputs.end(), path) == s.request.inputs.end()) s.request.inputs.push_back(path);
        std::error_code ec; s.sourceDir = fs::is_directory(u8path(path), ec) ? path : u8path(path).parent_path().u8string();
    }
    refresh();
}
}
void preloadBrowser(const std::string& projectRoot) { preloadBrowserImpl(projectRoot); }
void menu(const Record& record, const std::string& projectRoot) {
    auto& s = state(); const bool expanded = ImGui::BeginMenu("图集"); record("menu-atlas");
    if (expanded) {
        if (isHdAtlasDestination(u8path(projectRoot))) {
            const auto source = u8path(projectRoot) / "UIAtlas";
            if (ImGui::MenuItem("打开 Atlas 目录", nullptr, false, fs::is_directory(source))) openExplorer(source.u8string());
            record("menu-atlas-open-directory");
            if (ImGui::MenuItem("生成图集映射表", nullptr, false, !busy() && s.notified)) openRefresh(projectRoot, true);
            record("menu-atlas-index");
        } else {
            if (ImGui::MenuItem("图集-查看与打包", nullptr, false, !busy() || (!s.refreshing && s.request.pack))) open(true, projectRoot);
            record("menu-atlas-pack");
        }
        // Refreshing every atlas is the rarest action, so it stays last.
        if (ImGui::MenuItem("刷新所有 Atlas", nullptr, false, !busy() && s.notified)) openRefresh(projectRoot);
        record("menu-atlas-refresh");
        ImGui::EndMenu();
    }
}
void draw(HWND owner, float scale, const Record& record, const Log& log, const std::function<void()>& save,
          const std::function<void()>& resourcesChanged, const TextureUpload& upload,
          const TextureRelease& release) {
    auto& s = state(); s.upload = upload; s.release = release;
    drainRetiredTextures(s);
    // Commit navigation before any atlas draw commands or browser results can
    // use the previous selection. New generation rejects stale worker results.
    if (!s.pendingSelectedDir.empty()) {
        const std::string selectedDir = std::move(s.pendingSelectedDir);
        const bool reveal = s.pendingSelectedDirReveal;
        s.pendingSelectedDir.clear();
        s.pendingSelectedDirReveal = false;
        if (selectedDir != s.selectedDir) {
            setSelectedDir(selectedDir, /*reveal=*/false);
            save();
        }
        if (reveal) {
            // Folder navigation must reveal the destination even when the tree
            // is filtered or collapsed. Keep locating it until the scan settles.
            clearTreeSearchKeepSelection(s, /*scrollTop=*/false, /*reveal=*/false);
            s.treeScrollTop = false;
            s.treeOpen[s.selectedDir] = true;
            s.reveal.path = s.selectedDir;
            s.reveal.requestedFrame = ImGui::GetFrameCount();
        }
    }
    poll(); pollBrowser(s); drainTextureUploads(s);
    if (!s.notified && s.result.is_object()) {
        const auto title = s.refreshing ? refreshTitle(s) : s.textureTask ? "Texture 转换" : s.request.pack ? "图集打包" : "KTX转换";
        if (s.refreshing) log("刷新项目：" + s.refreshProject);
        log(std::string(title) + (s.result.value("ok", false) ? "完成" : s.result.value("cancelled", false) ? "已取消" : "失败") +
            "：完成 " + std::to_string(s.result.value("completed", 0)) + "，失败 " + std::to_string(s.result.value("failed", 0)) + "，未处理 " + std::to_string(s.result.value("remaining", 0)));
        if (s.result.contains("error")) log(s.result["error"].get<std::string>());
        for (const auto& error : s.result.value("errors", ordered_json::array())) log(error.get<std::string>());
        for (const auto& warning : s.result.value("warnings", ordered_json::array())) log(warning.get<std::string>());
        for (const auto& path : s.result.value("outputs", ordered_json::array())) log("已保存：" + path.get<std::string>());
        if (s.result.contains("index")) log("已更新游戏索引：" + s.result["index"].get<std::string>());
        if (s.refreshing || s.result.value("completed", 0) > 0) {
            resourcesChanged(); log("资源预览已请求更新");
        }
        s.notified = true;
    }
    const char* title = s.refreshing ? refreshTitle(s) : s.request.pack ? "打包图集" : "PNG转KTX";
    if (s.openRequested) { s.openRequested = false; s.open = true; ImGui::OpenPopup(title); }
    const auto* viewport = ImGui::GetMainViewport();
    const float dialogMargin = (s.request.pack ? 32.0f : 16.0f) * scale;
    const float maxWidth = std::max(1.0f, viewport->WorkSize.x - 2 * dialogMargin);
    const float width = s.request.pack ? maxWidth : std::min(1320 * scale, maxWidth);
    const bool viewportResized = s.dialogWorkSize.x != viewport->WorkSize.x ||
                                 s.dialogWorkSize.y != viewport->WorkSize.y;
    s.dialogWorkSize = viewport->WorkSize;
    if (s.refreshing) {
        const float marginX = std::min(16 * scale, viewport->WorkSize.x * 0.03f);
        const float marginY = std::min(16 * scale, viewport->WorkSize.y * 0.03f);
        const ImVec2 size(std::max(1.0f, std::min(720 * scale, viewport->WorkSize.x - 2 * marginX)),
                          std::max(1.0f, std::min(420 * scale, viewport->WorkSize.y - 2 * marginY)));
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + (viewport->WorkSize.x - size.x) * 0.5f,
                                     viewport->WorkPos.y + (viewport->WorkSize.y - size.y) * 0.5f), ImGuiCond_Always);
    } else {
        const float maxHeight = std::max(1.0f, viewport->WorkSize.y - 2 * dialogMargin);
        const float height = s.request.pack ? maxHeight : std::min(880 * scale, maxHeight);
        const ImVec2 size(width, height);
        // Fill the available workspace on open/host resize, while preserving
        // manual dialog resizing and movement between host size changes.
        const ImGuiCond cond = viewportResized ? ImGuiCond_Always : ImGuiCond_Appearing;
        ImGui::SetNextWindowSize(size, cond);
        const ImVec2 center = s.request.pack ? ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
            viewport->WorkPos.y + viewport->WorkSize.y * 0.5f) : viewport->GetCenter();
        ImGui::SetNextWindowPos(center, cond, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(960 * scale, width), std::min(680 * scale, height)),
            ImVec2(maxWidth, maxHeight));
    }
    bool openValue = s.open;
    const ImGuiID modalId = ImGui::GetCurrentWindow()->GetID(title);
    const bool running = s.refreshing ? refreshRunning(s) : busy() || (s.layoutTest && s.layoutRunning);
    const bool dxRefresh = s.refreshing && isHdAtlasDestination(u8path(s.refreshProject));
    const auto flags = ImGuiWindowFlags_NoSavedSettings | (s.refreshing
        ? ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
        : (s.request.pack ? ImGuiWindowFlags_None : ImGuiWindowFlags_AlwaysAutoResize));
    if (!ImGui::BeginPopupModal(title, running || dxRefresh ? nullptr : &openValue, flags)) {
        // A stacked popup (such as the directory context menu) can momentarily
        // make BeginPopupModal's level-based open check fail and clear p_open.
        // Keep the dialog unless its modal popup is gone from the whole stack.
        if (!ImGui::IsPopupOpen(modalId, ImGuiPopupFlags_AnyPopupLevel)) {
            s.open = false;
            s.pendingSelectedDir.clear();
            s.contextMenuRequested = false;
            s.contextMenuDir.clear();
            clearPendingFilteredReveal(s);
        }
        return;
    }
    s.open = openValue; bool changed = false;
    const ImVec2 dialogPos = ImGui::GetWindowPos(), dialogSize = ImGui::GetWindowSize();
    s.dialogMin = dialogPos;
    s.dialogMax = ImVec2(dialogPos.x + dialogSize.x, dialogPos.y + dialogSize.y);
    if (s.refreshing) {
        const bool titleClose = dxRefresh && ui::modalCloseButton();
        if (dxRefresh) record("atlas-refresh-title-close");
        const auto& style = ImGui::GetStyle();
        const bool compact = ImGui::GetContentRegionAvail().y < ImGui::GetTextLineHeight() +
                             2 * ImGui::GetFrameHeight() + 3 * style.ItemSpacing.y;
        if (compact) {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x, std::min(style.ItemSpacing.y, 4 * scale)));
        }
        ordered_json sample = ordered_json::object();
        const Record layoutRecord = [&](const char* id) {
            record(id);
            if (s.layoutTest) {
                const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                sample[id] = {a.x, a.y, b.x, b.y};
            }
        };
        const auto windowPos = ImGui::GetWindowPos(), windowSize = ImGui::GetWindowSize();
        const float footerY = ImGui::GetCursorPosY() + ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeight();
        // On very short windows, preserve the current path, progress and cancel button.
        const float fullHeaderHeight = 2 * ImGui::GetTextLineHeight() + 2 * ImGui::GetFrameHeight() +
                                       4 * ImGui::GetStyle().ItemSpacing.y;
        if (ImGui::GetContentRegionAvail().y >= fullHeaderHeight)
            pathLine("atlas-refresh-project", "项目：" + s.refreshProject, layoutRecord);
        std::string stage; int done, total;
        { std::lock_guard<std::mutex> lock(s.mutex); stage = s.stage; done = s.done; total = s.total; }
        pathLine("atlas-refresh-path", stage, layoutRecord);
        const auto label = total ? std::to_string(done) + " / " + std::to_string(total)
                                 : running ? std::string("扫描中") : std::string("0 / 0");
        ImGui::ProgressBar(total ? std::clamp(float(done) / total, 0.0f, 1.0f) : (!running && s.result.value("ok", false) ? 1.0f : 0.0f),
                          ImVec2(-1, ImGui::GetFrameHeight()), "");
        layoutRecord("atlas-progress");
        // ImGui's default overlay follows the filled edge. Center the counter instead.
        const auto barMin = ImGui::GetItemRectMin(), barMax = ImGui::GetItemRectMax();
        const auto textSize = ImGui::CalcTextSize(label.c_str());
        ImGui::GetWindowDrawList()->PushClipRect(barMin, barMax, true);
        ImGui::GetWindowDrawList()->AddText(ImVec2((barMin.x + barMax.x - textSize.x) * 0.5f,
                                                  (barMin.y + barMax.y - textSize.y) * 0.5f),
                                          ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
        ImGui::GetWindowDrawList()->PopClipRect();
        const float detailsHeight = footerY - ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y;
        if (detailsHeight > 0) {
            ImGui::BeginChild("atlas-refresh-details", ImVec2(0, detailsHeight), ImGuiChildFlags_Borders);
            if (!running && s.result.is_object() && !s.result.empty()) {
                ImGui::TextWrapped("完成 %d，失败 %d，未处理 %d", s.result.value("completed", 0), s.result.value("failed", 0), s.result.value("remaining", 0));
                if (s.result.value("cancelled", false)) ImGui::TextUnformatted("任务已取消");
                const auto indexStatus = s.result.value("index_status", "skipped");
                ImGui::TextWrapped("游戏映射表：%s", indexStatus == "succeeded" ? "已更新" : indexStatus == "failed" ? "生成失败，已尝试恢复原文件" : "未执行");
                if (s.result.contains("error")) ImGui::TextWrapped("%s", s.result["error"].get<std::string>().c_str());
                if (!s.error.empty()) ImGui::TextWrapped("%s", s.error.c_str());
                for (const auto& error : s.result.value("errors", ordered_json::array())) ImGui::TextWrapped("%s", error.get<std::string>().c_str());
            }
            if (s.indexOnly) ImGui::TextWrapped("使用当前工程的 SpriteNameToFile 配置生成游戏映射表。");
            else if (dxRefresh) ImGui::TextWrapped("从 DX 图集的 plist.meta 导出 JSON，再生成游戏映射表。");
            else ImGui::TextWrapped("同步 UIAtlas、UIAtlas2 的 Creator META，导出图集 JSON，再生成游戏映射表并更新预览。单个图集失败保留旧 JSON，其他图集继续处理。");
            ImGui::EndChild(); layoutRecord("atlas-refresh-details");
        }
        ImGui::SetCursorPosY(footerY);
        const ui::DialogButton buttons[] = {
            {refreshActionLabel(s), "atlas-refresh-action", running ? nullptr : ui::kPrimaryButton, running || (!busy() && s.notified),
             std::min(120 * scale, ImGui::GetContentRegionAvail().x)}
        };
        const bool activate = ui::dialogButtons(layoutRecord, buttons,
            {running ? -1 : 0, ui::DialogEnterPolicy::RespectInput, running ? 0 : -1}) == 0;
        if (running && (activate || titleClose)) {
            if (s.pending.valid() && s.cancel) s.cancel->store(true);
        } else if (activate && !titleClose) startRefresh(s.refreshProject, s.indexOnly);
        // Escape closes an idle refresh dialog, even when another resource job
        // disables Start. It must never be routed to the Start action.
        if (!running && (titleClose || ui::consumeModalEscape())) {
            s.open = false;
            s.contextMenuRequested = false;
            s.contextMenuDir.clear();
            ImGui::CloseCurrentPopup();
        }
        if (s.layoutTest) {
            sample["window"] = {windowPos.x, windowPos.y, windowPos.x + windowSize.x, windowPos.y + windowSize.y};
            sample["stage"] = stage; sample["running"] = running;
            sample["actionLabel"] = buttons[0].label; s.layoutSamples.push_back(std::move(sample));
        }
        if (compact) ImGui::PopStyleVar(2);
        ImGui::EndPopup(); return;
    }
    const auto footer = footerPresentation(s, running);
    ImGui::BeginDisabled(running);
    const float contentWidth = ImGui::GetContentRegionAvail().x;
    const float footerHeight = atlasFooterHeight(s.request.pack, footer, contentWidth);
    const float footerY = ImGui::GetCursorPosY() + ImGui::GetContentRegionAvail().y - footerHeight;
    if (s.request.pack) {
        drawAtlasEditor(owner, scale, record, changed, footerY);
    } else {
        if (ImGui::Button("添加PNG图片")) { auto paths = picker(owner, s.sourceDir, false); if (!paths.empty()) { add(paths); changed = true; } } record("atlas-add-files");
        ImGui::SameLine(); if (ImGui::Button("清空")) { s.request.inputs.clear(); refresh(); changed = true; } record("atlas-clear");
        ImGui::BeginChild("atlas-inputs", ImVec2(0, std::min(130 * scale, viewport->WorkSize.y * 0.15f)), ImGuiChildFlags_Borders);
        for (size_t i = 0; i < s.request.inputs.size(); ++i) {
            ImGui::PushID(int(i));
            if (ImGui::SmallButton("移除")) { s.request.inputs.erase(s.request.inputs.begin() + i); refresh(); changed = true; ImGui::PopID(); break; }
            ImGui::SameLine(); ImGui::TextWrapped("%s", s.request.inputs[i].c_str()); ImGui::PopID();
        }
        if (s.request.inputs.empty()) ImGui::TextDisabled("请选择PNG图片");
        ImGui::EndChild(); record("atlas-input-list");
        ImGui::Spacing();
        if (ImGui::Button("选择保存目录")) {
            const auto paths = picker(owner, s.request.output, true);
            if (!paths.empty()) { s.request.output = paths[0]; s.ktxDir = paths[0]; refresh(); changed = true; }
        } record("atlas-output-folder");
        ImGui::SameLine(); ImGui::TextWrapped("%s", s.request.output.empty() ? "尚未选择" : s.request.output.c_str());
    }
    if (s.request.pack || s.preview.value("ok", false)) {
        // At high DPI in a short window, the browser can hit its minimum height.
        // Keep paths scrollable within the remaining space, above the fixed footer.
        const float pathHeight = s.request.pack ? std::max(1.0f, std::min(outputPathPanelHeight(s),
            footerY - ImGui::GetCursorPosY())) : outputPathPanelHeight(s);
        ImGui::BeginChild("atlas-output-paths", ImVec2(0, pathHeight),
                          ImGuiChildFlags_Borders, ImGuiWindowFlags_AlwaysVerticalScrollbar);
        if (textureSelected(s)) {
            drawPathTitle("PNG / KTX / META 保存目录", "atlas-output-path-title", "atlas-open-output-directory", s.selectedDir, record);
            drawReadOnlyPath(s, "##atlas-texture-output", s.selectedDir, record);
            ImGui::TextWrapped("点击“转KTX”，按本地 SVN 状态仅转换当前目录有变更或缺少产物的图片（含外部修改，不含子目录）。SVN 不可用时采用转换记录。已有产物确认后覆盖，支持取消任务。");
            if (!s.textureNotice.empty()) ImGui::TextWrapped("%s", s.textureNotice.c_str());
        } else if (s.request.pack && s.atlasBrowserLoading && !s.preview.value("ok", false)) {
            ImGui::TextDisabled("正在加载图集信息…");
        } else if (s.preview.value("ok", false)) {
            // Point the shortcut at the packed PNG so Explorer selects it. The
            // directory is used while the atlas has not been produced yet.
            std::string productFile;
            for (const auto& target : s.preview.value("targets", ordered_json::array())) {
                const auto path = target.get<std::string>();
                if (productFile.empty()) productFile = path;
                if (isPng(u8path(path))) { productFile = path; break; }
            }
            drawPathTitle("图集成品保存路径", "atlas-output-path-title", "atlas-open-output-directory", productFile, record);
            for (size_t i = 0; i < s.preview["targets"].size(); ++i) {
                const auto& target = s.preview["targets"][i];
                std::string id = "##atlas-target-" + std::to_string(i);
                drawReadOnlyPath(s, id.c_str(), target.get<std::string>(), record, true);
            }
        } else if (s.request.pack) {
            const bool hasImages = s.inputFiles.is_object() && s.inputFiles.value("ok", false) && s.inputFiles.value("count", 0) > 0;
            ImGui::TextDisabled("%s", hasImages ? "无法准备打包，请查看下方错误信息" : "当前目录没有可处理的 PNG 图片");
        }
        ImGui::EndChild(); record("atlas-output-paths");
    }
    ImGui::EndDisabled();
    if (changed) save();
    if (s.request.pack) ImGui::SetCursorPosY(footerY);
    const int count = s.inputFiles.is_object() && s.inputFiles.value("ok", false) ? s.inputFiles.value("count", 0) : 0;
    ImGui::Separator();
    if (!s.request.pack) {
        if (!footer.message.empty()) {
            ImGui::TextWrapped("%s", footer.message.c_str()); record("atlas-footer-message");
        }
        if (footer.running) {
            const auto label = std::to_string(footer.done) + " / " + std::to_string(footer.total);
            ImGui::ProgressBar(footer.total ? float(footer.done) / footer.total : 0, ImVec2(-1, ImGui::GetFrameHeight()), label.c_str()); record("atlas-progress");
        } else if (!footer.result.empty()) {
            ImGui::TextUnformatted(footer.result.c_str()); record("atlas-footer-result");
        }
    }
    if (s.request.pack)
        ImGui::SetCursorPosY(footerY + footerHeight - ImGui::GetFrameHeight() - ImGui::GetStyle().WindowPadding.y);
    const bool textureMode = textureSelected(s);
    const ui::DialogButton buttons[] = {
        {textureMode ? "转KTX" : s.request.pack ? "打包图集" : "确认生成", "atlas-start", ui::kPrimaryButton,
            !running && !s.atlasBrowserLoading && (textureMode || (count > 0 && s.preview.value("ok", false) &&
            (!s.request.pack || s.selectedDir != s.atlasRoot)))},
        {running ? "取消任务" : "关闭", "atlas-close", nullptr, true}
    };
    if (s.request.pack) {
        const auto& style = ImGui::GetStyle();
        float buttonWidth = style.ItemSpacing.x;
        for (const auto& button : buttons)
            buttonWidth += ui::dialogButtonTextWidth(button.label) + style.FramePadding.x * 2;
        const float statusWidth = ImGui::GetContentRegionAvail().x - buttonWidth - style.ItemSpacing.x;
        drawCompactAtlasStatus(footer, std::max(1.0f, statusWidth), scale, record);
    }
    const auto clicked = ui::dialogButtons([&](const char* key) {
        record(key); // Record the button before the tooltip changes the current item.
        if (std::string(key) != "atlas-start" || !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) return;
        if (ImGui::BeginTooltip()) {
            const float tipWidth = std::min(480 * scale,
                std::max(1.0f, viewport->WorkSize.x - 2 * ImGui::GetStyle().WindowPadding.x - 16 * scale));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + tipWidth);
            std::string tip = textureMode ?
                "检查当前目录 PNG、KTX 和两份 META 的本地 SVN 状态，仅转换有变更或缺少产物的图片，不含子目录。未提交的变更再次点击仍会转换。SVN 不可用时按本地转换记录判断，无记录则转换。覆盖前需确认。" : s.request.pack ?
                "按右键菜单完整流程生成 PNG、plist、JSON、KTX 和 META；请选择右键图集源目录。" :
                "保存范围：游戏Resource及其子目录。输出沿用原图片名称；包含子目录时保留目录层级。转换结果与右键 PNG转KTX 一致。";
            if (!textureMode && s.config.is_object() && s.config.value("ok", false))
                for (const auto& root : s.config["allowed_roots"]) tip += "\n" + root.get<std::string>();
            if (!textureMode && s.config.is_object() && s.config.value("installation_required", false)) tip += "\n开始任务时将安装缺失的右键工具，可能需要系统授权。";
            tip += textureMode ? "\n实际处理数量以点击时扫描结果为准。" : "\n待处理图片：" + std::to_string(count) + " 张";
            ImGui::TextUnformatted(tip.c_str()); record("atlas-start-tooltip");
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }, buttons, {0, ui::DialogEnterPolicy::RespectInput, 1});
    if (clicked == 0) start(false);
    if (clicked == 1) {
        if (busy()) s.cancel->store(true);
        else {
            s.open = false;
            s.contextMenuRequested = false;
            s.contextMenuDir.clear();
            ImGui::CloseCurrentPopup();
        }
    }
    const float confirmationWidth = std::max(1.0f, std::min(600 * scale, viewport->WorkSize.x - 32 * scale));
    if (s.overwriteRequested) { s.overwriteRequested = false; ImGui::OpenPopup("确认覆盖输出"); }
    ImGui::SetNextWindowSize(ImVec2(confirmationWidth, 0), ImGuiCond_Always);
    ui::centerNextModal("确认覆盖输出");
    if (ImGui::BeginPopupModal("确认覆盖输出", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ui::updateModalCenterState("确认覆盖输出");
        ImGui::TextUnformatted("以下文件已存在，是否全部覆盖？");
        ImGui::BeginChild("atlas-overwrite-list", ImVec2(600 * scale, 120 * scale), ImGuiChildFlags_Borders);
        for (const auto& path : s.preview.value("existing", ordered_json::array())) ImGui::TextWrapped("%s", path.get<std::string>().c_str()); ImGui::EndChild();
        const ui::DialogButton confirm[] = {{"覆盖并生成", "atlas-overwrite", ui::kDangerButton}, {"取消", "atlas-overwrite-cancel"}};
        const int choice = ui::dialogButtons(record, confirm, {0, ui::DialogEnterPolicy::RespectInput, 1});
        if (choice == 0) { start(true); ImGui::CloseCurrentPopup(); }
        if (choice == 1) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (s.textureOverwriteRequested) { s.textureOverwriteRequested = false; ImGui::OpenPopup("确认覆盖 Texture 图片"); }
    ImGui::SetNextWindowSize(ImVec2(confirmationWidth, 0), ImGuiCond_Always);
    ui::centerNextModal("确认覆盖 Texture 图片");
    if (ImGui::BeginPopupModal("确认覆盖 Texture 图片", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ui::updateModalCenterState("确认覆盖 Texture 图片");
        ImGui::TextUnformatted("以下待转换图片的 KTX 或 META 已存在，是否覆盖并转换？");
        ImGui::BeginChild("texture-overwrite-list", ImVec2(0, 120 * scale), ImGuiChildFlags_Borders);
        for (const auto& path : s.textureImportPreview.value("existing", ordered_json::array())) ImGui::TextWrapped("%s", path.get<std::string>().c_str());
        ImGui::EndChild();
        const ui::DialogButton confirm[] = {{"覆盖并转换", "texture-overwrite", ui::kDangerButton}, {"取消", "texture-overwrite-cancel"}};
        const int choice = ui::dialogButtons(record, confirm, {0, ui::DialogEnterPolicy::RespectInput, 1});
        if (choice == 0) {
            auto request = s.pendingTextureImport; request.overwrite = true;
            startTextureImport(request, false); ImGui::CloseCurrentPopup();
        }
        if (choice == 1) { s.pendingTextureImport = {}; s.textureImportPreview = {}; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    if (s.textureCopyRequested) { s.textureCopyRequested = false; ImGui::OpenPopup("确认覆盖 Texture 源图片"); }
    ImGui::SetNextWindowSize(ImVec2(confirmationWidth, 0), ImGuiCond_Always);
    ui::centerNextModal("确认覆盖 Texture 源图片");
    if (ImGui::BeginPopupModal("确认覆盖 Texture 源图片", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ui::updateModalCenterState("确认覆盖 Texture 源图片");
        ImGui::TextUnformatted("以下 PNG 已存在，是否覆盖并添加整批图片？添加后需点击“转KTX”更新转换产物。");
        ImGui::BeginChild("texture-copy-list", ImVec2(0, 120 * scale), ImGuiChildFlags_Borders);
        for (const auto& path : s.textureCopyExisting) ImGui::TextWrapped("%s", path.c_str());
        ImGui::EndChild();
        const ui::DialogButton confirm[] = {{"覆盖并添加", "texture-copy-overwrite", ui::kDangerButton}, {"取消", "texture-copy-cancel"}};
        const int choice = ui::dialogButtons(record, confirm, {0, ui::DialogEnterPolicy::RespectInput, 1});
        if (choice == 0 || choice == 1) {
            auto request = s.pendingTextureCopy;
            s.pendingTextureCopy = {}; s.textureCopyExisting.clear();
            if (choice == 0) { request.overwrite = true; addTextureImages(request); }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    const char* createTitle = insideAtlasRoot(s.newDirectoryParent, s.textureRoot) ? "新建目录" : "新建图集";
    if (s.newDirectoryRequested) { s.newDirectoryRequested = false; ImGui::OpenPopup(createTitle); }
    ImGui::SetNextWindowSize(ImVec2(confirmationWidth, 0), ImGuiCond_Always);
    ui::centerNextModal(createTitle);
    if (ImGui::BeginPopupModal(createTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ui::updateModalCenterState(createTitle);
        ImGui::TextWrapped("在以下目录中%s：\n%s", createTitle, s.newDirectoryParent.c_str());
        ImGui::InputText("目录名称", s.newDirectoryName.data(), s.newDirectoryName.size());
        record("atlas-new-directory-name");
        ImGui::TextDisabled("仅支持英文字母和数字，且不能为空");
        if (!s.error.empty()) ImGui::TextWrapped("%s", s.error.c_str());
        const ui::DialogButton buttons[] = {
            {"新建", "atlas-new-directory-confirm", ui::kPrimaryButton},
            {"取消", "atlas-new-directory-cancel"}
        };
        const int choice = ui::dialogButtons(record, buttons, {0, ui::DialogEnterPolicy::ConfirmSingleLine, 1});
        if (choice == 0) {
            if (createAtlasDirectory(s.newDirectoryParent, s.newDirectoryName.data())) {
                changed = true;
                s.newDirectoryParent.clear();
                s.newDirectoryName.fill('\0');
                ImGui::CloseCurrentPopup();
            }
        }
        if (choice == 1) {
            s.newDirectoryParent.clear();
            s.newDirectoryName.fill('\0');
            s.error.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (s.deleteRequested) { s.deleteRequested = false; ImGui::OpenPopup("确认删除图集资源"); }
    ImGui::SetNextWindowSize(ImVec2(confirmationWidth, 0), ImGuiCond_Always);
    ui::centerNextModal("确认删除图集资源");
    if (ImGui::BeginPopupModal("确认删除图集资源", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ui::updateModalCenterState("确认删除图集资源");
        const std::vector<std::string> paths = s.deletePaths.empty() ? std::vector<std::string>{s.deletePath} : s.deletePaths;
        if (paths.size() > 1) ImGui::TextWrapped("确定将选中的 %d 个资源移入回收站吗？", static_cast<int>(paths.size()));
        else ImGui::TextWrapped("确定将以下资源移入回收站吗？\n%s", paths.front().c_str());
        if (paths.size() > 1) {
            ImGui::BeginChild("atlas-delete-list", ImVec2(600 * scale, 120 * scale), ImGuiChildFlags_Borders);
            for (const auto& path : paths) ImGui::TextWrapped("%s", path.c_str());
            ImGui::EndChild();
        }
        const ui::DialogButton buttons[] = {{"移入回收站", "atlas-delete-confirm", ui::kDangerButton}, {"取消", "atlas-delete-cancel"}};
        const int choice = ui::dialogButtons(record, buttons, {0, ui::DialogEnterPolicy::RespectInput, 1});
        if (choice == 0) {
            if (s.deletePaths.empty()) deletePath(s.deletePath);
            else deleteSelectedPaths(s.deletePaths);
            s.deletePaths.clear(); s.deletePath.clear(); changed = true; ImGui::CloseCurrentPopup();
        }
        if (choice == 1) { s.deletePaths.clear(); s.deletePath.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    if (s.renameRequested) { s.renameRequested = false; ImGui::OpenPopup("重命名图集资源"); }
    ImGui::SetNextWindowSize(ImVec2(confirmationWidth, 0), ImGuiCond_Always);
    ui::centerNextModal("重命名图集资源");
    if (ImGui::BeginPopupModal("重命名图集资源", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ui::updateModalCenterState("重命名图集资源");
        ImGui::TextWrapped("资源：%s", s.renamePath.c_str());
        ImGui::InputText("新名称", s.renameName.data(), s.renameName.size());
        record("atlas-rename-name");
        const ui::DialogButton buttons[] = {{"确定", "atlas-rename-confirm", ui::kPrimaryButton}, {"取消", "atlas-rename-cancel"}};
        const int choice = ui::dialogButtons(record, buttons, {0, ui::DialogEnterPolicy::ConfirmSingleLine, 1});
        if (choice == 0) { renamePath(s.renamePath, s.renameName.data()); refreshAtlasImages(); changed = true; ImGui::CloseCurrentPopup(); }
        if (choice == 1) { s.renamePath.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    if (s.overwriteSourceRequested) { s.overwriteSourceRequested = false; ImGui::OpenPopup("确认覆盖源图片"); }
    ImGui::SetNextWindowSize(ImVec2(confirmationWidth, 0), ImGuiCond_Always);
    ui::centerNextModal("确认覆盖源图片");
    if (ImGui::BeginPopupModal("确认覆盖源图片", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ui::updateModalCenterState("确认覆盖源图片");
        ImGui::TextWrapped("目标图片已存在，是否覆盖？\n%s", s.pendingCopyTarget.c_str());
        const ui::DialogButton buttons[] = {{"覆盖", "atlas-copy-overwrite", ui::kDangerButton}, {"跳过", "atlas-copy-skip"}};
        const int choice = ui::dialogButtons(record, buttons, {0, ui::DialogEnterPolicy::RespectInput, 1});
        if (choice == 0) {
            importPaths({s.pendingCopySource}, true);
            s.pendingCopySource.clear(); s.pendingCopyTarget.clear();
        }
        if (choice == 1) { s.pendingCopySource.clear(); s.pendingCopyTarget.clear(); refreshAtlasImages(); }
        if (choice == 0 || choice == 1) { changed = true; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    ImGui::EndPopup();
    if (!s.open) { clearInlineRename(s); clearPendingFilteredReveal(s); s.pendingSelectedDir.clear(); }

}
void shutdown(const TextureRelease& release) {
    auto& s = state();
    if (release) s.release = release;
    if (s.cancel) s.cancel->store(true);
    if (s.pending.valid()) { s.pending.wait(); poll(); }
    s.browserMonitor.reset();
    s.browserLatestGeneration.store(++s.browserGeneration);
    {
        std::lock_guard<std::mutex> lock(s.browserMutex);
        s.browserStop = true;
        s.browserJobs.clear();
    }
    s.browserCondition.notify_all();
    if (s.browserWorker.joinable()) s.browserWorker.join();
    releaseTextures(s); drainRetiredTextures(s, true);
}
bool handleDropFiles(HDROP drop, POINT point) {
    auto& s = state(); if (!s.open || !s.request.pack || s.selectedDir.empty() || busy()) return false;
    (void)point;
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); std::vector<std::string> paths;
    for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring value(length + 1, L'\0');
        DragQueryFileW(drop, i, value.data(), length + 1);
        // Exclude the terminator before appending children during directory traversal.
        value.resize(length);
        paths.push_back(pathText(fs::path(value)));
    }
    if (paths.empty()) return false; importPaths(paths); return true;
}
ordered_json preferences() { auto& s = state(); return {{"source_directory", s.sourceDir}, {"pack_directory", s.packDir}, {"ktx_directory", s.ktxDir}}; }
void loadPreferences(const ordered_json& data) {
    if (!data.is_object()) return;
    auto& s = state(); for (auto pair : {std::make_pair("source_directory", &s.sourceDir), std::make_pair("pack_directory", &s.packDir), std::make_pair("ktx_directory", &s.ktxDir)})
        if (data.contains(pair.first) && data[pair.first].is_string()) *pair.second = data[pair.first].get<std::string>();
}
bool editorBusy() {return busy();}
void setExternalBusy(bool value) {
    const bool completed = externallyBusy && !value;
    externallyBusy = value;
    auto& s = state();
    if (completed && textureSelected(s)) { releaseTextures(s); refreshAtlasImages(); }
}
ordered_json executeEditorCommand(const std::string& command, const ordered_json& p, const std::string& projectRoot) {
    auto& s=state();
    if(busy())return {{"ok",false},{"error",{{"code","resource_busy"},{"message","图集任务正在运行"}}}};
    s.error.clear(); configureBrowserRoots(s, projectRoot);
    const auto path=p.value("path",s.atlasRoot);
    if(command=="atlas.configure") {
        if(!p.value("open",true)){s.open=false;s.openRequested=false;return {{"ok",true},{"open",false}};}
        open(p.value("pack",true),projectRoot);
        if(s.request.pack && !path.empty())setSelectedDir(path);
        s.gridView=p.value("grid",s.gridView);s.thumbnailSize=p.value("thumbnailSize",s.thumbnailSize);
        if(p.contains("previewMode")){s.previewMode=p["previewMode"].get<int>();s.previewModeAutomatic=false;}
    } else {
        if(browserRoot(s,path).empty())return {{"ok",false},{"error",{{"code","path_denied"},{"message","资源文件管理仅适用于 UIAtlas2 或 Texture 内的文件"}}}};
        if(command=="atlas.create")createAtlasDirectory(path,p.at("name").get<std::string>());
        else if(command=="atlas.rename") { if(isBrowserRoot(s,path))s.error="不能重命名资源根目录";else renamePath(path,p.at("name").get<std::string>()); }
        else if(command=="atlas.delete")deletePath(norm(textPath(path)));
        else if(command=="atlas.import" && insideAtlasRoot(path,s.textureRoot)) {
            s.textureSelection = {}; s.textureNotice.clear();
            try {
                const auto request=textureImportRequest(projectRoot,path,p.at("inputs").get<std::vector<std::string>>(),p.value("overwrite",false));
                if(startTextureImport(request,false))return {{"ok",true},{"status","running"},{"path",path},{"message","Texture 转换已启动，尚未完成"}};
            } catch(const std::exception& e) {s.error=e.what();}
        }
        else if(command=="atlas.import") {
            if(!fs::is_directory(textPath(path)))s.error="目标图集目录不存在";
            else {
                // Preflight the entire input batch so a collision cannot leave a
                // half-import and a modal inaccessible to the calling model.
                std::set<std::string> names;
                for(const auto& raw:p.at("inputs")) {
                    std::vector<fs::path> files;const auto src=textPath(raw.get<std::string>());
                    if(fs::is_directory(src))for(const auto& e:fs::recursive_directory_iterator(src)) {if(e.is_regular_file()&&isPng(e.path()))files.push_back(e.path());}
                    else if(fs::is_regular_file(src)&&isPng(src))files.push_back(src);
                    else {s.error="导入对象不是 PNG 或目录："+pathText(src);break;}
                    for(const auto& file:files) {
                        const auto target=textPath(path)/file.filename();
                        auto key=norm(target);for(auto& c:key)c=char(std::tolower((unsigned char)c));
                        if(!names.insert(key).second){s.error="输入图片存在同名目标："+pathText(target);break;}
                        if(fs::exists(target)&&!p.value("overwrite",false)&&norm(file)!=norm(target)){s.error="目标图片已存在："+pathText(target);break;}
                    }
                    if(!s.error.empty())break;
                }
                if(s.error.empty()){setSelectedDir(path);importPaths(p.at("inputs").get<std::vector<std::string>>(),p.value("overwrite",false));}
            }
        } else s.error="未知图集命令";
    }
    if(!s.error.empty())return {{"ok",false},{"error",{{"code","operation_failed"},{"message",s.error}}}};
    return {{"ok",true},{"path",path},{"message",s.lastEdit}};
}

bool testAction(const ordered_json& action, std::string& error, const std::string& projectRoot) {
    auto& s = state(); const auto op = action.value("op", "");
    if (op == "atlas-layout-state" || op == "atlas-editor-layout-state") {
        // --edit-script only: deterministic presentation states, never start a writer.
        if (busy()) { error = "atlas task is busy"; return true; }
        if (!s.layoutTest) { s.openRequested = op == "atlas-layout-state" || !s.open; s.layoutSamples = ordered_json::array(); }
        s.layoutTest = s.notified = true; s.refreshing = op == "atlas-layout-state";
        s.layoutRunning = action.value("running", true);
        s.refreshProject = projectRoot; s.stage = action.value("stage", "扫描 Atlas");
        s.done = action.value("done", 0); s.total = action.value("total", 0);
        s.result = action.value("result", ordered_json::object()); s.error = s.result.value("error", std::string());
    }
    else if (op == "atlas-refresh-all") startRefresh(projectRoot);
    else if (op == "atlas-refresh") {
        if (action.value("editor", false) || s.request.pack) { s.atlasRoot = norm(textPath(projectRoot) / L"UIAtlas2"); scanAtlasBrowser(projectRoot); setSelectedDir(action.value("directory", s.atlasRoot)); s.open = true; s.openRequested = true; }
        else startRefresh(projectRoot);
    }
    else if (op == "atlas-choice") s.choices.push_back(action.value("paths", std::vector<std::string>()));
    else if (op == "atlas-setup") {
        if (busy()) { error = "atlas task is busy"; return true; }
        suspendBrowser(s);
        s.refreshing = false;
        s.request = {}; s.request.projectRoot = projectRoot; s.request.pack = action.value("pack", true); s.request.inputs = action.value("inputs", std::vector<std::string>());
        s.request.output = action.value("output", ""); s.request.recursive = action.value("recursive", false);
        s.request.rightClick = action.value("rightClick", false);
        std::snprintf(s.name.data(), s.name.size(), "%s", action.value("name", "").c_str());
        s.config = configuration(s.request.pack, {}, projectRoot); s.result = {}; refresh();
    } else if (op == "atlas-command") {
        s.result = executeEditorCommand(action.at("command").get<std::string>(), action.value("parameters", ordered_json::object()), projectRoot);
    } else if (op == "atlas-browser-hold") {
        s.browserHold = action.value("hold", true);
    } else if (op == "atlas-editor-open") {
        if (busy()) { error = "atlas task is busy"; return true; }
        s.browserSuspended = false;
        s.request = {}; s.request.pack = true; s.request.rightClick = true; s.atlasRoot = norm(textPath(projectRoot) / L"UIAtlas2");
        scanAtlasBrowser(projectRoot); setSelectedDir(action.value("directory", s.atlasRoot)); s.open = true; s.openRequested = true; s.lastEdit.clear();
    } else if (op == "atlas-select-dir") {
        setSelectedDir(action.value("path", s.atlasRoot));
    } else if (op == "atlas-select-image") {
        s.selectedImage = action.value("path", std::string());
        s.selectedImages.clear();
        if (!s.selectedImage.empty()) s.selectedImages.insert(s.selectedImage);
        s.selectionAnchor = s.selectedImage;
    } else if (op == "atlas-tree-search") {
        std::snprintf(s.treeSearch.data(), s.treeSearch.size(), "%s", action.value("query", std::string()).c_str());
    } else if (op == "atlas-tree-clear") {
        clearTreeSearchKeepSelection(s);
    } else if (op == "atlas-view") {
        s.gridView = action.value("grid", true); s.thumbnailSize = action.value("thumbnailSize", s.thumbnailSize);
        if (action.contains("previewMode")) {
            s.previewMode = std::clamp(action.value("previewMode", s.previewMode), 0, 3);
            s.previewModeAutomatic = false;
        }
    } else if (op == "atlas-add-files" || op == "atlas-add-directory") {
        importPaths(action.value("paths", std::vector<std::string>()));
    } else if (op == "atlas-new-directory") {
        const auto parent = action.value("path", s.selectedDir.empty() ? s.atlasRoot : s.selectedDir);
        const auto name = action.value("name", std::string());
        if (action.value("confirm", true)) createAtlasDirectory(parent, name);
        else openNewDirectory(parent);
    } else if (op == "atlas-delete") {
        const auto path = action.value("path", std::string()); if (action.value("confirm", false)) deletePath(path); else { s.deletePath = path; s.deleteRequested = true; }
    } else if (op == "atlas-rename") {
        const auto path = action.value("path", std::string()); const auto name = action.value("name", std::string()); if (action.value("confirm", false)) renamePath(path, name); else openRename(path);
    } else if (op == "atlas-refresh-editor") {
        s.lastEdit = "已刷新";
    } else if (op == "atlas-start") start(action.value("overwrite", false));
#ifdef EDITOR_ENABLE_GUI_TESTS
    else if (op == "atlas-refresh-hold") s.testRefreshHold->store(action.value("hold", true));
    else if (op == "atlas-external-busy") externallyBusy = action.value("busy", true);
    else if (op == "atlas-cancel-at-stage") s.testCancelAtStage = action.at("stage").get<std::string>();
    else if (op == "atlas-browser-wait") {
        const auto contains = action.value("contains", std::vector<std::string>());
        const auto excludes = action.value("excludes", std::vector<std::string>());
        const uint64_t minScans = action.value("minScans", uint64_t(0));
        const auto deadline = GetTickCount64() + 30000;
        bool hasAll = false, hasNone = false;
        do {
            preloadBrowser(projectRoot);
            pollBrowser(s);
            hasAll = std::all_of(contains.begin(), contains.end(), [&](const auto& path) {
                return std::find(s.atlasImages.begin(), s.atlasImages.end(), norm(textPath(path))) != s.atlasImages.end();
            });
            hasNone = std::none_of(excludes.begin(), excludes.end(), [&](const auto& path) {
                return std::find(s.atlasImages.begin(), s.atlasImages.end(), norm(textPath(path))) != s.atlasImages.end();
            });
            if (!s.atlasBrowserLoading && hasAll && hasNone && s.browserScansQueued >= minScans) break;
            Sleep(10);
        } while (GetTickCount64() < deadline);
        if (s.atlasBrowserLoading || !s.atlasBrowserReady || !hasAll || !hasNone || s.browserScansQueued < minScans)
            error = "atlas browser readiness wait failed: " + s.error;
    }
#endif
    else if (op == "atlas-cancel") { if (s.cancel) s.cancel->store(true); }
    else if (op == "atlas-wait") {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (s.pending.valid()) {
            if (s.pending.wait_until(deadline) != std::future_status::ready) { error = "atlas task wait timed out"; break; }
            poll(); // Preflight may launch conversion, or stop at overwrite confirmation.
        }
    } else return false;
    return true;
}
ordered_json testState() {
    auto& s = state(); std::lock_guard<std::mutex> lock(s.mutex);
    size_t thumbnailPending = 0, thumbnailQueued = 0;
    {
        std::lock_guard<std::mutex> thumbnailLock(s.thumbnailMutex);
        thumbnailPending = s.thumbnailPending.size();
        thumbnailQueued = s.thumbnailJobs.size() + s.thumbnailReady.size();
    }
    std::vector<std::string> expanded;
    for (const auto& entry : s.treeOpen) if (entry.second) expanded.push_back(entry.first);
    std::sort(expanded.begin(), expanded.end());
    const int count = s.inputFiles.is_object() && s.inputFiles.value("ok", false)
        ? s.inputFiles.value("count", 0) : 0;
    return {{"busy", busy()}, {"open", s.open}, {"pack", s.request.pack}, {"starts", s.starts}, {"inputs", s.request.inputs},
        {"output", s.request.output}, {"name", s.name.data()}, {"recursive", s.request.recursive}, {"ktx", true},
        {"refreshing", s.refreshing}, {"project", s.refreshProject},
        {"refreshRunning", refreshRunning(s)}, {"refreshActionLabel", refreshActionLabel(s)},
        {"refreshActionEnabled", refreshRunning(s) || (!busy() && s.notified)},
        {"cancelRequested", s.cancel && s.cancel->load()},
        {"editorRoot", s.atlasRoot}, {"directories", s.atlasDirs}, {"selectedDirectory", s.selectedDir},
        {"thumbnails", s.atlasImages}, {"atlasRoot", s.atlasRoot}, {"atlasDirs", s.atlasDirs},
        {"textureRoot", s.textureRoot}, {"textureSelected", textureSelected(s)}, {"textureTask", s.textureTask},
        {"textureScanning", s.textureScanning}, {"textureSelection", s.textureSelection}, {"textureNotice", s.textureNotice},
        {"selectedDir", s.selectedDir}, {"atlasImages", s.atlasImages},
        {"atlasSubdirs", s.atlasSubdirs}, {"selectedSubdir", s.selectedSubdir},
        {"selectedImage", s.selectedImage}, {"selectedImages", selectedThumbnailPaths(s)}, {"selectionAnchor", s.selectionAnchor},
        {"inlineRenameActive", s.inlineRenameActive}, {"inlineRenamePath", s.inlineRenamePath},
        {"inlineRenameDirectory", s.inlineRenameDirectory},
        {"inlineRenameName", s.inlineRenameName.data()},
        {"dirRenameActive", s.dirRenameActive}, {"dirRenamePath", s.dirRenamePath},
        {"dirRenameName", s.dirRenameName.data()},
        {"pendingSelectedDir", s.pendingSelectedDir}, {"treeSearch", s.treeSearch.data()}, {"gridView", s.gridView},
        {"newDirectoryParent", s.newDirectoryParent}, {"newDirectoryName", s.newDirectoryName.data()},
        {"thumbnailSize", s.thumbnailSize}, {"previewMode", s.previewMode},
        {"thumbnailScrollY", s.thumbnailScrollY}, {"thumbnailScrollMaxY", s.thumbnailScrollMaxY},
        {"thumbnailPaneScrollY", s.thumbnailPaneScrollY},
        {"previewModeAutomatic", s.previewModeAutomatic}, {"previewWidth", s.previewWidth}, {"previewHeight", s.previewHeight},
        {"treeScrollY", s.treeScrollY}, {"treeScrollTop", s.treeScrollTop},
        {"pendingRevealDir", s.reveal.path}, {"revealAppliedFrame", s.reveal.appliedFrame},
        {"retiredTextures", s.retiredTextures.size()},
#ifdef EDITOR_ENABLE_GUI_TESTS
        {"progressHistory", s.progressHistory},
        {"texturesReleased", s.texturesReleased}, {"releasedDrawnTextures", s.releasedDrawnTextures},
        {"retiredDrawnThisFrame", s.retiredDrawnThisFrame},
        {"textureReleaseViolations", s.textureReleaseViolations},
        {"lastExplorerPath", s.lastExplorerPath},
        {"lastExplorerSelect", s.lastExplorerSelect},
#endif
        {"directoryLoads", s.directoryLoads}, {"treeResets", s.treeResets}, {"selectionReveals", s.selectionReveals},
        {"edgeReveals", s.edgeReveals},
        {"dirMenuOpenFrames", s.dirMenuOpenFrames},
        {"browserLoading", s.atlasBrowserLoading}, {"browserPreloadRequested", s.browserPreloadRequested},
        {"browserPreloadActive", s.browserPreloadActive}, {"browserCacheReady", s.browserCacheReady},
        {"browserDirty", s.browserDirty}, {"browserScansQueued", s.browserScansQueued},
        {"browserGeneration", s.browserGeneration}, {"thumbnailLoaded", s.textures.size()},
        {"thumbnailPending", thumbnailPending}, {"thumbnailQueued", thumbnailQueued},
        {"expandedDirectories", expanded}, {"canStart", !busy() && !s.atlasBrowserLoading && (textureSelected(s) ||
            (count > 0 && s.preview.is_object() && s.preview.value("ok", false) && (!s.request.pack || s.selectedDir != s.atlasRoot)))},
        {"pendingConfirmation", s.deleteRequested || s.renameRequested || s.newDirectoryRequested || s.overwriteSourceRequested ||
            s.textureOverwriteRequested || !s.pendingTextureImport.textureProject.empty() || s.textureCopyRequested || !s.pendingTextureCopy.textureProject.empty()},
        {"textureOverwriteExisting", s.textureImportPreview.is_object() ? s.textureImportPreview.value("existing", ordered_json::array()) : ordered_json::array()},
        {"lastEdit", s.lastEdit}, {"error", s.error},
        {"dialogBounds", {s.dialogMin.x, s.dialogMin.y, s.dialogMax.x, s.dialogMax.y}},
        {"layoutSamples", s.layoutSamples},
        {"preview", s.preview}, {"inventory", s.inputFiles}, {"result", s.result}, {"stage", s.stage}, {"done", s.done}, {"total", s.total}};
}
}
