#pragma once
#include "prefab_cli.h"
#include <functional>
#include <windows.h>

namespace atlas {
using Record = std::function<void(const char*)>;
using Log = std::function<void(const std::string&)>;
void menu(const Record& record);
void draw(HWND owner, float scale, const Record& record, const Log& log, const std::function<void()>& save);
void shutdown();
ordered_json preferences();
void loadPreferences(const ordered_json& data);
bool testAction(const ordered_json& action, std::string& error);
ordered_json testState();
}
