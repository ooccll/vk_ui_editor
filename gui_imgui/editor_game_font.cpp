#include "editor_game_font.h"
#include "editor_context.h"
#include "editor_persistence.h"
#include "editor_platform.h"
#include "editor_preview.h"
#include "editor_test_driver.h"
#include "editor_workspace.h"
#include "editor_log.h"
#include <utility>

namespace editor {
namespace {
struct FontChoice { const char* id; const char* name; const char* file; double offsetY; };
constexpr FontChoice choices[] = {
    {"prefab", "按 Prefab 原字体", "", 0},
    {"beiwei", "方正北魏楷书简体", "HYJinKaiJ.ttf", 0},
    {"heiti", "方正黑体", "fzht_GBK.ttf", 0},
    {"misans", "小米 Sans", "MiSans-Medium.ttf", 1.5},
};
const FontChoice* choice(const std::string& style) {
    for (const auto& item : choices) if (style == item.id) return &item;
    return nullptr;
}
}

bool validGameFontStyle(const std::string& style) { return choice(style) != nullptr; }

bool resolveGameFont(const GameFontSettings& settings, const std::string& prefabPath,
                     pr::PreviewFontOverride& font, std::string& error) {
    font = {}; error.clear();
    if (settings.style == "prefab" || !pr::hdProjectRoot(prefabPath).empty()) return true;
    const auto* selected = choice(settings.style);
    if (!selected) { error = "未知的游戏界面字体：" + settings.style; return false; }
    std::vector<fs::path> directories;
    if (!settings.directory.empty()) directories.push_back(u8path(settings.directory));
    else {
        const auto paths = pr::detectProjectPaths(prefabPath);
        directories.push_back(u8path(paths.projectRoot) / "assets" / "Fonts" / "Base");
        directories.push_back(u8path(paths.clientMui) / "Fonts" / "Base");
    }
    for (const auto& directory : directories) {
        const auto path = directory / selected->file;
        std::error_code ec;
        if (!fs::is_regular_file(path, ec)) continue;
        if (!pr::loadFontTables(path.u8string())) {
            error = "无法读取游戏字体：" + path.u8string(); return false;
        }
        font.file = path.u8string(); font.offsetY = selected->offsetY;
        return true;
    }
    error = std::string("未找到 ") + selected->file + "，请在“查看 → 游戏界面字体”中选择客户端 mui/Fonts/Base 目录";
    return false;
}

bool setGameFont(Application& app, WorkspaceState& st, const GameFontSettings& settings,
                 std::string& error) {
    pr::PreviewFontOverride resolved;
    if (!resolveGameFont(settings, documentContextPath(st), resolved, error)) {
        app.gameFontError = error;
        logLine(st, "[字体] " + error);
        return false;
    }
    if (app.gameFont.style == settings.style && app.gameFont.directory == settings.directory) return true;
    app.gameFont = settings;
    app.gameFontError.clear();
    ++app.gameFontGeneration;
    auto invalidate = [&](WorkspaceState& view) {
        // Workers own a settings snapshot; stale results are rejected before publication.
        if (!view.workspaceReady) {
            app.workspaceLoader.cancel(view.workspaceId);
            view.loading.requested = false;
            view.loading.status = "pending";
            view.loading.error.clear();
        }
        if (view.preview.gpuPreview) view.preview.gpuPreview->invalidate();
        view.preview.lastImage = {};
        view.preview.lastNodeRects.clear();
        view.preview.visualBounds.clear();
        view.preview.boundFacts.clear(); view.preview.textFacts.clear();
        view.preview.previewInvalidated = true;
    };
    if (app.sessionReady) for (auto& view : app.session.workspaces) invalidate(*view);
    else invalidate(st);
    if (st.workspaceReady && st.editDocument->hasDocument()) renderPrefab(app, st, st.currentAbs);
    saveGuiState(app, st);
    logLine(st, std::string("界面预览字体：") + choice(settings.style)->name);
    return true;
}

void drawGameFontMenu(Application& app, WorkspaceState& st) {
    if (st.hdProject) {
        const bool open = ImGui::BeginMenu("字号调整", st.editDocument->hasDocument());
        recordUiControl(st, "dx-font-size-menu");
        if (!open) return;
        for (int offset : {-2, -1, 0, 1, 2, 3}) {
            const auto key = std::to_string(offset);
            const auto label = offset > 0 ? "+" + key : offset == 0 ? "0（恢复）" : key;
            if (ImGui::MenuItem(label.c_str(), nullptr, st.preview.dxFontSizeOffset == offset) &&
                st.preview.dxFontSizeOffset != offset) {
                const int previous = std::exchange(st.preview.dxFontSizeOffset, offset);
                if (!renderPrefab(app, st, st.currentAbs)) st.preview.dxFontSizeOffset = previous;
            }
            recordUiControl(st, "dx-font-size:" + key);
        }
        ImGui::EndMenu();
        return;
    }
    const bool open = ImGui::BeginMenu("游戏界面字体");
    recordUiControl(st, "menu-game-font");
    if (!open) return;
    for (const auto& item : choices) {
        if (ImGui::MenuItem(item.name, nullptr, app.gameFont.style == item.id)) {
            auto settings = app.gameFont; settings.style = item.id;
            std::string error; setGameFont(app, st, settings, error);
        }
        recordUiControl(st, std::string("game-font:") + item.id);
    }
    ImGui::Separator();
    if (ImGui::MenuItem("选择客户端字体目录…")) {
        const auto paths = pr::detectProjectPaths(documentContextPath(st));
        const auto picked = pickFolderDialog(app.platform.window, app.gameFont.directory.empty()
            ? (u8path(paths.projectRoot) / "assets" / "Fonts" / "Base").u8string() : app.gameFont.directory);
        if (!picked.empty()) {
            auto settings = app.gameFont; settings.directory = picked;
            std::string error; setGameFont(app, st, settings, error);
        }
    }
    recordUiControl(st, "game-font-directory");
    if (ImGui::MenuItem("使用工程字体目录", nullptr, app.gameFont.directory.empty())) {
        auto settings = app.gameFont; settings.directory.clear();
        std::string error; setGameFont(app, st, settings, error);
    }
    recordUiControl(st, "game-font-project-directory");
    ImGui::Separator();
    ImGui::TextDisabled("即时作用于所有分页的界面文字");
    ImGui::TextDisabled("独立字体、战斗字体和位图字体保留原样");
    ImGui::TextDisabled("仅用于预览和界面截图");
    pr::PreviewFontOverride font; std::string error;
    if (resolveGameFont(app.gameFont, documentContextPath(st), font, error) && !font.file.empty()) {
        ImGui::TextDisabled("字体文件：%s", u8path(font.file).filename().u8string().c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", font.file.c_str());
    }
    if (!app.gameFontError.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 360 * app.theme.scale);
        ImGui::TextColored(ImVec4(1.f,.45f,.35f,1.f), "%s", app.gameFontError.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndMenu();
}
}
