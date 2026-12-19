#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_playback.h"
#include "editor_log.h"
#include "editor_selection.h"
#include "editor_search.h"
#include "editor_index_jobs.h"
#include "editor_inspector_panel.h"
#include "editor_export.h"
#include "editor_persistence.h"
#include "editor_tree_panel.h"
#include "editor_test_driver.h"
#include "editor_ai_controller.h"
#include "editor_ui.h"
#include "editor_layout.h"
#include "editor_directory_refresh.h"

namespace editor {

static std::string recentAbsolutePath(const std::string& path);
static void openRecentModified(Application& app, WorkspaceState& st, const RecentModifiedPrefab& entry);
static ordered_json workspaceStateJson(Application& app, const WorkspaceState& st);
static void activateWorkspace(Application& app, WorkspaceState& old, uint64_t id);
static void closeWorkspace(Application& app, uint64_t id, bool deleted = false);
static std::filesystem::path workspacePrefabPath(const WorkspaceState& workspace);

// 未命名文档的上下文仅用于资源解析，不是保存路径，也不在磁盘创建文件。
std::string documentContextPath(const WorkspaceState& st) {
    if (!st.currentAbs.empty()) return st.currentAbs;
    if (!st.editDocument->isUntitled()) return (u8path(st.prefabRoot)/"__workspace_context.prefab").u8string();
    return (u8path(st.prefabRoot) / ("__untitled_" + st.editDocument->identity() + ".prefab")).u8string();
}

std::string atlasProjectRoot(const WorkspaceState& st) {
    auto context = documentContextPath(st);
    if (!st.prefabRoot.empty()) {
        std::error_code ec;
        const auto prefabRoot = std::filesystem::weakly_canonical(u8path(st.prefabRoot), ec);
        if (!ec && prefabRoot.filename() == L"Prefab" && prefabRoot.parent_path().filename() == L"assets") {
            const auto project = prefabRoot.parent_path().parent_path();
            const auto wide = project.wstring();
            const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
            std::string result(std::max(0, length), '\0');
            if (length > 0) WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), result.data(), length, nullptr, nullptr);
            return result;
        }
    }
    if (context.empty()) context = (u8path(st.prefabRoot) / "__atlas_context.prefab").u8string();
    return pr::detectProjectPaths(context).projectRoot;
}

void finishMoveDrag(WorkspaceState& st) { st.canvas.moveDrag.reset(); }

bool samePrefabPath(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    if (a == b) return true;
    std::error_code ec;
    return std::filesystem::equivalent(u8path(a), u8path(b), ec) && !ec;
}

void setWorkspacePrefabRoot(WorkspaceState& st, const std::string& dir) {
    st.prefabRoot = pr::resolvePrefabDirectory(dir);
    st.hdProject = !st.prefabRoot.empty() && pr::detectProjectPaths(st.prefabRoot).isHd;
    if (st.hdProject) {
        std::error_code ec;
        const auto resolved = fs::weakly_canonical(u8path(st.prefabRoot), ec);
        if (!ec) st.prefabRoot = resolved.u8string();
    }
    if (st.editDocument && st.editDocument->isUntitled()) st.editDocument->setUntitledPrefabDirectory(u8path(st.prefabRoot));
}

std::string otherProjectPrefabRoot(const WorkspaceState& st, const std::string& prefabPath) {
    if (prefabPath.empty()) return {};
    const auto target = pr::detectProjectPaths(prefabPath);
    if (!target.isHd && !st.hdProject) return {};
    if (target.isHd == st.hdProject &&
        workspacePathKey(target.projectRoot) == workspacePathKey(pr::detectProjectPaths(st.prefabRoot).projectRoot)) return {};
    std::error_code ec;
    if (target.prefabRoot.empty() || !fs::is_directory(u8path(target.prefabRoot), ec)) return {};
    return target.prefabRoot;
}

void resolveWorkspaceOpenRoot(WorkspaceState& st, const std::string& prefabPath) {
    const auto root = otherProjectPrefabRoot(st, prefabPath);
    if (root.empty()) return;
    setWorkspacePrefabRoot(st, root);
    st.search.indexPath.clear();
    st.search.indexExplicit = false;
}

static fs::path recentDirectoryPath(const std::string& path) {
    if (path.empty() || path.find('\0') != std::string::npos) return {};
    auto normalized = u8path(recentAbsolutePath(path)).make_preferred();
    if (normalized.has_relative_path() && !normalized.has_filename()) normalized = normalized.parent_path();
    return normalized;
}

static bool sameDirectoryPath(const fs::path& a, const fs::path& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

static bool removeRecentDirectory(Application& app, const fs::path& path) {
    auto& entries = app.session.recentOpenDirectories;
    const auto removed = std::remove_if(entries.begin(), entries.end(), [&](const auto& entry) {
        return sameDirectoryPath(entry, path);
    });
    if (removed == entries.end()) return false;
    entries.erase(removed, entries.end());
    return true;
}

void saveOpenedDirectory(Application& app, const WorkspaceState& st) {
    const auto path = recentDirectoryPath(st.prefabRoot);
    if (app.sessionReady && !path.empty()) {
        auto& entries = app.session.recentOpenDirectories;
        removeRecentDirectory(app, path);
        entries.insert(entries.begin(), path);
        if (entries.size() > kRecentOpenDirectoryLimit) entries.pop_back();
    }
    saveGuiState(app, st);
}

static bool hasAccessibleDirectoryAncestor(fs::path path, DWORD error) {
    // 找不到路径也可能是共享盘或挂载点离线，需确认上级目录仍然可访问。
    while (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
        const auto parent = path.parent_path();
        if (parent.empty() || parent == path) return false;
        path = parent;
        const DWORD attributes = GetFileAttributesW(path.c_str());
        error = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
        if (attributes != INVALID_FILE_ATTRIBUTES || error == ERROR_BAD_NETPATH) {
            if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return true;
            std::error_code ec;
            fs::directory_iterator contents(path, ec);
            return !ec;
        }
    }
    return false;
}

static bool canOpenDirectory(Application& app, WorkspaceState& st, const fs::path& path) {
    if (path.empty()) return false;
    std::error_code ec;
    fs::directory_iterator contents(path, ec);
    if (!ec) return true;

    const DWORD attributes = GetFileAttributesW(path.c_str());
    const DWORD error = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
    const bool missing = attributes == INVALID_FILE_ATTRIBUTES ? hasAccessibleDirectoryAncestor(path, error)
                                                               : !(attributes & FILE_ATTRIBUTE_DIRECTORY);
    st.logging.status = (missing ? "目录已不存在：" : "目录暂时无法访问：") + path.u8string();
    app.session.directoryOpenError = st.logging.status;
    logLine(st, st.logging.status);
    if (missing && removeRecentDirectory(app, path)) saveGuiState(app, st);
    return false;
}

static void openDirectory(Application& app, WorkspaceState& st, const fs::path& directory, bool fromHistory) {
    if (!canOpenDirectory(app, st, directory)) return;
    const auto root = directory.u8string();
    if (fromHistory) {
        if (sameDirectoryPath(recentDirectoryPath(st.prefabRoot), directory)) {
            saveOpenedDirectory(app, st);
            return;
        }
        for (const auto& workspace : app.session.workspaces) {
            if (!workspace->pendingTabClose && sameDirectoryPath(recentDirectoryPath(workspace->prefabRoot), directory)) {
                requestWorkspace(app, "activate-directory", workspace->workspaceId, "", root);
                return;
            }
        }
    }
    if (!otherProjectPrefabRoot(st, root).empty()) {
        requestWorkspace(app, "new-directory", st.workspaceId, "", root);
        return;
    }
    setWorkspacePrefabRoot(st, root);
    st.search.pendingPrefabRevealPath.clear();
    st.search.pendingPrefabSelectionPath.clear();
    st.search.prefabRevealScrollPath.clear();
    st.search.pendingPrefabDropFeedback = false;
    st.search.prefabDropFlash = {};
    ++st.search.directoryGeneration;
    if (!st.search.indexExplicit) st.search.indexPath.clear();
    configureWorkspaceIndex(st);
    st.search.searchBuf[0] = '\0'; st.search.selStructure.clear(); st.search.selFunction.clear();
    st.search.expandedDirectories.clear();
    st.search.directoryExpansionInitialized = false;
    updateWindowTitle(app, st);
    // 换了根目录：旧索引的描述表按 rel_path 建立，对新根不再可信，先丢弃
    st.search.descByRelBuilt = false;
    st.search.descByRel.clear();
    refreshList(st);          // 扫描新目录 → 目录列表
    invalidateResourcePreviews(app, st);
    if (st.search.autoIndex) {
        selectWorkspaceIndexOutput(st);
        forgetPrefabIndexCheck(app, st.prefabRoot, st.search.indexPath);
    } else startRebuildIndex(app, st);  // 手动选目录仍可在关闭自动检查时生成索引。
    saveOpenedDirectory(app, st);
}

void openDirPicked(Application& app, WorkspaceState& st) {
    const auto picked = pickFolderDialog(app.platform.window, st.prefabRoot);
    if (!picked.empty()) openDirectory(app, st, recentDirectoryPath(pr::resolvePrefabDirectory(picked)), false);
}

void openRecentDirectory(Application& app, WorkspaceState& st, const std::string& path) {
    openDirectory(app, st, u8path(path), true);
}

static std::string recentDirectoryName(const fs::path& path) {
    const auto folder = path.filename();
    const auto assets = path.parent_path();
    const auto project = assets.parent_path();
    if (sameDirectoryPath(folder, L"Prefab") && sameDirectoryPath(assets.filename(), L"assets") &&
        sameDirectoryPath(project.parent_path().filename(), L"CocosCreator")) {
        if (sameDirectoryPath(project.filename(), L"project_hd")) return "DX";
        if (sameDirectoryPath(project.filename(), L"project")) return "VK";
    }
    return path.has_filename() ? folder.u8string() : path.u8string();
}

bool drawOpenDirectoryMenu(Application& app, WorkspaceState& st, std::string& selected) {
    const bool open = ImGui::BeginMenu("打开目录");
    recordUiControl(st, "menu-open-directory");
    if (!open) return false;

    const bool pickRequested = ImGui::MenuItem("选择目录…");
    recordUiControl(st, "menu-pick-directory");
    ImGui::Separator();
    const auto& entries = app.session.recentOpenDirectories;
    if (entries.empty()) {
        ImGui::MenuItem("暂无最近打开的目录", nullptr, false, false);
        recordUiControl(st, "recent-open-directory-empty");
    }
    const auto current = recentDirectoryPath(st.prefabRoot);
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& path = entries[i];
        const auto fullPath = path.u8string();
        const auto name = recentDirectoryName(path);
        const auto parent = path.has_relative_path() ? path.parent_path().u8string() : std::string{};
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::MenuItem(name.c_str(), parent.c_str(), sameDirectoryPath(path, current))) selected = fullPath;
        recordUiControl(st, "recent-open-directory:" + std::to_string(i));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", fullPath.c_str());
        ImGui::PopID();
    }
    ImGui::EndMenu();
    return pickRequested;
}

void loadRecentOpenDirectories(Application& app, const ordered_json& config) {
    if (!app.sessionReady) return;
    auto& entries = app.session.recentOpenDirectories;
    entries.clear();
    auto append = [&](const ordered_json& entry) {
        if (entries.size() == kRecentOpenDirectoryLimit || !entry.is_string()) return;
        try {
            const auto& text = entry.get_ref<const std::string&>();
            if (!u8path(text).is_absolute()) return;
            auto path = recentDirectoryPath(text);
            if (path.empty() || std::any_of(entries.begin(), entries.end(), [&](const auto& previous) {
                return sameDirectoryPath(previous, path);
            })) return;
            entries.push_back(std::move(path));
        } catch (const std::exception&) { /* 损坏的历史条目不影响工作区恢复。 */ }
    };
    const auto& saved = pr::member(config, "recent_open_directories");
    if (saved.is_array()) for (const auto& entry : saved) {
        append(entry);
        if (entries.size() == kRecentOpenDirectoryLimit) break;
    }
    if (entries.size() == kRecentOpenDirectoryLimit || pr::member(config, "recent_open_directories_migrated") == true) return;

    // 旧版可能只有分页目录。迁移一次，避免失效历史删除后又从分页加回来。
    const auto& workspaces = pr::member(config, "workspaces");
    const auto& activeId = pr::member(config, "active_workspace");
    if (workspaces.is_array() && activeId.is_number_integer()) {
        const auto active = std::find_if(workspaces.begin(), workspaces.end(), [&](const auto& workspace) {
            return pr::member(workspace, "id") == activeId;
        });
        if (active != workspaces.end()) append(pr::member(*active, "prefab_root"));
    }
    append(pr::member(config, "prefab_root"));
    if (workspaces.is_array()) for (const auto& workspace : workspaces) {
        append(pr::member(workspace, "prefab_root"));
        if (entries.size() == kRecentOpenDirectoryLimit) break;
    }
}

// 工作区会话：协调共享文档、分页与资源生命周期。
std::string workspacePathKey(const std::string& path) {
    if (path.empty()) return {};
    std::error_code ec;
    auto normalized = std::filesystem::weakly_canonical(u8path(path), ec);
    if (ec) normalized = std::filesystem::absolute(u8path(path), ec).lexically_normal();
    auto wide = normalized.wstring();
    if (!wide.empty()) CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
    return std::filesystem::path(wide).generic_u8string();
}

void finishGuideDrag(Application& app, WorkspaceState& st, bool persist) {
    const bool dragging = st.canvas.guideDragAxis != 0;
    st.canvas.guideDragAxis = st.canvas.guideHoverAxis = 0;
    st.canvas.guideDragIndex = st.canvas.guideHoverIndex = -1;
    st.canvas.guideDragPosition = 0;
    if (dragging && persist) saveGuiState(app, st);
}

void bindPrefabGuides(Application& app, WorkspaceState& st, const std::string& path) {
    if (!app.sessionReady || path.empty()) return;
    auto& shared = app.session.prefabGuides[workspacePathKey(path)];
    if (!shared) shared = std::make_shared<PrefabGuides>();
    st.canvas.guides = shared;
}

void loadPrefabGuides(Application& app, const ordered_json& config) {
    if (!app.sessionReady) return;
    auto import = [&](const std::string& path, const ordered_json& value) {
        if (path.empty() || !value.is_object()) return;
        try {
            const auto key = workspacePathKey(path);
            if (app.session.prefabGuides.count(key)) return;
            auto guides = std::make_shared<PrefabGuides>();
            if (value.contains("guides_visible")) {
                if (!value["guides_visible"].is_boolean()) return;
                guides->visible = value["guides_visible"].get<bool>();
            }
            auto read = [&](const char* name, std::vector<float>& target) {
                if (!value.contains(name)) return true;
                if (!value[name].is_array()) return false;
                for (const auto& coordinate : value[name]) {
                    if (!coordinate.is_number()) return false;
                    const float position = coordinate.get<float>();
                    if (!std::isfinite(position)) return false;
                    target.push_back(position);
                }
                return true;
            };
            if (!read("horizontal_guides", guides->horizontal) || !read("vertical_guides", guides->vertical)) return;
            app.session.prefabGuides.emplace(key, std::move(guides));
        } catch (const std::exception&) { /* 单个损坏记录不影响其他文件。 */ }
    };
    const auto& stored = pr::member(config, "prefab_guides");
    if (stored.is_object()) for (auto it = stored.begin(); it != stored.end(); ++it) import(it.key(), it.value());
    // 先导入共享记录（包括已清空的记录），再迁移旧版分页；活动页优先，不能被惰性恢复覆盖。
    const auto& workspaces = pr::member(config, "workspaces");
    if (workspaces.is_array()) for (int pass = 0; pass < 2; ++pass) for (const auto& workspace : workspaces) {
        if (!workspace.is_object() ||
            (pass == 0 && pr::member(workspace, "id") != pr::member(config, "active_workspace"))) continue;
        import(pr::strOr(pr::member(workspace, "current"), ""), workspace);
    }
}

WorkspaceState* workspaceById(Application& app, uint64_t id) {
    if (app.sessionReady) for (auto& workspace : app.session.workspaces)
        if (workspace->workspaceId == id) return workspace.get();
    return nullptr;
}

WorkspaceState& activeWorkspace(Application& app, WorkspaceState& fallback) {
    auto* active = app.sessionReady ? workspaceById(app, app.session.activeId) : nullptr;
    return active ? *active : fallback;
}

static std::string recentAbsolutePath(const std::string& path) {
    std::error_code ec;
    auto absolute = std::filesystem::absolute(u8path(path), ec);
    return ec ? std::string() : absolute.lexically_normal().u8string();
}

// namespace
ordered_json recentModifiedJson(Application& app) {
    auto result = ordered_json::array();
    if (app.sessionReady) for (const auto& entry : app.session.recentModified)
        result.push_back({{"prefab_path", entry.path}, {"prefab_root", entry.root}});
    return result;
}

void loadRecentModified(Application& app, const ordered_json& config) {
    if (!app.sessionReady) return;
    app.session.recentModified.clear();
    const auto& entries = pr::member(config, "recent_modified");
    if (!entries.is_array()) return;
    std::set<std::string> seen;
    for (const auto& entry : entries) {
        if (!entry.is_object()) continue;
        const auto path = pr::strOr(pr::member(entry, "prefab_path"), "");
        const auto root = pr::strOr(pr::member(entry, "prefab_root"), "");
        if (path.empty() || root.empty()) continue;
        try {
            if (!u8path(path).is_absolute() || !u8path(root).is_absolute()) continue;
            const auto key = workspacePathKey(path);
            if (u8path(key).extension() != ".prefab" || !seen.insert(key).second) continue;
            app.session.recentModified.push_back({recentAbsolutePath(path), recentAbsolutePath(root)});
            if (app.session.recentModified.size() == kRecentModifiedLimit) break;
        } catch (const std::exception&) { /* 损坏的历史条目不影响工作区恢复。 */ }
    }
}

void recordRecentlyModified(Application& app, const inspector::EditDocument& document) {
    if (!app.sessionReady || document.doc.path.empty()) return;
    WorkspaceState* owner = workspaceById(app, app.session.activeId);
    if (!owner || owner->editDocument.get() != &document) {
        owner = nullptr;
        for (const auto& workspace : app.session.workspaces)
            if (workspace->editDocument.get() == &document) { owner = workspace.get(); break; }
    }
    if (!owner) return;
    RecentModifiedPrefab entry{recentAbsolutePath(document.doc.path.u8string()), recentAbsolutePath(owner->prefabRoot)};
    if (entry.path.empty() || entry.root.empty()) return;
    const auto key = workspacePathKey(entry.path);
    auto& entries = app.session.recentModified;
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto& previous) {
        return workspacePathKey(previous.path) == key;
    }), entries.end());
    entries.insert(entries.begin(), std::move(entry));
    if (entries.size() > kRecentModifiedLimit) entries.resize(kRecentModifiedLimit);
    saveGuiState(app, *owner);
}

static void openRecentModified(Application& app, WorkspaceState& st, const RecentModifiedPrefab& entry) {
    const auto key = workspacePathKey(entry.path);
    // 先复用当前页，再按标签顺序查找已打开或尚未加载的分页。
    auto matches = [&](const WorkspaceState& workspace) {
        return workspacePathKey(workspace.currentAbs.empty() ? workspace.pendingRestore : workspace.currentAbs) == key;
    };
    if (matches(st)) return;
    for (const auto& workspace : app.session.workspaces) if (matches(*workspace)) {
        requestWorkspace(app, "activate", workspace->workspaceId); return;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(u8path(entry.path), ec)) {
        logLine(st, "最近修改的 prefab 文件不存在：" + entry.path);
        auto& entries = app.session.recentModified;
        entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto& previous) {
            return workspacePathKey(previous.path) == key;
        }), entries.end());
        saveGuiState(app, st); return;
    }
    requestWorkspace(app, "new", st.workspaceId, entry.path, entry.root);
}

void drawRecentModifiedMenu(Application& app, WorkspaceState& st) {
    const bool open = ImGui::BeginMenu("最近修改");
    recordUiControl(st, "menu-recent-modified");
    if (!open) return;
    RecentModifiedPrefab selected;
    if (app.session.recentModified.empty()) {
        ImGui::MenuItem("暂无最近修改", nullptr, false, false);
        recordUiControl(st, "recent-modified-empty");
    }
    for (size_t i = 0; i < app.session.recentModified.size(); ++i) {
        const auto& entry = app.session.recentModified[i];
        const auto path = u8path(entry.path);
        auto directory = path.parent_path(); directory.make_preferred();
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::MenuItem(path.filename().u8string().c_str(), directory.u8string().c_str())) selected = entry;
        recordUiControl(st, "recent-modified:" + std::to_string(i));
        ImGui::PopID();
    }
    ImGui::EndMenu();
    if (!selected.path.empty()) openRecentModified(app, st, selected);
}

std::shared_ptr<inspector::EditDocument> acquireDocument(Application& app, const std::string& path, std::string& error) {
    const auto key = workspacePathKey(path);
    auto bindViews = [&](const std::shared_ptr<inspector::EditDocument>& document) {
        if (app.sessionReady) for (const auto& workspace : app.session.workspaces)
            if (!workspace->workspaceReady && workspacePathKey(workspace->pendingRestore) == key) workspace->editDocument = document;
    };
    if (app.sessionReady) {
        auto& reference = app.session.documents[key];
        if (auto existing = reference.lock()) { bindViews(existing); return existing; }
    }
    auto document = std::make_shared<inspector::EditDocument>();
    error = document->load(u8path(path));
    if (!error.empty()) return {};
    document->onEdited = [&app](const inspector::EditDocument& document) { recordRecentlyModified(app, document); };
    if (app.sessionReady) app.session.documents[key] = document;
    bindViews(document);
    return document;
}

bool hasOtherDocumentViews(Application& app, const WorkspaceState& st) {
    if (!st.editDocument->hasDocument() || !app.sessionReady) return false;
    for (const auto& workspace : app.session.workspaces)
        if (workspace.get() != &st && (workspace->editDocument == st.editDocument ||
            (!st.currentAbs.empty() && workspacePathKey(workspace->currentAbs.empty() ? workspace->pendingRestore : workspace->currentAbs) == workspacePathKey(st.currentAbs))))
            return true;
    return false;
}

void broadcastDocumentChanges(Application& app) {
    if (!app.sessionReady) return;
    for (const auto& workspace : app.session.workspaces) {
        auto& document = *workspace->editDocument;
        if (document.activeChanges.empty() && document.removedObjects.empty()) continue;
        for (const auto& view : app.session.workspaces) if (view->editDocument == workspace->editDocument) {
            for (int id : document.activeChanges) {
                if (!document.validObject(id) || !isNode(document.doc.arr[id])) continue;
                // 激活属性单向覆盖本节点的预览显隐；隐藏优先于特效预览的强制显示。
                view->selection.forcedVisibleNodes.erase(id);
                if (document.doc.arr[id].value("_active", true)) view->selection.hiddenNodes.erase(id);
                else view->selection.hiddenNodes.insert(id);
                view->preview.previewInvalidated = true;
            }
            view->panels.inspectorUi.forgetRemovedObjects(document.removedObjects);
        }
        document.activeChanges.clear();
        document.removedObjects.clear();
    }
}

void discardWorkspaceChanges(Application& app, WorkspaceState& st) {
    if (!st.editing.pendingClose && hasOtherDocumentViews(app, st)) { st.panels.inspectorUi.reset(); return; }
    st.editDocument->discard();
    if (app.sessionReady) {
        for (const auto& workspace : app.session.workspaces) if (workspace->editDocument == st.editDocument) {
            workspace->panels.inspectorUi.reset(); workspace->preview.previewInvalidated = true;
        }
    } else st.panels.inspectorUi.reset();
}

static std::string defaultIndexOutput(const WorkspaceState& st) {
    const auto cacheDirectory = userDataDir() + "/indexes";
    std::error_code ec;
    std::filesystem::create_directories(u8path(cacheDirectory), ec);
    return cacheDirectory + "/" + pr::sha256Hex(workspacePathKey(st.prefabRoot)) + ".pbi";
}

void selectWorkspaceIndexOutput(WorkspaceState& st) {
    if (st.hdProject || !pr::hdProjectRoot(st.search.indexPath).empty()) st.search.indexExplicit = false;
    auto output = st.search.indexExplicit ? st.search.indexPath : defaultIndexOutput(st);
    if (output.empty()) output = resolveIndexPath("");
    if (pr::asciiLower(u8path(output).extension().u8string()) == ".json")
        output = u8path(output).replace_extension(".pbi").u8string();
    if (st.search.indexPath == output) return;
    st.search.indexPath = std::move(output);
    st.search.indexLoaded = st.search.descByRelBuilt = false;
    st.search.descByRel.clear();
}

void configureWorkspaceIndex(WorkspaceState& st) {
    if (st.hdProject) st.search.indexExplicit = false;
    if (st.search.indexExplicit) return;
    const auto cached = defaultIndexOutput(st);
    std::error_code ec;
    const auto previous = st.search.indexPath;
    auto changePath = [&] {
        st.search.indexPath = cached;
        if (st.search.indexPath != previous) {
            st.search.indexLoaded = st.search.descByRelBuilt = false; st.search.descByRel.clear(); st.search.index = ordered_json();
        }
    };
    if (st.search.indexPath.empty() || std::filesystem::is_regular_file(u8path(cached), ec)) {
        changePath(); return;
    }
    std::string indexedRoot, error;
    if (pr::isBinaryIndex(u8path(st.search.indexPath))) {
        pr::BinaryIndex binary;
        if (binary.open(u8path(st.search.indexPath), error)) indexedRoot = binary.prefabRoot();
    } else {
        ordered_json index;
        if (pr::loadSearchIndex(u8path(st.search.indexPath), index, error)) indexedRoot = index.value("prefab_root", "");
    }
    if (workspacePathKey(indexedRoot) != workspacePathKey(st.prefabRoot)) changePath();
}

static bool validCanvasSize(ImVec2 size) {
    return std::isfinite(size.x) && std::isfinite(size.y) &&
        size.x > kMinCanvasSideForZoom && size.y > kMinCanvasSideForZoom;
}

void restoreWorkspaceCanvas(WorkspaceState& st, const ordered_json& config) {
    st.canvas.zoom = std::clamp(config.value("zoom", 1.0f), kMinZoom, 100.0f);
    if (config.contains("pan") && config["pan"].is_array() && config["pan"].size() == 2)
        st.canvas.pan = ImVec2(config["pan"][0].get<float>(), config["pan"][1].get<float>());
    st.canvas.fitPending = false;
    const auto& aspect = pr::member(config, "content_fit_aspect");
    const float savedAspect = aspect.is_number() ? aspect.get<float>() : 0.0f;
    st.canvas.contentFitAspect = std::isfinite(savedAspect) && savedAspect > 0.0f ? savedAspect : 0.0f;
    st.canvas.lastCanvasSize = ImVec2(0, 0);
    // 图片就绪后才恢复旧尺寸，首次绘制复用窗口缩放逻辑。后台未显示的分页
    // 也保留这个基准，直到首次切入；旧配置或损坏的可选字段仍按原百分比恢复。
    const auto& size = pr::member(config, "canvas_size");
    if (st.preview.hasImage && size.is_array() && size.size() == 2 &&
        size[0].is_number() && size[1].is_number()) {
        const ImVec2 saved(size[0].get<float>(), size[1].get<float>());
        if (validCanvasSize(saved)) st.canvas.lastCanvasSize = saved;
    }
}

static ordered_json workspaceStateJson(Application& app, const WorkspaceState& st) {
    if (!st.workspaceReady && st.restoreWorkspace.is_object()) {
        auto result = st.restoreWorkspace;
        result["horizontal_guides"] = st.canvas.guides->horizontal;
        result["vertical_guides"] = st.canvas.guides->vertical;
        result["guides_visible"] = st.canvas.guides->visible;
        return result;
    }
    ordered_json result = {{"id", st.workspaceId}, {"prefab_root", st.prefabRoot}, {"index_path", st.search.indexPath},
        {"index_explicit", st.search.indexExplicit},
        {"current", !st.workspaceReady && !st.pendingRestore.empty() ? st.pendingRestore : st.currentAbs},
        {"search", std::string(st.search.searchBuf)},
        {"executed_query", st.search.executedQuery}, {"structure", st.search.selStructure}, {"function", st.search.selFunction},
        {"result_mode", st.search.resultMode}, {"similar_source", st.search.similarSource}, {"preview", buildPreviewStateJson(st)},
        {"center_content", st.preview.centerContentByBounds}, {"zoom", st.canvas.zoom}, {"pan", {st.canvas.pan.x, st.canvas.pan.y}},
        {"selected", st.selection.selectedNodeId}, {"inspector", st.panels.showInspector}, {"node_panel_collapsed", st.panels.nodePanelCollapsed},
        {"list_panel_collapsed", st.panels.listPanelCollapsed}, {"ai_panel_selected", st.panels.aiPanelSelected},
        {"list_view", st.search.directoryView ? "directory" : "flat"},
        {"directory_expansion_initialized", st.search.directoryExpansionInitialized},
        {"expanded_dirs", st.search.expandedDirectories},
        {"left_width", st.panels.leftW / app.theme.scale}, {"right_width", st.panels.rightW / app.theme.scale},
        {"inspector_width", st.panels.inspectorWidthBase}, {"inspector_docked", st.panels.inspectorDocked},
        {"log_height", st.panels.logHeightBase}, {"log_visible", st.panels.logVisible},
        {"hidden", st.selection.hiddenNodes}, {"forced_visible", st.selection.forcedVisibleNodes},
        {"show_ruler", st.canvas.showRuler}, {"guides_visible", st.canvas.guides->visible},
        {"show_spacing", st.canvas.showSpacing}, {"move_tool", st.canvas.moveToolEnabled},
        {"move_placement", st.canvas.movePlacementReady
            ? ordered_json::array({st.canvas.movePlacement.x, st.canvas.movePlacement.y}) : ordered_json()},
        {"horizontal_guides", st.canvas.guides->horizontal}, {"vertical_guides", st.canvas.guides->vertical}};
    for (const auto& entry : {std::make_pair("left_ratio", st.panels.leftRatio),
            std::make_pair("right_ratio", st.panels.rightRatio), std::make_pair("inspector_ratio", st.panels.inspectorRatio)})
        if (std::isfinite(entry.second) && entry.second > 0.0f && entry.second < 1.0f) result[entry.first] = entry.second;
    if (st.preview.hasImage && validCanvasSize(st.canvas.lastCanvasSize))
        result["canvas_size"] = {st.canvas.lastCanvasSize.x, st.canvas.lastCanvasSize.y};
    if (st.canvas.contentFitAspect > 0.0f) result["content_fit_aspect"] = st.canvas.contentFitAspect;
    return result;
}

ordered_json sessionStateJson(Application& app, const WorkspaceState& fallback) {
    const WorkspaceState& active = activeWorkspace(app, const_cast<WorkspaceState&>(fallback));
    ordered_json result = {{"version", 2}, {"prefab_root", active.prefabRoot}, {"last_prefab", active.currentAbs},
        {"index_path", active.search.indexPath}, {"active_workspace", active.workspaceId}, {"workspaces", ordered_json::array()}};
    result["inspector_language"] = inspector::inspectorLanguageCode(app.sessionReady
        ? app.session.inspectorLanguage : inspector::InspectorLanguage::English);
    result["recent_modified"] = recentModifiedJson(app);
    result["recent_open_directories"] = ordered_json::array();
    result["recent_open_directories_migrated"] = true;
    if (app.sessionReady) for (const auto& directory : app.session.recentOpenDirectories)
        result["recent_open_directories"].push_back(directory.u8string());
    result["prefab_guides"] = ordered_json::object();
    if (app.sessionReady) for (const auto& entry : app.session.prefabGuides)
        result["prefab_guides"][entry.first] = {{"horizontal_guides", entry.second->horizontal},
            {"vertical_guides", entry.second->vertical}, {"guides_visible", entry.second->visible}};
    if (app.sessionReady) for (const auto& workspace : app.session.workspaces) {
        // Clean, unvisited AI pages are transient and must not reappear as normal
        // pages after a restart if cleanup was queued at the same frame as save.
        if (workspace->aiOwned && !workspace->aiUserVisited && !workspace->editDocument->dirty() &&
            !workspace->panels.inspectorUi.hasDrafts()) continue;
        result["workspaces"].push_back(workspaceStateJson(app, *workspace));
    }
    else result["workspaces"].push_back(workspaceStateJson(app, active));
    return result;
}

void applyWorkspaceConfig(Application& app, WorkspaceState& st, const ordered_json& config) {
    if (!config.is_object()) return;
    auto invalid = [] { throw std::runtime_error("分页状态格式错误"); };
    for (const auto* key : {"prefab_root", "index_path", "current", "search", "executed_query", "structure", "function", "similar_source", "result_mode", "list_view"})
        if (config.contains(key) && !config[key].is_string()) invalid();
    for (const auto* key : {"index_explicit", "center_content", "node_panel_collapsed", "list_panel_collapsed", "inspector", "inspector_docked", "directory_expansion_initialized", "show_ruler", "guides_visible", "show_spacing", "move_tool", "log_visible"})
        if (config.contains(key) && !config[key].is_boolean()) invalid();
    for (const auto* key : {"left_width", "right_width", "inspector_width", "zoom"})
        if (config.contains(key) && (!config[key].is_number() || !std::isfinite(config[key].get<double>()))) invalid();
    if (config.contains("inspector_width") && !std::isfinite(config["inspector_width"].get<float>())) invalid();
    if (config.contains("log_height") && (!config["log_height"].is_number() ||
        !std::isfinite(config["log_height"].get<float>()))) invalid();
    if (config.contains("id") && (!config["id"].is_number_integer() || config["id"].get<int64_t>() <= 0)) invalid();
    if (config.contains("selected") && !config["selected"].is_number_integer()) invalid();
    if (config.contains("preview") && !config["preview"].is_object()) invalid();
    if (config.contains("move_placement") && !config["move_placement"].is_null()) {
        const auto& placement = config["move_placement"];
        if (!placement.is_array() || placement.size() != 2) invalid();
        for (const auto& value : placement)
            if (!value.is_number() || !std::isfinite(value.get<double>())) invalid();
    }
    if (config.contains("pan")) {
        const auto& pan = config["pan"];
        if (!pan.is_array() || pan.size() != 2) invalid();
        for (const auto& value : pan) if (!value.is_number() || !std::isfinite(value.get<double>())) invalid();
    }
    for (const auto* key : {"hidden", "forced_visible"}) if (config.contains(key)) {
        if (!config[key].is_array()) invalid();
        for (const auto& value : config[key]) if (!value.is_number_integer()) invalid();
    }
    if (config.contains("expanded_dirs")) {
        if (!config["expanded_dirs"].is_array()) invalid();
        for (const auto& value : config["expanded_dirs"])
            if (!value.is_string()) invalid();
    }
    for (const auto* key : {"horizontal_guides", "vertical_guides"}) if (config.contains(key)) {
        if (!config[key].is_array()) invalid();
        for (const auto& value : config[key])
            if (!value.is_number() || !std::isfinite(value.get<double>())) invalid();
    }
    if (config.contains("list_view") && config["list_view"] != "flat" && config["list_view"] != "directory") invalid();
    if (config.contains("ai_panel_selected") && config["ai_panel_selected"].is_boolean()) st.panels.aiPanelSelected = config["ai_panel_selected"].get<bool>();
    st.workspaceId = config.value("id", st.workspaceId);
    setWorkspacePrefabRoot(st, config.value("prefab_root", st.prefabRoot));
    st.search.indexPath = config.value("index_path", st.search.indexPath);
    st.search.indexExplicit = config.value("index_explicit", st.search.indexExplicit);
    if (app.sessionReady && !app.session.cliIndexPath.empty()) { st.search.indexPath = app.session.cliIndexPath; st.search.indexExplicit = true; }
    st.pendingRestore = config.value("current", "");
    resolveWorkspaceOpenRoot(st, st.pendingRestore);
    std::snprintf(st.search.searchBuf, sizeof(st.search.searchBuf), "%s", config.value("search", "").c_str());
    st.search.executedQuery = config.value("executed_query", std::string(st.search.searchBuf));
    st.search.selStructure = config.value("structure", ""); st.search.selFunction = config.value("function", "");
    st.search.similarSource = config.value("similar_source", "");
    st.selection.hiddenNodes = config.value("hidden", std::set<int>{});
    st.selection.forcedVisibleNodes = config.value("forced_visible", std::set<int>{});
    if (config.contains("preview")) applyPreviewState(st, config["preview"]);
    st.canvas.showRuler = config.value("show_ruler", st.canvas.showRuler);
    st.canvas.showSpacing = config.value("show_spacing", st.canvas.showSpacing);
    st.canvas.moveToolEnabled = config.value("move_tool", st.canvas.moveToolEnabled);
    st.canvas.movePlacementReady = !st.pendingRestore.empty() &&
        config.contains("move_placement") && config["move_placement"].is_array();
    if (st.canvas.movePlacementReady) {
        st.canvas.movePlacement.x = config["move_placement"][0].get<double>();
        st.canvas.movePlacement.y = config["move_placement"][1].get<double>();
        st.canvas.movePlacementPath = st.pendingRestore;
    }
    st.preview.centerContentByBounds = config.value("center_content", true);
    st.panels.leftW = std::clamp(config.value("left_width", 300.0f), 160.0f, 900.0f) * app.theme.scale;
    st.panels.rightW = std::clamp(config.value("right_width", 300.0f), 200.0f, 900.0f) * app.theme.scale;
    st.panels.inspectorWidthBase = std::max(240.0f, config.value("inspector_width", 360.0f));
    const auto ratio = [&](const char* key) {
        const auto value = config.find(key);
        if (value == config.end() || !value->is_number()) return 0.0f;
        const float number = value->get<float>();
        return std::isfinite(number) && number > 0.0f && number < 1.0f ? number : 0.0f;
    };
    st.panels.leftRatio = ratio("left_ratio"); st.panels.rightRatio = ratio("right_ratio");
    st.panels.inspectorRatio = ratio("inspector_ratio"); st.panels.layoutReferenceW = 0.0f;
    st.panels.inspectorDocked = config.value("inspector_docked", false);
    st.panels.showInspector = st.panels.inspectorDocked || config.value("inspector", false);
    st.panels.logHeightBase = std::max(0.0f, config.value("log_height", kFooterBaseH));
    st.panels.logVisible = config.value("log_visible", true);
    st.panels.appliedUiScale = app.theme.scale;
    st.panels.nodePanelCollapsed = config.value("node_panel_collapsed", false);
    st.panels.listPanelCollapsed = config.value("list_panel_collapsed", false);
    st.search.directoryView = config.value("list_view", "flat") == "directory";
    st.search.directoryExpansionInitialized = config.value("directory_expansion_initialized", false);
    st.search.expandedDirectories.clear();
    if (config.contains("expanded_dirs"))
        for (const auto& value : config["expanded_dirs"]) st.search.expandedDirectories.insert(value.get<std::string>());
    bindPrefabGuides(app, st, st.pendingRestore);
    st.restoreWorkspace = config;
}

void prepareWorkspace(Application& app, WorkspaceState& st) {
    if (st.workspaceReady) return;
    if ((app.workspaceLoader.started() || st.loading.requested) && !st.editDocument->isUntitled()) {
        app.workspaceLoader.request(app, st, st.workspaceId == app.session.activeId);
        return;
    }
    const auto config = st.restoreWorkspace;
    configureWorkspaceIndex(st);
    refreshList(st);
    const auto desired = st.pendingRestore;
    st.search.restoringResults = true;
    if (config.is_object()) {
        const auto mode = config.value("result_mode", "directory");
        if (mode == "query" || mode == "sprite") {
            const std::string input = st.search.searchBuf;
            std::snprintf(st.search.searchBuf, sizeof(st.search.searchBuf), "%s", st.search.executedQuery.c_str());
            runSearch(app, st);
            std::snprintf(st.search.searchBuf, sizeof(st.search.searchBuf), "%s", input.c_str());
        } else if (mode == "similar" && !st.search.similarSource.empty() && renderPrefab(app, st, st.search.similarSource)) runFindSimilar(app, st);
    }
    st.search.restoringResults = false;
    if (!desired.empty() && !samePrefabPath(desired, st.currentAbs)) {
        if (!renderPrefab(app, st, desired)) { st.currentAbs.clear(); logLine(st, "上次打开的文件无法恢复：" + desired); }
    }
    st.search.selResult = currentPrefabResult(st);
    if (config.is_object()) {
        restoreWorkspaceCanvas(st, config);
        const int selected = config.value("selected", -1);
        std::vector<int> path{0};
        if (selected >= 0 && findPathByItemIndex(st.preview.skeleton, path, selected)) selectByPath(st, path);
        st.panels.showInspector = st.panels.inspectorDocked ||
            (config.value("inspector", false) && st.editDocument->validObject(st.selection.selectedNodeId));
    }
    st.pendingRestore.clear(); st.restoreWorkspace = ordered_json(); st.workspaceReady = true;
    // 启动恢复与新分页重新定位当前文件；普通分页切换不会经过此分支。
    st.search.directoryExpansionInitialized = false;
    st.search.directoryRevealFrames = 0;
    st.search.expandedDirectories.clear();
    if (st.search.directoryView) initializeDirectoryExpansion(st);
}

void initializeWorkspaces(Application& app, WorkspaceState& st, bool deferLoading) {
    if (!app.sessionReady || app.session.initialized) return;
    auto& session = app.session;
    session.initialized = true;
    if (session.restoreState.is_object() && session.restoreState.contains("workspaces")) {
        auto first = std::move(session.workspaces.front());
        session.workspaces.clear();
        const auto wanted = session.restoreState.value("active_workspace", first->workspaceId);
        std::set<uint64_t> ids;
        for (const auto& config : session.restoreState["workspaces"]) {
            if (!config.is_object()) continue;
            try {
                WorkspaceState candidate;
                applyWorkspaceConfig(app, candidate, config);
                const auto id = config.value("id", uint64_t(0));
                if (!id || !ids.insert(id).second) continue;
                std::unique_ptr<WorkspaceState> workspace;
                if (id == wanted && first) workspace = std::move(first);
                else workspace = std::make_unique<WorkspaceState>();
                workspace->statePath = st.statePath; workspace->disableState = st.disableState;
                workspace->search.autoIndex = st.search.autoIndex;
                applyWorkspaceConfig(app, *workspace, config);
                session.nextId = std::max(session.nextId, id + 1);
                session.workspaces.push_back(std::move(workspace));
            } catch (const std::exception&) { /* 单个损坏条目不影响其他分页。 */ }
        }
        if (first) { session.retiredInitial = std::move(first); }
        if (session.workspaces.empty()) {
            if (session.retiredInitial) session.workspaces.push_back(std::move(session.retiredInitial));
            else session.workspaces.push_back(std::make_unique<WorkspaceState>());
        }
        session.activeId = workspaceById(app, wanted) ? wanted : session.workspaces.front()->workspaceId;
    } else if (deferLoading) {
        session.activeId = st.workspaceId;
    } else {
        const auto previousIndex = st.search.indexPath;
        configureWorkspaceIndex(st);
        if (st.search.indexPath != previousIndex) {
            refreshList(st);
            st.search.selResult = currentPrefabResult(st);
        }
        st.workspaceReady = true;
        session.activeId = st.workspaceId;
    }
    session.selectPendingId = session.activeId;
    if (deferLoading) app.workspaceLoader.request(app, activeWorkspace(app, st), true);
    else prepareWorkspace(app, activeWorkspace(app, st));
    for (const auto& workspace : session.workspaces) if (!workspace->workspaceReady && !workspace->pendingRestore.empty()) {
        const auto document = session.documents.find(workspacePathKey(workspace->pendingRestore));
        if (document != session.documents.end()) if (auto shared = document->second.lock()) workspace->editDocument = std::move(shared);
    }
}

void requestWorkspace(Application& app, const std::string& kind, uint64_t id, const std::string& path, const std::string& root,
                      bool activate, bool aiOwned, const std::string& aiTurnId) {
    if (kind == "activate" || kind == "activate-directory") if (auto* target = workspaceById(app, id)) {
        if (target->aiOwned) target->aiUserVisited = true;
        target->loading.switchRequestedAt = workspaceLoadClockMs();
        target->loading.feedbackRecorded = target->loading.visibleRecorded = false;
    }
    if (app.sessionReady) app.session.requests.push_back({kind, path, id, root, activate, aiOwned, aiTurnId});
}

static void initializeUntitledPrefab(Application& app, WorkspaceState& st) {
    st.editDocument->createEmpty(u8path(st.prefabRoot));
    st.editDocument->onEdited = [&app](const inspector::EditDocument& document) { recordRecentlyModified(app, document); };
    st.currentName = "未命名 " + std::to_string(app.session.nextUntitled++);
}

static void showUntitledPrefab(Application& app, WorkspaceState& st) {
    renderPrefab(app, st, "");
    selectByPath(st, std::vector<int>{0});
    st.panels.showInspector = true;
    saveGuiState(app, st);
}

void createPrefabInBlankWorkspace(Application& app, WorkspaceState& st) {
    if (!st.workspaceReady || workspaceLoading(st) || st.pendingTabClose || !st.currentAbs.empty() ||
        !st.pendingRestore.empty() || st.editDocument->hasDocument() || !st.editDocument->identity().empty())
        throw std::runtime_error("目标分页已不再空白或尚未就绪，请重新读取上下文。");
    initializeUntitledPrefab(app, st);
    showUntitledPrefab(app, st);
}

void cleanupAiWorkspaces(Application& app, const std::string& turnId) {
    if (!app.sessionReady || turnId.empty()) return;
    for (const auto& workspace : app.session.workspaces) {
        if (!workspace->aiOwned || workspace->aiTurnId != turnId || workspace->pendingTabClose ||
            workspace->workspaceId == app.session.activeId || workspace->aiUserVisited ||
            workspace->editDocument->dirty() || workspace->panels.inspectorUi.hasDrafts()) continue;
        workspace->pendingTabClose = true;
        requestWorkspace(app, "close-background", workspace->workspaceId);
    }
}

void releaseWorkspaceResources(Application& app, WorkspaceState& st) {
    app.workspaceLoader.cancel(st.workspaceId);
    finishMoveDrag(st);
    // 关闭流程此时已移走分页指针；等 closeWorkspace 完成移除后统一保存。
    finishGuideDrag(app, st, false);
    invalidateSfxPreview(st); st.playback.sfxService.reset();
    st.panels.inspectorUi.invalidateAssets(); st.panels.inspectorUi.reset();
    releaseTexture(st); st.preview.gpuPreview.reset(); releaseInspectorPreview(st);
    for (auto& texture : st.preview.inspectorThumbnails) texture.second->Release();
    st.preview.inspectorThumbnails.clear();
}

static void activateWorkspace(Application& app, WorkspaceState& old, uint64_t id) {
    auto* next = workspaceById(app, id);
    if (!next || next == &old) return;
    old.playback.animationLastTick=next->playback.animationLastTick=std::chrono::steady_clock::now();
    old.preview.hoverFrames.hovered = -1;
    old.panels.ensureTreeSelectionVisibleFrames = 0;
    finishMoveDrag(old);
    finishGuideDrag(app, old);
    old.panels.inspectorUi.pssPicker().close();
    old.playback.sfxPlaying = false;
    invalidateSfxPreview(old);
    old.playback.sfxRequested = false; old.playback.sfxWasRequested = false;
    old.playback.sfxIdentityKey.clear();
    if (old.playback.sfxSelectedId >= 0) old.preview.previewInvalidated = true;
    old.panels.inspectorUi.commitAll(*old.editDocument);
    if (GImGui->InputTextState.ID == GImGui->ActiveId) ImGui::ClearActiveID();
    app.session.activeId = id; app.session.selectPendingId = id;
    app.workspaceLoader.prioritize(id);
    prepareWorkspace(app, *next);
    next->panels.restoreTreeScroll = next->panels.restoreInspectorScroll = true;
    updateWindowTitle(app, *next);
}

static void preserveDeletedListViewport(SearchState& target, const SearchState& source) {
    target.directoryView = source.directoryView;
    target.directoryExpansionInitialized = source.directoryExpansionInitialized;
    target.expandedDirectories = source.expandedDirectories;
    target.resultsScrollY = source.resultsScrollY;
    target.restoreResultsScroll = true;
    target.resultsContentHeight = source.resultsContentHeight;
    target.restoreResultsContent = true;
    // Deleting a file must not replay a pending reveal/selection scroll.
    target.directoryRevealFrames = target.ensureResultVisibleFrames = 0;
    target.ensureResultVisibleIndex = -1;
    target.scrollResults = target.scrollResultsToTop = false;
    target.scrollDirectoryTarget.clear();
    target.pendingPrefabRevealPath.clear();
    target.pendingPrefabSelectionPath.clear();
    target.prefabRevealScrollPath.clear();
    target.pendingPrefabDropFeedback = false;
}

static void closeWorkspace(Application& app, uint64_t id, bool deleted) {
    auto& session = app.session;
    auto found = std::find_if(session.workspaces.begin(), session.workspaces.end(), [id](const auto& ws) { return ws->workspaceId == id; });
    if (found == session.workspaces.end()) return;
    const auto position = size_t(found - session.workspaces.begin());
    auto removed = std::move(*found);
    releaseWorkspaceResources(app, *removed);
    session.workspaces.erase(found);
    const bool keepActiveList = deleted && session.activeId == id;
    const bool replaceLast = session.workspaces.empty();
    if (session.workspaces.empty()) {
        auto blank = std::make_unique<WorkspaceState>();
        blank->workspaceId = session.nextId++;
        setWorkspacePrefabRoot(*blank, removed->prefabRoot); blank->search.indexPath = removed->search.indexPath;
        blank->search.indexExplicit = removed->search.indexExplicit; blank->statePath = removed->statePath;
        blank->disableState = removed->disableState; blank->search.autoIndex = removed->search.autoIndex;
        applyPreviewState(*blank, buildPreviewStateJson(*removed));
        inheritPanelWidths(blank->panels, removed->panels);
        blank->panels.logHeightBase = removed->panels.logHeightBase;
        blank->search.directoryView = removed->search.directoryView;
        if (deleted) {
            // The document is gone, but the already-refreshed browser is still
            // valid. Avoid a new load that briefly empties and resets the tree.
            blank->search = std::move(removed->search);
            blank->search.fileAction = {};
            blank->search.dynRows.clear(); blank->search.dynTitle.clear();
            blank->search.selDyn = blank->search.dynCtxRequest = blank->search.dynCtxIndex = -1;
            blank->search.dynamicScrollY = 0;
            preserveDeletedListViewport(blank->search, blank->search);
            blank->workspaceReady = true;
            blank->loading.status = "ready";
        }
        session.workspaces.push_back(std::move(blank));
    }
    if (session.activeId == id) session.activeId = session.workspaces[std::min(position, session.workspaces.size() - 1)]->workspaceId;
    auto& active = *workspaceById(app, session.activeId);
    // A different project/search keeps its own view. Within the same listing,
    // closing the deleted tab should not move the browser to another viewport.
    if (keepActiveList && !replaceLast && active.workspaceReady &&
        samePrefabPath(active.prefabRoot, removed->prefabRoot) &&
        active.search.resultMode == removed->search.resultMode &&
        active.search.executedQuery == removed->search.executedQuery &&
        active.search.similarSource == removed->search.similarSource &&
        active.search.selStructure == removed->search.selStructure &&
        active.search.selFunction == removed->search.selFunction)
        preserveDeletedListViewport(active.search, removed->search);
    if (removed.get() == session.startup) {
        removed->editDocument = std::make_shared<inspector::EditDocument>();
        removed->preview.lastImage = pr::Image(); removed->preview.skeleton = ordered_json(); removed->search.replaceResults({}); removed->selection.hits.clear();
        session.retiredInitial = std::move(removed);
    }
    session.selectPendingId = session.activeId;
    prepareWorkspace(app, active); updateWindowTitle(app, active); saveGuiState(app, active);
}

void pollWorkspaceTasks(Application& app) {
    app.jobs.reap();
    auto& ccreator = ccreatorExportState(app);
    if (ccreator.pending.valid()) {
        auto* owner = workspaceById(app, ccreator.ownerId);
        if (!owner) owner = workspaceById(app, app.session.activeId);
        if (owner) pollCcreatorExport(app, *owner);
    }
    auto& rb = rebuildState(app);
    if (rb.done.load()) {
        auto* owner = workspaceById(app, rb.ownerId);
        if (owner && owner->search.directoryGeneration == rb.generation) pollRebuild(app, *owner);
        else rb.done.store(false);
        if (rb.ok.load() && rb.reloaded.load()) prefabRefreshIndexUpdated(app, rb.output);
        if (rb.directoryRevision && (!rb.ok.load() || rb.incomplete.load()))
            prefabRefreshIndexFailed(app, rb.root, rb.output, rb.directoryRevision);
        if (rb.ok.load() && rb.reloaded.load()) for (const auto& workspace : app.session.workspaces) {
            if (workspace.get() == owner || workspacePathKey(workspace->search.indexPath) != workspacePathKey(rb.output)) continue;
            workspace->search.indexLoaded = workspace->search.descByRelBuilt = false; workspace->search.descByRel.clear();
            if (!rb.listRefresh) {
                if (workspace->workspaceReady) applyIndexDescsToRows(*workspace);
                workspace->panels.inspectorUi.invalidateAssets();
            }
        }
    }
    if (!rb.running.load() && !rb.done.load()) while (!app.jobs.indexRequests.empty()) {
        auto request = app.jobs.indexRequests.front(); app.jobs.indexRequests.pop_front();
        auto* owner = workspaceById(app, request.ownerId);
        if (request.directoryRevision && (!owner || owner->search.directoryGeneration != request.generation)) {
            owner = nullptr;
            for (const auto& candidate : app.session.workspaces) {
                if (candidate->workspaceReady && candidate->search.autoIndex &&
                    workspacePathKey(candidate->prefabRoot) == workspacePathKey(request.root) &&
                    workspacePathKey(candidate->search.indexPath) == workspacePathKey(request.output)) {
                    owner = candidate.get(); request.generation = owner->search.directoryGeneration; break;
                }
            }
        }
        if (!owner || owner->search.directoryGeneration != request.generation) {
            if (request.directoryRevision) forgetPrefabIndexCheck(app, request.root, request.output);
            continue;
        }
        startRebuildIndex(app, *owner, request.listRefresh, request.directoryRevision); break;
    }
    auto& exportState = sliceExportState(app);
    if (exportState.done.load()) {
        if (auto* owner = workspaceById(app, exportState.ownerId)) pollSliceExport(app, *owner);
        else exportState.done.store(false);
    }
}

static std::filesystem::path workspacePrefabPath(const WorkspaceState& workspace) {
    if (workspace.editDocument->isUntitled()) return {};
    const auto& source = workspace.currentAbs.empty() ? workspace.pendingRestore : workspace.currentAbs;
    if (source.empty()) return {};
    std::error_code ec;
    auto path = std::filesystem::absolute(u8path(source), ec);
    if (ec) return {};
    return path.lexically_normal().make_preferred();
}

void drawWorkspaceTabs(Application& app, WorkspaceState& st) {
    if (!app.sessionReady) return;
    auto& session = app.session;
    if (!ImGui::BeginTabBar("##workspaces", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyScroll |
        ImGuiTabBarFlags_TabListPopupButton)) return;
    auto* bar = ImGui::GetCurrentTabBar();
    const bool programmaticSelection = session.selectPendingId != 0;
    std::unordered_map<ImGuiID, uint64_t> tabIds;
    for (const auto& workspace : session.workspaces) {
        auto title = workspace->currentName;
        if (title.empty() && !workspace->pendingRestore.empty()) title = u8path(workspace->pendingRestore).stem().u8string();
        if (title.empty()) title = u8path(workspace->prefabRoot).filename().u8string();
        if (title.empty()) title = "新分页";
        if (workspace->hdProject) title += " · HD";
        if (workspace->aiOwned) title = "AI · " + title;
        title += "###workspace" + std::to_string(workspace->workspaceId);
        const ImGuiID tabId = ImGui::GetID(title.c_str());
        tabIds[tabId] = workspace->workspaceId;
        bool open = true;
        ImGuiTabItemFlags flags = workspace->editDocument->dirty() || workspace->panels.inspectorUi.hasDrafts() ? ImGuiTabItemFlags_UnsavedDocument : ImGuiTabItemFlags_None;
        if (session.selectPendingId == workspace->workspaceId) flags |= ImGuiTabItemFlags_SetSelected;
        if (workspace->aiOwned) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.78f, 1.0f, 1.0f));
        // The first item lays out the bar and consumes its previous selection request.
        const ImGuiID pendingSelection = bar->WantLayout ? 0 : bar->NextSelectedTabId;
        const bool selected = ImGui::BeginTabItem(title.c_str(), &open, flags);
        if (workspace->aiOwned) ImGui::PopStyleColor();
        const bool clicked = ImGui::IsItemClicked();
        // ImGui queues focus on both right-button press and release. Keep context
        // menus independent of selection, preserving left-click and SetSelected.
        if (!clicked && open && !(flags & ImGuiTabItemFlags_SetSelected) &&
            bar->NextSelectedTabId == tabId &&
            ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup | ImGuiHoveredFlags_AllowWhenOverlappedByItem) &&
            (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseReleased(ImGuiMouseButton_Right)))
            bar->NextSelectedTabId = pendingSelection;
        recordUiControl(st, "tab:" + std::to_string(workspace->workspaceId));
        const auto rect = st.automation.testControls["tab:" + std::to_string(workspace->workspaceId)];
        st.automation.testControls["tab-close:" + std::to_string(workspace->workspaceId)] =
            ImVec4(rect.z - ImGui::GetFrameHeight(), rect.y, rect.z, rect.w);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s%s\n%s", workspace->aiOwned ? "AI 后台分页\n" : "", workspace->prefabRoot.c_str(),
            (workspace->editDocument->isUntitled() ? workspace->currentName + "（未保存）" :
                workspace->currentAbs.empty() ? workspace->pendingRestore : workspace->currentAbs).c_str());
        if (!open) requestWorkspace(app, "close", workspace->workspaceId);
        if (clicked && workspace->workspaceId != session.activeId) {
            if (workspace->aiOwned) workspace->aiUserVisited = true;
            requestWorkspace(app, "activate", workspace->workspaceId);
        }
        if (selected) {
            if (!programmaticSelection && workspace->workspaceId != session.activeId) {
                if (workspace->aiOwned) workspace->aiUserVisited = true;
                requestWorkspace(app, "activate", workspace->workspaceId);
            }
            ImGui::EndTabItem();
        }
        // EndTabItem restores the same ID scope for selected and inactive tabs.
        const auto contextId = "##workspace-context:" + std::to_string(workspace->workspaceId);
        if (ImGui::BeginPopupContextItem(contextId.c_str())) {
            const auto path = workspacePrefabPath(*workspace);
            if (ImGui::MenuItem("在新分页打开", nullptr, false, !path.empty()))
                requestWorkspace(app, "new", workspace->workspaceId, path.u8string());
            recordUiControl(st, "tab-menu-open-new-tab");
            if (ImGui::MenuItem("复制文件名", nullptr, false, !path.empty())) {
                const auto name = path.stem().u8string();
                ImGui::SetClipboardText(name.c_str());
                const char* copied = ImGui::GetClipboardText();
                workspace->logging.status = copied && name == copied ? "已复制文件名" : "复制文件名失败";
                logLine(*workspace, workspace->logging.status + ": " + name);
            }
            recordUiControl(st, "tab-menu-copy-name");
            if (ImGui::MenuItem("复制绝对路径", nullptr, false, !path.empty())) {
                const auto text = path.u8string();
                ImGui::SetClipboardText(text.c_str());
                const char* copied = ImGui::GetClipboardText();
                workspace->logging.status = copied && text == copied ? "已复制绝对路径" : "复制绝对路径失败";
                logLine(*workspace, workspace->logging.status + ": " + text);
            }
            recordUiControl(st, "tab-menu-copy-path");
            if (ImGui::MenuItem("打开预制所在目录", nullptr, false, !path.empty()))
                openPrefabDirectory(*workspace, path);
            recordUiControl(st, "tab-menu-open-directory");
            ImGui::EndPopup();
        }
    }
    session.selectPendingId = 0;
    const bool newPressed = ImGui::TabItemButton("＋", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip);
    if (newPressed) requestWorkspace(app, "new", st.workspaceId);
    recordUiControl(st, "tab-new");
    if (session.forceTabOrder) {
        auto rank = [&](const ImGuiTabItem& tab) {
            auto found = tabIds.find(tab.ID);
            if (found == tabIds.end()) return session.workspaces.size();
            const auto workspace = std::find_if(session.workspaces.begin(), session.workspaces.end(), [&](const auto& ws) { return ws->workspaceId == found->second; });
            return size_t(workspace - session.workspaces.begin());
        };
        std::stable_sort(bar->Tabs.begin(), bar->Tabs.end(), [&](const auto& a, const auto& b) { return rank(a) < rank(b); });
        bar->WantLayout = true; session.forceTabOrder = false;
    }
    std::vector<uint64_t> order;
    for (const auto& tab : bar->Tabs) if (tabIds.count(tab.ID)) order.push_back(tabIds[tab.ID]);
    if (order.size() == session.workspaces.size()) session.pendingOrder = std::move(order);
    ImGui::EndTabBar();
}

void drawSessionUi(Application& app, WorkspaceState& fallback, bool& running) {
    ui::beginModalEnterFrame(aiImeEnterBlocked(app));
    initializeWorkspaces(app, fallback);
    auto& session = app.session;
    pollWorkspaceTasks(app);
    if (app.svn.visible) {
        app.workspaceLoader.poll(app);
        drawUi(app, activeWorkspace(app, fallback), running);
        // Handle this frame's Stop click before consuming a ready result/launching TortoiseSVN.
        pollSvn(app);
        return;
    }
    pollAiTasks(app);
    if (session.approvedCloseId) { closeWorkspace(app, session.approvedCloseId); session.approvedCloseId = 0; }
    if (!session.pendingOrder.empty()) {
        auto rank = [&](uint64_t id) { return std::find(session.pendingOrder.begin(), session.pendingOrder.end(), id) - session.pendingOrder.begin(); };
        std::stable_sort(session.workspaces.begin(), session.workspaces.end(), [&](const auto& a, const auto& b) { return rank(a->workspaceId) < rank(b->workspaceId); });
        session.pendingOrder.clear();
    }
    if (app.platform.closeRequested) { session.exitRequested = true; app.platform.closeRequested = false; session.requests.clear(); }
    auto& initialActive = activeWorkspace(app, fallback);
    if (!initialActive.editing.unsavedPopup && !initialActive.editing.pendingAction && !session.exitRequested && !ImGui::GetTopMostPopupModal()) {
        while (!session.requests.empty()) {
            auto request = session.requests.front(); session.requests.pop_front();
            auto* source = workspaceById(app, request.id);
            if (!source) continue;
            auto& old = activeWorkspace(app, fallback);
            if (request.kind == "activate") activateWorkspace(app, old, request.id);
            else if (request.kind == "activate-directory") {
                const auto directory = u8path(request.root);
                if (source->pendingTabClose || !sameDirectoryPath(recentDirectoryPath(source->prefabRoot), directory) ||
                    !canOpenDirectory(app, old, directory)) continue;
                activateWorkspace(app, old, request.id);
                saveOpenedDirectory(app, *source);
            }
            else if (request.kind == "close-deleted") closeWorkspace(app, request.id, true);
            else if (request.kind == "close-background") {
                if (request.id == session.activeId) continue;
                auto found = std::find_if(session.workspaces.begin(), session.workspaces.end(),
                    [&](const auto& workspace) { return workspace->workspaceId == request.id; });
                if (found == session.workspaces.end()) continue;
                auto removed = std::move(*found);
                releaseWorkspaceResources(app, *removed);
                session.workspaces.erase(found);
                if (auto* active = workspaceById(app, session.activeId)) {
                    active->panels.restoreTreeScroll = active->panels.restoreInspectorScroll = true;
                    saveGuiState(app, *active);
                }
            }
            else if (request.kind == "new" || request.kind == "new-prefab" || request.kind == "new-directory") {
                if (request.kind == "new-directory" && !canOpenDirectory(app, *source, u8path(request.root))) continue;
                if (request.activate) old.panels.inspectorUi.commitAll(*old.editDocument);
                auto workspace = std::make_unique<WorkspaceState>();
                workspace->workspaceId = session.nextId++;
                workspace->aiOwned = request.aiOwned; workspace->aiTurnId = request.aiTurnId;
                setWorkspacePrefabRoot(*workspace, source->prefabRoot); workspace->search.indexPath = source->search.indexPath;
                workspace->search.indexExplicit = source->search.indexExplicit; workspace->statePath = source->statePath;
                if (!request.root.empty()) {
                    setWorkspacePrefabRoot(*workspace, request.root);
                    if (workspacePathKey(workspace->prefabRoot) != workspacePathKey(source->prefabRoot)) {
                        workspace->search.indexPath.clear(); workspace->search.indexExplicit = false;
                    }
                }
                workspace->disableState = source->disableState; workspace->search.autoIndex = source->search.autoIndex;
                inheritPanelWidths(workspace->panels, source->panels);
                workspace->panels.logHeightBase = source->panels.logHeightBase;
                workspace->preview.centerContentByBounds = source->preview.centerContentByBounds;
                workspace->search.directoryView = source->search.directoryView;
                applyPreviewState(*workspace, buildPreviewStateJson(*source));
                workspace->pendingRestore = request.path;
                resolveWorkspaceOpenRoot(*workspace, request.path);
                if (request.kind == "new-prefab") initializeUntitledPrefab(app, *workspace);
                const auto id = workspace->workspaceId;
                session.workspaces.push_back(std::move(workspace));
                if (request.activate) activateWorkspace(app, old, id);
                else if (auto* created = workspaceById(app, id)) prepareWorkspace(app, *created);
                if (request.kind == "new-prefab") {
                    showUntitledPrefab(app, *workspaceById(app, id));
                } else if (request.kind == "new-directory") {
                    saveOpenedDirectory(app, *workspaceById(app, id));
                }
            } else if (request.kind == "close") {
                activateWorkspace(app, old, request.id);
                source->editing.pendingAction = source->pendingTabClose = true;
                source->editing.pendingClose = source->editing.actionApproved = false; source->editing.pendingOpenPath.clear();
                break;
            }
        }
    }
    if (session.exitRequested && app.ai.active) { cancelAiTask(app); pollAiTasks(app); }
    if (session.exitRequested && !app.ai.active && !activeWorkspace(app, fallback).editing.unsavedPopup && !activeWorkspace(app, fallback).editing.pendingAction) {
        WorkspaceState* pending = nullptr;
        // 先处理每页草稿，再处理共享文档；每个文档只需保存或放弃一次。
        for (const auto& workspace : session.workspaces) {
            workspace->panels.inspectorUi.commitAll(*workspace->editDocument);
            if (workspace->panels.inspectorUi.hasDrafts()) { pending = workspace.get(); break; }
        }
        if (!pending) for (const auto& workspace : session.workspaces)
            if (workspace->editDocument->dirty()) { pending = workspace.get(); break; }
        if (pending) {
            activateWorkspace(app, activeWorkspace(app, fallback), pending->workspaceId);
            pending->editing.pendingAction = pending->editing.pendingClose = true;
            pending->pendingTabClose = pending->editing.actionApproved = false; pending->editing.pendingOpenPath.clear();
        } else running = false;
    }
    broadcastDocumentChanges(app);
    app.workspaceLoader.poll(app);
    // Directory changes update the list independently of document/GPU loading.
    // Reconcile newly published workspaces before their first visible frame.
    pollPrefabDirectoryRefresh(app);
    auto& active = activeWorkspace(app, fallback);
    drawUi(app, active, running);
    updateNodeDragCursor(app, active);
    const bool modal = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    const auto& io = ImGui::GetIO();
    if (!modal && !session.exitRequested && io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_T, false)) requestWorkspace(app, "new", active.workspaceId);
        else if (ImGui::IsKeyPressed(ImGuiKey_W, false)) requestWorkspace(app, "close", active.workspaceId);
        else if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
            const auto position = std::find_if(session.workspaces.begin(), session.workspaces.end(), [&](const auto& ws) { return ws->workspaceId == session.activeId; }) - session.workspaces.begin();
            const auto next = (position + session.workspaces.size() + (io.KeyShift ? -1 : 1)) % session.workspaces.size();
            requestWorkspace(app, "activate", session.workspaces[next]->workspaceId);
        }
    }
}

ordered_json workspaceTestReport(Application& app) {
    ordered_json result = ordered_json::array();
    if (app.sessionReady) for (const auto& workspace : app.session.workspaces) {
        auto& st = *workspace;
        ensurePreviewPixels(st);
        auto entry = workspaceStateJson(app, st);
        entry["aiOwned"] = st.aiOwned; entry["aiUserVisited"] = st.aiUserVisited;
        entry["loadingStatus"] = st.loading.status; entry["loadingError"] = st.loading.error;
        entry["ai_busy"] = aiDocumentBusy(app, st); entry["document_revision"] = st.editDocument->revision; entry["rendered_revision"] = st.preview.renderedRevision;
        entry["dirty"] = st.editDocument->dirty(); entry["drafts"] = st.panels.inspectorUi.hasDrafts();
        entry["canUndo"] = st.editDocument->canUndo(); entry["canRedo"] = st.editDocument->canRedo();
        entry["untitled"] = st.editDocument->isUntitled(); entry["document_name"] = st.currentName;
        entry["document"] = st.editDocument->doc.arr; entry["error"] = st.panels.inspectorUi.error;
        entry["saveErrorPopup"] = st.editing.saveErrorPopup; entry["saveError"] = st.editing.saveError;
        entry["node_tree"] = nodeTreeTestState(app, st);
        entry["ready"] = st.workspaceReady; entry["results"] = ordered_json::array();
        entry["loadStatus"] = st.workspaceReady ? "ready" : st.loading.status;
        entry["loadGeneration"] = st.loading.generation;
        entry["synchronousRenders"] = st.loading.synchronousRenders;
        entry["loadError"] = st.loading.error;
        for (const auto& row : st.search.results) entry["results"].push_back(row.path);
        entry["log"] = st.logging.log;
        entry["list_scroll"] = {st.search.resultsScrollY, st.search.dynamicScrollY};
        entry["list_selection"] = st.search.selResult;
        entry["image_hash"] = pr::sha256Hex(std::string(reinterpret_cast<const char*>(st.preview.lastImage.pixels.data()), st.preview.lastImage.pixels.size()));
        result.push_back(std::move(entry));
    }
    return result;
}
}
