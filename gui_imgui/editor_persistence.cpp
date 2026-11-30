#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_persistence.h"
#include "editor_ai_controller.h"

namespace editor {

static std::string legacyGuiStatePath();

// ---------------- GUI 状态持久化 ----------------
// 对应 gui.py 的 _load_gui_state / _save_gui_state（原版只存输入路径，落 gui_state.json）
// 落点：--state-file 覆盖 > 用户级数据目录（%LOCALAPPDATA%\PrefabPreview）> exe 同级。
// 放在用户目录而不是 exe 旁边：exe 可以单独分发，放在只读位置（Program Files、只读共享）
// 时 exe 同级写入会静默失败。
std::string guiStatePath(const WorkspaceState& st) {
    if (!st.statePath.empty()) return st.statePath;
    const std::string dir = userDataDir();
    if (!dir.empty()) return dir + "/gui_state.json";
    return exeDir() + "/gui_state.json";
}

// 旧版把状态写在 exe 同级；这里做一次性迁移读，之后只写新位置

static std::string legacyGuiStatePath() { return exeDir() + "/gui_state.json"; }

// Search is transient within a running session. Normalize only the disk-state
// copy so saving never clears live tabs, including tabs still being loaded.
static void clearPersistedSearch(ordered_json& doc) {
    auto workspaces = doc.find("workspaces");
    if (workspaces == doc.end() || !workspaces->is_array()) return;
    for (auto& workspace : *workspaces) {
        if (!workspace.is_object()) continue;
        for (const auto* key : {"search", "executed_query", "structure", "function", "similar_source"})
            workspace.erase(key);
        workspace["result_mode"] = "directory";
    }
}

void loadGuiState(Application& app, WorkspaceState& st, bool preferencesOnly ) {
    if (st.disableState) return;
    std::string path = guiStatePath(st);
    if (st.statePath.empty()) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(u8path(path), ec)) {
            const std::string legacy = legacyGuiStatePath();
            if (std::filesystem::is_regular_file(u8path(legacy), ec)) path = legacy;
        }
    }
    std::error_code ec;
    const std::filesystem::path p(u8path(path).wstring());
    if (!std::filesystem::is_regular_file(p, ec)) return;
    std::string raw;
    std::string err;
    if (!readFileBin(u8path(path), raw, err)) return;
    ordered_json doc;
    try {
        doc = ordered_json::parse(raw);
    } catch (const std::exception&) {
        return;   // 损坏的状态文件按「无状态」处理（同原版）
    }
    if (!doc.is_object()) return;
    if (const auto& font = pr::member(doc, "game_font"); font.is_object()) {
        const auto style = pr::strOr(pr::member(font, "style"), "prefab");
        if (validGameFontStyle(style)) {
            app.gameFont.style = style;
            app.gameFont.directory = pr::strOr(pr::member(font, "directory"), "");
        }
    }
    if (doc.contains("atlas_tools")) atlas::loadPreferences(doc["atlas_tools"]);
    loadRecentModified(app, doc);
    loadRecentOpenDirectories(app, doc);
    loadAiPreferences(app, doc.value("ai", ordered_json::object()));
    loadPrefabGuides(app, doc);
    inspector::loadSearchHistory(doc.value("reference_search_history", ordered_json::object()));
    if (app.sessionReady) app.session.inspectorLanguage = pr::strOr(pr::member(doc, "inspector_language"), "en") == "zh"
        ? inspector::InspectorLanguage::Chinese : inspector::InspectorLanguage::English;
    if (preferencesOnly) return;
    clearPersistedSearch(doc); // Also discard filters saved by older versions.
    if (app.sessionReady) app.session.lastSfxRoot = pr::strOr(pr::member(doc, "sfx_client_root"), "");
    if (app.sessionReady && pr::member(doc, "version") == 2 && doc.contains("workspaces") && doc["workspaces"].is_array()) {
        app.session.restoreState = doc;
        for (int pass = 0; pass < 2; ++pass) for (const auto& workspace : doc["workspaces"]) {
            if (!workspace.is_object() || (pass == 0 && pr::member(workspace, "id") != pr::member(doc, "active_workspace"))) continue;
            try {
                applyWorkspaceConfig(app, st, workspace);
                app.session.restoreState["active_workspace"] = st.workspaceId;
                return;
            } catch (const std::exception&) {
                // 类型损坏的单页记录按无效条目处理。
            }
        }
        app.session.restoreState = ordered_json();
    }
    const std::string root = pr::strOr(pr::member(doc, "prefab_root"), "");
    if (!root.empty()) {
        setWorkspacePrefabRoot(st, root);
    }
    const std::string last = pr::strOr(pr::member(doc, "last_prefab"), "");
    if (!last.empty()) st.pendingRestore = last;
    const std::string idx = pr::strOr(pr::member(doc, "index_path"), "");
    if (!idx.empty() && st.search.indexPath.empty()) st.search.indexPath = idx;
}

void saveGuiState(Application& app, const WorkspaceState& st) {
    if (st.disableState) return;
    const auto path = u8path(guiStatePath(st));
    if (!pr::hdProjectRoot(path.u8string()).empty()) return;
    ordered_json doc = sessionStateJson(app, st);
    clearPersistedSearch(doc);
    doc["game_font"] = {{"style", app.gameFont.style}, {"directory", app.gameFont.directory}};
    doc["atlas_tools"] = atlas::preferences();
    doc["ai"] = aiPreferences(app);
    doc["reference_search_history"] = inspector::searchHistoryJson();
    if (app.sessionReady) doc["sfx_client_root"] = app.session.lastSfxRoot;
    std::string err;
    writeFileBin(path, doc.dump(2), err);   // 失败不打断界面（同原版）
}

// ---------------- 预览状态（跨实例传递）+ 新开实例打开动态控件 ----------------
// 对应 gui.py 的 _current_preview_state / _preview_state_to_arg：
// 新开实例时把父窗口的预览选项传过去（键名沿用原版；原版另有 show_hierarchy /
// auto_zoom_small_widgets，本版节点树常驻且无小控件自动缩放，故不参与传递）。
ordered_json buildPreviewStateJson(const WorkspaceState& st) {
    ordered_json s = ordered_json::object();
    s["sprites"] = st.preview.sprites;
    s["show_background"] = st.preview.showBackground;
    s["show_text"] = !st.preview.noText;
    if (!st.preview.dxLocale.empty()) s["dx_locale"] = st.preview.dxLocale;
    s["clip_to_canvas"] = st.canvas.clipToCanvas;
    s["wireframe"] = st.canvas.showWireframe;
    s["names"] = st.canvas.showNames;
    s["lua"] = st.preview.injectLua;
    s["prefer_visible_renderable"] = st.selection.preferVisibleRenderable;
    s["hide_dynamic_border"] = !st.preview.dynamicOverlay;
    s["cocos_canvas"] = st.preview.cocosCanvas;
    s["show_ruler"] = st.canvas.showRuler;
    char zoom[32];
    std::snprintf(zoom, sizeof(zoom), "%.4f", static_cast<double>(st.canvas.zoom));
    s["scale"] = zoom;
    return s;
}

void applyPreviewState(WorkspaceState& st, const ordered_json& s) {
    if (!s.is_object()) return;
    auto asBool = [&](const char* key, bool fallback) {
        const ordered_json& v = pr::member(s, key);
        if (v.is_boolean()) return v.get<bool>();
        if (v.is_number()) return v.get<double>() != 0.0;
        return fallback;
    };
    st.preview.sprites = asBool("sprites", st.preview.sprites);
    st.preview.showBackground = asBool("show_background", st.preview.showBackground);
    st.preview.noText = !asBool("show_text", !st.preview.noText);
    st.preview.dxLocale = pr::strOr(pr::member(s, "dx_locale"), "");
    st.canvas.clipToCanvas = asBool("clip_to_canvas", st.canvas.clipToCanvas);
    st.canvas.showWireframe = asBool("wireframe", st.canvas.showWireframe);
    st.canvas.showNames = asBool("names", st.canvas.showNames);
    st.preview.injectLua = asBool("lua", st.preview.injectLua);
    st.selection.preferVisibleRenderable = asBool("prefer_visible_renderable", false);
    st.preview.dynamicOverlay = !asBool("hide_dynamic_border", !st.preview.dynamicOverlay);
    st.preview.cocosCanvas = asBool("cocos_canvas", st.preview.cocosCanvas);
    st.canvas.showRuler = asBool("show_ruler", st.canvas.showRuler);
    const ordered_json& sc = pr::member(s, "scale");
    if (sc.is_number()) {
        st.canvas.zoom = static_cast<float>(sc.get<double>());
    } else if (sc.is_string()) {
        st.canvas.zoom = static_cast<float>(std::atof(sc.get<std::string>().c_str()));
    }
    if (st.canvas.zoom < 0.01f) st.canvas.zoom = 1.0f;
}
}
