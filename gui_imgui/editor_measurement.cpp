#include "editor_context.h"
#include "editor_selection.h"
#include "editor_measurement.h"
#include "measurement_geometry.h"

namespace editor {

static bool measureBoundsValid(const MeasureBounds& b);
static bool collectNodeVisualBounds(pr::Node& node, const pr::AssetIndex& index, pr::AtlasCache& atlas,
                             bool renderSprites, bool renderText, int canvasWidth, int canvasHeight, bool gpuText,
                             const std::string& textBackend,pr::ITextRaster* textRaster,
                             MeasureBounds& out);
static const MeasureBounds* lookupVisualBounds(WorkspaceState& st, int idx);
static bool measurementTargetSelected(WorkspaceState& st, MeasureTarget& out);
static bool measurementTargetHovered(WorkspaceState& st, MeasureTarget& out);
static bool measurementSameTarget(const MeasureTarget& a, const MeasureTarget& b);
static bool measurementTargetFromPath(WorkspaceState& st, const std::vector<int>& path, MeasureTarget& out);
static void addMeasureSegment(std::vector<MeasureSegment>& out, float x0, float y0,
                       float x1, float y1, bool includeZero = false);
static void addInsetSegments(const MeasureBounds& outer, const MeasureBounds& inner,
                      std::vector<MeasureSegment>& out, bool includeZero);
static void buildMeasureSegments(const MeasureBounds& a, const MeasureBounds& b,
                          std::vector<MeasureSegment>& out);
static bool measureBoundsSame(const MeasureBounds& a, const MeasureBounds& b);
static void drawMeasureSegments(Application& app, ImDrawList* dl, const std::vector<MeasureSegment>& segments,
                         const ImVec2& org, float zoom, ImU32 color, float lateral = 0.0f);
static ordered_json measurementBoundsJson(const MeasureBounds& b);
static ordered_json measurementSegmentsJson(const std::vector<MeasureSegment>& segments);

static bool measureBoundsValid(const MeasureBounds& b) {
    return std::isfinite(b.l) && std::isfinite(b.t) && std::isfinite(b.r) && std::isfinite(b.b)
        && b.r > b.l && b.b > b.t;
}

// 采集节点自身图片/文字层的非透明像素边界，并转换为 GUI skeleton 的文档坐标。
// 采样画布与 commands_query 的 F07 口径一致：不含子节点、不施加 Mask、不做视口裁剪。

static bool collectNodeVisualBounds(pr::Node& node, const pr::AssetIndex& index, pr::AtlasCache& atlas,
                             bool renderSprites, bool renderText, int canvasWidth, int canvasHeight, bool gpuText,
                             const std::string& textBackend,pr::ITextRaster* textRaster,
                             MeasureBounds& out) {
    const bool hasImage = bool(node.externalImage) || (renderSprites && node.sprite() != nullptr);
    const bool hasText = renderText && (node.label() != nullptr || node.richText() != nullptr);
    if (!hasImage && !hasText) return false;

    bool found = false;
    double minX = 0, minY = 0, maxX = -1, maxY = -1;
    auto sample = [&](bool imageLayer) {
        pr::RenderOptions options;
        options.canvasWidth = canvasWidth;
        options.canvasHeight = canvasHeight;
        options.scale = 1.0;
        options.showBackground = false;
        options.showText = !imageLayer;
        options.sprites = imageLayer;
        options.textRasterBackend = textBackend;options.textRaster=textRaster;
        options.probeGpuText = gpuText;
        options.probeSelfImageOnly = imageLayer;
        options.probeSelfTextOnly = !imageLayer;
        pr::Image layer;
        std::string err;
        double offsetX=canvasWidth*.5,offsetY=canvasHeight*.5;
        if(GpuPreview::needsViewport(options)) {
            pr::NodeLayerProbe probe;
            const bool ok=pr::probeNodeLayer(node,index,atlas,options,probe,err);
            if(!ok&&probe.reason!="missing_mask_resource"&&probe.reason!="unsupported_mask")return;
            layer=std::move(probe.before);offsetX=probe.offsetX;offsetY=probe.offsetY;
        } else if (!pr::renderNodeLayer(node, index, atlas, options, layer, err)) return;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!pr::alphaBounds(layer, 32, x0, y0, x1, y1)) return;
        const double l=x0-offsetX,t=y0-offsetY,r=x1+1-offsetX,b=y1+1-offsetY;
        if (!found) {
            minX = l; minY = t; maxX = r; maxY = b; found = true;
        } else {
            minX = std::min(minX, l); minY = std::min(minY, t);
            maxX = std::max(maxX, r); maxY = std::max(maxY, b);
        }
    };
    if (hasImage) sample(true);
    if (hasText) sample(false);
    if (!found) return false;

    // renderNodeLayer 的采样画布在当前画布尺寸上各留一圈余量，整图居中放置。
    // 渲染器的 absLeft/absBottom 已经是画布文档坐标，因此这里只减去采样视口偏移，
    // 不再重复换算到以画布中心为原点的世界坐标。
    out.l = static_cast<float>(minX);out.r = static_cast<float>(maxX);
    out.t = static_cast<float>(minY);out.b = static_cast<float>(maxY);
    return measureBoundsValid(out);
}

// 测距数据源：按需探测某节点的视觉边界。缓存命中（含探测失败的空结果）直接返回，
// 否则用常驻的探测上下文算一次再存入缓存。返回 nullptr 表示该节点没有可用的视觉边界，
// 调用方应回退到控件 bounds。每帧只会有选中/悬停这两个节点落到这里。

static const MeasureBounds* lookupVisualBounds(WorkspaceState& st, int idx) {
    auto it = st.preview.visualBounds.find(idx);
    if (it == st.preview.visualBounds.end()) {
        MeasureBounds bounds;
        bool ok = false;
        pr::Node* node = nullptr;
        if (st.preview.previewTree) {
            const auto nit = st.preview.previewTree->byIdx.find(idx);
            if (nit != st.preview.previewTree->byIdx.end()) node = nit->second;
        }
        if (node != nullptr && st.preview.visualProbeIndex && st.preview.visualProbeAtlas) {
            ok = collectNodeVisualBounds(*node, *st.preview.visualProbeIndex,
                                         *st.preview.visualProbeAtlas, st.preview.sprites, !st.preview.noText,
                                         st.canvas.previewCanvasWidth, st.canvas.previewCanvasHeight, st.preview.gpuFrame,
                                         st.preview.previewRenderOptions.textRasterBackend,st.preview.previewTextRaster.get(),bounds);
        }
        it = st.preview.visualBounds.emplace(idx, bounds).first;
        if (!ok) return nullptr;   // 失败也留在缓存里，避免每帧重复探测
    }
    return measureBoundsValid(it->second) ? &it->second : nullptr;
}

static bool measurementTargetSelected(WorkspaceState& st, MeasureTarget& out) {
    if (st.search.selDyn >= 0) {
        for (const DynGeom& g : st.canvas.dynGeom) {
            if (g.rowIndex != st.search.selDyn || g.r <= g.l || g.b <= g.t) continue;
            out.control = {g.l, g.t, g.r, g.b};
            out.dynamic = true;
            out.id = g.rowIndex;
            if (g.rowIndex < static_cast<int>(st.search.dynRows.size())) out.name = st.search.dynRows[g.rowIndex].name;
            return true;
        }
        return false;
    }
    if (st.selection.selHit < 0 || st.selection.selHit >= static_cast<int>(st.selection.hits.size())) return false;
    const SelectionState::HitNode& h = st.selection.hits[st.selection.selHit];
    out.control = {h.l, h.t, h.r, h.b};
    out.id = h.itemIndex;
    out.name = h.name;
    if (const MeasureBounds* vb = lookupVisualBounds(st, h.itemIndex)) {
        out.visual = *vb;
        out.hasVisual = true;
    }
    return measureBoundsValid(out.control);
}

static bool measurementTargetHovered(WorkspaceState& st, MeasureTarget& out) {
    if (!st.canvas.dynHoverCands.empty()) {
        const int gi = st.canvas.dynHoverCands[st.canvas.dynHoverIdx % static_cast<int>(st.canvas.dynHoverCands.size())];
        if (gi >= 0 && gi < static_cast<int>(st.canvas.dynGeom.size())) {
            const DynGeom& g = st.canvas.dynGeom[gi];
            if (g.r > g.l && g.b > g.t) {
                out.control = {g.l, g.t, g.r, g.b};
                out.dynamic = true;
                out.id = g.rowIndex;
                if (g.rowIndex < static_cast<int>(st.search.dynRows.size())) out.name = st.search.dynRows[g.rowIndex].name;
                return true;
            }
        }
        return false;
    }
    if (st.selection.hoverCands.empty()) return false;
    const int hi = st.selection.hoverCands[st.selection.hoverIdx % static_cast<int>(st.selection.hoverCands.size())];
    if (hi < 0 || hi >= static_cast<int>(st.selection.hits.size())) return false;
    const SelectionState::HitNode& h = st.selection.hits[hi];
    out.control = {h.l, h.t, h.r, h.b};
    out.id = h.itemIndex;
    out.name = h.name;
    if (const MeasureBounds* vb = lookupVisualBounds(st, h.itemIndex)) {
        out.visual = *vb;
        out.hasVisual = true;
    }
    return measureBoundsValid(out.control);
}

static bool measurementSameTarget(const MeasureTarget& a, const MeasureTarget& b) {
    return a.dynamic == b.dynamic && a.id == b.id;
}

// 由节点树路径构造测距目标：控件 bounds 取骨架 bounds，视觉 bounds 取渲染时记录的非透明像素边界。
// 节点树能选到画布命中列表覆盖不到的行（隐藏节点、被父级裁剪等），故测距不能只依赖 hits。

static bool measurementTargetFromPath(WorkspaceState& st, const std::vector<int>& path, MeasureTarget& out) {
    if (path.empty()) return false;
    const ordered_json& entry = *nodeEntryByPath(st, path);
    const ordered_json& bounds = pr::member(entry, "bounds");
    if (!pr::member(bounds, "left").is_number() || !pr::member(bounds, "top").is_number() ||
        !pr::member(bounds, "width").is_number() || !pr::member(bounds, "height").is_number()) {
        return false;
    }
    const float l = static_cast<float>(pr::numOr(pr::member(bounds, "left"), 0.0));
    const float t = static_cast<float>(pr::numOr(pr::member(bounds, "top"), 0.0));
    out.control = {l, t, l + static_cast<float>(pr::numOr(pr::member(bounds, "width"), 0.0)),
                   t + static_cast<float>(pr::numOr(pr::member(bounds, "height"), 0.0))};
    if (!measureBoundsValid(out.control)) return false;
    out.id = pr::intOr(pr::member(entry, "itemIndex"), -1);
    out.name = pr::strOr(pr::member(entry, "name"), "");
    out.dynamic = false;
    if (const MeasureBounds* vb = lookupVisualBounds(st, out.id)) {
        out.visual = *vb;
        out.hasVisual = true;
    }
    return true;
}

// 解析本帧要显示的测距：选中项优先取画布命中（含动态控件），退回节点树选中路径；
// 悬停项节点树优先——鼠标在树上时画布悬停已清空，两者不会同时成立。
// 非 const：视觉边界在这里按需探测（见 lookupVisualBounds）。
MeasureSource resolveMeasurement(WorkspaceState& st, MeasureTarget& selected, MeasureTarget& hovered) {
    if (!measurementTargetSelected(st, selected)
        && !measurementTargetFromPath(st, st.selection.selPath, selected)) {
        return MeasureSource::None;
    }
    if (!st.selection.treeHoverPath.empty() && measurementTargetFromPath(st, st.selection.treeHoverPath, hovered)) {
        return MeasureSource::Tree;
    }
    if (measurementTargetHovered(st, hovered)) return MeasureSource::Canvas;
    return MeasureSource::None;
}

static void addMeasureSegment(std::vector<MeasureSegment>& out, float x0, float y0,
                       float x1, float y1, bool includeZero ) {
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) return;
    const float value = std::sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));
    if (value <= 0.0001f && !includeZero) return;
    out.push_back({ImVec2(x0, y0), ImVec2(x1, y1), value});
}

static void addInsetSegments(const MeasureBounds& outer, const MeasureBounds& inner,
                      std::vector<MeasureSegment>& out, bool includeZero) {
    const float midX = (inner.l + inner.r) * 0.5f;
    const float midY = (inner.t + inner.b) * 0.5f;
    if (inner.l - outer.l >= 0.0f) addMeasureSegment(out, outer.l, midY, inner.l, midY, includeZero);
    if (outer.r - inner.r >= 0.0f) addMeasureSegment(out, inner.r, midY, outer.r, midY, includeZero);
    if (inner.t - outer.t >= 0.0f) addMeasureSegment(out, midX, outer.t, midX, inner.t, includeZero);
    if (outer.b - inner.b >= 0.0f) addMeasureSegment(out, midX, inner.b, midX, outer.b, includeZero);
}

static void buildMeasureSegments(const MeasureBounds& a, const MeasureBounds& b,
                          std::vector<MeasureSegment>& out) {
    if (!measureBoundsValid(a) || !measureBoundsValid(b)) return;
    const float overlapW = std::min(a.r, b.r) - std::max(a.l, b.l);
    const float overlapH = std::min(a.b, b.b) - std::max(a.t, b.t);
    constexpr float eps = 0.0001f;
    if (overlapW <= eps || overlapH <= eps) {
        if (overlapW <= eps) {
            const bool aFirst = a.r <= b.l;
            const float x0 = aFirst ? a.r : b.r;
            const float x1 = aFirst ? b.l : a.l;
            const float y = (a.t + a.b + b.t + b.b) * 0.25f;
            addMeasureSegment(out, x0, y, x1, y);
        }
        if (overlapH <= eps) {
            const bool aFirst = a.b <= b.t;
            const float y0 = aFirst ? a.b : b.b;
            const float y1 = aFirst ? b.t : a.t;
            const float x = (a.l + a.r + b.l + b.r) * 0.25f;
            addMeasureSegment(out, x, y0, x, y1);
        }
        return;
    }
    const bool aContains = a.l <= b.l + eps && a.r + eps >= b.r
        && a.t <= b.t + eps && a.b + eps >= b.b;
    const bool bContains = b.l <= a.l + eps && b.r + eps >= a.r
        && b.t <= a.t + eps && b.b + eps >= a.b;
    if (aContains || bContains) {
        if (!(aContains && bContains)) {
            addInsetSegments(aContains ? a : b, aContains ? b : a, out, true);
        }
        return;
    }
    const MeasureBounds intersection{
        std::max(a.l, b.l), std::max(a.t, b.t), std::min(a.r, b.r), std::min(a.b, b.b)};
    addInsetSegments(a, intersection, out, false);
    addInsetSegments(b, intersection, out, false);
}

static bool measureBoundsSame(const MeasureBounds& a, const MeasureBounds& b) {
    constexpr float eps = 0.1f;
    return std::fabs(a.l - b.l) <= eps && std::fabs(a.t - b.t) <= eps
        && std::fabs(a.r - b.r) <= eps && std::fabs(a.b - b.b) <= eps;
}

// 画一条测距线（两端短刻度 + 中部数值标签）。
// `lateral`：把整条线沿其法线平移的屏幕像素数。控件测距与视觉测距往往落在同一位置，
// 两组线重叠后就都看不清；调用方让它们分别取 -lateral / +lateral 拉开，数值标签再放到
// 各自「偏离方向」的外侧，这样两组线和数值互不遮挡。

static void drawMeasureSegments(Application& app, ImDrawList* dl, const std::vector<MeasureSegment>& segments,
                         const ImVec2& org, float zoom, ImU32 color, float lateral ) {
    for (const MeasureSegment& s : segments) {
        const ImVec2 a0(org.x + s.a.x * zoom, org.y + s.a.y * zoom);
        const ImVec2 b0(org.x + s.b.x * zoom, org.y + s.b.y * zoom);
        const float dx = b0.x - a0.x, dy = b0.y - a0.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        const float nx = len > 0.001f ? -dy / len : 0.0f;
        const float ny = len > 0.001f ? dx / len : -1.0f;
        const ImVec2 a(a0.x + nx * lateral, a0.y + ny * lateral);
        const ImVec2 b(b0.x + nx * lateral, b0.y + ny * lateral);
        dl->AddLine(a, b, color, 1.5f);
        dl->AddLine(ImVec2(a.x - nx * 3.0f, a.y - ny * 3.0f),
                    ImVec2(a.x + nx * 3.0f, a.y + ny * 3.0f), color, 1.5f);
        dl->AddLine(ImVec2(b.x - nx * 3.0f, b.y - ny * 3.0f),
                    ImVec2(b.x + nx * 3.0f, b.y + ny * 3.0f), color, 1.5f);
        char text[64];
        std::snprintf(text, sizeof(text), "%.1f px", static_cast<double>(s.value));
        const ImVec2 ts = ImGui::CalcTextSize(text);
        const ImVec2 mid((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        // 标签沿法线放到线外侧：平移方向为正就放 +n 侧，为负就放 -n 侧（平移为 0 时统一放 +n 侧）。
        const float side = lateral < 0.0f ? -1.0f : 1.0f;
        const float ext = std::fabs(nx) * ts.x * 0.5f + std::fabs(ny) * ts.y * 0.5f;
        const float gap = 4.0f * app.theme.scale + ext;
        const ImVec2 anchor(mid.x + nx * side * gap, mid.y + ny * side * gap);
        const ImVec2 pos(anchor.x - ts.x * 0.5f, anchor.y - ts.y * 0.5f);
        dl->AddRectFilled(ImVec2(pos.x - 2.0f, pos.y - 1.0f),
                          ImVec2(pos.x + ts.x + 2.0f, pos.y + ts.y + 1.0f),
                          IM_COL32(0x11, 0x18, 0x20, 0xe8));
        dl->AddText(pos, color, text);
    }
}

// 在已解析出的两个测距目标之间绘制控件（蓝）与视觉（橙）两组测距；
// 两组同时存在时沿法线反向拉开，避免线与数值重叠。
void drawMeasurementPair(Application& app, ImDrawList* dl, const ImVec2& org, float zoom,
                         const MeasureTarget& selected, const MeasureTarget& hovered) {
    if (!measureBoundsValid(selected.control) || !measureBoundsValid(hovered.control)) return;
    if (measurementSameTarget(selected, hovered)) return;
    const ImU32 controlColor = IM_COL32(0x00, 0x99, 0xff, 0xff);
    const ImU32 visualColor = IM_COL32(0xff, 0x9f, 0x43, 0xff);
    const MeasureBounds selectedVisual = selected.hasVisual ? selected.visual : selected.control;
    const MeasureBounds hoveredVisual = hovered.hasVisual ? hovered.visual : hovered.control;
    const bool showVisual = !measureBoundsSame(selectedVisual, selected.control)
        || !measureBoundsSame(hoveredVisual, hovered.control);
    const float lateral = showVisual ? 8.0f * app.theme.scale : 0.0f;
    std::vector<MeasureSegment> control;
    buildMeasureSegments(selected.control, hovered.control, control);
    drawMeasureSegments(app, dl, control, org, zoom, controlColor, -lateral);
    if (showVisual) {
        std::vector<MeasureSegment> visual;
        buildMeasureSegments(selectedVisual, hoveredVisual, visual);
        drawMeasureSegments(app, dl, visual, org, zoom, visualColor, +lateral);
    }
}

void drawMeasurementOverlay(Application& app, WorkspaceState& st, ImDrawList* dl, const ImVec2& org, float zoom) {
    if (!st.canvas.showSpacing) return;
    MeasureTarget selected, hovered;
    if (!measurementTargetSelected(st, selected) || !measurementTargetHovered(st, hovered)
        || measurementSameTarget(selected, hovered)) return;
    drawMeasurementPair(app, dl, org, zoom, selected, hovered);
}

static ordered_json measurementBoundsJson(const MeasureBounds& b) {
    return ordered_json{{"left", b.l}, {"top", b.t}, {"right", b.r}, {"bottom", b.b},
                        {"width", b.r - b.l}, {"height", b.b - b.t}};
}

static ordered_json measurementSegmentsJson(const std::vector<MeasureSegment>& segments) {
    ordered_json out = ordered_json::array();
    for (const MeasureSegment& s : segments) {
        out.push_back(ordered_json{{"a", {s.a.x, s.a.y}}, {"b", {s.b.x, s.b.y}},
                                   {"px", s.value}});
    }
    return out;
}

static ordered_json measurementReport(const MeasureTarget& selected, const MeasureTarget& hovered,
                                      const char* source, bool enabled) {
    ordered_json out = ordered_json::object();
    if (measurementSameTarget(selected, hovered)) {
        out["active"] = false;
        return out;
    }
    out["active"] = true;
    out["enabled"] = enabled;
    out["source"] = source;
    out["selected"] = ordered_json{{"name", selected.name}, {"id", selected.id},
                                    {"dynamic", selected.dynamic}};
    out["hovered"] = ordered_json{{"name", hovered.name}, {"id", hovered.id},
                                   {"dynamic", hovered.dynamic}};
    out["selectedControl"] = measurementBoundsJson(selected.control);
    out["hoveredControl"] = measurementBoundsJson(hovered.control);
    const MeasureBounds selectedVisual = selected.hasVisual ? selected.visual : selected.control;
    const MeasureBounds hoveredVisual = hovered.hasVisual ? hovered.visual : hovered.control;
    std::vector<MeasureSegment> control, visual;
    buildMeasureSegments(selected.control, hovered.control, control);
    buildMeasureSegments(selectedVisual, hoveredVisual, visual);
    out["control"] = measurementSegmentsJson(control);
    out["visual"] = measurementSegmentsJson(visual);
    out["visualDifferent"] = !measureBoundsSame(selectedVisual, selected.control)
        || !measureBoundsSame(hoveredVisual, hovered.control);
    out["selectedVisual"] = measurementBoundsJson(selectedVisual);
    out["hoveredVisual"] = measurementBoundsJson(hoveredVisual);
    out["coordinateSpace"]="document";out["unit"]="px";out["xDirection"]="right";out["yDirection"]="down";
    out["controlMetrics"]=prefab_ai::measurementGeometry(out["selectedControl"],out["hoveredControl"]);
    out["visualMetrics"]=prefab_ai::measurementGeometry(out["selectedVisual"],out["hoveredVisual"]);
    out["visualStatus"]={{"a",{{"available",selected.hasVisual},{"fallbackUsed",!selected.hasVisual},{"actualKind",selected.hasVisual?"visual":"control"}}},
                         {"b",{{"available",hovered.hasVisual},{"fallbackUsed",!hovered.hasVisual},{"actualKind",hovered.hasVisual?"visual":"control"}}}};
    if(!selected.hasVisual)out["visualStatus"]["a"]["fallbackReason"]="visual_unavailable";
    if(!hovered.hasVisual)out["visualStatus"]["b"]["fallbackReason"]="visual_unavailable";
    return out;
}

ordered_json buildMeasurementReport(WorkspaceState& st) {
    MeasureTarget selected, hovered;
    const MeasureSource source = resolveMeasurement(st, selected, hovered);
    if (source == MeasureSource::None) return {{"active", false}};
    return measurementReport(selected, hovered, source == MeasureSource::Tree ? "tree" : "canvas", st.canvas.showSpacing);
}

ordered_json buildMeasurementReport(WorkspaceState& st, int a, int b) {
    MeasureTarget selected, hovered;
    std::vector<int> aPath{0}, bPath{0};
    if (!findPathByItemIndex(st.preview.skeleton, aPath, a) ||
        !findPathByItemIndex(st.preview.skeleton, bPath, b) ||
        !measurementTargetFromPath(st, aPath, selected) ||
        !measurementTargetFromPath(st, bPath, hovered)) return {{"active", false}};
    return measurementReport(selected, hovered, "explicit", st.canvas.showSpacing);
}
}
