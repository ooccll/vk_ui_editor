#pragma once
#include "editor_types.h"
namespace editor {

MeasureSource resolveMeasurement(WorkspaceState& st, MeasureTarget& selected, MeasureTarget& hovered);

void drawMeasurementPair(Application& app, ImDrawList* dl, const ImVec2& org, float zoom,
                         const MeasureTarget& selected, const MeasureTarget& hovered);
void drawMeasurementOverlay(Application& app, WorkspaceState& st, ImDrawList* dl, const ImVec2& org, float zoom);

ordered_json buildMeasurementReport(WorkspaceState& st);
// 显式节点使用完整骨架，不依赖画布命中或当前选择；调用方负责校验引用并刷新预览。
ordered_json buildMeasurementReport(WorkspaceState& st, int a, int b);
}
