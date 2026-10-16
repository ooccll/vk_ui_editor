#pragma once
#include "editor_types.h"
namespace editor {

MeasureSource resolveMeasurement(WorkspaceState& st, MeasureTarget& selected, MeasureTarget& hovered);

void drawMeasurementPair(Application& app, ImDrawList* dl, const ImVec2& org, float zoom,
                         const MeasureTarget& selected, const MeasureTarget& hovered);
void drawMeasurementOverlay(Application& app, WorkspaceState& st, ImDrawList* dl, const ImVec2& org, float zoom);

ordered_json buildMeasurementReport(WorkspaceState& st);
}
