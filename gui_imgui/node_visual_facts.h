#pragma once
#include "editor_types.h"
namespace editor {
ordered_json nodeBoundsFacts(WorkspaceState& st,int id,const ordered_json& options=ordered_json::object());
ordered_json nodeTextMetrics(WorkspaceState& st,int id);
ordered_json semanticMeasurement(WorkspaceState& st,int a,int b,const ordered_json& parameters);
prefab_ai::spatial::Shape nodeSpatialShape(WorkspaceState& st,int id,const ordered_json& spec,bool pixels);
}
