// layout_component.cpp — Layout 组件排列与 Widget 写回（对应 component_layout.py）
#include "layout_component.h"
#include "dx_layout.h"
#include "dx_widget.h"
#include "math_match.h"
#include "json_util.h"
#include "layout_trace.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace pr {

namespace {

constexpr double kPi = 3.14159265358979323846;

// 与 CPython 的 math.radians 同序：degrees * (pi / 180)（不能写成 degrees * pi / 180，
// 那是 (degrees * pi) / 180，会差 1 ulp 并传给 cos/sin）
double toRadians(double degrees) { return degrees * (kPi / 180.0); }

// component_layout._value：_N$key 优先，其次 _key
double layoutValue(const ordered_json& data, const char* key, double def = 0.0) {
    const std::string prefixed = std::string("_N$") + key;
    const std::string plain = std::string("_") + key;
    const ordered_json value = memberOr(data, prefixed.c_str(),
                                        memberOr(data, plain.c_str(), ordered_json(def)));
    return numOr(value, def);
}

bool layoutFlag(const ordered_json& data, const char* key, bool def = false) {
    const std::string prefixed = std::string("_N$") + key;
    const std::string plain = std::string("_") + key;
    const ordered_json value = memberOr(data, prefixed.c_str(),
                                        memberOr(data, plain.c_str(), ordered_json(def)));
    return value.is_null() ? def : truthy(value);
}

// component_layout._layout_transform：局部仿射 (a,b,c,d,tx,ty)，不含 skew
struct Affine {
    double a = 1.0, b = 0.0, c = 0.0, d = 1.0, tx = 0.0, ty = 0.0;
};

Affine transformOf(const Node* node, const Affine& parent) {
    const double angle = toRadians(node->eulerZ);
    const double co = msCos(angle);
    const double si = msSin(angle);
    const double a = co * node->scaleX;
    const double b = si * node->scaleX;
    const double c = -si * node->scaleY;
    const double d = co * node->scaleY;
    Affine out;
    out.a = parent.a * a + parent.c * b;
    out.b = parent.b * a + parent.d * b;
    out.c = parent.a * c + parent.c * d;
    out.d = parent.b * c + parent.d * d;
    out.tx = parent.a * node->posX + parent.c * node->posY + parent.tx;
    out.ty = parent.b * node->posX + parent.d * node->posY + parent.ty;
    return out;
}

// component_layout._basic_layout_bounds：把活跃后代的世界 AABB 反算回本节点局部空间
bool basicLayoutBounds(Node* node, const std::vector<Node*>& children, bool includeDynamicChildren,
                       double& x0, double& x1, double& y0, double& y1) {
    std::vector<Node*> ancestors;
    for (Node* current = node; current != nullptr; current = current->parent) {
        ancestors.push_back(current);
    }
    Affine matrix;
    for (size_t i = ancestors.size(); i-- > 0;) matrix = transformOf(ancestors[i], matrix);
    const double determinant = matrix.a * matrix.d - matrix.b * matrix.c;
    if (std::fabs(determinant) < 1e-12) return false;

    std::vector<std::pair<double, double>> points;

    std::function<void(Node*, const Affine&)> collect = [&](Node* child, const Affine& parent) {
        if (!child->active) return;
        const Affine transform = transformOf(child, parent);
        const double xs[2] = {-child->anchorX * child->width,
                              (1.0 - child->anchorX) * child->width};
        const double ys[2] = {-child->anchorY * child->height,
                              (1.0 - child->anchorY) * child->height};
        for (double x : xs) {
            for (double y : ys) {
                points.emplace_back(transform.a * x + transform.c * y + transform.tx,
                                    transform.b * x + transform.d * y + transform.ty);
            }
        }
        for (Node* descendant : child->children) collect(descendant, transform);
        if (includeDynamicChildren) {
            for (const DynamicChild& dynamic : child->dynamicChildren) {
                if (dynamic.node != nullptr) collect(dynamic.node, transform);
            }
        }
    };
    for (Node* child : children) collect(child, matrix);
    if (points.empty()) return false;

    double minX = points[0].first, maxX = points[0].first;
    double minY = points[0].second, maxY = points[0].second;
    for (const auto& point : points) {
        minX = std::min(minX, point.first);
        maxX = std::max(maxX, point.first);
        minY = std::min(minY, point.second);
        maxY = std::max(maxY, point.second);
    }
    // Basic Layout 把世界 AABB 的两个对角点反算回局部空间
    const double lowX = (matrix.d * (minX - matrix.tx) - matrix.c * (minY - matrix.ty)) / determinant;
    const double lowY = (matrix.a * (minY - matrix.ty) - matrix.b * (minX - matrix.tx)) / determinant;
    const double highX = (matrix.d * (maxX - matrix.tx) - matrix.c * (maxY - matrix.ty)) / determinant;
    const double highY = (matrix.a * (maxY - matrix.ty) - matrix.b * (maxX - matrix.tx)) / determinant;
    x0 = lowX;
    x1 = highX;
    y0 = lowY;
    y1 = highY;
    return true;
}

// 引擎 adjustWidgetToAllowMovingInEditor：布局排列移动节点时改写其 Widget 序列化边距
void writebackWidgetOffsets(Node* child, double oldX, double oldY) {
    Comp* widget = child->getEnabledComponent("cc.Widget");
    if (widget == nullptr) return;
    ordered_json& data = *widget->data;
    const int flags = intOr(member(data, "_alignFlags"), 0);
    if (flags == 0) return;
    const double dx = child->posX - oldX;
    const double dy = child->posY - oldY;
    if (dx == 0.0 && dy == 0.0) return;
    Node* target = child->parent;
    const double tw = target != nullptr ? target->width : 0.0;
    const double th = target != nullptr ? target->height : 0.0;
    const double px = tw != 0.0 ? dx / tw : 0.0;
    const double py = th != 0.0 ? dy / th : 0.0;

    auto offset = [&](const char* key, const char* absKey, double delta, double percent) {
        const double value = numOr(member(data, key), 0.0);
        const ordered_json& isAbs = member(data, absKey);
        const bool absolute = isAbs.is_null() ? true : truthy(isAbs);
        const double updated = value + (absolute ? delta : percent);
        traceLayoutWrite(child->idx, "widgetMargin", "widget-writeback", "cc.Widget",
                         widget->sourceIndex, key, value, updated);
        data[key] = updated;
    };
    if (flags & 8) offset("_left", "_isAbsLeft", dx, px);
    if (flags & 32) offset("_right", "_isAbsRight", -dx, -px);
    if (flags & 16) offset("_horizontalCenter", "_isAbsHorizontalCenter", dx, px);
    if (flags & 1) offset("_top", "_isAbsTop", -dy, -py);
    if (flags & 4) offset("_bottom", "_isAbsBottom", dy, py);
    if (flags & 2) offset("_verticalCenter", "_isAbsVerticalCenter", dy, py);
}

// 引擎 adjustWidgetToAllowResizingInEditor：节点自身尺寸变化时改写 Widget 边距
void writebackWidgetResize(Node* node, double oldWidth, double oldHeight) {
    Comp* widget = node->getEnabledComponent("cc.Widget");
    if (widget == nullptr) return;
    ordered_json& data = *widget->data;
    const int flags = intOr(member(data, "_alignFlags"), 0);
    if (flags == 0) return;
    const double dx = node->width - oldWidth;
    const double dy = node->height - oldHeight;
    if (dx == 0.0 && dy == 0.0) return;
    Node* target = node->parent;
    const double tw = target != nullptr ? target->width : 0.0;
    const double th = target != nullptr ? target->height : 0.0;
    const double px = tw != 0.0 ? dx / tw : 0.0;
    const double py = th != 0.0 ? dy / th : 0.0;

    auto shift = [&](const char* key, const char* absKey, double delta, double percent,
                     double factor) {
        const double value = numOr(member(data, key), 0.0);
        const ordered_json& isAbs = member(data, absKey);
        const bool absolute = isAbs.is_null() ? true : truthy(isAbs);
        const double updated = value - (absolute ? delta : percent) * factor;
        traceLayoutWrite(node->idx, "widgetMargin", "widget-writeback", "cc.Widget",
                         widget->sourceIndex, key, value, updated);
        data[key] = updated;
    };
    if (flags & 1) shift("_top", "_isAbsTop", dy, py, 1.0 - node->anchorY);
    if (flags & 4) shift("_bottom", "_isAbsBottom", dy, py, node->anchorY);
    if (flags & 8) shift("_left", "_isAbsLeft", dx, px, node->anchorX);
    if (flags & 32) shift("_right", "_isAbsRight", dx, px, 1.0 - node->anchorX);
}

struct LayoutAxis {
    double Node::*size;
    double Node::*anchor;
    double Node::*position;
    double dxlayout::CellMargins::*before;
    double dxlayout::CellMargins::*after;
    const char* sizeName;
    const char* positionName;
    bool forward;
    double lowPadding;
    double highPadding;
    double gap;
    bool centered;
    bool around;

    double padding() const { return lowPadding + highPadding; }
    bool distributes() const { return centered || around; }
};

LayoutAxis dxLayoutAxis(const ordered_json& data, bool horizontal) {
    using Margins = dxlayout::CellMargins;
    const double low = layoutValue(data, horizontal ? "paddingLeft" : "paddingBottom");
    const double high = layoutValue(data, horizontal ? "paddingRight" : "paddingTop");
    const int direction = static_cast<int>(layoutValue(
        data, horizontal ? "horizontalDirection" : "verticalDirection", horizontal ? 0 : 1));
    const bool forward = horizontal ? direction != 1 : direction == 0;
    const auto lowMargin = horizontal ? &Margins::left : &Margins::bottom;
    const auto highMargin = horizontal ? &Margins::right : &Margins::top;
    return {
        horizontal ? &Node::width : &Node::height, horizontal ? &Node::anchorX : &Node::anchorY,
        horizontal ? &Node::posX : &Node::posY,
        forward ? lowMargin : highMargin, forward ? highMargin : lowMargin,
        horizontal ? "width" : "height", horizontal ? "x" : "y",
        forward, low, high, layoutValue(data, horizontal ? "spacingX" : "spacingY"),
        direction == dxlayout::center,
        layoutValue(data, horizontal ? "spacingModeX" : "spacingModeY") == dxlayout::spaceAround
    };
}

bool isPageViewContent(const Node& node) {
    for (Node* parent = node.parent; parent && parent->prefabRoot == node.prefabRoot; parent = parent->parent) {
        const Comp* pageView = parent->getComponent("cc.PageView");
        if (pageView && refId(firstNonNull(pageView->json(), "content", "_N$content")) == node.idx) return true;
    }
    return false;
}

dxlayout::CellMargins layoutCellMargins(Node& node) {
    const Comp* component = node.getEnabledComponent(dxlayout::cellMarginType);
    return component ? dxlayout::cellMargins(component->json()) : dxlayout::CellMargins{};
}

bool cellCrossPositionIsControlled(Node& child, bool horizontal, const dxlayout::CellMargins& margins) {
    const bool hasCrossMargin = horizontal ? margins.top || margins.bottom : margins.left || margins.right;
    if (!hasCrossMargin) return false;
    const Comp* widget = child.widget();
    const int crossFlags = horizontal ? 0b000111 : 0b111000;
    return !widget || (widgetPositionAlignFlags(widget->json(), true) & crossFlags) == 0;
}

struct LayoutDistribution {
    double start;
    double gap;
};

LayoutDistribution distribute(const LayoutAxis& axis, double available, double occupied, size_t count) {
    const double free = std::max(0.0, available - occupied);
    const double extra = axis.around ? free / static_cast<double>(count) : 0.0;
    return {axis.around ? extra / 2.0 : (axis.centered ? free / 2.0 : 0.0), axis.gap + extra};
}

void placeLayoutItem(const LayoutAxis& axis, const Node& container, Node& child, double offset,
                     const Comp& component) {
    const double extent = child.*(axis.size);
    const double anchor = child.*(axis.anchor);
    const double containerSize = container.*(axis.size);
    const double containerAnchor = container.*(axis.anchor);
    const double position = axis.forward
        ? -containerAnchor * containerSize + axis.lowPadding + offset + anchor * extent
        : (1.0 - containerAnchor) * containerSize - axis.highPadding - offset - (1.0 - anchor) * extent;
    double& current = child.*(axis.position);
    traceLayoutWrite(child.idx, axis.positionName, "layout", "cc.Layout", component.sourceIndex,
                     "layoutType", current, position);
    current = position;
}

void resizeLayoutAxis(const LayoutAxis& axis, Node& node, double size, const Comp& component, const char* field) {
    double& current = node.*(axis.size);
    traceLayoutWrite(node.idx, axis.sizeName, "layout", "cc.Layout", component.sourceIndex, field, current, size);
    current = size;
}

void clampCellCrossPosition(const Node& parent, Node& child, const LayoutAxis& axis,
                            const Comp& component, const dxlayout::CellMargins& margins, bool horizontal) {
    if (!cellCrossPositionIsControlled(child, horizontal, margins)) return;
    const double parentExtent = parent.*(axis.size);
    const double parentAnchor = parent.*(axis.anchor);
    const double childExtent = child.*(axis.size);
    const double childAnchor = child.*(axis.anchor);
    const double lowMargin = horizontal ? margins.bottom : margins.left;
    const double highMargin = horizontal ? margins.top : margins.right;
    const double low = -parentAnchor * parentExtent + axis.lowPadding + lowMargin + childAnchor * childExtent;
    const double high = (1.0 - parentAnchor) * parentExtent - axis.highPadding - highMargin - (1.0 - childAnchor) * childExtent;
    double& position = child.*(axis.position);
    // An oversized cell is pinned to the top edge of a row or the left edge of a column.
    const double clamped = horizontal ? std::min(high, std::max(low, position)) : std::max(low, std::min(high, position));
    traceLayoutWrite(child.idx, axis.positionName, "layout", "cc.Layout", component.sourceIndex,
                     "layoutType", position, clamped);
    position = clamped;
}

void applyDistributedLayout(Node& node, const std::vector<Node*>& children, const Comp& component,
                            int kind, int resize, const LayoutAxis& x, const LayoutAxis& y,
                            bool withMargins, bool writebackWidgets) {
    const auto& data = component.json();
    const bool grid = kind == 3;
    const bool horizontal = kind == 1 || (grid && layoutValue(data, "startAxis") == 0);
    auto main = horizontal ? x : y;
    auto cross = horizontal ? y : x;
    if (withMargins) main.around = cross.around = false;
    double available = node.*(main.size) - main.padding();

    struct Line {
        size_t begin;
        size_t end;
        double length = 0.0;
        double thickness = 0.0;
    };
    std::vector<Line> lines;
    const auto& cell = firstNonNull(data, "_N$cellSize", "_cellSize");
    std::vector<dxlayout::CellMargins> margins;
    double totalMainMargins = 0.0;
    if (withMargins) {
        margins.reserve(children.size());
        for (Node* child : children) {
            const auto edges = layoutCellMargins(*child);
            totalMainMargins += edges.*(main.before) + edges.*(main.after);
            margins.push_back(edges);
        }
    }
    const dxlayout::CellMargins zeroMargins;
    for (size_t index = 0; index < children.size(); ++index) {
        Node& child = *children[index];
        const auto& edges = withMargins ? margins[index] : zeroMargins;
        if (resize == 2) {
            const double target = grid ? numOr(member(cell, main.sizeName), 40.0)
                : (available - totalMainMargins - (children.size() - 1) * main.gap) / children.size();
            resizeLayoutAxis(main, child, std::max(0.0, target), component, grid ? "_N$cellSize" : "_resize");
            if (grid) resizeLayoutAxis(cross, child, std::max(0.0, numOr(member(cell, cross.sizeName), 40.0)),
                                       component, "_N$cellSize");
        }
        const double extent = edges.*(main.before) + child.*(main.size) + edges.*(main.after);
        // Determine each line using the configured gap before distributing any free space.
        if (lines.empty() || (grid && lines.back().length + main.gap + extent > available))
            lines.push_back({index, index});
        auto& line = lines.back();
        if (line.end != line.begin) line.length += main.gap;
        line.length += extent;
        line.end = index + 1;
        if (grid) {
            const double thickness = edges.*(cross.before) + child.*(cross.size) + edges.*(cross.after);
            line.thickness = std::max(line.thickness, thickness);
        }
    }

    double blockSize = (lines.size() - 1) * cross.gap;
    for (const auto& line : lines) blockSize += line.thickness;
    if (resize == 1) {
        if (grid) {
            resizeLayoutAxis(cross, node, blockSize + cross.padding(), component, "_resize");
        } else {
            available = lines.front().length;
            resizeLayoutAxis(main, node, available + main.padding(), component, "_resize");
        }
    }

    const auto block = distribute(cross, node.*(cross.size) - cross.padding(), blockSize, lines.size());
    double crossOffset = block.start;
    for (const auto& line : lines) {
        const auto run = distribute(main, available, line.length, line.end - line.begin);
        double offset = run.start;
        for (size_t index = line.begin; index < line.end; ++index) {
            Node& child = *children[index];
            const auto& edges = withMargins ? margins[index] : zeroMargins;
            const double oldX = child.posX, oldY = child.posY;
            placeLayoutItem(main, node, child, offset + edges.*(main.before), component);
            if (grid) {
                placeLayoutItem(cross, node, child, crossOffset + edges.*(cross.before), component);
            } else if (withMargins) {
                clampCellCrossPosition(node, child, cross, component, edges, horizontal);
            }
            if (writebackWidgets) writebackWidgetOffsets(&child, oldX, oldY);
            offset += edges.*(main.before) + child.*(main.size) + edges.*(main.after) + run.gap;
        }
        crossOffset += line.thickness + block.gap;
    }
}

void applyWrapLayout(Node& node, const std::vector<Node*>& children, const Comp& component,
                     int resize, bool writebackWidgets) {
    const auto& data = component.json();
    const double left = layoutValue(data, "paddingLeft");
    const double right = layoutValue(data, "paddingRight");
    const double top = layoutValue(data, "paddingTop");
    const double bottom = layoutValue(data, "paddingBottom");
    const double gapX = layoutValue(data, "spacingX");
    const double gapY = layoutValue(data, "spacingY");
    const double width = std::max(0.0, node.width - left - right);

    struct Row { double width = 0, height = 0, top = 0; bool used = false; };
    struct Piece { size_t row; WrapLabelLayout::Line line; double height; };
    struct Item { Node* child; dxlayout::CellMargins margins; std::vector<Piece> pieces; };
    std::vector<Row> rows(1);
    std::vector<Item> items;
    items.reserve(children.size());
    for (auto* child : children) {
        Item item{child, layoutCellMargins(*child), {}};
        const auto& margin = item.margins;
        const double marginX = margin.left + margin.right;
        const auto remaining = [&] {
            const auto& row = rows.back();
            return width - row.width - (row.used ? gapX : 0) - marginX;
        };
        const auto append = [&](std::string text, double w, double h) {
            auto& row = rows.back();
            const double x = row.width + (row.used ? gapX : 0);
            row.width = x + w + marginX;
            row.height = std::max(row.height, h + margin.top + margin.bottom);
            row.used = true;
            item.pieces.push_back({rows.size() - 1, {std::move(text), x + margin.left, 0, w}, h});
        };
        if (const auto& metrics = child->wrapLabelMetrics) {
            const auto* label = child->label();
            auto characters = utf8ToCodepoints(child->effectiveText(*label));
            characters.erase(std::remove(characters.begin(), characters.end(), '\r'), characters.end());
            static const auto closingPunctuation = utf8ToCodepoints(">》)）}｝]］】’”,，.。!：:！?？%％…—、");
            for (size_t start = 0; start < characters.size();) {
                std::string text;
                double measured = 0;
                size_t end = start;
                const double available = remaining();
                while (end < characters.size() && characters[end] != '\n') {
                    const auto character = codepointsToUtf8({characters[end]});
                    const double next = metrics->measure(text + character);
                    if (next > available && (rows.back().used || end > start)) break;
                    text += character;
                    measured = next;
                    ++end;
                }
                if (end == start && characters[end] != '\n') {
                    rows.back().height = std::max(rows.back().height, metrics->lineHeight + margin.top + margin.bottom);
                    rows.emplace_back();
                    continue;
                }
                if (end > start && end < characters.size() &&
                    std::find(closingPunctuation.begin(), closingPunctuation.end(), characters[end]) != closingPunctuation.end()) {
                    text += codepointsToUtf8({characters[end++]});
                    measured = metrics->measure(text);
                }
                append(std::move(text), measured, metrics->lineHeight);
                if (end < characters.size()) {
                    if (characters[end] == '\n') ++end;
                    rows.emplace_back();
                } else if (width - rows.back().width <= 0.0001) {
                    rows.emplace_back();
                }
                start = end;
            }
        } else {
            if (rows.back().used && child->width > remaining()) rows.emplace_back();
            append({}, child->width, child->height);
        }
        if (!item.pieces.empty()) items.push_back(std::move(item));
    }

    double height = 0;
    for (auto& row : rows) {
        row.top = height;
        if (row.used) height += row.height + gapY;
    }
    if (!items.empty()) height -= gapY;
    if (resize == 1) {
        const double previous = node.height;
        const double next = height + top + bottom;
        traceLayoutWrite(node.idx, "height", "layout", "cc.Layout", component.sourceIndex, "_resize", previous, next);
        node.height = next;
        if (writebackWidgets) writebackWidgetResize(&node, node.width, previous);
    }

    const bool reverse = dxlayout::wrapRowsReversed(data);
    const int horizontal = static_cast<int>(layoutValue(data, "horizontalDirection"));
    const int vertical = static_cast<int>(layoutValue(data, "verticalDirection", 1));
    const int itemAlign = intOr(member(data, dxlayout::wrapItemAlign), 2);
    const double freeHeight = node.height - top - bottom - height;
    const double xOrigin = left - node.anchorX * node.width;
    const double yOrigin = (1 - node.anchorY) * node.height - top
        - (vertical == 0 ? freeHeight : vertical == dxlayout::center ? freeHeight / 2 : 0);
    for (auto& item : items) {
        double x = std::numeric_limits<double>::infinity(), y = x;
        double xEnd = -x, yEnd = -y;
        for (auto& piece : item.pieces) {
            const auto& row = rows[piece.row];
            const double freeWidth = width - row.width;
            const double extraHeight = row.height - piece.height - item.margins.top - item.margins.bottom;
            piece.line.x += horizontal == 1 ? freeWidth : horizontal == dxlayout::center ? freeWidth / 2 : 0;
            piece.line.y = (reverse ? height - row.top - row.height : row.top) + item.margins.top
                + (itemAlign == 0 ? 0 : itemAlign == 1 ? extraHeight / 2 : extraHeight);
            x = std::min(x, piece.line.x);
            y = std::min(y, piece.line.y);
            xEnd = std::max(xEnd, piece.line.x + piece.line.width);
            yEnd = std::max(yEnd, piece.line.y + piece.height);
        }
        Node& child = *item.child;
        const double w = xEnd - x, h = yEnd - y;
        if (child.wrapLabelMetrics) {
            const double oldWidth = child.width, oldHeight = child.height;
            auto layout = std::make_shared<WrapLabelLayout>();
            layout->width = w;
            layout->height = h;
            for (auto& piece : item.pieces) {
                piece.line.x -= x;
                piece.line.y -= y;
                layout->lines.push_back(std::move(piece.line));
            }
            traceLayoutWrite(child.idx, "width", "layout", "cc.Layout", component.sourceIndex, "layoutType", oldWidth, w);
            traceLayoutWrite(child.idx, "height", "layout", "cc.Layout", component.sourceIndex, "layoutType", oldHeight, h);
            child.width = w;
            child.height = h;
            if (child.labelLayout) {
                auto textLayout = std::make_shared<LabelLayout>(*child.labelLayout);
                applyWrapLabelLayout(*textLayout, *layout);
                child.labelLayout = std::move(textLayout);
            }
            child.wrapLabelLayout = std::move(layout);
            if (writebackWidgets) writebackWidgetResize(&child, oldWidth, oldHeight);
        }
        const double oldX = child.posX, oldY = child.posY;
        child.posX = xOrigin + x + w * child.anchorX;
        child.posY = yOrigin - yEnd + h * child.anchorY;
        child.posZ = 0;
        traceLayoutWrite(child.idx, "x", "layout", "cc.Layout", component.sourceIndex, "layoutType", oldX, child.posX);
        traceLayoutWrite(child.idx, "y", "layout", "cc.Layout", component.sourceIndex, "layoutType", oldY, child.posY);
        if (writebackWidgets) writebackWidgetOffsets(&child, oldX, oldY);
    }
}

} // namespace

bool usesDxWrapLayout(Node& node) {
    const auto* layout = node.getEnabledComponent("cc.Layout");
    return layout && dxlayout::layoutType(layout->json()) == dxlayout::wrap && !isPageViewContent(node);
}

bool layoutOwnsCellCrossPosition(const Node& parent, Node& child, bool horizontal) {
    return child.active && cellCrossPositionIsControlled(child, horizontal, layoutCellMargins(child)) && !isPageViewContent(parent);
}

double pyRound2(double value) {
    // printf 的 %f 对精确二进制值做正确舍入、平局取偶，与 Python round(x, 2) 同口径
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.2f", value);
    return std::strtod(buffer, nullptr);
}

static void applyLayout(Node* node, bool writebackWidgets, bool includeDynamicChildren, bool dxProject) {
    Comp* component = node->getEnabledComponent("cc.Layout");
    if (component == nullptr || !node->active) return;

    std::vector<Node*> children;
    for (Node* child : node->children) {
        if (child->active) children.push_back(child);
    }
    if (includeDynamicChildren) {
        for (const DynamicChild& dynamic : node->dynamicChildren) {
            if (dynamic.node != nullptr && dynamic.node->active) children.push_back(dynamic.node);
        }
    }
    const ordered_json& data = component->json();
    const int kind = dxlayout::layoutType(data);
    const int resize = intOr(member(data, "_resize"), 0);
    if (kind == dxlayout::wrap) {
        if (dxProject && !isPageViewContent(*node)) applyWrapLayout(*node, children, *component, resize, writebackWidgets);
        return;
    }
    if (children.empty()) return;
    if (dxProject && kind >= 1 && kind <= 3) {
        const auto x = dxLayoutAxis(data, true);
        const auto y = dxLayoutAxis(data, false);
        const bool withMargins = std::any_of(children.begin(), children.end(), [](Node* child) {
            return layoutCellMargins(*child).any();
        });
        if ((withMargins || (kind != 2 && x.distributes()) || (kind != 1 && y.distributes())) && !isPageViewContent(*node)) {
            applyDistributedLayout(*node, children, *component, kind, resize, x, y, withMargins, writebackWidgets);
            return;
        }
    }
    const bool affected = layoutFlag(data, "affectedByScale");
    const double left = layoutValue(data, "paddingLeft");
    const double right = layoutValue(data, "paddingRight");
    const double top = layoutValue(data, "paddingTop");
    const double bottom = layoutValue(data, "paddingBottom");
    const double gapX = layoutValue(data, "spacingX");
    const double gapY = layoutValue(data, "spacingY");
    const bool rtl = static_cast<int>(layoutValue(data, "horizontalDirection")) == 1;
    const int verticalDirection = static_cast<int>(layoutValue(data, "verticalDirection", 1.0));
    const bool down = dxProject ? verticalDirection != 0 : verticalDirection == 1;

    auto scales = [&](Node* child, double& sx, double& sy) {
        if (affected) {
            sx = std::fabs(child->scaleX);
            sy = std::fabs(child->scaleY);
        } else {
            sx = 1.0;
            sy = 1.0;
        }
    };

    if (resize == 2) {
        const ordered_json& cell = firstNonNull(data, "_N$cellSize", "_cellSize");
        const double count = static_cast<double>(children.size());
        for (Node* child : children) {
            double sx = 1.0, sy = 1.0;
            scales(child, sx, sy);
            if (kind == 1) {
                const double newWidth = std::max(0.0, (node->width - left - right
                                                      - gapX * (count - 1.0)) / count)
                                      / std::max(sx, 1e-8);
                traceLayoutWrite(child->idx, "width", "layout", "cc.Layout",
                                 component->sourceIndex, "_resize", child->width, newWidth);
                child->width = newWidth;
            } else if (kind == 2) {
                const double newHeight = std::max(0.0, (node->height - top - bottom
                                                       - gapY * (count - 1.0)) / count)
                                       / std::max(sy, 1e-8);
                traceLayoutWrite(child->idx, "height", "layout", "cc.Layout",
                                 component->sourceIndex, "_resize", child->height, newHeight);
                child->height = newHeight;
            } else if (kind == 3) {
                const double newWidth = numOr(member(cell, "width"), 40.0) / std::max(sx, 1e-8);
                const double newHeight = numOr(member(cell, "height"), 40.0) / std::max(sy, 1e-8);
                traceLayoutWrite(child->idx, "width", "layout", "cc.Layout",
                                 component->sourceIndex, "_N$cellSize", child->width, newWidth);
                traceLayoutWrite(child->idx, "height", "layout", "cc.Layout",
                                 component->sourceIndex, "_N$cellSize", child->height, newHeight);
                child->width = newWidth;
                child->height = newHeight;
            }
        }
    }

    std::vector<std::pair<double, double>> sizes;
    sizes.reserve(children.size());
    for (Node* child : children) {
        double sx = 1.0, sy = 1.0;
        scales(child, sx, sy);
        sizes.emplace_back(child->width * sx, child->height * sy);
    }

    if (kind == 0) {
        if (resize != 1) return;
        double x0, x1, y0, y1;
        if (!basicLayoutBounds(node, children, includeDynamicChildren, x0, x1, y0, y1)) return;
        const double oldWidth = node->width;
        const double oldHeight = node->height;
        x0 -= left;
        x1 += right;
        y0 -= bottom;
        y1 += top;
        // 引擎把容器尺寸直接交给 setContentSize（此处不走 toFixed）
        const double newWidth = pyRound2(x1 - x0);
        const double newHeight = pyRound2(y1 - y0);
        traceLayoutWrite(node->idx, "width", "layout", "cc.Layout", component->sourceIndex,
                         "_resize", node->width, newWidth);
        traceLayoutWrite(node->idx, "height", "layout", "cc.Layout", component->sourceIndex,
                         "_resize", node->height, newHeight);
        node->width = newWidth;
        node->height = newHeight;
        if (node->width != 0.0) {
            const double newAnchorX = pyRound2(-x0 / node->width);
            traceLayoutWrite(node->idx, "anchorX", "layout", "cc.Layout", component->sourceIndex,
                             "layoutType", node->anchorX, newAnchorX);
            node->anchorX = newAnchorX;
        }
        if (node->height != 0.0) {
            const double newAnchorY = pyRound2(-y0 / node->height);
            traceLayoutWrite(node->idx, "anchorY", "layout", "cc.Layout", component->sourceIndex,
                             "layoutType", node->anchorY, newAnchorY);
            node->anchorY = newAnchorY;
        }
        if (writebackWidgets) writebackWidgetResize(node, oldWidth, oldHeight);
        return;
    }
    if (kind == 1 && resize == 1) {
        std::vector<double> widths;
        widths.reserve(sizes.size());
        for (const auto& size : sizes) widths.push_back(size.first);
        const double newWidth = std::max(0.0, pySum(widths) + left + right
                                            + gapX * (static_cast<double>(children.size()) - 1.0));
        traceLayoutWrite(node->idx, "width", "layout", "cc.Layout", component->sourceIndex,
                         "_resize", node->width, newWidth);
        node->width = newWidth;
    }
    if (kind == 2 && resize == 1) {
        std::vector<double> heights;
        heights.reserve(sizes.size());
        for (const auto& size : sizes) heights.push_back(size.second);
        const double newHeight = std::max(0.0, pySum(heights) + top + bottom
                                             + gapY * (static_cast<double>(children.size()) - 1.0));
        traceLayoutWrite(node->idx, "height", "layout", "cc.Layout", component->sourceIndex,
                         "_resize", node->height, newHeight);
        node->height = newHeight;
    }

    const bool horizontal = kind == 1
        || (kind == 3 && static_cast<int>(layoutValue(data, "startAxis")) == 0);
    const bool grid = kind == 3;
    const double available = horizontal ? node->width - left - right : node->height - top - bottom;
    const double gap = horizontal ? gapX : gapY;

    // 分线：每个元素记录 (child, size, 线内偏移)
    struct Item { Node* child; double w; double h; double offset; };
    std::vector<std::vector<Item>> lines;
    std::vector<Item> current;
    double used = 0.0;
    for (size_t i = 0; i < children.size(); i++) {
        const double extent = horizontal ? sizes[i].first : sizes[i].second;
        if (grid && !current.empty() && used + gap + extent > available + 1e-6) {
            lines.push_back(current);
            current.clear();
            used = 0.0;
        }
        if (!current.empty()) used += gap;
        current.push_back(Item{children[i], sizes[i].first, sizes[i].second, used});
        used += extent;
    }
    if (!current.empty()) lines.push_back(current);

    std::vector<double> crossSizes;
    crossSizes.reserve(lines.size());
    for (const auto& line : lines) {
        double cross = 0.0;
        for (const Item& item : line) cross = std::max(cross, horizontal ? item.h : item.w);
        crossSizes.push_back(cross);
    }

    // _layoutSize 是 Creator 的尺寸缓存，不会禁用 CONTAINER 的交叉轴重算。
    if (grid && resize == 1) {
        const double sum = pySum(crossSizes);
        if (horizontal) {
            const double newHeight = std::max(0.0, sum + top + bottom
                                                 + gapY * (static_cast<double>(lines.size()) - 1.0));
            traceLayoutWrite(node->idx, "height", "layout", "cc.Layout", component->sourceIndex,
                             "_resize", node->height, newHeight);
            node->height = newHeight;
        } else {
            const double newWidth = std::max(0.0, sum + left + right
                                                + gapX * (static_cast<double>(lines.size()) - 1.0));
            traceLayoutWrite(node->idx, "width", "layout", "cc.Layout", component->sourceIndex,
                             "_resize", node->width, newWidth);
            node->width = newWidth;
        }
    }

    const double xLeft = -node->anchorX * node->width + left;
    const double xRight = (1.0 - node->anchorX) * node->width - right;
    const double yTop = (1.0 - node->anchorY) * node->height - top;
    const double yBottom = -node->anchorY * node->height + bottom;

    std::map<Node*, std::pair<double, double>> oldPositions;
    if (writebackWidgets) {
        for (Node* child : children) oldPositions[child] = {child->posX, child->posY};
    }

    double cross = 0.0;
    for (size_t lineIndex = 0; lineIndex < lines.size(); lineIndex++) {
        const double crossSize = crossSizes[lineIndex];
        for (const Item& item : lines[lineIndex]) {
            Node* child = item.child;
            const double w = item.w;
            const double h = item.h;
            const double offset = item.offset;
            // 超尺寸元素保持原位置
            if ((horizontal && node->width < w + left + right)
                || (!horizontal && node->height < h + top + bottom)) {
                continue;
            }
            if (horizontal) {
                const double newX = rtl ? xRight - offset - (1.0 - child->anchorX) * w
                                        : xLeft + offset + child->anchorX * w;
                traceLayoutWrite(child->idx, "x", "layout", "cc.Layout", component->sourceIndex,
                                 "layoutType", child->posX, newX);
                child->posX = newX;
                if (grid) {
                    const double newY = down ? yTop - cross - child->anchorY * h
                                             : yBottom + cross + child->anchorY * h;
                    traceLayoutWrite(child->idx, "y", "layout", "cc.Layout",
                                     component->sourceIndex, "layoutType", child->posY, newY);
                    child->posY = newY;
                }
            } else {
                const double newY = down ? yTop - offset - (1.0 - child->anchorY) * h
                                         : yBottom + offset + child->anchorY * h;
                traceLayoutWrite(child->idx, "y", "layout", "cc.Layout", component->sourceIndex,
                                 "layoutType", child->posY, newY);
                child->posY = newY;
                if (grid) {
                    const double newX = rtl ? xRight - cross - (1.0 - child->anchorX) * w
                                            : xLeft + cross + child->anchorX * w;
                    traceLayoutWrite(child->idx, "x", "layout", "cc.Layout",
                                     component->sourceIndex, "layoutType", child->posX, newX);
                    child->posX = newX;
                }
            }
            // 引擎用 setPosition(v2) 排列子节点，z 一并归零
            child->posZ = 0.0;
            if (writebackWidgets) {
                const auto [oldX, oldY] = oldPositions.at(child);
                writebackWidgetOffsets(child, oldX, oldY);
            }
        }
        cross += crossSize + (horizontal ? gapY : gapX);
    }
}

void applyLayoutComponent(Node* node, bool writebackWidgets, bool dxProject) {
    applyLayout(node, writebackWidgets, false, dxProject);
}

void applyDynamicHostLayout(Node* node, bool dxProject) {
    applyLayout(node, false, true, dxProject);
}

void refreshLayoutComponents(Node* root, const std::set<int>* scheduledLayouts, bool dxProject) {
    if (!root->active) return;
    for (Node* child : root->children) refreshLayoutComponents(child, scheduledLayouts, dxProject);
    if (scheduledLayouts == nullptr || scheduledLayouts->count(root->idx) == 0) {
        applyLayoutComponent(root, true, dxProject);
    }
}

} // namespace pr
