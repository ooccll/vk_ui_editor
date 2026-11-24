#pragma once
#include "prefab_edit.h"
#include "layout_world.h"
#include <array>

namespace gizmo {

// 拖动开始时捕获生效布局及序列化基线；每帧由累计世界位移计算，避免增量漂移。
struct MovePlan {
    int nodeId = -1, widgetId = -1, flags = 0;
    uint64_t nodeToken = 0, widgetToken = 0;
    pr::Linear parent;
    ordered_json trs, margins = ordered_json::object();
    double baseX = 0, baseY = 0, targetScaleX = 1, targetScaleY = 1;
    double targetWidth = 0, targetHeight = 0;
    bool snapToLocalPixels = true;
    std::array<bool, 6> absolute{{true, true, true, true, true, true}};

    std::string prepare(const inspector::EditDocument& document, pr::Node& node,
                        const pr::PreviewPlacement& placement, double canvasWidth, double canvasHeight);
    std::string apply(inspector::EditDocument& document, double worldX, double worldY) const;
    std::string prepareReference(const pr::Node& node, double x, double y);
    std::string position(double worldX, double worldY, double& x, double& y) const;
};

} // namespace gizmo
