#pragma once
#include "editor_common.h"

namespace editor {
struct PrefabSaveChoice {
    std::string path, error;
    bool overwrite = false;
};

// ---------------- 启动自更新 ----------------
// 与 Python 版保持相同的交互语义：启动 GUI 时静默检查共享 exe，发现较新版本后
// 先复制到临时目录，再由独立 PowerShell 进程等待当前进程退出、覆盖并重启。
constexpr wchar_t kUpdateSourceExe[] =
    LR"(\\10.11.8.239\剑网3ui共享库\共享软件\剑网三界面辅助工具\vk_ui_editor.exe)";
}
