#pragma once
#include "editor_types.h"
namespace editor {
void splitterBar(const char* id, float* size, float minSize, float maxSize, float height,
                 float dragSign);
bool horizontalSplitterBar(const char* id, float* size, float minSize, float maxSize,
                           float width, float thickness);
void loadCjkFont();

float queryDpiScale(HWND hwnd);
void centeredWindowPos(Application& app, int w, int h, int& x, int& y);
void windowSizeForScale(Application& app, float scale, int& w, int& h);
void fitWindowToUiScale(Application& app);
void applyUiScale(Application& app, float scale);
void setUiScaleBase(Application& app, float base);
void nudgeUiScale(Application& app, int dir);
void reportUiScale(Application& app, WorkspaceState& st);
}
