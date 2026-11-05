#pragma once
#include "prefab_cli.h"
#include <functional>
#include <windows.h>
#include "raster_image.h"

namespace atlas {
using Record = std::function<void(const char*)>;
using Log = std::function<void(const std::string&)>;
using Texture = void*;
using TextureUpload = std::function<Texture(const pr::Image&)>;
using TextureRelease = std::function<void(Texture)>;
void menu(const Record& record, const std::string& projectRoot);
// Queue an idempotent background browser scan for the active project. This
// never opens the dialog or starts a conversion job; draw() consumes results.
void preloadBrowser(const std::string& projectRoot);
void draw(HWND owner, float scale, const Record& record, const Log& log, const std::function<void()>& save,
          const std::function<void()>& resourcesChanged, const TextureUpload& upload = {},
          const TextureRelease& release = {});
void shutdown(const TextureRelease& release = {});
bool handleDropFiles(HDROP drop, POINT point);
ordered_json preferences();
void loadPreferences(const ordered_json& data);
bool testAction(const ordered_json& action, std::string& error, const std::string& projectRoot);
ordered_json testState();
// Production service; AI and UI share import/rename/recycle and directory validation.
ordered_json executeEditorCommand(const std::string& command, const ordered_json& parameters, const std::string& projectRoot);
bool editorBusy();
void setExternalBusy(bool busy);
}
