#pragma once
#include "editor_types.h"
namespace editor {
struct LogPanelLayout {
    bool sliceExportRunning = false;
    float logSplitterH = 0.0f;
    float minFooterH = 0.0f;
    float maxFooterH = 0.0f;
    float footerH = 0.0f;
    float availH = 0.0f;
};
LogPanelLayout calculateLogPanelLayout(Application& app, WorkspaceState& st, bool leftCollapsed);
void drawLogPanel(Application& app, WorkspaceState& st, LogPanelLayout& layout);
}
