#pragma once
#include "prefab_cli.h"
#include <functional>
#include <windows.h>

namespace atlas {
using Record = std::function<void(const char*)>;
using Log = std::function<void(const std::string&)>;
void menu(const Record& record, const std::string& projectRoot);
void draw(HWND owner, float scale, const Record& record, const Log& log, const std::function<void()>& save,
          const std::function<void()>& resourcesChanged);
void shutdown();
ordered_json preferences();
void loadPreferences(const ordered_json& data);
bool testAction(const ordered_json& action, std::string& error, const std::string& projectRoot);
ordered_json testState();
}
