// 工作区会话：仅由 main.cpp 引入，沿用现有渲染、搜索与属性面板流程。
std::string workspacePathKey(const std::string& path) {
    if (path.empty()) return {};
    std::error_code ec;
    auto normalized = std::filesystem::weakly_canonical(u8path(path), ec);
    if (ec) normalized = std::filesystem::absolute(u8path(path), ec).lexically_normal();
    auto wide = normalized.wstring();
    if (!wide.empty()) CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
    return std::filesystem::path(wide).generic_u8string();
}

void finishGuideDrag(AppState& st, bool persist) {
    const bool dragging = st.guideDragAxis != 0;
    st.guideDragAxis = st.guideHoverAxis = 0;
    st.guideDragIndex = st.guideHoverIndex = -1;
    st.guideDragPosition = 0;
    if (dragging && persist) saveGuiState(st);
}

void bindPrefabGuides(AppState& st, const std::string& path) {
    if (!g_session || path.empty()) return;
    auto& shared = g_session->prefabGuides[workspacePathKey(path)];
    if (!shared) shared = std::make_shared<PrefabGuides>();
    st.guides = shared;
}

void loadPrefabGuides(const ordered_json& config) {
    if (!g_session) return;
    auto import = [&](const std::string& path, const ordered_json& value) {
        if (path.empty() || !value.is_object()) return;
        try {
            const auto key = workspacePathKey(path);
            if (g_session->prefabGuides.count(key)) return;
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
            g_session->prefabGuides.emplace(key, std::move(guides));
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

AppState* workspaceById(uint64_t id) {
    if (g_session) for (auto& workspace : g_session->workspaces)
        if (workspace->workspaceId == id) return workspace.get();
    return nullptr;
}

AppState& activeWorkspace(AppState& fallback) {
    auto* active = g_session ? workspaceById(g_session->activeId) : nullptr;
    return active ? *active : fallback;
}

namespace {
constexpr size_t kRecentModifiedLimit = 20;

std::string recentAbsolutePath(const std::string& path) {
    std::error_code ec;
    auto absolute = std::filesystem::absolute(u8path(path), ec);
    return ec ? std::string() : absolute.lexically_normal().u8string();
}
} // namespace

ordered_json recentModifiedJson() {
    auto result = ordered_json::array();
    if (g_session) for (const auto& entry : g_session->recentModified)
        result.push_back({{"prefab_path", entry.path}, {"prefab_root", entry.root}});
    return result;
}

void loadRecentModified(const ordered_json& config) {
    if (!g_session) return;
    g_session->recentModified.clear();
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
            g_session->recentModified.push_back({recentAbsolutePath(path), recentAbsolutePath(root)});
            if (g_session->recentModified.size() == kRecentModifiedLimit) break;
        } catch (const std::exception&) { /* 损坏的历史条目不影响工作区恢复。 */ }
    }
}

void recordRecentlyModified(const inspector::EditDocument& document) {
    if (!g_session || document.doc.path.empty()) return;
    AppState* owner = workspaceById(g_session->activeId);
    if (!owner || owner->editDocument.get() != &document) {
        owner = nullptr;
        for (const auto& workspace : g_session->workspaces)
            if (workspace->editDocument.get() == &document) { owner = workspace.get(); break; }
    }
    if (!owner) return;
    RecentModifiedPrefab entry{recentAbsolutePath(document.doc.path.u8string()), recentAbsolutePath(owner->prefabRoot)};
    if (entry.path.empty() || entry.root.empty()) return;
    const auto key = workspacePathKey(entry.path);
    auto& entries = g_session->recentModified;
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto& previous) {
        return workspacePathKey(previous.path) == key;
    }), entries.end());
    entries.insert(entries.begin(), std::move(entry));
    if (entries.size() > kRecentModifiedLimit) entries.resize(kRecentModifiedLimit);
    saveGuiState(*owner);
}

void openRecentModified(AppState& st, const RecentModifiedPrefab& entry) {
    const auto key = workspacePathKey(entry.path);
    // 先复用当前页，再按标签顺序查找已打开或尚未加载的分页。
    auto matches = [&](const AppState& workspace) {
        return workspacePathKey(workspace.currentAbs.empty() ? workspace.pendingRestore : workspace.currentAbs) == key;
    };
    if (matches(st)) return;
    for (const auto& workspace : g_session->workspaces) if (matches(*workspace)) {
        requestWorkspace("activate", workspace->workspaceId); return;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(u8path(entry.path), ec)) {
        logLine(st, "最近修改的 prefab 文件不存在：" + entry.path);
        auto& entries = g_session->recentModified;
        entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto& previous) {
            return workspacePathKey(previous.path) == key;
        }), entries.end());
        saveGuiState(st); return;
    }
    requestWorkspace("new", st.workspaceId, entry.path, entry.root);
}

void drawRecentModifiedMenu(AppState& st) {
    const bool open = ImGui::BeginMenu("最近修改");
    recordUiControl(st, "menu-recent-modified");
    if (!open) return;
    RecentModifiedPrefab selected;
    if (g_session->recentModified.empty()) {
        ImGui::MenuItem("暂无最近修改", nullptr, false, false);
        recordUiControl(st, "recent-modified-empty");
    }
    for (size_t i = 0; i < g_session->recentModified.size(); ++i) {
        const auto& entry = g_session->recentModified[i];
        const auto path = u8path(entry.path);
        auto directory = path.parent_path(); directory.make_preferred();
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::MenuItem(path.filename().u8string().c_str(), directory.u8string().c_str())) selected = entry;
        recordUiControl(st, "recent-modified:" + std::to_string(i));
        ImGui::PopID();
    }
    ImGui::EndMenu();
    if (!selected.path.empty()) openRecentModified(st, selected);
}

std::shared_ptr<inspector::EditDocument> acquireDocument(const std::string& path, std::string& error) {
    const auto key = workspacePathKey(path);
    auto bindViews = [&](const std::shared_ptr<inspector::EditDocument>& document) {
        if (g_session) for (const auto& workspace : g_session->workspaces)
            if (!workspace->workspaceReady && workspacePathKey(workspace->pendingRestore) == key) workspace->editDocument = document;
    };
    if (g_session) {
        auto& reference = g_session->documents[key];
        if (auto existing = reference.lock()) { bindViews(existing); return existing; }
    }
    auto document = std::make_shared<inspector::EditDocument>();
    error = document->load(u8path(path));
    if (!error.empty()) return {};
    document->onEdited = recordRecentlyModified;
    if (g_session) g_session->documents[key] = document;
    bindViews(document);
    return document;
}

bool hasOtherDocumentViews(const AppState& st) {
    if (!st.editDocument->hasDocument() || !g_session) return false;
    for (const auto& workspace : g_session->workspaces)
        if (workspace.get() != &st && (workspace->editDocument == st.editDocument ||
            (!st.currentAbs.empty() && workspacePathKey(workspace->currentAbs.empty() ? workspace->pendingRestore : workspace->currentAbs) == workspacePathKey(st.currentAbs))))
            return true;
    return false;
}

void broadcastDocumentChanges() {
    if (!g_session) return;
    for (const auto& workspace : g_session->workspaces) {
        auto& document = *workspace->editDocument;
        if (document.activeChanges.empty() && document.removedObjects.empty()) continue;
        for (const auto& view : g_session->workspaces) if (view->editDocument == workspace->editDocument) {
            for (int id : document.activeChanges) {
                if (!document.validObject(id) || !isNode(document.doc.arr[id])) continue;
                // 激活属性单向覆盖本节点的预览显隐；隐藏优先于特效预览的强制显示。
                view->forcedVisibleNodes.erase(id);
                if (document.doc.arr[id].value("_active", true)) view->hiddenNodes.erase(id);
                else view->hiddenNodes.insert(id);
                view->previewInvalidated = true;
            }
            view->inspectorUi.forgetRemovedObjects(document.removedObjects);
        }
        document.activeChanges.clear();
        document.removedObjects.clear();
    }
}

void discardWorkspaceChanges(AppState& st) {
    if (!st.pendingClose && hasOtherDocumentViews(st)) { st.inspectorUi.reset(); return; }
    st.editDocument->discard();
    if (g_session) {
        for (const auto& workspace : g_session->workspaces) if (workspace->editDocument == st.editDocument) {
            workspace->inspectorUi.reset(); workspace->previewInvalidated = true;
        }
    } else st.inspectorUi.reset();
}

void configureWorkspaceIndex(AppState& st) {
    if (st.indexExplicit) return;
    const auto cacheDirectory = userDataDir() + "/indexes";
    const auto cached = cacheDirectory + "/" + pr::sha256Hex(workspacePathKey(st.prefabRoot)) + ".pbi";
    std::error_code ec;
    std::filesystem::create_directories(u8path(cacheDirectory), ec);
    const auto previous = st.indexPath;
    auto changePath = [&] {
        st.indexPath = cached;
        if (st.indexPath != previous) {
            st.indexLoaded = st.descByRelBuilt = false; st.descByRel.clear(); st.index = ordered_json();
        }
    };
    if (st.indexPath.empty() || std::filesystem::is_regular_file(u8path(cached), ec)) {
        changePath(); return;
    }
    std::string indexedRoot, error;
    if (pr::isBinaryIndex(u8path(st.indexPath))) {
        pr::BinaryIndex binary;
        if (binary.open(u8path(st.indexPath), error)) indexedRoot = binary.prefabRoot();
    } else {
        ordered_json index;
        if (pr::loadSearchIndex(u8path(st.indexPath), index, error)) indexedRoot = index.value("prefab_root", "");
    }
    if (workspacePathKey(indexedRoot) != workspacePathKey(st.prefabRoot)) changePath();
}

ordered_json workspaceStateJson(const AppState& st) {
    if (!st.workspaceReady && st.restoreWorkspace.is_object()) {
        auto result = st.restoreWorkspace;
        result["horizontal_guides"] = st.guides->horizontal;
        result["vertical_guides"] = st.guides->vertical;
        result["guides_visible"] = st.guides->visible;
        return result;
    }
    return {{"id", st.workspaceId}, {"prefab_root", st.prefabRoot}, {"index_path", st.indexPath},
        {"index_explicit", st.indexExplicit}, {"current", st.currentAbs}, {"search", std::string(st.searchBuf)},
        {"executed_query", st.executedQuery}, {"structure", st.selStructure}, {"function", st.selFunction},
        {"result_mode", st.resultMode}, {"similar_source", st.similarSource}, {"preview", buildPreviewStateJson(st)},
        {"center_content", st.centerContentByBounds}, {"zoom", st.zoom}, {"pan", {st.pan.x, st.pan.y}},
        {"selected", st.selectedNodeId}, {"inspector", st.showInspector}, {"node_panel_collapsed", st.nodePanelCollapsed},
        {"list_panel_collapsed", st.listPanelCollapsed}, {"ai_panel_selected", st.aiPanelSelected},
        {"list_view", st.directoryView ? "directory" : "flat"},
        {"directory_expansion_initialized", st.directoryExpansionInitialized},
        {"expanded_dirs", st.expandedDirectories},
        {"left_width", st.leftW / g_uiScale}, {"right_width", st.rightW / g_uiScale},
        {"inspector_width", st.inspectorWidthBase}, {"inspector_docked", st.inspectorDocked},
        {"log_height", st.logHeightBase}, {"log_visible", st.logVisible},
        {"hidden", st.hiddenNodes}, {"forced_visible", st.forcedVisibleNodes},
        {"show_ruler", st.showRuler}, {"guides_visible", st.guides->visible},
        {"show_spacing", st.showSpacing}, {"move_tool", st.moveToolEnabled},
        {"move_placement", st.moveToolEnabled && st.movePlacementReady
            ? ordered_json::array({st.movePlacement.x, st.movePlacement.y}) : ordered_json()},
        {"horizontal_guides", st.guides->horizontal}, {"vertical_guides", st.guides->vertical}};
}

ordered_json sessionStateJson(const AppState& fallback) {
    const AppState& active = activeWorkspace(const_cast<AppState&>(fallback));
    ordered_json result = {{"version", 2}, {"prefab_root", active.prefabRoot}, {"last_prefab", active.currentAbs},
        {"index_path", active.indexPath}, {"active_workspace", active.workspaceId}, {"workspaces", ordered_json::array()}};
    result["inspector_language"] = inspector::inspectorLanguageCode(g_session
        ? g_session->inspectorLanguage : inspector::InspectorLanguage::English);
    result["recent_modified"] = recentModifiedJson();
    result["prefab_guides"] = ordered_json::object();
    if (g_session) for (const auto& entry : g_session->prefabGuides)
        result["prefab_guides"][entry.first] = {{"horizontal_guides", entry.second->horizontal},
            {"vertical_guides", entry.second->vertical}, {"guides_visible", entry.second->visible}};
    if (g_session) for (const auto& workspace : g_session->workspaces) result["workspaces"].push_back(workspaceStateJson(*workspace));
    else result["workspaces"].push_back(workspaceStateJson(active));
    return result;
}

void applyWorkspaceConfig(AppState& st, const ordered_json& config) {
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
    if (config.contains("ai_panel_selected") && config["ai_panel_selected"].is_boolean()) st.aiPanelSelected = config["ai_panel_selected"].get<bool>();
    st.workspaceId = config.value("id", st.workspaceId);
    st.prefabRoot = config.value("prefab_root", st.prefabRoot);
    st.indexPath = config.value("index_path", st.indexPath);
    st.indexExplicit = config.value("index_explicit", st.indexExplicit);
    if (g_session && !g_session->cliIndexPath.empty()) { st.indexPath = g_session->cliIndexPath; st.indexExplicit = true; }
    st.pendingRestore = config.value("current", "");
    std::snprintf(st.searchBuf, sizeof(st.searchBuf), "%s", config.value("search", "").c_str());
    st.executedQuery = config.value("executed_query", std::string(st.searchBuf));
    st.selStructure = config.value("structure", ""); st.selFunction = config.value("function", "");
    st.similarSource = config.value("similar_source", "");
    if (config.contains("preview")) applyPreviewState(st, config["preview"]);
    st.showRuler = config.value("show_ruler", st.showRuler);
    st.showSpacing = config.value("show_spacing", st.showSpacing);
    st.moveToolEnabled = config.value("move_tool", st.moveToolEnabled);
    st.movePlacementReady = st.moveToolEnabled && !st.pendingRestore.empty() &&
        config.contains("move_placement") && config["move_placement"].is_array();
    if (st.movePlacementReady) {
        st.movePlacement.x = config["move_placement"][0].get<double>();
        st.movePlacement.y = config["move_placement"][1].get<double>();
        st.movePlacementPath = st.pendingRestore;
    }
    st.centerContentByBounds = config.value("center_content", true);
    st.leftW = std::clamp(config.value("left_width", 300.0f), 160.0f, 900.0f) * g_uiScale;
    st.rightW = std::clamp(config.value("right_width", 300.0f), 200.0f, 900.0f) * g_uiScale;
    st.inspectorWidthBase = std::max(240.0f, config.value("inspector_width", 360.0f));
    st.inspectorDocked = config.value("inspector_docked", false);
    st.showInspector = st.inspectorDocked || config.value("inspector", false);
    st.logHeightBase = std::max(0.0f, config.value("log_height", kFooterBaseH));
    st.logVisible = config.value("log_visible", true);
    st.appliedUiScale = g_uiScale;
    st.nodePanelCollapsed = config.value("node_panel_collapsed", false);
    st.listPanelCollapsed = config.value("list_panel_collapsed", false);
    st.directoryView = config.value("list_view", "flat") == "directory";
    st.directoryExpansionInitialized = config.value("directory_expansion_initialized", false);
    st.expandedDirectories.clear();
    if (config.contains("expanded_dirs"))
        for (const auto& value : config["expanded_dirs"]) st.expandedDirectories.insert(value.get<std::string>());
    bindPrefabGuides(st, st.pendingRestore);
    st.restoreWorkspace = config;
}

void prepareWorkspace(AppState& st) {
    if (st.workspaceReady) return;
    const auto config = st.restoreWorkspace;
    configureWorkspaceIndex(st);
    refreshList(st);
    const auto desired = st.pendingRestore;
    st.restoringResults = true;
    if (config.is_object()) {
        const auto mode = config.value("result_mode", "directory");
        if (mode == "query" || mode == "sprite") {
            const std::string input = st.searchBuf;
            std::snprintf(st.searchBuf, sizeof(st.searchBuf), "%s", st.executedQuery.c_str());
            runSearch(st);
            std::snprintf(st.searchBuf, sizeof(st.searchBuf), "%s", input.c_str());
        } else if (mode == "similar" && !st.similarSource.empty() && renderPrefab(st, st.similarSource)) runFindSimilar(st);
    }
    st.restoringResults = false;
    if (!desired.empty() && !samePrefabPath(desired, st.currentAbs)) {
        if (!renderPrefab(st, desired)) { st.currentAbs.clear(); logLine(st, "上次打开的文件无法恢复：" + desired); }
    }
    st.selResult = currentPrefabResult(st);
    if (config.is_object()) {
        if (config.contains("hidden")) st.hiddenNodes = config["hidden"].get<std::set<int>>();
        if (config.contains("forced_visible")) st.forcedVisibleNodes = config["forced_visible"].get<std::set<int>>();
        if ((!st.hiddenNodes.empty() || !st.forcedVisibleNodes.empty()) && !st.currentAbs.empty()) renderPrefab(st, st.currentAbs);
        st.zoom = std::clamp(config.value("zoom", 1.0f), 0.01f, 100.0f);
        if (config.contains("pan") && config["pan"].is_array() && config["pan"].size() == 2)
            st.pan = ImVec2(config["pan"][0].get<float>(), config["pan"][1].get<float>());
        st.fitPending = false;
        const int selected = config.value("selected", -1);
        std::vector<int> path{0};
        if (selected >= 0 && findPathByItemIndex(st.skeleton, path, selected)) selectByPath(st, path);
        st.showInspector = st.inspectorDocked ||
            (config.value("inspector", false) && st.editDocument->validObject(st.selectedNodeId));
    }
    st.pendingRestore.clear(); st.restoreWorkspace = ordered_json(); st.workspaceReady = true;
    // 启动恢复与新分页重新定位当前文件；普通分页切换不会经过此分支。
    st.directoryExpansionInitialized = false;
    st.directoryRevealFrames = 0;
    st.expandedDirectories.clear();
    if (st.directoryView) initializeDirectoryExpansion(st);
    if (st.autoIndex) startRebuildIndex(st);
}

void initializeWorkspaces(AppState& st) {
    if (!g_session || g_session->initialized) return;
    auto& session = *g_session;
    session.initialized = true;
    if (session.restoreState.is_object() && session.restoreState.contains("workspaces")) {
        auto first = std::move(session.workspaces.front());
        session.workspaces.clear();
        const auto wanted = session.restoreState.value("active_workspace", first->workspaceId);
        std::set<uint64_t> ids;
        for (const auto& config : session.restoreState["workspaces"]) {
            if (!config.is_object()) continue;
            try {
                AppState candidate;
                applyWorkspaceConfig(candidate, config);
                const auto id = config.value("id", uint64_t(0));
                if (!id || !ids.insert(id).second) continue;
                std::unique_ptr<AppState> workspace;
                if (id == wanted && first) workspace = std::move(first);
                else workspace = std::make_unique<AppState>();
                workspace->statePath = st.statePath; workspace->disableState = st.disableState;
                workspace->autoIndex = st.autoIndex;
                applyWorkspaceConfig(*workspace, config);
                session.nextId = std::max(session.nextId, id + 1);
                session.workspaces.push_back(std::move(workspace));
            } catch (const std::exception&) { /* 单个损坏条目不影响其他分页。 */ }
        }
        if (first) { session.retiredInitial = std::move(first); }
        if (session.workspaces.empty()) {
            if (session.retiredInitial) session.workspaces.push_back(std::move(session.retiredInitial));
            else session.workspaces.push_back(std::make_unique<AppState>());
        }
        session.activeId = workspaceById(wanted) ? wanted : session.workspaces.front()->workspaceId;
    } else {
        const auto previousIndex = st.indexPath;
        configureWorkspaceIndex(st);
        if (st.indexPath != previousIndex) {
            refreshList(st);
            for (int i = 0; i < int(st.results.size()); ++i)
                if (samePrefabPath(st.results[i].path, st.currentAbs)) { st.selResult = i; break; }
        }
        st.workspaceReady = true;
        session.activeId = st.workspaceId;
    }
    session.selectPendingId = session.activeId;
    prepareWorkspace(activeWorkspace(st));
    for (const auto& workspace : session.workspaces) if (!workspace->workspaceReady && !workspace->pendingRestore.empty()) {
        const auto document = session.documents.find(workspacePathKey(workspace->pendingRestore));
        if (document != session.documents.end()) if (auto shared = document->second.lock()) workspace->editDocument = std::move(shared);
    }
}

void requestWorkspace(const std::string& kind, uint64_t id, const std::string& path, const std::string& root) {
    if (g_session) g_session->requests.push_back({kind, path, id, root});
}

void releaseWorkspaceResources(AppState& st) {
    finishMoveDrag(st);
    // 关闭流程此时已移走分页指针；等 closeWorkspace 完成移除后统一保存。
    finishGuideDrag(st, false);
    invalidateSfxPreview(st); st.sfxService.reset();
    st.inspectorUi.invalidateAssets(); st.inspectorUi.reset();
    releaseTexture(st); st.gpuPreview.reset(); releaseInspectorPreview(st);
    for (auto& texture : st.inspectorThumbnails) texture.second->Release();
    st.inspectorThumbnails.clear();
}

void activateWorkspace(AppState& old, uint64_t id) {
    auto* next = workspaceById(id);
    if (!next || next == &old) return;
    old.animationLastTick=next->animationLastTick=std::chrono::steady_clock::now();
    old.ensureTreeSelectionVisibleFrames = 0;
    finishMoveDrag(old);
    finishGuideDrag(old);
    old.inspectorUi.pssPicker().close();
    old.sfxPlaying = false;
    invalidateSfxPreview(old);
    old.sfxRequested = false; old.sfxWasRequested = false;
    old.sfxIdentityKey.clear();
    old.inspectorUi.commitAll(*old.editDocument);
    if (GImGui->InputTextState.ID == GImGui->ActiveId) ImGui::ClearActiveID();
    g_session->activeId = id; g_session->selectPendingId = id;
    prepareWorkspace(*next);
    next->restoreTreeScroll = next->restoreInspectorScroll = true;
    updateWindowTitle(*next);
}

void closeWorkspace(uint64_t id) {
    auto& session = *g_session;
    auto found = std::find_if(session.workspaces.begin(), session.workspaces.end(), [id](const auto& ws) { return ws->workspaceId == id; });
    if (found == session.workspaces.end()) return;
    const auto position = size_t(found - session.workspaces.begin());
    auto removed = std::move(*found);
    releaseWorkspaceResources(*removed);
    session.workspaces.erase(found);
    if (session.workspaces.empty()) {
        auto blank = std::make_unique<AppState>();
        blank->workspaceId = session.nextId++;
        blank->prefabRoot = removed->prefabRoot; blank->indexPath = removed->indexPath;
        blank->indexExplicit = removed->indexExplicit; blank->statePath = removed->statePath;
        blank->disableState = removed->disableState; blank->autoIndex = removed->autoIndex;
        applyPreviewState(*blank, buildPreviewStateJson(*removed));
        blank->leftW = removed->leftW; blank->rightW = removed->rightW;
        blank->logHeightBase = removed->logHeightBase;
        blank->inspectorWidthBase = removed->inspectorWidthBase;
        blank->directoryView = removed->directoryView;
        session.workspaces.push_back(std::move(blank));
    }
    if (session.activeId == id) session.activeId = session.workspaces[std::min(position, session.workspaces.size() - 1)]->workspaceId;
    if (removed.get() == session.startup) {
        removed->editDocument = std::make_shared<inspector::EditDocument>();
        removed->lastImage = pr::Image(); removed->skeleton = ordered_json(); removed->results.clear(); removed->hits.clear();
        session.retiredInitial = std::move(removed);
    }
    session.selectPendingId = session.activeId;
    auto& active = *workspaceById(session.activeId);
    prepareWorkspace(active); updateWindowTitle(active); saveGuiState(active);
}

void pollWorkspaceTasks() {
    auto& ccreator = ccreatorExportState();
    if (ccreator.pending.valid()) {
        auto* owner = workspaceById(ccreator.ownerId);
        if (!owner) owner = workspaceById(g_session->activeId);
        if (owner) pollCcreatorExport(*owner);
    }
    auto& rb = rebuildState();
    if (rb.done.load()) {
        auto* owner = workspaceById(rb.ownerId);
        if (owner && owner->directoryGeneration == rb.generation) pollRebuild(*owner);
        else rb.done.store(false);
        if (rb.ok.load() && rb.reloaded.load()) for (const auto& workspace : g_session->workspaces) {
            if (workspace.get() == owner || workspacePathKey(workspace->indexPath) != workspacePathKey(rb.output)) continue;
            workspace->indexLoaded = workspace->descByRelBuilt = false; workspace->descByRel.clear();
            if (workspace->workspaceReady) applyIndexDescsToRows(*workspace);
            workspace->inspectorUi.invalidateAssets();
        }
    }
    if (!rb.running.load() && !rb.done.load()) while (!g_indexRequests.empty()) {
        auto request = g_indexRequests.front(); g_indexRequests.pop_front();
        auto* owner = workspaceById(request.ownerId);
        if (!owner || owner->directoryGeneration != request.generation) continue;
        startRebuildIndex(*owner); break;
    }
    auto& exportState = sliceExportState();
    if (exportState.done.load()) {
        if (auto* owner = workspaceById(exportState.ownerId)) pollSliceExport(*owner);
        else exportState.done.store(false);
    }
}

std::filesystem::path workspacePrefabPath(const AppState& workspace) {
    if (workspace.editDocument->isUntitled()) return {};
    const auto& source = workspace.currentAbs.empty() ? workspace.pendingRestore : workspace.currentAbs;
    if (source.empty()) return {};
    std::error_code ec;
    auto path = std::filesystem::absolute(u8path(source), ec);
    if (ec) return {};
    return path.lexically_normal().make_preferred();
}

void drawWorkspaceTabs(AppState& st) {
    if (!g_session) return;
    auto& session = *g_session;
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
        title += "###workspace" + std::to_string(workspace->workspaceId);
        tabIds[ImGui::GetID(title.c_str())] = workspace->workspaceId;
        bool open = true;
        ImGuiTabItemFlags flags = workspace->editDocument->dirty() || workspace->inspectorUi.hasDrafts() ? ImGuiTabItemFlags_UnsavedDocument : ImGuiTabItemFlags_None;
        if (session.selectPendingId == workspace->workspaceId) flags |= ImGuiTabItemFlags_SetSelected;
        const bool selected = ImGui::BeginTabItem(title.c_str(), &open, flags);
        const bool clicked = ImGui::IsItemClicked();
        recordUiControl(st, "tab:" + std::to_string(workspace->workspaceId));
        const auto rect = st.testControls["tab:" + std::to_string(workspace->workspaceId)];
        st.testControls["tab-close:" + std::to_string(workspace->workspaceId)] =
            ImVec4(rect.z - ImGui::GetFrameHeight(), rect.y, rect.z, rect.w);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", workspace->prefabRoot.c_str(),
            (workspace->editDocument->isUntitled() ? workspace->currentName + "（未保存）" :
                workspace->currentAbs.empty() ? workspace->pendingRestore : workspace->currentAbs).c_str());
        if (!open) requestWorkspace("close", workspace->workspaceId);
        if (clicked && workspace->workspaceId != session.activeId) requestWorkspace("activate", workspace->workspaceId);
        if (selected) {
            if (!programmaticSelection && workspace->workspaceId != session.activeId) requestWorkspace("activate", workspace->workspaceId);
            ImGui::EndTabItem();
        }
        // EndTabItem restores the same ID scope for selected and inactive tabs.
        const auto contextId = "##workspace-context:" + std::to_string(workspace->workspaceId);
        if (ImGui::BeginPopupContextItem(contextId.c_str())) {
            const auto path = workspacePrefabPath(*workspace);
            if (ImGui::MenuItem("在新分页打开", nullptr, false, !path.empty()))
                requestWorkspace("new", workspace->workspaceId, path.u8string());
            recordUiControl(st, "tab-menu-open-new-tab");
            if (ImGui::MenuItem("复制文件名", nullptr, false, !path.empty())) {
                const auto name = path.stem().u8string();
                ImGui::SetClipboardText(name.c_str());
                const char* copied = ImGui::GetClipboardText();
                workspace->status = copied && name == copied ? "已复制文件名" : "复制文件名失败";
                logLine(*workspace, workspace->status + ": " + name);
            }
            recordUiControl(st, "tab-menu-copy-name");
            if (ImGui::MenuItem("复制绝对路径", nullptr, false, !path.empty())) {
                const auto text = path.u8string();
                ImGui::SetClipboardText(text.c_str());
                const char* copied = ImGui::GetClipboardText();
                workspace->status = copied && text == copied ? "已复制绝对路径" : "复制绝对路径失败";
                logLine(*workspace, workspace->status + ": " + text);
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
    if (newPressed) requestWorkspace("new", st.workspaceId);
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

void drawSessionUi(AppState& fallback, bool& running) {
    initializeWorkspaces(fallback);
    pollAiTasks();
    auto& session = *g_session;
    pollWorkspaceTasks();
    if (session.approvedCloseId) { closeWorkspace(session.approvedCloseId); session.approvedCloseId = 0; }
    if (!session.pendingOrder.empty()) {
        auto rank = [&](uint64_t id) { return std::find(session.pendingOrder.begin(), session.pendingOrder.end(), id) - session.pendingOrder.begin(); };
        std::stable_sort(session.workspaces.begin(), session.workspaces.end(), [&](const auto& a, const auto& b) { return rank(a->workspaceId) < rank(b->workspaceId); });
        session.pendingOrder.clear();
    }
    if (g_closeRequested) { session.exitRequested = true; g_closeRequested = false; session.requests.clear(); }
    auto& initialActive = activeWorkspace(fallback);
    if (!initialActive.unsavedPopup && !initialActive.pendingAction && !session.exitRequested && !ImGui::GetTopMostPopupModal()) {
        while (!session.requests.empty()) {
            auto request = session.requests.front(); session.requests.pop_front();
            auto* source = workspaceById(request.id);
            if (!source) continue;
            auto& old = activeWorkspace(fallback);
            if (request.kind == "activate") activateWorkspace(old, request.id);
            else if (request.kind == "new" || request.kind == "new-prefab") {
                old.inspectorUi.commitAll(*old.editDocument);
                auto workspace = std::make_unique<AppState>();
                workspace->workspaceId = session.nextId++;
                workspace->prefabRoot = source->prefabRoot; workspace->indexPath = source->indexPath;
                workspace->indexExplicit = source->indexExplicit; workspace->statePath = source->statePath;
                if (!request.root.empty()) {
                    workspace->prefabRoot = request.root;
                    if (workspacePathKey(request.root) != workspacePathKey(source->prefabRoot)) {
                        workspace->indexPath.clear(); workspace->indexExplicit = false;
                    }
                }
                workspace->disableState = source->disableState; workspace->autoIndex = source->autoIndex;
                workspace->leftW = source->leftW; workspace->rightW = source->rightW;
                workspace->logHeightBase = source->logHeightBase;
                workspace->inspectorWidthBase = source->inspectorWidthBase;
                workspace->centerContentByBounds = source->centerContentByBounds;
                workspace->directoryView = source->directoryView;
                applyPreviewState(*workspace, buildPreviewStateJson(*source));
                workspace->pendingRestore = request.path;
                if (request.kind == "new-prefab") {
                    workspace->editDocument->createEmpty();
                    workspace->editDocument->onEdited = recordRecentlyModified;
                    workspace->currentName = "未命名 " + std::to_string(session.nextUntitled++);
                }
                const auto id = workspace->workspaceId;
                session.workspaces.push_back(std::move(workspace)); activateWorkspace(old, id);
                if (request.kind == "new-prefab") {
                    auto& created = *workspaceById(id);
                    renderPrefab(created, ""); selectByPath(created, std::vector<int>{0});
                    created.showInspector = true;
                    saveGuiState(created);
                }
            } else if (request.kind == "close") {
                activateWorkspace(old, request.id);
                source->pendingAction = source->pendingTabClose = true;
                source->pendingClose = source->actionApproved = false; source->pendingOpenPath.clear();
                break;
            }
        }
    }
    if (session.exitRequested && g_ai.active) { cancelAiTask(); pollAiTasks(); }
    if (session.exitRequested && !g_ai.active && !activeWorkspace(fallback).unsavedPopup && !activeWorkspace(fallback).pendingAction) {
        AppState* pending = nullptr;
        // 先处理每页草稿，再处理共享文档；每个文档只需保存或放弃一次。
        for (const auto& workspace : session.workspaces) {
            workspace->inspectorUi.commitAll(*workspace->editDocument);
            if (workspace->inspectorUi.hasDrafts()) { pending = workspace.get(); break; }
        }
        if (!pending) for (const auto& workspace : session.workspaces)
            if (workspace->editDocument->dirty()) { pending = workspace.get(); break; }
        if (pending) {
            activateWorkspace(activeWorkspace(fallback), pending->workspaceId);
            pending->pendingAction = pending->pendingClose = true;
            pending->pendingTabClose = pending->actionApproved = false; pending->pendingOpenPath.clear();
        } else running = false;
    }
    broadcastDocumentChanges();
    auto& active = activeWorkspace(fallback);
    drawUi(active, running);
    updateNodeDragCursor(active);
    const bool modal = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    const auto& io = ImGui::GetIO();
    if (!modal && !session.exitRequested && io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_T, false)) requestWorkspace("new", active.workspaceId);
        else if (ImGui::IsKeyPressed(ImGuiKey_W, false)) requestWorkspace("close", active.workspaceId);
        else if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
            const auto position = std::find_if(session.workspaces.begin(), session.workspaces.end(), [&](const auto& ws) { return ws->workspaceId == session.activeId; }) - session.workspaces.begin();
            const auto next = (position + session.workspaces.size() + (io.KeyShift ? -1 : 1)) % session.workspaces.size();
            requestWorkspace("activate", session.workspaces[next]->workspaceId);
        }
    }
}

ordered_json workspaceTestReport() {
    ordered_json result = ordered_json::array();
    if (g_session) for (const auto& workspace : g_session->workspaces) {
        auto& st = *workspace;
        ensurePreviewPixels(st);
        auto entry = workspaceStateJson(st);
        entry["ai_busy"] = aiDocumentBusy(st); entry["document_revision"] = st.editDocument->revision; entry["rendered_revision"] = st.renderedRevision;
        entry["dirty"] = st.editDocument->dirty(); entry["drafts"] = st.inspectorUi.hasDrafts();
        entry["canUndo"] = st.editDocument->canUndo(); entry["canRedo"] = st.editDocument->canRedo();
        entry["untitled"] = st.editDocument->isUntitled(); entry["document_name"] = st.currentName;
        entry["document"] = st.editDocument->doc.arr; entry["error"] = st.inspectorUi.error;
        entry["node_tree"] = nodeTreeTestState(st);
        entry["ready"] = st.workspaceReady; entry["results"] = ordered_json::array();
        for (const auto& row : st.results) entry["results"].push_back(row.path);
        entry["log"] = st.log;
        entry["list_scroll"] = {st.resultsScrollY, st.dynamicScrollY};
        entry["list_selection"] = st.selResult;
        entry["image_hash"] = pr::sha256Hex(std::string(reinterpret_cast<const char*>(st.lastImage.pixels.data()), st.lastImage.pixels.size()));
        result.push_back(std::move(entry));
    }
    return result;
}
