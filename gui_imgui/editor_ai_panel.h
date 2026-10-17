#pragma once
#include "editor_types.h"
namespace editor {

void drawAiPanel(Application& app, WorkspaceState& st);

// 由 Win32 窗口过程转发的文件拖放。point 使用客户区坐标。
bool aiHandleDropFiles(Application& app, HDROP drop, POINT point);
}
