#pragma once
#include "font_resolve.h"
#include "font_preview.h"
#include <future>

namespace editor {
struct Application;
struct WorkspaceState;
struct GameFontSettings {
    std::string style = "prefab";
    std::string directory;
};

struct DxFontCatalogPanel {
    enum class Edit { None, Add, Copy, Update, Remove };
    bool requested = false, showColors = false, saving = false;
    int selected = -1;
    Edit edit = Edit::None;
    std::string project, resource, status, search;
    ordered_json snapshot, draft;
    std::future<ordered_json> task;
    std::string sampleText = "字体预览 Font 0123456789";
    bool sampleLight = false;
    ordered_json sampleKey, pendingSampleKey;
    std::future<inspector::SchemeSample> sampleJob;
    std::shared_ptr<void> sampleTexture;
    std::string sampleError, missingGlyphs;
    double sampleWidth = 0, sampleHeight = 0;
};
bool validGameFontStyle(const std::string& style);
bool resolveGameFont(const GameFontSettings& settings, const std::string& prefabPath,
                     pr::PreviewFontOverride& font, std::string& error);
bool setGameFont(Application& app, WorkspaceState& st, const GameFontSettings& settings,
                 std::string& error);
void drawGameFontMenu(Application& app, WorkspaceState& st);
void requestDxFontCatalog(Application& app, const WorkspaceState& st, bool colors);
void drawDxFontCatalog(Application& app, WorkspaceState& st);
}
