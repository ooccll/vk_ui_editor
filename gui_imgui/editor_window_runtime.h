#pragma once
#include "editor_common.h"
namespace editor {
struct Application;
struct ApplicationOptions;
struct GuiWindow {
    WNDCLASSEXW windowClass{sizeof(WNDCLASSEXW)};
    HWND hwnd = nullptr;
    bool imguiInitialized = false;
};
bool initializeGuiWindow(Application& app, const ApplicationOptions& options, GuiWindow& window);
void shutdownGuiWindow(Application& app, const GuiWindow& window);
}
