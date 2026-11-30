// layout_world.cpp — 世界变换与 Widget 对齐（对应 layout_engine.py）
#include "layout_world.h"
#include "math_match.h"
#include "json_util.h"
#include "layout_component.h"
#include "layout_trace.h"

#include <cctype>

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

Node* widgetTargetNode(Node* node) {
    Comp* wc = node->widget();
    if (wc == nullptr) return nullptr;
    const int targetId = refId(member(wc->json(), "_target"));
    if (targetId >= 0 && node->parent != nullptr && node->prefabRoot != nullptr) {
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

bool alignWidgetInParentSpace(Node* node, Node* target) {
    Node* parent = node->parent;
    if (parent == nullptr) return false;
    // 只组合父级到目标之间的平移与缩放
    std::vector<Node*> chain;
    for (Node* current = parent; current != target; current = current->parent) {
        if (current == nullptr) return false;
        chain.push_back(current);
    }

    ordered_json& data = *node->widget()->data;
    const int flags = intOr(member(data, "_alignFlags"), 0);
    for (int axis = 0; axis < 2; axis++) {
        const bool isX = axis == 0;
        const int lowFlag = isX ? kLeft : kBottom;
        const int highFlag = isX ? kRight : kTop;
        const int centerFlag = isX ? kHCenter : kVCenter;
        if ((flags & (lowFlag | highFlag | centerFlag)) == 0) continue;

        double translation = 0.0;
        double scale = 1.0;
        for (Node* ancestor : chain) {
            const double ancestorScale = isX ? ancestor->effectiveScaleX() : ancestor->effectiveScaleY();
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
        const double ownScale = isX ? node->effectiveScaleX() : node->effectiveScaleY();
        double anchor = isX ? node->anchorX : node->anchorY;
        if (ownScale < 0) anchor = 1.0 - anchor;
        double extent = (isX ? node->width : node->height) * std::fabs(ownScale);
        double position;
        if ((flags & lowFlag) != 0 && (flags & highFlag) != 0) {
            extent = high - low;
            if (ownScale != 0.0) {
                const int widgetIndex = node->widget() != nullptr ? node->widget()->sourceIndex : -1;
                if (isX) {
                    traceLayoutWrite(node->idx, "width", "widget", "cc.Widget", widgetIndex,
                                     "_alignFlags", node->width, extent / std::fabs(ownScale));
                    node->width = extent / std::fabs(ownScale);
                } else {
                    traceLayoutWrite(node->idx, "height", "widget", "cc.Widget", widgetIndex,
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
                             node->widget() != nullptr ? node->widget()->sourceIndex : -1,
                             "_alignFlags", node->posX, position);
            node->posX = position;
        } else {
            traceLayoutWrite(node->idx, "y", "widget", "cc.Widget",
                             node->widget() != nullptr ? node->widget()->sourceIndex : -1,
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

bool applyWidgetToNode(Node* node, const Bounds& target) {
    Comp* widget = node->widget();
    if (widget == nullptr) return false;
    Node* targetNode = widgetTargetNode(node);
    if (node->parent != nullptr && targetNode != nullptr) {
        if (alignWidgetInParentSpace(node, targetNode)) return true;
    }

    ordered_json& data = *widget->data;
    const int flags = intOr(member(data, "_alignFlags"), 0);
    const double tpLeft = target.left;
    const double tpBottom = target.bottom;
    const double tpWidth = target.width;
    const double tpHeight = target.height;
    const double tpRight = tpLeft + tpWidth;
    const double tpTop = tpBottom + tpHeight;
    const double tpCx = tpLeft + tpWidth / 2.0;
    const double tpCy = tpBottom + tpHeight / 2.0;

    double targetScaleX = 1.0, targetScaleY = 1.0;
    widgetTargetScale(node, targetScaleX, targetScaleY);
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
        traceLayoutWrite(node->idx, "width", "widget", "cc.Widget", widget->sourceIndex,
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
        traceLayoutWrite(node->idx, "height", "widget", "cc.Widget", widget->sourceIndex,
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
            traceLayoutWrite(node->idx, "x", "widget", "cc.Widget", widget->sourceIndex,
                             "_alignFlags", node->posX, dx / psx);
            node->posX = dx / psx;
        }
        if (std::fabs(psy) > 1e-8) {
            traceLayoutWrite(node->idx, "y", "widget", "cc.Widget", widget->sourceIndex,
                             "_alignFlags", node->posY, dy / psy);
            node->posY = dy / psy;
        }
    } else {
        // 根节点的虚拟父级是导出 host：恒等变换、锚点在目标中心
        traceLayoutWrite(node->idx, "x", "widget", "cc.Widget", widget->sourceIndex,
                         "_alignFlags", node->posX, node->worldAnchorX - tpCx);
        traceLayoutWrite(node->idx, "y", "widget", "cc.Widget", widget->sourceIndex,
                         "_alignFlags", node->posY, node->worldAnchorY - tpCy);
        node->posX = node->worldAnchorX - tpCx;
        node->posY = node->worldAnchorY - tpCy;
    }
    return true;
}

void layoutChildren(Node* parent, bool applyWidgets) {
    const double parentWsX = parent->worldScaleX;
    const double parentWsY = parent->worldScaleY;
    const double parentRotZ = parent->worldRotationZ;
    const double parentAnchorWorldX = parent->worldAnchorX;
    const double parentAnchorWorldY = parent->worldAnchorY;

    for (Node* child : parent->children) {
        const Linear parentLinear{parent->linA, parent->linB, parent->linC, parent->linD};
        child->worldScaleX = parentWsX * child->effectiveScaleX();
        child->worldScaleY = parentWsY * child->effectiveScaleY();
        child->worldRotationZ = parentRotZ + child->eulerZ;
        const Linear linear = composeLinear(parentLinear, child->eulerZ, child->effectiveScaleX(),
                                            child->effectiveScaleY(), child->skewX, child->skewY);
        child->linA = linear.a; child->linB = linear.b;
        child->linC = linear.c; child->linD = linear.d;
        child->hasLinear = true;

        // 父线性变换（旋转/缩放/镜像/skew）作用于局部偏移
        const double offsetX = parentLinear.a * child->posX + parentLinear.c * child->posY;
        const double offsetY = parentLinear.b * child->posX + parentLinear.d * child->posY;
        child->worldAnchorX = parentAnchorWorldX + offsetX;
        child->worldAnchorY = parentAnchorWorldY + offsetY;

        updateWorldBounds(child);

        Bounds tgt;
        if (applyWidgets && widgetTargetBounds(child, tgt)) {
            applyWidgetToNode(child, tgt);
        }

        layoutChildren(child, applyWidgets);
    }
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

void computeLayout(Node* root, double canvasW, double canvasH, bool cocosCanvas,
                   const std::function<void(Node*)>& textMeasure, bool centerContentByBounds,
                   const PreviewPlacement* placement) {
    root->worldScaleX = root->effectiveScaleX();
    root->worldScaleY = root->effectiveScaleY();
    root->worldRotationZ = root->eulerZ;
    const Linear rootLinear = composeLinear(
        Linear{1.0, 0.0, 0.0, 1.0}, root->eulerZ, root->effectiveScaleX(), root->effectiveScaleY(),
        root->skewX, root->skewY);
    root->linA = rootLinear.a; root->linB = rootLinear.b;
    root->linC = rootLinear.c; root->linD = rootLinear.d;
    root->hasLinear = true;

    const bool rootPosition = placement ? placement->rootPosition : cocosCanvas;
    root->worldAnchorX = canvasW * 0.5 + (rootPosition ? root->posX : 0.0);
    root->worldAnchorY = canvasH * 0.5 + (rootPosition ? root->posY : 0.0);
    updateWorldBounds(root);
    applyWidgetToNode(root, Bounds{0.0, 0.0, canvasW, canvasH});

    const Bounds canvasBounds{0.0, 0.0, canvasW, canvasH};
    for (int pass = 0; pass < 2; pass++) {
        layoutChildren(root, true);
        if (textMeasure) {
            textMeasure(root);
            updateWorldBounds(root);
            applyWidgetToNode(root, canvasBounds);
            layoutChildren(root, true);
        }
        refreshLayoutComponents(root);
        updateWorldBounds(root);
        layoutChildren(root, false);
    }

    // 预览专用居中：必须放在全部布局之后。根节点自身可能带 cc.Widget 的 left/right/top/bottom，
    // 上面第 456/464 行的 applyWidgetToNode 会把它贴到画布边上——若按「根节点自身包围盒」居中，
    // 结果立刻被覆盖（例：WidgetPartnerListCell 被钉在画布右下角）。改成在全布局跑完后，用整棵树
    // 的联合包围盒把内容整体平移，既绕开这个覆盖，也顺带把外溢的子节点一并算进居中范围。
    //
    // 仅在该轴上「内容比画布小」时才平移：这个开关的用途是让画布框住的小控件（列表面板 cell 等）
    // 居中可见；整屏面板的根节点本就等于画布大小，只是有动画节点向外溢出（例：PanelLeftBag 的
    // 根节点正好 1600×900、联合包围盒 2110×1100），此时画布本身就是取景框，平移只会把可见的
    // 那一部分推出画布。
    if (placement) {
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
}

void refreshWorldBounds(Node* root) {
    updateWorldBounds(root);
    layoutChildren(root, false);
}

// layout_engine.layout_dynamic_root
void layoutDynamicRoot(Node* root, Node* parent, const std::function<void(Node*)>& textMeasure) {
    const double parentWsX = parent->worldScaleX;
    const double parentWsY = parent->worldScaleY;
    const double parentRotZ = parent->worldRotationZ;

    root->parent = parent;
    root->worldScaleX = parentWsX * root->effectiveScaleX();
    root->worldScaleY = parentWsY * root->effectiveScaleY();
    root->worldRotationZ = parentRotZ + root->eulerZ;
    const Linear parentLinear = parent->hasLinear
                                    ? Linear{parent->linA, parent->linB, parent->linC, parent->linD}
                                    : Linear{1.0, 0.0, 0.0, 1.0};
    const Linear rootLinear = composeLinear(parentLinear, root->eulerZ, root->effectiveScaleX(), root->effectiveScaleY(),
                                            root->skewX, root->skewY);
    root->linA = rootLinear.a;
    root->linB = rootLinear.b;
    root->linC = rootLinear.c;
    root->linD = rootLinear.d;
    root->hasLinear = true;

    root->absWidth = std::fabs(root->width * root->worldScaleX);
    root->absHeight = std::fabs(root->height * root->worldScaleY);
    root->absLeft = parent->absLeft;
    root->absBottom = parent->absBottom + parent->absHeight - root->absHeight;
    anchorFromAxisAlignedBounds(root);
    updateWorldBounds(root);

    const Bounds parentBounds{parent->absLeft, parent->absBottom, parent->absWidth, parent->absHeight};
    applyWidgetToNode(root, parentBounds);
    for (int pass = 0; pass < 2; pass++) {
        layoutChildren(root, true);
        if (textMeasure) {
            textMeasure(root);
            updateWorldBounds(root);
            layoutChildren(root, true);
        }
        refreshLayoutComponents(root);
        updateWorldBounds(root);
        layoutChildren(root, false);
    }
}

} // namespace pr
