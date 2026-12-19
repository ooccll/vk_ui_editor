#include "move_gizmo.h"
#include "layout_component.h"
#include "dx_widget.h"
#include "json_util.h"
#include <cmath>

namespace gizmo {
namespace {
const char* const kMargins[] = {"_left", "_right", "_horizontalCenter", "_bottom", "_top", "_verticalCenter"};
const char* const kUnits[] = {"_isAbsLeft", "_isAbsRight", "_isAbsHorizontalCenter", "_isAbsBottom", "_isAbsTop", "_isAbsVerticalCenter"};
const int kMasks[] = {8, 32, 16, 4, 1, 2};
const double kSigns[] = {1, -1, 1, 1, -1, 1};
}

std::string MovePlan::prepare(const inspector::EditDocument& document, pr::Node& node,
                              const pr::PreviewPlacement& placement, double canvasWidth, double canvasHeight) {
    *this = MovePlan{};
    nodeId = node.idx;
    if (!document.validObject(nodeId) || inspector::objectType(document.doc.arr[nodeId]) != "cc.Node")
        return "此节点不属于当前预制，请打开所属预制后移动";
    nodeToken = document.objectToken(nodeId);
    const auto& object = document.doc.arr[nodeId];
    trs = object.value("_trs", ordered_json());
    if (!trs.is_object() || !trs.contains("array") || !trs["array"].is_array() || trs["array"].size() < 10)
        return "节点变换数据无效";
    for (int i = 0; i < 3; ++i)
        if (!trs["array"][i].is_number() || !std::isfinite(trs["array"][i].get<double>()))
            return "节点位置数据无效";
    baseX = trs["array"][0].get<double>(); baseY = trs["array"][1].get<double>();
    if (node.parent) {
        if (node.active) if (const auto* layout = node.parent->getEnabledComponent("cc.Layout")) {
            const auto& data = layout->json();
            const int kind = pr::intOr(pr::memberOr(data, "_N$layoutType", pr::member(data, "_layoutType")), 0);
            if ((kind >= 1 && kind <= 3) || (document.isDxProject() && pr::usesDxWrapLayout(*node.parent)))
                return "节点由父级 Layout 自动排列，无法直接移动";
        }
        parent = {node.parent->linA, node.parent->linB, node.parent->linC, node.parent->linD};
    }
    const double determinant = parent.a * parent.d - parent.b * parent.c;
    if (!std::isfinite(determinant) || std::fabs(determinant) < 1e-12)
        return "父节点变换不可逆，无法移动";
    auto* widget = node.widget();
    if (!widget) return "";
    widgetId = widget->sourceIndex;
    if (!document.validObject(widgetId) || inspector::objectType(document.doc.arr[widgetId]) != "cc.Widget")
        return "Widget 不属于当前预制";
    widgetToken = document.objectToken(widgetId);
    targetWidth = canvasWidth;
    targetHeight = canvasHeight;
    const auto& data = document.doc.arr[widgetId];
    const bool dx = document.isDxProject();
    flags = pr::widgetPositionAlignFlags(data, dx);
    if (flags & 56) baseX = node.posX - (node.parent ? 0 : placement.x);
    if (flags & 7) baseY = node.posY - (node.parent ? 0 : placement.y);
    if (!std::isfinite(baseX) || !std::isfinite(baseY)) return "节点布局位置无效";
    if (flags && dx && pr::dxwidget::fullscreen(data, pr::dxwidget::positionType)) {
        pr::Bounds projected;
        if (!pr::dxWidgetFullscreenBounds(node, projected, targetScaleX, targetScaleY))
            return "全屏挂靠的父节点变换不可逆";
        targetWidth = projected.width * targetScaleX;
        targetHeight = projected.height * targetScaleY;
    } else if (flags && (node.parent || (dx && refId(pr::member(data, "_target")) >= 0))) {
        auto* target = pr::widgetTargetNode(&node, dx);
        if (!target) return "Widget Target 无效";
        targetWidth = target->width; targetHeight = target->height;
        auto* ancestor = node.parent;
        for (; ancestor && ancestor != target; ancestor = ancestor->parent) {
            targetScaleX *= ancestor->scaleX; targetScaleY *= ancestor->scaleY;
        }
        if (!ancestor) {
            pr::Bounds projected;
            if (!dx || !pr::dxWidgetProjectedTargetBounds(node, *target, data, projected))
                return "无法计算 Widget Target 的对齐范围";
            targetWidth = projected.width; targetHeight = projected.height;
            targetScaleX = targetScaleY = 1;
        }
    }
    for (int i = 0; i < 6; ++i) if (flags & kMasks[i]) {
        this->margins[kMargins[i]] = data.contains(kMargins[i]) ? data[kMargins[i]] : ordered_json();
        const auto& value = this->margins[kMargins[i]];
        if (data.contains(kMargins[i]) && (!value.is_number() || !std::isfinite(value.get<double>())))
            return "Widget 边距数据无效";
        const auto& unit = pr::member(data, kUnits[i]);
        absolute[i] = unit.is_null() || pr::truthy(unit);
        const double span = i < 3 ? targetWidth : targetHeight;
        if (!absolute[i] && (!std::isfinite(span) || std::fabs(span) < 1e-12))
            return "Widget 百分比对齐目标尺寸为零，无法移动";
    }
    return "";
}

std::string MovePlan::prepareReference(const pr::Node& node, double x, double y) {
    *this = MovePlan{};
    nodeId = node.idx; baseX = x; baseY = y;
    if (node.parent) parent = {node.parent->linA, node.parent->linB, node.parent->linC, node.parent->linD};
    const double det = parent.a * parent.d - parent.b * parent.c;
    if (!std::isfinite(det) || std::fabs(det) < 1e-12) return "父节点变换不可逆，无法移动";
    return {};
}
std::string MovePlan::position(double worldX, double worldY, double& x, double& y) const {
    if (!std::isfinite(worldX) || !std::isfinite(worldY)) return "移动距离必须是有限数";
    const double det = parent.a * parent.d - parent.b * parent.c;
    if (!std::isfinite(det) || std::fabs(det) < 1e-12) return "父节点变换不可逆，无法移动";
    if (std::fabs(worldX) < 1e-9 && std::fabs(worldY) < 1e-9) { x = baseX; y = baseY; return {}; }
    x = baseX + (parent.d * worldX - parent.c * worldY) / det;
    y = baseY + (parent.a * worldY - parent.b * worldX) / det;
    if (snapToLocalPixels) { x = std::round(x); y = std::round(y); }
    return {};
}
std::string MovePlan::apply(inspector::EditDocument& document, double worldX, double worldY) const {
    if (document.objectToken(nodeId) != nodeToken ||
        (widgetId >= 0 && document.objectToken(widgetId) != widgetToken)) return "移动目标已失效";
    if (!std::isfinite(worldX) || !std::isfinite(worldY)) return "移动距离必须是有限数";
    if (std::fabs(worldX) < 1e-9 && std::fabs(worldY) < 1e-9)
        return document.setPositionMove(nodeId, trs, widgetId, this->margins);
    // Widget 边距使用实际局部位移，使重新布局后的位置与变换一致。
    double x, y;
    const auto failure = position(worldX, worldY, x, y);
    if (!failure.empty()) return failure;
    auto nextTrs = trs;
    nextTrs["array"][0] = x; nextTrs["array"][1] = y;
    auto nextMargins = this->margins;
    for (int i = 0; i < 6; ++i) if (flags & kMasks[i]) {
        const double span = i < 3 ? targetWidth : targetHeight;
        const double delta = i < 3 ? (x - baseX) * targetScaleX : (y - baseY) * targetScaleY;
        const double before = nextMargins[kMargins[i]].is_number() ? nextMargins[kMargins[i]].get<double>() : 0;
        nextMargins[kMargins[i]] = before + kSigns[i] * delta / (absolute[i] ? 1 : span);
    }
    return document.setPositionMove(nodeId, nextTrs, widgetId, nextMargins);
}

} // namespace gizmo
