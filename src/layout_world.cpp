// layout_world.cpp — 世界变换与 Widget 对齐（对应 layout_engine.py）
#include "layout_world.h"
#include "math_match.h"
#include "json_util.h"
#include "layout_component.h"
#include "layout_trace.h"

#include "dx_layout.h"
#include "dx_widget.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>
#include <optional>
#include <set>

namespace pr {

namespace {

constexpr double kPi = 3.14159265358979323846;

// 与 CPython 的 math.radians 同序：degrees * (pi / 180)（不能写成 degrees * pi / 180，
// 那是 (degrees * pi) / 180，会差 1 ulp 并传给 cos/sin）
double toRadians(double degrees) { return degrees * (kPi / 180.0); }

} // namespace

void rotateVec(double x, double y, double degrees, double& outX, double& outY) {
    if (std::fabs(degrees) <= 0.0001) {
        outX = x;
        outY = y;
        return;
    }
    const double rad = toRadians(degrees);
    const double cosV = msCos(rad);
    const double sinV = msSin(rad);
    outX = x * cosV - y * sinV;
    outY = x * sinV + y * cosV;
}

Linear localLinear(double thetaDeg, double sx, double sy, double skewX, double skewY) {
    const double radians = toRadians(thetaDeg);
    const double cosT = msCos(radians);
    const double sinT = msSin(radians);
    Linear l;
    l.a = cosT * sx;
    l.b = sinT * sx;
    l.c = -sinT * sy;
    l.d = cosT * sy;
    if (skewX != 0.0 || skewY != 0.0) {
        const double skx = msTan(toRadians(skewX));
        const double sky = msTan(toRadians(skewY));
        const double a = l.a, b = l.b, c = l.c, d = l.d;
        l.a = a + c * sky;
        l.b = b + d * sky;
        l.c = c + a * skx;
        l.d = d + b * skx;
    }
    return l;
}

Linear composeLinear(const Linear& parent, double thetaDeg, double sx, double sy,
                     double skewX, double skewY) {
    const Linear m = localLinear(thetaDeg, sx, sy, skewX, skewY);
    Linear out;
    out.a = parent.a * m.a + parent.c * m.b;
    out.b = parent.b * m.a + parent.d * m.b;
    out.c = parent.a * m.c + parent.c * m.d;
    out.d = parent.b * m.c + parent.d * m.d;
    return out;
}

void updateWorldBounds(Node* node) {
    const double scaleX = node->worldScaleX;
    const double scaleY = node->worldScaleY;
    const double rotationZ = node->worldRotationZ;

    const double x0 = -node->anchorX * node->width * scaleX;
    const double x1 = (1.0 - node->anchorX) * node->width * scaleX;
    const double y0 = -node->anchorY * node->height * scaleY;
    const double y1 = (1.0 - node->anchorY) * node->height * scaleY;

    const double corners[4][2] = {{x0, y0}, {x0, y1}, {x1, y0}, {x1, y1}};
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    for (int i = 0; i < 4; i++) {
        double rx = 0.0, ry = 0.0;
        rotateVec(corners[i][0], corners[i][1], rotationZ, rx, ry);
        const double px = node->worldAnchorX + rx;
        const double py = node->worldAnchorY + ry;
        if (i == 0) {
            minX = maxX = px;
            minY = maxY = py;
        } else {
            minX = std::min(minX, px);
            maxX = std::max(maxX, px);
            minY = std::min(minY, py);
            maxY = std::max(maxY, py);
        }
    }
    node->absLeft = minX;
    node->absBottom = minY;
    node->absWidth = maxX - minX;
    node->absHeight = maxY - minY;
    // 渲染路径用（精灵的 native/opaque 判定与 render_w/render_h）：与参考实现一致，
    // 取节点自身尺寸乘世界缩放的绝对值，不参与轴对齐包围盒
    node->worldRenderWidth = std::abs(node->width * scaleX);
    node->worldRenderHeight = std::abs(node->height * scaleY);
}

void anchorFromAxisAlignedBounds(Node* node) {
    double anchorX;
    if (node->worldScaleX >= 0) {
        anchorX = node->absLeft + node->absWidth * node->anchorX;
    } else {
        anchorX = node->absLeft + node->absWidth * (1.0 - node->anchorX);
    }
    double anchorY;
    if (node->worldScaleY >= 0) {
        anchorY = node->absBottom + node->absHeight * node->anchorY;
    } else {
        anchorY = node->absBottom + node->absHeight * (1.0 - node->anchorY);
    }
    node->worldAnchorX = anchorX;
    node->worldAnchorY = anchorY;
}

Node* widgetTargetNode(Node* node, bool allowRootTarget) {
    Comp* wc = node->widget();
    if (wc == nullptr) return nullptr;
    const int targetId = refId(member(wc->json(), "_target"));
    if (targetId >= 0 && (node->parent != nullptr || allowRootTarget) && node->prefabRoot != nullptr) {
        // _find_node_by_idx 从 prefab 根出发做广度优先查找
        std::vector<Node*> queue{node->prefabRoot};
        for (size_t head = 0; head < queue.size(); head++) {
            if (queue[head]->idx == targetId) return queue[head];
            for (Node* c : queue[head]->children) queue.push_back(c);
        }
    }
    return node->parent;
}

bool widgetTargetBounds(Node* node, Bounds& out) {
    Node* target = widgetTargetNode(node);
    if (target == nullptr) return false;
    out.left = target->absLeft;
    out.bottom = target->absBottom;
    out.width = target->absWidth;
    out.height = target->absHeight;
    return true;
}

void widgetTargetScale(Node* node, double& sx, double& sy) {
    Node* target = widgetTargetNode(node);
    if (target == nullptr) {
        sx = 1.0;
        sy = 1.0;
        return;
    }
    sx = std::max(std::fabs(target->worldScaleX), 1e-8);
    sy = std::max(std::fabs(target->worldScaleY), 1e-8);
}

double resolveWidgetOffset(double rawValue, bool isAbs, double targetSpan) {
    return isAbs ? rawValue : targetSpan * rawValue;
}

// Widget 对齐标志（layout_engine 顶部常量）
constexpr int kTop = 1;
constexpr int kVCenter = 2;
constexpr int kBottom = 4;
constexpr int kLeft = 8;
constexpr int kHCenter = 16;
constexpr int kRight = 32;

bool alignFlag(const ordered_json& data, const char* key, bool def) {
    const ordered_json& v = member(data, key);
    return v.is_null() ? def : truthy(v);
}

static bool alignWidgetInParentSpace(Node* node, Node* target, const Comp& widget, int flags) {
    Node* parent = node->parent;
    if (parent == nullptr) return false;
    // 只组合父级到目标之间的平移与缩放
    std::vector<Node*> chain;
    for (Node* current = parent; current != target; current = current->parent) {
        if (current == nullptr) return false;
        chain.push_back(current);
    }

    const ordered_json& data = widget.json();
    for (int axis = 0; axis < 2; axis++) {
        const bool isX = axis == 0;
        const int lowFlag = isX ? kLeft : kBottom;
        const int highFlag = isX ? kRight : kTop;
        const int centerFlag = isX ? kHCenter : kVCenter;
        if ((flags & (lowFlag | highFlag | centerFlag)) == 0) continue;

        double translation = 0.0;
        double scale = 1.0;
        for (Node* ancestor : chain) {
            const double ancestorScale = isX ? ancestor->scaleX : ancestor->scaleY;
            translation = translation * ancestorScale + (isX ? ancestor->posX : ancestor->posY);
            scale *= ancestorScale;
        }
        const double inverseScale = scale != 0.0 ? 1.0 / scale : 1.0;
        const double span = isX ? target->width : target->height;
        const double targetAnchor = isX ? target->anchorX : target->anchorY;

        auto offsetOf = [&](const char* key) -> double {
            const std::string dataKey = std::string("_") + key;
            const std::string absKey = std::string("_isAbs")
                + static_cast<char>(std::toupper(static_cast<unsigned char>(key[0])))
                + (key + 1);
            const bool isAbs = alignFlag(data, absKey.c_str(), true);
            return resolveWidgetOffset(numOr(member(data, dataKey.c_str()), 0.0), isAbs, span);
        };

        const double low = (-targetAnchor * span + offsetOf(isX ? "left" : "bottom") - translation)
                         * inverseScale;
        const double high = ((1.0 - targetAnchor) * span - offsetOf(isX ? "right" : "top")
                             - translation) * inverseScale;
        const double ownScale = isX ? node->scaleX : node->scaleY;
        double anchor = isX ? node->anchorX : node->anchorY;
        if (ownScale < 0) anchor = 1.0 - anchor;
        double extent = (isX ? node->width : node->height) * std::fabs(ownScale);
        double position;
        if ((flags & lowFlag) != 0 && (flags & highFlag) != 0) {
            extent = high - low;
            if (ownScale != 0.0) {
                if (isX) {
                    traceLayoutWrite(node->idx, "width", "widget", "cc.Widget", widget.sourceIndex,
                                     "_alignFlags", node->width, extent / std::fabs(ownScale));
                    node->width = extent / std::fabs(ownScale);
                } else {
                    traceLayoutWrite(node->idx, "height", "widget", "cc.Widget", widget.sourceIndex,
                                     "_alignFlags", node->height, extent / std::fabs(ownScale));
                    node->height = extent / std::fabs(ownScale);
                }
            }
            position = low + anchor * extent;
        } else if ((flags & centerFlag) != 0) {
            const double center = ((0.5 - targetAnchor) * span
                                   + offsetOf(isX ? "horizontalCenter" : "verticalCenter")
                                   - translation) * inverseScale;
            position = center + (anchor - 0.5) * extent;
        } else if ((flags & lowFlag) != 0) {
            position = low + anchor * extent;
        } else {
            position = high - (1.0 - anchor) * extent;
        }
        if (isX) {
            traceLayoutWrite(node->idx, "x", "widget", "cc.Widget",
                             widget.sourceIndex,
                             "_alignFlags", node->posX, position);
            node->posX = position;
        } else {
            traceLayoutWrite(node->idx, "y", "widget", "cc.Widget",
                             widget.sourceIndex,
                             "_alignFlags", node->posY, position);
            node->posY = position;
        }
    }

    double dx = 0.0, dy = 0.0;
    rotateVec(node->posX * parent->worldScaleX, node->posY * parent->worldScaleY,
              parent->worldRotationZ, dx, dy);
    node->worldAnchorX = parent->worldAnchorX + dx;
    node->worldAnchorY = parent->worldAnchorY + dy;
    updateWorldBounds(node);
    return true;
}

static bool applyWidgetWithFlags(Node* node, const Bounds& target, Node* targetNode,
                                 const Comp& widget, int flags) {
    if (node->parent != nullptr && targetNode != nullptr) {
        if (alignWidgetInParentSpace(node, targetNode, widget, flags)) return true;
    }

    const ordered_json& data = widget.json();
    const double tpLeft = target.left;
    const double tpBottom = target.bottom;
    const double tpWidth = target.width;
    const double tpHeight = target.height;
    const double tpRight = tpLeft + tpWidth;
    const double tpTop = tpBottom + tpHeight;
    const double tpCx = tpLeft + tpWidth / 2.0;
    const double tpCy = tpBottom + tpHeight / 2.0;

    double targetScaleX = 1.0, targetScaleY = 1.0;
    if (targetNode != nullptr) {
        targetScaleX = std::max(std::fabs(targetNode->worldScaleX), 1e-8);
        targetScaleY = std::max(std::fabs(targetNode->worldScaleY), 1e-8);
    }
    const double targetLocalW = tpWidth / targetScaleX;
    const double targetLocalH = tpHeight / targetScaleY;

    const double wLeft = resolveWidgetOffset(numOr(member(data, "_left"), 0.0),
                                             alignFlag(data, "_isAbsLeft", true), targetLocalW) * targetScaleX;
    const double wRight = resolveWidgetOffset(numOr(member(data, "_right"), 0.0),
                                              alignFlag(data, "_isAbsRight", true), targetLocalW) * targetScaleX;
    const double wTop = resolveWidgetOffset(numOr(member(data, "_top"), 0.0),
                                            alignFlag(data, "_isAbsTop", true), targetLocalH) * targetScaleY;
    const double wBottom = resolveWidgetOffset(numOr(member(data, "_bottom"), 0.0),
                                               alignFlag(data, "_isAbsBottom", true), targetLocalH) * targetScaleY;
    const double wHc = resolveWidgetOffset(numOr(member(data, "_horizontalCenter"), 0.0),
                                           alignFlag(data, "_isAbsHorizontalCenter", true), targetLocalW) * targetScaleX;
    const double wVc = resolveWidgetOffset(numOr(member(data, "_verticalCenter"), 0.0),
                                           alignFlag(data, "_isAbsVerticalCenter", true), targetLocalH) * targetScaleY;

    const bool hasLeft = (flags & kLeft) != 0;
    const bool hasRight = (flags & kRight) != 0;
    const bool hasTop = (flags & kTop) != 0;
    const bool hasBottom = (flags & kBottom) != 0;
    const bool hasHc = (flags & kHCenter) != 0;
    const bool hasVc = (flags & kVCenter) != 0;
    const double scaleXAbs = std::max(std::fabs(node->worldScaleX), 1e-6);
    const double scaleYAbs = std::max(std::fabs(node->worldScaleY), 1e-6);

    if (hasLeft && hasRight) {
        const double newLeft = tpLeft + wLeft;
        const double newRight = tpRight - wRight;
        node->absWidth = std::max(newRight - newLeft, 0.0);
        traceLayoutWrite(node->idx, "width", "widget", "cc.Widget", widget.sourceIndex,
                         "_alignFlags", node->width, node->absWidth / scaleXAbs);
        node->width = node->absWidth / scaleXAbs;
        node->absLeft = newLeft;
    } else if (hasLeft) {
        node->absLeft = tpLeft + wLeft;
    } else if (hasRight) {
        node->absLeft = tpRight - wRight - node->absWidth;
    } else if (hasHc) {
        node->absLeft = tpCx + wHc - node->absWidth * 0.5;
    }

    if (hasTop && hasBottom) {
        const double newBottom = tpBottom + wBottom;
        const double newTop = tpTop - wTop;
        node->absHeight = std::max(newTop - newBottom, 0.0);
        traceLayoutWrite(node->idx, "height", "widget", "cc.Widget", widget.sourceIndex,
                         "_alignFlags", node->height, node->absHeight / scaleYAbs);
        node->height = node->absHeight / scaleYAbs;
        node->absBottom = newBottom;
    } else if (hasBottom) {
        node->absBottom = tpBottom + wBottom;
    } else if (hasTop) {
        node->absBottom = tpTop - wTop - node->absHeight;
    } else if (hasVc) {
        node->absBottom = tpCy + wVc - node->absHeight * 0.5;
    }

    anchorFromAxisAlignedBounds(node);
    updateWorldBounds(node);
    Node* parent = node->parent;
    if (parent != nullptr) {
        double dx = 0.0, dy = 0.0;
        rotateVec(node->worldAnchorX - parent->worldAnchorX,
                  node->worldAnchorY - parent->worldAnchorY,
                  -parent->worldRotationZ, dx, dy);
        const double psx = parent->worldScaleX;
        const double psy = parent->worldScaleY;
        if (std::fabs(psx) > 1e-8) {
            traceLayoutWrite(node->idx, "x", "widget", "cc.Widget", widget.sourceIndex,
                             "_alignFlags", node->posX, dx / psx);
            node->posX = dx / psx;
        }
        if (std::fabs(psy) > 1e-8) {
            traceLayoutWrite(node->idx, "y", "widget", "cc.Widget", widget.sourceIndex,
                             "_alignFlags", node->posY, dy / psy);
            node->posY = dy / psy;
        }
    } else {
        // 根节点的虚拟父级是导出 host：恒等变换、锚点在目标中心
        traceLayoutWrite(node->idx, "x", "widget", "cc.Widget", widget.sourceIndex,
                         "_alignFlags", node->posX, node->worldAnchorX - tpCx);
        traceLayoutWrite(node->idx, "y", "widget", "cc.Widget", widget.sourceIndex,
                         "_alignFlags", node->posY, node->worldAnchorY - tpCy);
        node->posX = node->worldAnchorX - tpCx;
        node->posY = node->worldAnchorY - tpCy;
    }
    return true;
}

bool applyWidgetToNode(Node* node, const Bounds& target) {
    Comp* widget = node->widget();
    if (widget == nullptr) return false;
    const int flags = intOr(member(widget->json(), "_alignFlags"), 0);
    return applyWidgetWithFlags(node, target, widgetTargetNode(node), *widget, flags);
}

static void updateChildWorld(Node* parent, Node* child) {
    const Linear parentLinear{parent->linA, parent->linB, parent->linC, parent->linD};
    child->worldScaleX = parent->worldScaleX * child->scaleX;
    child->worldScaleY = parent->worldScaleY * child->scaleY;
    child->worldRotationZ = parent->worldRotationZ + child->eulerZ;
    const Linear linear = composeLinear(parentLinear, child->eulerZ, child->scaleX,
                                        child->scaleY, child->skewX, child->skewY);
    child->linA = linear.a; child->linB = linear.b;
    child->linC = linear.c; child->linD = linear.d;
    child->hasLinear = true;
    const double x = parentLinear.a * child->posX + parentLinear.c * child->posY;
    const double y = parentLinear.b * child->posX + parentLinear.d * child->posY;
    child->worldAnchorX = parent->worldAnchorX + x;
    child->worldAnchorY = parent->worldAnchorY + y;
    updateWorldBounds(child);
}

static void layoutChildrenExcept(Node* parent, bool applyWidgets,
                                 const std::set<int>* scheduledWidgets) {
    for (Node* child : parent->children) {
        updateChildWorld(parent, child);
        Bounds tgt;
        if (applyWidgets && (scheduledWidgets == nullptr || scheduledWidgets->count(child->idx) == 0)
            && widgetTargetBounds(child, tgt)) {
            applyWidgetToNode(child, tgt);
        }

        layoutChildrenExcept(child, applyWidgets, scheduledWidgets);
    }
}

void layoutChildren(Node* parent, bool applyWidgets) {
    layoutChildrenExcept(parent, applyWidgets, nullptr);
}

namespace {

constexpr int kHorizontal = kLeft | kHCenter | kRight;
constexpr int kVertical = kBottom | kVCenter | kTop;
constexpr unsigned kWidth = 1;
constexpr unsigned kHeight = 2;
constexpr unsigned kPositionX = 4;
constexpr unsigned kPositionY = 8;
constexpr unsigned kSize = kWidth | kHeight;
constexpr unsigned kPosition = kPositionX | kPositionY;
constexpr size_t kNoTask = std::numeric_limits<size_t>::max();

enum class TaskKind { Width, Height, Widget, Layout };

bool isAncestor(const Node* ancestor, const Node* node) {
    for (const Node* parent = node->parent; parent != nullptr; parent = parent->parent) {
        if (parent == ancestor) return true;
    }
    return false;
}

struct WidgetCrossPaths {
    std::vector<const Node*> target;
    std::vector<const Node*> source;
};

std::optional<WidgetCrossPaths> widgetCrossPaths(const Node& node, const Node& target) {
    if (&node == &target || node.prefabRoot != target.prefabRoot) return std::nullopt;
    std::set<const Node*> ancestors;
    for (const Node* parent = node.parent; parent; parent = parent->parent) ancestors.insert(parent);
    WidgetCrossPaths paths;
    const Node* common = &target;
    while (common && ancestors.count(common) == 0) {
        paths.target.push_back(common);
        common = common->parent;
    }
    // A prefab root without a serialized parent still has the preview canvas as its host.
    if (!common && (node.parent || paths.target.back() != &node)) return std::nullopt;
    for (const Node* parent = node.parent; parent != common; parent = parent->parent)
        paths.source.push_back(parent);
    return paths;
}

bool invertLinear(const Linear& value, Linear& result) {
    const double determinant = value.a * value.d - value.b * value.c;
    if (determinant == 0 || !std::isfinite(determinant)) return false;
    result = {value.d / determinant, -value.b / determinant, -value.c / determinant, value.a / determinant};
    return std::isfinite(result.a) && std::isfinite(result.b) && std::isfinite(result.c) && std::isfinite(result.d);
}

Linear appendNodeLinear(const Linear& basis, const Node& node) {
    return composeLinear(basis, node.eulerZ, node.scaleX, node.scaleY, node.skewX, node.skewY);
}

using WidgetBaseline = std::array<double, 4>;

std::optional<WidgetBaseline> decodedWidgetBaseline(const Node& node, const ordered_json& widget) {
    const auto& stored = member(widget, "_descendantBaseline");
    if (stored.is_null()) {
        if (node.widgetDesignBaseline) return *node.widgetDesignBaseline;
        return WidgetBaseline{node.posX, node.posY, node.width, node.height};
    }
    WidgetBaseline baseline{};
    const char* const keys[] = {"x", "y", "width", "height"};
    for (size_t i = 0; i < baseline.size(); ++i) {
        const auto& field = member(stored, keys[i]);
        if (!field.is_number()) return std::nullopt;
        baseline[i] = field.get<double>();
    }
    return baseline;
}

struct WidgetTransform {
    Linear basis;
    double x = 0, y = 0;
};

WidgetTransform widgetPathTransform(const std::vector<const Node*>& path,
                                    const Node* source = nullptr, const WidgetBaseline* baseline = nullptr,
                                    int flags = 0) {
    WidgetTransform transform;
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
        const Node& node = **it;
        const double x = &node == source && baseline && (flags & kHorizontal) ? (*baseline)[0] : node.posX;
        const double y = &node == source && baseline && (flags & kVertical) ? (*baseline)[1] : node.posY;
        transform.x += transform.basis.a * x + transform.basis.c * y;
        transform.y += transform.basis.b * x + transform.basis.d * y;
        transform.basis = appendNodeLinear(transform.basis, node);
    }
    return transform;
}

bool projectedWidgetBounds(const Node& node, const Node& target, const ordered_json& widget,
                           const WidgetCrossPaths& paths, Bounds& out) {
    std::optional<WidgetBaseline> baseline;
    if (isAncestor(&node, &target)) {
        baseline = decodedWidgetBaseline(node, widget);
        if (!baseline || (*baseline)[2] < 0 || (*baseline)[3] < 0 ||
            !std::all_of(baseline->begin(), baseline->end(), [](double value) {
                return std::abs(value) <= std::numeric_limits<float>::max();
            })) return false;
    }
    const auto source = widgetPathTransform(paths.source);
    const auto targetTransform = widgetPathTransform(paths.target, &node, baseline ? &*baseline : nullptr,
                                                      intOr(member(widget, "_alignFlags"), 0));
    Linear inverseSource, inverseTarget;
    if (!invertLinear(source.basis, inverseSource) || !invertLinear(targetTransform.basis, inverseTarget)) return false;

    const double left = -target.anchorX * target.width, bottom = -target.anchorY * target.height;
    double xmin = std::numeric_limits<double>::infinity(), xmax = -xmin;
    double ymin = xmin, ymax = xmax;
    for (int i = 0; i < 4; ++i) {
        const double x = left + ((i & 1) ? target.width : 0.0);
        const double y = bottom + ((i & 2) ? target.height : 0.0);
        const double commonX = targetTransform.basis.a * x + targetTransform.basis.c * y + targetTransform.x - source.x;
        const double commonY = targetTransform.basis.b * x + targetTransform.basis.d * y + targetTransform.y - source.y;
        const double projectedX = inverseSource.a * commonX + inverseSource.c * commonY;
        const double projectedY = inverseSource.b * commonX + inverseSource.d * commonY;
        if (!std::isfinite(projectedX) || !std::isfinite(projectedY)) return false;
        xmin = std::min(xmin, projectedX); xmax = std::max(xmax, projectedX);
        ymin = std::min(ymin, projectedY); ymax = std::max(ymax, projectedY);
    }
    out = {xmin, ymin, xmax - xmin, ymax - ymin};
    return std::isfinite(out.width) && std::isfinite(out.height);
}

unsigned sizeAnchorAxes(const Comp& widget) {
    const ordered_json& data = widget.json();
    return (dxwidget::enabled(data, dxwidget::width) ? kWidth : 0)
        | (dxwidget::enabled(data, dxwidget::height) ? kHeight : 0);
}

bool needsDxWidgetOrder(Node* node, bool includeSizeAnchors = true) {
    if (!node->active) return false;
    const Comp* widget = node->widget();
    if (widget) {
        if (includeSizeAnchors && sizeAnchorAxes(*widget)) return true;
        const auto& data = widget->json();
        if (dxwidget::fullscreen(data, dxwidget::positionType) && widgetPositionAlignFlags(data, true)) return true;
        const auto& reference = member(data, "_target");
        if (!reference.is_null() && widgetPositionAlignFlags(data, true)) {
            const int targetId = refId(reference);
            const Node* parent = node->parent;
            while (parent && (parent->idx != targetId || parent->prefabRoot != node->prefabRoot)) parent = parent->parent;
            if (!parent) return true;
        }
    }
    return std::any_of(node->children.begin(), node->children.end(), [=](Node* child) {
        return needsDxWidgetOrder(child, includeSizeAnchors);
    });
}

struct LayoutAccess {
    unsigned containerRead = 0, containerWrite = 0, childRead = 0, childWrite = 0;
    bool readsDescendants = false;
    unsigned marginCrossSize = 0, marginCrossPosition = 0;
    bool wrapChildren = false;
};

LayoutAccess layoutAccess(Node& node, const Comp& layout) {
    const ordered_json& data = layout.json();
    const int kind = dxlayout::layoutType(data);
    const int resize = intOr(member(data, "_resize"), 0);
    const bool container = resize == 1;
    const bool resizeChildren = resize == 2;
    if (kind == dxlayout::wrap) {
        if (!usesDxWrapLayout(node)) return {};
        return {container ? kWidth : kSize, container ? kHeight : 0, kSize, kPosition, false, 0, 0, true};
    }
    if (kind == 0) {
        return {0, container ? kSize : 0, container ? kPosition | kSize : 0, 0, true};
    }
    const unsigned size = kind == 1 ? kWidth : (kind == 2 ? kHeight : kSize);
    const unsigned position = kind == 1 ? kPositionX : (kind == 2 ? kPositionY : kPosition);
    unsigned containerRead = size;
    if (container) {
        const int startAxis = intOr(firstNonNull(data, "_N$startAxis", "_startAxis"), 0);
        containerRead = kind == 3 ? (startAxis == 0 ? kWidth : kHeight) : 0;
    }
    const unsigned containerWrite = container ? (kind == 3 ? kSize & ~containerRead : size) : 0;
    return {containerRead, containerWrite, resizeChildren ? 0 : size,
            position | (resizeChildren ? size : 0), false,
            kind == 1 ? kHeight : (kind == 2 ? kWidth : 0),
            kind == 1 ? kPositionY : (kind == 2 ? kPositionX : 0)};
}

struct LayoutNode {
    Node* node = nullptr;
    Comp* widget = nullptr;
    Comp* layout = nullptr;
    Node* sizeTarget = nullptr;
    Node* positionTarget = nullptr;
    bool activeInHierarchy = false;
    bool positionEnabled = true;
    bool fullscreenPosition = false, fullscreenSize = false;
    std::optional<WidgetCrossPaths> crossPaths;
    unsigned sizeAxes = 0;
    int flags = 0;
    LayoutAccess access;
    std::array<size_t, 4> tasks{kNoTask, kNoTask, kNoTask, kNoTask};

    size_t task(TaskKind kind) const { return tasks[static_cast<size_t>(kind)]; }
};

unsigned widgetWrites(int flags) {
    const bool stretchX = (flags & (kLeft | kRight)) == (kLeft | kRight);
    const bool stretchY = (flags & (kBottom | kTop)) == (kBottom | kTop);
    return ((flags & kHorizontal) ? kPositionX : 0) | ((flags & kVertical) ? kPositionY : 0)
        | (stretchX ? kWidth : 0) | (stretchY ? kHeight : 0);
}

struct LayoutTask {
    LayoutNode* node;
    TaskKind kind;
    std::vector<size_t> dependencies;
    size_t index = kNoTask;
    size_t low = kNoTask;
    bool onStack = false;
};

// DX 的 WidgetManager 把尺寸跟随、位置挂靠和 Layout 分为有读写依赖的任务。
class SizeAnchorLayout {
public:
    SizeAnchorLayout(Node* root, const Bounds& canvas, std::vector<Diagnostic>* diagnostics,
                     bool includeSizeAnchors = true)
        : root_(root), canvas_(canvas), diagnostics_(diagnostics) {
        collect(root, true);
        for (auto& entry : nodes_) resolveTargets(entry.second);
        for (size_t id = 0; id < tasks_.size(); ++id) addDependencies(id);
        const std::vector<bool> selected = selectTasks(includeSizeAnchors);
        for (size_t id = 0; id < tasks_.size(); ++id) {
            if (selected[id] && tasks_[id].index == kNoTask) orderTask(id);
        }
    }

    const std::set<int>& scheduledWidgets() const { return scheduledWidgets_; }
    const std::set<int>& scheduledLayouts() const { return scheduledLayouts_; }

    void apply() {
        for (const size_t id : ordered_) {
            const LayoutTask& task = tasks_[id];
            if (task.kind == TaskKind::Layout) {
                // 导出器持有 WidgetManager.isAligning，不通过编辑器监听器改写边距。
                applyLayoutComponent(task.node->node, false, true);
            } else if (task.kind == TaskKind::Widget) {
                alignWidget(*task.node);
            } else {
                updateSize(*task.node, task.kind == TaskKind::Width);
            }
        }
        refreshWorldBounds(root_);
    }

private:
    Node* root_;
    Bounds canvas_;
    std::vector<Diagnostic>* diagnostics_;
    std::map<int, LayoutNode> nodes_;
    std::vector<LayoutTask> tasks_;
    std::vector<size_t> stack_;
    std::vector<size_t> ordered_;
    size_t nextIndex_ = 0;
    std::set<std::pair<int, bool>> invalidSizes_;
    std::set<int> invalidCrossBounds_;
    std::set<std::pair<int, bool>> invalidCrossAxes_;
    std::set<int> scheduledWidgets_;
    std::set<int> scheduledLayouts_;

    void report(const LayoutNode& entry, const Comp& component, const char* code,
                const char* property, const std::string& message, ordered_json details) {
        if (diagnostics_ == nullptr) return;
        Diagnostic d("warning", code, "layout", message);
        d.sourceObjectIndex = entry.node->idx;
        d.componentType = component.type;
        d.componentIndex = static_cast<int>(&component - entry.node->comps.data());
        d.sourceComponentIndex = component.sourceIndex;
        d.property = property;
        d.details = std::move(details);
        diagnostics_->push_back(std::move(d));
    }

    void addTask(LayoutNode& node, TaskKind kind) {
        node.tasks[static_cast<size_t>(kind)] = tasks_.size();
        tasks_.push_back({&node, kind, {}});
    }

    void collect(Node* node, bool parentActive) {
        LayoutNode& entry = nodes_[node->idx];
        entry.node = node;
        entry.activeInHierarchy = parentActive && node->active;
        entry.widget = entry.activeInHierarchy ? node->widget() : nullptr;
        if (entry.widget != nullptr) {
            entry.sizeAxes = sizeAnchorAxes(*entry.widget);
            entry.flags = widgetPositionAlignFlags(entry.widget->json(), true);
            if (entry.sizeAxes & kWidth) {
                addTask(entry, TaskKind::Width);
            }
            if (entry.sizeAxes & kHeight) {
                addTask(entry, TaskKind::Height);
            }
            if (entry.flags & (kHorizontal | kVertical)) addTask(entry, TaskKind::Widget);
        }
        for (Node* child : node->children) collect(child, entry.activeInHierarchy);
        if (entry.activeInHierarchy) entry.layout = node->getEnabledComponent("cc.Layout");
        if (entry.layout != nullptr) {
            entry.access = layoutAccess(*node, *entry.layout);
            addTask(entry, TaskKind::Layout);
        }
    }

    Node* lookupTarget(const LayoutNode& entry, const ordered_json& ref) const {
        const auto found = nodes_.find(refId(ref));
        return found == nodes_.end() || found->second.node == entry.node ? nullptr : found->second.node;
    }

    void resolveTargets(LayoutNode& entry) {
        if (entry.widget == nullptr) return;
        const ordered_json& data = entry.widget->json();
        entry.fullscreenPosition = dxwidget::fullscreen(data, dxwidget::positionType);
        entry.fullscreenSize = dxwidget::fullscreen(data, dxwidget::sizeType);
        if (entry.sizeAxes != 0 && !entry.fullscreenSize) {
            const ordered_json& target = member(data, dxwidget::target);
            entry.sizeTarget = lookupTarget(entry, target);
            if (entry.sizeTarget == nullptr && diagnostics_ != nullptr) {
                const char* reason = target.is_null() ? "missing-target"
                    : (refId(target) == entry.node->idx ? "self-target" : "target-unresolved");
                report(entry, *entry.widget, "widget-size-anchor-invalid-target", dxwidget::target,
                       "[Widget] 无法解析尺寸跟随目标: " + entry.node->name,
                       {{"reason", reason}, {"target", target},
                        {"followsWidth", (entry.sizeAxes & kWidth) != 0},
                        {"followsHeight", (entry.sizeAxes & kHeight) != 0}});
            }
        }
        if (entry.fullscreenPosition) return;
        const ordered_json& target = member(data, "_target");
        entry.positionTarget = target.is_null() ? entry.node->parent : lookupTarget(entry, target);
        entry.positionEnabled = target.is_null() || entry.positionTarget != nullptr;
        if (entry.positionTarget && !isAncestor(entry.positionTarget, entry.node)) {
            entry.crossPaths = widgetCrossPaths(*entry.node, *entry.positionTarget);
            entry.positionEnabled = entry.crossPaths.has_value();
            if (entry.positionEnabled && isAncestor(entry.node, entry.positionTarget) &&
                member(data, "_descendantBaseline").is_null() && !entry.node->widgetDesignBaseline) {
                entry.node->widgetDesignBaseline = std::make_shared<const WidgetBaseline>(
                    WidgetBaseline{entry.node->posX, entry.node->posY, entry.node->width, entry.node->height});
            }
        }
    }

    void depend(size_t id, size_t dependency) {
        if (dependency == kNoTask || dependency == id) return;
        auto& deps = tasks_[id].dependencies;
        if (std::find(deps.begin(), deps.end(), dependency) == deps.end()) deps.push_back(dependency);
    }

    void addWriters(size_t id, const Node* node, unsigned fields) {
        if (node == nullptr || fields == 0 || node->prefabRoot != root_->prefabRoot) return;
        const LayoutNode& entry = nodes_.at(node->idx);
        if (entry.activeInHierarchy && entry.widget != nullptr) {
            if (entry.positionEnabled && (widgetWrites(entry.flags) & fields)) {
                depend(id, entry.task(TaskKind::Widget));
            }
            if (fields & kWidth) depend(id, entry.task(TaskKind::Width));
            if (fields & kHeight) depend(id, entry.task(TaskKind::Height));
        }
        if (entry.access.containerWrite & fields) depend(id, entry.task(TaskKind::Layout));
        if (node != root_ && node->parent != nullptr) {
            const LayoutNode& parent = nodes_.at(node->parent->idx);
            const auto& access = parent.access;
            const bool readsFromSameLayout = tasks_[id].node->node->parent == parent.node;
            const bool inlineSize = (fields & kSize) && access.wrapChildren && entry.activeInHierarchy &&
                !readsFromSameLayout && entry.node->wrapLabelMetrics &&
                !entry.node->effectiveText(*entry.node->label()).empty();
            if ((access.childWrite & fields) || inlineSize || ((access.marginCrossPosition & fields) &&
                layoutOwnsCellCrossPosition(*parent.node, *entry.node, access.marginCrossSize == kHeight))) {
                depend(id, parent.task(TaskKind::Layout));
            }
        }
    }

    void addLayoutInputs(size_t id, const LayoutNode& entry) {
        const auto& access = entry.access;
        addWriters(id, entry.node, access.containerRead);
        if (access.childRead == 0 && access.marginCrossSize == 0) return;
        unsigned crossSize = 0;
        std::vector<Node*> children = entry.node->children;
        for (size_t i = 0; i < children.size(); ++i) {
            Node* child = children[i];
            if (!child->active) continue;
            unsigned childRead = access.childRead;
            if (access.marginCrossSize && layoutOwnsCellCrossPosition(*entry.node, *child, access.marginCrossSize == kHeight)) {
                crossSize = access.marginCrossSize;
                childRead |= crossSize;
            }
            addWriters(id, child, childRead);
            if (access.readsDescendants) {
                children.insert(children.end(), child->children.begin(), child->children.end());
            }
        }
        addWriters(id, entry.node, crossSize);
    }

    void addCrossInputs(size_t id, const LayoutNode& entry, unsigned outputs) {
        const auto& paths = *entry.crossPaths;
        Linear commonToSource;
        if (!invertLinear(widgetPathTransform(paths.source).basis, commonToSource)) return;

        const auto mapFields = [&](const Linear& l, unsigned x, unsigned y) {
            unsigned fields = 0;
            // 同 WidgetManager.getProjectedInputFields 的零系数判定。
            if (outputs & kPositionX) fields |= (std::abs(l.a) > 1e-7 ? x : 0) | (std::abs(l.c) > 1e-7 ? y : 0);
            if (outputs & kPositionY) fields |= (std::abs(l.b) > 1e-7 ? x : 0) | (std::abs(l.d) > 1e-7 ? y : 0);
            return fields;
        };
        const auto addPath = [&](const std::vector<const Node*>& path) {
            Linear transform = commonToSource;
            for (auto it = path.rbegin(); it != path.rend(); ++it) {
                const Node* node = *it;
                if (node != entry.node) addWriters(id, node, mapFields(transform, kPositionX, kPositionY));
                transform = appendNodeLinear(transform, *node);
            }
            return transform;
        };
        const Linear targetToSource = addPath(paths.target);
        addPath(paths.source);
        addWriters(id, entry.positionTarget, mapFields(targetToSource, kWidth, kHeight));
    }

    void addDependencies(size_t id) {
        const LayoutTask& task = tasks_[id];
        const LayoutNode& entry = *task.node;
        if (task.kind == TaskKind::Layout) {
            addLayoutInputs(id, entry);
            return;
        }
        const bool isSize = task.kind == TaskKind::Width || task.kind == TaskKind::Height;
        if (isSize ? entry.fullscreenSize : entry.fullscreenPosition) {
            for (auto* parent = entry.node->parent; parent; parent = parent->parent)
                addWriters(id, parent, kPosition);
        }
        if (isSize) {
            const unsigned axis = task.kind == TaskKind::Width ? kWidth : kHeight;
            addWriters(id, entry.sizeTarget, axis);
            if (entry.access.containerWrite & axis) depend(id, entry.task(TaskKind::Layout));
            if (entry.node != root_ && entry.node->parent != nullptr) {
                const LayoutNode& parent = nodes_.at(entry.node->parent->idx);
                if (parent.access.childWrite & axis) depend(id, parent.task(TaskKind::Layout));
            }
            return;
        }
        if (!entry.positionEnabled) return;
        const unsigned outputs = widgetWrites(entry.flags);
        unsigned ownInputs = 0;
        if ((outputs & kPositionX) && !(outputs & kWidth)) ownInputs |= kWidth;
        if ((outputs & kPositionY) && !(outputs & kHeight)) ownInputs |= kHeight;
        addWriters(id, entry.node, ownInputs);

        const Node* target = entry.positionTarget;
        if (target == nullptr || target->prefabRoot != root_->prefabRoot) return;
        const LayoutNode& targetEntry = nodes_.at(target->idx);
        if (targetEntry.activeInHierarchy && targetEntry.positionTarget == entry.node) {
            depend(id, targetEntry.task(TaskKind::Widget));
        }
        if (isAncestor(target, entry.node)) {
            const unsigned dimensions = ((outputs & kPositionX) ? kWidth : 0)
                | ((outputs & kPositionY) ? kHeight : 0);
            addWriters(id, target, dimensions);
            for (Node* parent = entry.node->parent; parent != target; parent = parent->parent) {
                addWriters(id, parent, kPosition);
            }
        } else if (entry.crossPaths) {
            addCrossInputs(id, entry, outputs);
        }
    }

    std::vector<bool> selectTasks(bool includeSizeAnchors) {
        std::vector<std::vector<size_t>> consumers(tasks_.size());
        std::vector<bool> selected(tasks_.size(), false);
        std::vector<size_t> pending;
        auto select = [&](size_t id) {
            if (selected[id]) return;
            selected[id] = true;
            pending.push_back(id);
        };
        for (size_t id = 0; id < tasks_.size(); ++id) {
            const LayoutTask& task = tasks_[id];
            for (size_t dependency : task.dependencies) consumers[dependency].push_back(id);
            if (includeSizeAnchors && task.kind != TaskKind::Layout && task.node->sizeAxes != 0) select(id);
            if (task.kind == TaskKind::Widget && (task.node->fullscreenPosition || task.node->crossPaths || !task.node->positionEnabled)) select(id);
        }
        // 先收集跨节点挂靠、尺寸跟随及其写入的消费者。额外的前置任务只是读入，
        // 不能沿前置任务继续扩大消费者范围，否则会纳入共用祖先的无关分支。
        for (size_t i = 0; i < pending.size(); ++i) {
            for (size_t consumer : consumers[pending[i]]) select(consumer);
        }
        for (size_t i = 0; i < pending.size(); ++i) {
            for (size_t prerequisite : tasks_[pending[i]].dependencies) select(prerequisite);
        }
        for (size_t id : pending) {
            const LayoutTask& task = tasks_[id];
            const LayoutNode& entry = *task.node;
            if (task.kind == TaskKind::Layout) scheduledLayouts_.insert(entry.node->idx);
            if (task.kind != TaskKind::Widget) continue;
            scheduledWidgets_.insert(entry.node->idx);
            if (!entry.positionEnabled && diagnostics_ != nullptr) {
                report(entry, *entry.widget, "widget-invalid-target", "_target",
                       "[Widget] 无法解析位置挂靠目标: " + entry.node->name,
                       {{"target", member(entry.widget->json(), "_target")}});
            }
        }
        return selected;
    }

    void orderTask(size_t id) {
        LayoutTask& task = tasks_[id];
        task.index = task.low = nextIndex_++;
        task.onStack = true;
        stack_.push_back(id);
        for (size_t dependencyId : task.dependencies) {
            LayoutTask& prerequisite = tasks_[dependencyId];
            if (prerequisite.index == kNoTask) {
                orderTask(dependencyId);
                task.low = std::min(task.low, prerequisite.low);
            } else if (prerequisite.onStack) {
                task.low = std::min(task.low, prerequisite.index);
            }
        }
        if (task.index != task.low) return;
        std::vector<size_t> group;
        while (true) {
            const size_t member = stack_.back();
            stack_.pop_back();
            tasks_[member].onStack = false;
            group.push_back(member);
            if (member == id) break;
        }
        if (group.size() == 1) {
            ordered_.push_back(id);
        } else if (diagnostics_ != nullptr) {
            ordered_json nodes = ordered_json::array();
            for (size_t member : group) nodes.push_back(tasks_[member].node->node->idx);
            for (size_t member : group) {
                const LayoutTask& cycle = tasks_[member];
                const bool layout = cycle.kind == TaskKind::Layout;
                const char* field = cycle.kind == TaskKind::Width ? dxwidget::width
                    : (cycle.kind == TaskKind::Height ? dxwidget::height
                       : (layout ? "layoutType" : "_alignFlags"));
                report(*cycle.node, *(layout ? cycle.node->layout : cycle.node->widget),
                       "widget-size-anchor-cycle", field,
                       "[Widget] 布局依赖成环: " + cycle.node->node->name,
                       {{"sourceObjectIndices", nodes}, {"field", field}});
            }
        }
    }

    void refreshPath(Node* node) {
        if (node == root_) {
            updateWorldBounds(node);
        } else {
            refreshPath(node->parent);
            updateChildWorld(node->parent, node);
        }
    }

    void alignWidget(const LayoutNode& entry) {
        if (!entry.positionEnabled) return;
        Node* node = entry.node;
        Node* target = entry.positionTarget;
        if (entry.fullscreenPosition || entry.crossPaths) {
            alignCrossWidget(entry);
        } else if (node->parent != nullptr && target != nullptr) {
            alignWidgetInParentSpace(node, target, *entry.widget, entry.flags);
        } else {
            refreshPath(node);
            applyWidgetWithFlags(node, canvas_, nullptr, *entry.widget, entry.flags);
        }
    }

    void alignCrossWidget(const LayoutNode& entry) {
        Node* node = entry.node;
        const Comp& widget = *entry.widget;
        const auto& data = widget.json();
        Bounds bounds;
        double unitsX = 1, unitsY = 1;
        const bool valid = entry.fullscreenPosition ? dxWidgetFullscreenBounds(*node, bounds, unitsX, unitsY)
            : projectedWidgetBounds(*node, *entry.positionTarget, data, *entry.crossPaths, bounds);
        if (!valid) {
            if (diagnostics_ != nullptr && invalidCrossBounds_.insert(node->idx).second) {
                report(entry, widget, "widget-cross-target-invalid-bounds", "_target",
                       "[Widget] 跨节点挂靠的目标外框无效: " + node->name,
                       {{"targetSourceObjectIndex", entry.positionTarget ? entry.positionTarget->idx : -1}});
            }
            return;
        }

        const auto alignAxis = [&](bool horizontal, int lowFlag, int highFlag, int centerFlag,
                                   double min, double span, double anchor, double scale,
                                   double& position, double& size,
                                   double lowMargin, double highMargin, double centerMargin) {
            const int edges = lowFlag | highFlag;
            if ((entry.flags & (edges | centerFlag)) == 0) return;
            const double low = min + lowMargin, high = min + span - highMargin;
            const double scaleMagnitude = std::abs(scale);
            if (scale < 0) anchor = 1 - anchor;
            const bool stretch = (entry.flags & edges) == edges;
            double newPosition = position, newSize = size;
            if (stretch) {
                newSize = (scaleMagnitude > 0 && high >= low) ? (high - low) / scaleMagnitude
                                                             : std::numeric_limits<double>::quiet_NaN();
                newPosition = low + anchor * (high - low);
            } else if (entry.flags & centerFlag) {
                newPosition = min + span * 0.5 + (anchor - 0.5) * size * scaleMagnitude + centerMargin;
            } else if (entry.flags & lowFlag) {
                newPosition = low + anchor * size * scaleMagnitude;
            } else {
                newPosition = high + (anchor - 1) * size * scaleMagnitude;
            }
            if (!std::isfinite(newPosition) || !std::isfinite(newSize)) {
                if (diagnostics_ != nullptr && invalidCrossAxes_.emplace(node->idx, horizontal).second) {
                    report(entry, widget, "widget-cross-target-invalid-axis", "_alignFlags",
                           "[Widget] 跨节点挂靠无法求解: " + node->name,
                           {{"axis", horizontal ? "horizontal" : "vertical"}});
                }
                return;
            }
            const char* axis = horizontal ? "x" : "y";
            traceLayoutWrite(node->idx, axis, "widget", "cc.Widget", widget.sourceIndex,
                             "_alignFlags", position, newPosition);
            position = newPosition;
            if (stretch) {
                traceLayoutWrite(node->idx, horizontal ? "width" : "height", "widget", "cc.Widget",
                                 widget.sourceIndex, "_alignFlags", size, newSize);
                size = newSize;
            }
            if (!node->parent) {
                if (horizontal) node->worldAnchorX = canvas_.left + canvas_.width * 0.5 + position;
                else node->worldAnchorY = canvas_.bottom + canvas_.height * 0.5 + position;
            }
        };
        const auto margin = [&](const char* key, const char* absolute, double span, double units) {
            const bool isAbsolute = alignFlag(data, absolute, true);
            return resolveWidgetOffset(numOr(member(data, key), 0), isAbsolute, span) / (isAbsolute ? units : 1);
        };
        alignAxis(true, kLeft, kRight, kHCenter, bounds.left, bounds.width, node->anchorX,
                  node->scaleX, node->posX, node->width,
                  margin("_left", "_isAbsLeft", bounds.width, unitsX), margin("_right", "_isAbsRight", bounds.width, unitsX),
                  margin("_horizontalCenter", "_isAbsHorizontalCenter", bounds.width, unitsX));
        alignAxis(false, kBottom, kTop, kVCenter, bounds.bottom, bounds.height, node->anchorY,
                  node->scaleY, node->posY, node->height,
                  margin("_bottom", "_isAbsBottom", bounds.height, unitsY), margin("_top", "_isAbsTop", bounds.height, unitsY),
                  margin("_verticalCenter", "_isAbsVerticalCenter", bounds.height, unitsY));
        refreshPath(node);
    }

    void updateSize(LayoutNode& entry, bool width) {
        if (!entry.fullscreenSize && entry.sizeTarget == nullptr) return;
        const char* field = width ? dxwidget::widthOffset : dxwidget::heightOffset;
        const ordered_json& value = member(entry.widget->json(), field);
        const double offset = numOr(value, 0.0);
        double size;
        if (entry.fullscreenSize) {
            Bounds bounds;
            double unitsX, unitsY;
            const double scale = std::abs(width ? entry.node->scaleX : entry.node->scaleY);
            if (!(scale > 0) || !dxWidgetFullscreenBounds(*entry.node, bounds, unitsX, unitsY)) return;
            size = ((width ? bounds.width : bounds.height) + offset / (width ? unitsX : unitsY)) / scale;
        } else size = (width ? entry.sizeTarget->width : entry.sizeTarget->height) + offset;
        if ((!value.is_null() && !value.is_number()) || !std::isfinite(size)) {
            if (diagnostics_ != nullptr && invalidSizes_.emplace(entry.node->idx, width).second) {
                report(entry, *entry.widget, "widget-size-anchor-invalid-size", field,
                       "[Widget] 尺寸跟随无法计算有限数值: " + entry.node->name,
                       {{"targetSourceObjectIndex", entry.sizeTarget ? entry.sizeTarget->idx : -1}, {"offset", value}});
            }
            return;
        }
        double& destination = width ? entry.node->width : entry.node->height;
        const double updated = std::max(0.0, size);
        traceLayoutWrite(entry.node->idx, width ? "width" : "height", "widget-size-anchor",
                         "cc.Widget", entry.widget->sourceIndex, field, destination, updated);
        destination = updated;
    }
};

} // namespace

bool usesDxFullscreen(Node* node) {
    if (!node || !node->active) return false;
    if (const Comp* widget = node->widget()) {
        const auto& data = widget->json();
        if (dxwidget::fullscreen(data, dxwidget::positionType) ||
            (dxwidget::fullscreen(data, dxwidget::sizeType) && sizeAnchorAxes(*widget))) return true;
    }
    return std::any_of(node->children.begin(), node->children.end(), usesDxFullscreen);
}

bool dxWidgetFullscreenBounds(const Node& node, Bounds& out, double& unitsX, double& unitsY) {
    std::vector<const Node*> parents;
    const Node* canvas = nullptr;
    for (const Node* current = &node; current; current = current->parent) {
        if (current != &node) parents.push_back(current);
        if (std::any_of(current->comps.begin(), current->comps.end(), [](const Comp& c) {
            return c.type == "cc.Canvas" && c.enabled();
        })) canvas = current;
    }
    const auto transform = widgetPathTransform(parents);
    Linear inverse;
    if (!invertLinear(transform.basis, inverse)) return false;
    unitsX = std::hypot(transform.basis.a, transform.basis.b);
    unitsY = std::hypot(transform.basis.c, transform.basis.d);
    // In prefab mode Creator measures from the design frame's lower-left corner.
    double left = 0, bottom = 0;
    if (canvas) {
        std::vector<const Node*> path;
        for (auto* current = canvas; current; current = current->parent) path.push_back(current);
        const auto center = widgetPathTransform(path);
        left = center.x - dxDesignWidth * 0.5;
        bottom = center.y - dxDesignHeight * 0.5;
    }
    const double x = left + dxDesignWidth * 0.5 - transform.x, y = bottom + dxDesignHeight * 0.5 - transform.y;
    const double w = std::abs(inverse.a) * dxDesignWidth + std::abs(inverse.c) * dxDesignHeight;
    const double h = std::abs(inverse.b) * dxDesignWidth + std::abs(inverse.d) * dxDesignHeight;
    out = {inverse.a * x + inverse.c * y - w / 2, inverse.b * x + inverse.d * y - h / 2, w, h};
    return std::isfinite(out.left) && std::isfinite(out.bottom) && std::isfinite(w) && std::isfinite(h);
}

bool dxWidgetProjectedTargetBounds(const Node& node, const Node& target, const ordered_json& widget, Bounds& out) {
    const auto paths = widgetCrossPaths(node, target);
    return paths && projectedWidgetBounds(node, target, widget, *paths, out);
}

namespace {

void accumulateUnion(Node* node, bool& any, double& minX, double& minY, double& maxX, double& maxY) {
    if (!node->active) return;   // 引擎语义：inactive 连同子树一起隐藏
    if (node->absWidth > 0.0 && node->absHeight > 0.0) {
        const double right = node->absLeft + node->absWidth;
        const double top = node->absBottom + node->absHeight;
        if (!any) {
            minX = node->absLeft;
            maxX = right;
            minY = node->absBottom;
            maxY = top;
            any = true;
        } else {
            minX = std::min(minX, node->absLeft);
            maxX = std::max(maxX, right);
            minY = std::min(minY, node->absBottom);
            maxY = std::max(maxY, top);
        }
    }
    for (Node* child : node->children) accumulateUnion(child, any, minX, minY, maxX, maxY);
}

} // namespace

bool treeBoundsUnion(Node* root, Bounds& out) {
    if (root == nullptr) return false;
    bool any = false;
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    accumulateUnion(root, any, minX, minY, maxX, maxY);
    if (!any) return false;
    out.left = minX;
    out.bottom = minY;
    out.width = maxX - minX;
    out.height = maxY - minY;
    return true;
}

void translateTree(Node* root, double dx, double dy) {
    if (root == nullptr || (dx == 0.0 && dy == 0.0)) return;
    root->worldAnchorX += dx;
    root->worldAnchorY += dy;
    root->posX += dx;
    root->posY += dy;
    updateWorldBounds(root);
    layoutChildren(root, false);
}

// Ordinary widgets keep their existing traversal unless their fields participate
// in cross-node alignment or size following.
static void runLayoutPasses(Node* root, const Bounds& canvas, const std::function<void(Node*)>& textMeasure,
                            SizeAnchorLayout* anchors, bool alignRootAfterText, bool dxProject) {
    const auto* widgets = anchors ? &anchors->scheduledWidgets() : nullptr;
    const auto* layouts = anchors ? &anchors->scheduledLayouts() : nullptr;
    const auto alignRoot = [&] {
        if (!widgets || !widgets->count(root->idx)) applyWidgetToNode(root, canvas);
    };
    alignRoot();
    for (int pass = 0; pass < 2; ++pass) {
        layoutChildrenExcept(root, true, widgets);
        if (anchors) anchors->apply();
        if (textMeasure) {
            textMeasure(root);
            updateWorldBounds(root);
            if (alignRootAfterText) alignRoot();
            layoutChildrenExcept(root, true, widgets);
            if (anchors) anchors->apply();
        }
        refreshLayoutComponents(root, layouts, dxProject);
        refreshWorldBounds(root);
    }
}

bool refreshDxWidgetDependencies(Node* root, const Bounds& canvas, bool includeSizeAnchors) {
    if (!needsDxWidgetOrder(root, includeSizeAnchors)) return false;
    SizeAnchorLayout(root, canvas, nullptr, includeSizeAnchors).apply();
    return true;
}

Bounds computeLayout(Node* root, double canvasW, double canvasH, bool cocosCanvas,
                     const std::function<void(Node*)>& textMeasure, bool centerContentByBounds,
                     const PreviewPlacement* placement, bool dxProject,
                     std::vector<Diagnostic>* diagnostics, const std::function<void()>& finishGeometry) {
    root->worldScaleX = root->scaleX;
    root->worldScaleY = root->scaleY;
    root->worldRotationZ = root->eulerZ;
    const Linear rootLinear = composeLinear(
        Linear{1.0, 0.0, 0.0, 1.0}, root->eulerZ, root->scaleX, root->scaleY,
        root->skewX, root->skewY);
    root->linA = rootLinear.a; root->linB = rootLinear.b;
    root->linC = rootLinear.c; root->linD = rootLinear.d;
    root->hasLinear = true;

    const bool rootPosition = placement ? placement->rootPosition : cocosCanvas;
    root->worldAnchorX = canvasW * 0.5 + (rootPosition ? root->posX : 0.0);
    root->worldAnchorY = canvasH * 0.5 + (rootPosition ? root->posY : 0.0);
    updateWorldBounds(root);
    Bounds canvas{0.0, 0.0, canvasW, canvasH};
    std::optional<SizeAnchorLayout> anchors;
    if (dxProject && needsDxWidgetOrder(root)) anchors.emplace(root, canvas, diagnostics);
    runLayoutPasses(root, canvas, textMeasure, anchors ? &*anchors : nullptr, true, dxProject);

    if (anchors && finishGeometry) {
        finishGeometry();
        anchors->apply();
    }
    const double beforePlacementX = root->worldAnchorX;
    const double beforePlacementY = root->worldAnchorY;

    // 预览专用居中：必须放在全部布局之后。根节点自身可能带 cc.Widget 的 left/right/top/bottom，
    // Widget 会把它贴到画布边上——若按「根节点自身包围盒」居中，
    // 结果立刻被覆盖（例：WidgetPartnerListCell 被钉在画布右下角）。改成在全布局跑完后，用整棵树
    // 的联合包围盒把内容整体平移，既绕开这个覆盖，也顺带把外溢的子节点一并算进居中范围。
    //
    // 仅在该轴上「内容比画布小」时才平移：这个开关的用途是让画布框住的小控件（列表面板 cell 等）
    // 居中可见；整屏面板的根节点本就等于画布大小，只是有动画节点向外溢出（例：PanelLeftBag 的
    // 根节点正好 1600×900、联合包围盒 2110×1100），此时画布本身就是取景框，平移只会把可见的
    // 那一部分推出画布。
    if (dxProject && usesDxFullscreen(root) && !root->getEnabledComponent("cc.Canvas")) {
        // The prefab design frame starts at scene (0,0). Move the viewport origin
        // without changing the authored local transform used by Widget projection.
        root->worldAnchorX = root->posX + (canvasW - dxDesignWidth) * 0.5 + (placement ? placement->x : 0);
        root->worldAnchorY = root->posY + (canvasH - dxDesignHeight) * 0.5 + (placement ? placement->y : 0);
        refreshWorldBounds(root);
    } else if (placement) {
        translateTree(root, placement->x, placement->y);
    } else if (centerContentByBounds) {
        // renderer._build_viewport 的 _root_matches_canvas_size 分支：根节点自身尺寸等于画布尺寸
        // 时，参考实现把视口偏移取成 -abs_left/-abs_bottom，等价于把根节点包围盒对到画布原点。
        // 根节点被自身 cc.Widget 摆到画布外时（例：PanelActivityCalendar 的 _left=1784.956 /
        // _top=1844.859 把整块 1600×900 面板推到 x∈[1784.956,3384.956]），下面的联合包围盒居中
        // 判断不成立（包围盒正好等于画布大小），旧实现会一个像素都不落图、预览全透明。
        // 这里必须用根节点自身包围盒而非联合包围盒：参考实现该分支只看根节点，动画子节点外溢
        // 不影响是否对齐。
        if (std::fabs(root->absWidth - canvasW) <= 2.0
            && std::fabs(root->absHeight - canvasH) <= 2.0) {
            translateTree(root, -root->absLeft, -root->absBottom);
        } else {
            Bounds ub;
            if (treeBoundsUnion(root, ub)) {
                double dx = 0.0;
                double dy = 0.0;
                if (ub.width < canvasW) dx = canvasW * 0.5 - (ub.left + ub.width * 0.5);
                if (ub.height < canvasH) dy = canvasH * 0.5 - (ub.bottom + ub.height * 0.5);
                translateTree(root, dx, dy);
            }
        }
    }
    canvas.left += root->worldAnchorX - beforePlacementX;
    canvas.bottom += root->worldAnchorY - beforePlacementY;
    if (!anchors && finishGeometry) finishGeometry();
    return canvas;
}

void refreshWorldBounds(Node* root) {
    updateWorldBounds(root);
    layoutChildren(root, false);
}

void layoutDynamicRoot(Node* root, Node* parent, const std::function<void(Node*)>& textMeasure,
                       bool dxProject, DynamicRootOrigin origin, const std::function<void()>& finishGeometry) {
    root->parent = parent;
    // AddPrefab 和对象池会清零局部坐标。原生 ScrollView 的内容原点在左下角。
    root->posX = 0.0;
    root->posY = 0.0;
    root->posZ = 0.0;
    if (origin == DynamicRootOrigin::ScrollContent) {
        root->posX = -parent->anchorX * parent->width;
        root->posY = -parent->anchorY * parent->height;
    } else if (origin == DynamicRootOrigin::ListPreview) {
        // UIScrollList 在运行时另建内容节点，预览以列表左上角展示样例。
        root->posX = -parent->anchorX * parent->width + root->anchorX * root->width * root->scaleX;
        root->posY = (1.0 - parent->anchorY) * parent->height
            - (1.0 - root->anchorY) * root->height * root->scaleY;
    }
    updateChildWorld(parent, root);

    const Bounds parentBounds{parent->absLeft, parent->absBottom, parent->absWidth, parent->absHeight};
    std::optional<SizeAnchorLayout> anchors;
    if (dxProject && needsDxWidgetOrder(root)) anchors.emplace(root, parentBounds, nullptr);
    runLayoutPasses(root, parentBounds, textMeasure, anchors ? &*anchors : nullptr, false, dxProject);
    if (finishGeometry) {
        finishGeometry();
        if (anchors) anchors->apply();
    }
}

static bool reflowDynamicHosts(Node* node, const std::set<Node*>& scrollContents, bool dxProject, bool& reflowed) {
    if (!node->active) return false;
    bool childResized = false;
    for (Node* child : node->children) {
        if (reflowDynamicHosts(child, scrollContents, dxProject, reflowed)) childResized = true;
    }
    if ((!childResized && node->dynamicChildren.empty()) || !node->getEnabledComponent("cc.Layout")) return false;

    const double width = node->width, height = node->height;
    const double anchorX = node->anchorX, anchorY = node->anchorY;
    applyDynamicHostLayout(node, dxProject);
    reflowed = true;
    if (scrollContents.count(node)) {
        // 内容大小变化时维持当前预览的滚动起点。
        const double dx = node->anchorX * node->width - anchorX * width;
        const double dy = (1.0 - anchorY) * height - (1.0 - node->anchorY) * node->height;
        const Linear local = localLinear(node->eulerZ, node->scaleX, node->scaleY,
                                         node->skewX, node->skewY);
        node->posX += local.a * dx + local.c * dy;
        node->posY += local.b * dx + local.d * dy;
    }
    return node->width != width || node->height != height || node->anchorX != anchorX || node->anchorY != anchorY;
}

void refreshDynamicHostLayouts(Node* root, const std::set<Node*>& scrollContents, bool dxProject) {
    bool reflowed = false;
    reflowDynamicHosts(root, scrollContents, dxProject, reflowed);
    if (!reflowed) return;

    refreshWorldBounds(root);
    std::vector<Node*> pending{root};
    while (!pending.empty()) {
        Node* host = pending.back();
        pending.pop_back();
        pending.insert(pending.end(), host->children.begin(), host->children.end());
        for (const DynamicChild& child : host->dynamicChildren) {
            if (!child.node) continue;
            const double oldWidth = child.node->worldRenderWidth;
            const double oldHeight = child.node->worldRenderHeight;
            updateChildWorld(host, child.node);
            // 宿主已经决定动态根的位置，子节点仍需适配排版后的根尺寸。
            layoutChildren(child.node, oldWidth != child.node->worldRenderWidth || oldHeight != child.node->worldRenderHeight);
        }
    }
}

} // namespace pr
