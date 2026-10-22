#pragma once
#include "font_resolve.h"

namespace editor {
struct Application;
struct WorkspaceState;
struct GameFontSettings {
    std::string style = "prefab";
    std::string directory;
};
bool validGameFontStyle(const std::string& style);
bool resolveGameFont(const GameFontSettings& settings, const std::string& prefabPath,
                     pr::PreviewFontOverride& font, std::string& error);
bool setGameFont(Application& app, WorkspaceState& st, const GameFontSettings& settings,
                 std::string& error);
void drawGameFontMenu(Application& app, WorkspaceState& st);
}
