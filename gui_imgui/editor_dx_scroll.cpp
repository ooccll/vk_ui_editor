#include "editor_context.h"
#include "editor_preview.h"
#include "layout_world.h"
#include <algorithm>
#include <cmath>

namespace editor {
namespace {
struct Point { double x, y; };

Point worldPoint(const pr::Node& node, Point p) {
    return {node.worldAnchorX + node.linA*p.x + node.linC*p.y,
            node.worldAnchorY + node.linB*p.x + node.linD*p.y};
}
bool localPoint(const pr::Node& node, Point world, Point& local) {
    const double det = node.linA*node.linD - node.linB*node.linC;
    if (std::abs(det) < 1e-12) return false;
    const double dx = world.x-node.worldAnchorX, dy = world.y-node.worldAnchorY;
    local = {(node.linD*dx-node.linC*dy)/det, (node.linA*dy-node.linB*dx)/det};
    return std::isfinite(local.x) && std::isfinite(local.y);
}
void place(pr::Node& node, Point world) {
    Point local;
    if (!node.parent || !localPoint(*node.parent, world, local)) return;
    node.posX = local.x;
    node.posY = local.y;
    node.worldAnchorX = world.x;
    node.worldAnchorY = world.y;
    pr::refreshWorldBounds(&node);
}
const ordered_json& field(const ordered_json& data, const char* name) {
    const auto key = std::string("_N$") + name;
    auto it = data.find(key);
    if (it == data.end()) it = data.find(name);
    return it == data.end() ? pr::member(data, (std::string("_")+name).c_str()) : *it;
}
pr::Node* nodeRef(pr::PrefabTree& tree, const ordered_json& ref) {
    const auto it = tree.byIdx.find(refId(ref));
    return it == tree.byIdx.end() ? nullptr : it->second;
}
pr::Node* componentOwner(pr::PrefabTree& tree, const ordered_json& ref, const char* type) {
    const auto it = tree.componentObjects.find(refId(ref));
    if (it == tree.componentObjects.end() || !it->second.is_object() || it->second.value("__type__", "") != type) return nullptr;
    return nodeRef(tree, pr::member(it->second,"node"));
}
void prepareBar(ScrollPreview& state, pr::PrefabTree& tree, pr::Node& view, const ordered_json& scroll,
                pr::Node& content, bool vertical) {
    const auto& enabled = field(scroll, vertical ? "vertical" : "horizontal");
    if (!enabled.is_null() && !pr::truthy(enabled)) return;
    const auto& ref = field(scroll, vertical ? "verticalScrollBar" : "horizontalScrollBar");
    auto* track = componentOwner(tree, ref, "cc.Scrollbar");
    if (!track || !track->active || !track->getEnabledComponent("cc.Scrollbar")) return;
    const auto& data = tree.componentObjects.at(refId(ref));
    auto* handle = componentOwner(tree, field(data,"handleButton"), "cc.Button");
    const bool interactive = handle != nullptr;
    if (!handle) handle = componentOwner(tree, field(data,"handle"), "cc.Sprite");
    if (!handle || !handle->parent || !content.parent) return;
    const double page = vertical ? view.height : view.width;
    const double length = vertical ? content.height : content.width;
    const double trackLength = vertical ? track->height : track->width;
    const auto& viewport = *content.parent;
    const double limit = std::max(0., length-(vertical ? viewport.height : viewport.width));
    if (page <= 0 || trackLength <= 0) return;
    if (limit <= 0 || page >= length) {
        if (interactive) track->opacity = 0;
        return;
    }
    Point anchor{content.posX, content.posY};
    const auto edge = worldPoint(content, {-content.anchorX*content.width, (1-content.anchorY)*content.height});
    Point start;
    if (!localPoint(viewport, edge, start)) return;
    const double original = vertical ? start.y-(1-viewport.anchorY)*viewport.height : -viewport.anchorX*viewport.width-start.x;
    const auto saved = state.offsets.find(track->idx);
    const double offset = std::clamp(saved == state.offsets.end() ? original : saved->second, 0., limit);
    if (vertical) anchor.y += offset-original;
    else anchor.x -= offset-original;
    place(content, worldPoint(viewport, anchor));

    const bool fixed = pr::truthy(field(data,"fixedHandleLength"));
    if (!fixed) {
        handle->anchorX = handle->anchorY = 0;
        (vertical ? handle->height : handle->width) = trackLength*page/length;
    }
    Point pos;
    if (!localPoint(*track, worldPoint(*handle,{0,0}), pos)) return;
    const double travel = trackLength - (vertical ? handle->height : handle->width);
    Point contentStart;
    if (!localPoint(view, worldPoint(content, {-content.anchorX*content.width, -content.anchorY*content.height}), contentStart)) return;
    const double pixels = vertical ? -contentStart.y-view.anchorY*page : -contentStart.x-view.anchorX*page;
    const double fraction = std::clamp(pixels/(length-page), 0., 1.);
    if (vertical) {
        pos.y = travel*fraction + handle->height*handle->anchorY - track->anchorY*trackLength;
        if (!fixed) pos.x = -track->anchorX*track->width + (track->width-handle->width)/2;
    } else {
        pos.x = travel*fraction + handle->width*handle->anchorX - track->anchorX*trackLength;
        if (!fixed) pos.y = -track->anchorY*track->height + (track->height-handle->height)/2;
    }
    place(*handle, worldPoint(*track, pos));
    auto buttonId = [&](const char* key) {
        auto* owner = componentOwner(tree, field(data,key), "cc.Button");
        return owner ? owner->idx : -1;
    };
    const auto& v = field(scroll, "vertical");
    const bool wheelAxis = vertical || (!v.is_null() && !pr::truthy(v));
    state.bars.push_back({view.idx,track->idx,handle->idx,buttonId("decrementButton"),buttonId("incrementButton"),
        vertical,interactive,wheelAxis,offset,limit,page,pr::numOr(field(data,"scrollStep"),0),
        interactive ? pr::numOr(field(data,"wheelScrollStep"),0) : 0});
}
void visitViews(ScrollPreview& state, pr::PrefabTree& tree, pr::Node& node) {
    if (!node.active) return;
    if (auto* view = node.getEnabledComponent("cc.ScrollView")) {
        const auto& data = view->json();
        if (auto* content = nodeRef(tree, field(data,"content"))) {
            prepareBar(state,tree,node,data,*content,false);
            prepareBar(state,tree,node,data,*content,true);
        }
    }
    for (auto* child : node.children) visitViews(state,tree,*child);
}
} // namespace

void applyDxScrollPreview(ScrollPreview& state, pr::PrefabTree& tree) {
    state.bars.clear();
    if (tree.root) visitViews(state,tree,*tree.root);
}

bool updateDxScrollPreview(Application& app, WorkspaceState& st, bool hovered, double x, double y) {
    auto& state = st.preview.scroll;
    auto* tree = st.preview.previewTree.get();
    if (!tree || !tree->root || st.preview.previewInvalidated || state.document.lock() != st.editDocument ||
        state.revision != st.editDocument->revision) return false;
    auto& io = ImGui::GetIO();
    if (io.AppFocusLost || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
        state.drag = -1;
        return false;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && state.drag >= 0) {
        state.drag = -1;
        return true;
    }
    const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const double wheel = io.KeyCtrl ? 0 : io.MouseWheel;
    if (state.drag < 0 && (!hovered || (!clicked && !wheel))) return false;
    auto hits = [&](int id) {
        auto it = tree->byIdx.find(id);
        return it != tree->byIdx.end() && hitsPreviewControl(st.preview,*it->second,x,y);
    };
    for (auto it = state.bars.rbegin(); it != state.bars.rend(); ++it) {
        const auto& bar = *it;
        if (state.drag >= 0 && bar.track != state.drag) continue;
        auto& track = *tree->byIdx.at(bar.track);
        auto& handle = *tree->byIdx.at(bar.handle);
        double next = bar.offset;
        if (wheel && state.drag < 0 && bar.wheelAxis && (hits(bar.view) || hits(bar.track))) {
            next -= wheel * (bar.wheelStep > 0 ? bar.wheelStep : 12);
        } else if (bar.interactive && (clicked || state.drag == bar.track)) {
            Point point, center;
            if (!localPoint(track,{x,y},point) || !localPoint(track,worldPoint(handle,{0,0}),center)) continue;
            const double cursor = bar.vertical ? point.y : point.x;
            const double handlePos = bar.vertical ? center.y : center.x;
            if (state.drag == bar.track) {
                const double length = bar.vertical ? track.height : track.width;
                const double thumb = bar.vertical ? handle.height : handle.width;
                if (length <= thumb) return true;
                const double fraction = (cursor + state.grabOffset + length*(bar.vertical ? track.anchorY : track.anchorX)
                    - thumb*(bar.vertical ? handle.anchorY : handle.anchorX))/(length-thumb);
                next = bar.limit*(bar.vertical ? 1-fraction : fraction);
            } else if (hits(bar.decrement)) next -= bar.arrowStep > 0 ? bar.arrowStep : bar.page;
            else if (hits(bar.increment)) next += bar.arrowStep > 0 ? bar.arrowStep : bar.page;
            else if (hits(bar.handle)) {
                state.drag = bar.track;
                state.grabOffset = handlePos-cursor;
                return true;
            } else if (hits(bar.track)) next += ((cursor < handlePos) == bar.vertical ? 1 : -1)*bar.page;
            else continue;
        } else continue;
        next = std::clamp(next, 0., bar.limit);
        if (std::abs(next-bar.offset) > 1e-6) {
            state.offsets[bar.track] = next;
            renderPrefab(app,st,st.currentAbs);
        }
        return true;
    }
    state.drag = -1;
    return false;
}
} // namespace editor
