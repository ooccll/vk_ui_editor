#pragma once
#include "prefab_cli.h"
#include "json_util.h"
#include <algorithm>

namespace inspector {

struct ColliderNodeBounds {
    double width, height, anchorX, anchorY;
};

// The editor executable supplies its asset index and texture decoder. Independent
// document tools can still initialize colliders for nodes with no sprite frame.
using ReadColliderContour = bool (*)(const fs::path&, const std::string&, const ColliderNodeBounds&, ordered_json&);
inline ReadColliderContour readColliderContour = nullptr;

inline ordered_json colliderPoint(double x, double y) {
    return {{"__type__", "cc.Vec2"}, {"x", x}, {"y", y}};
}

inline void initializeCollider(const ordered_json& objects, int nodeId, ordered_json& collider,
                               const fs::path& prefabPath) {
    const auto type = pr::typeOf(collider);
    const bool box = type == "cc.BoxCollider" || type == "cc.PhysicsBoxCollider";
    const bool circle = type == "cc.CircleCollider" || type == "cc.PhysicsCircleCollider";
    if (!box && !circle && type != "cc.PhysicsChainCollider") return;
    const auto& node = objects[nodeId];
    const auto& size = pr::member(node, "_contentSize");
    const auto& anchor = pr::member(node, "_anchorPoint");
    const ColliderNodeBounds bounds{pr::numOr(pr::member(size, "width"), 0), pr::numOr(pr::member(size, "height"), 0),
        pr::numOr(pr::member(anchor, "x"), 0.5), pr::numOr(pr::member(anchor, "y"), 0.5)};
    const double w = bounds.width, h = bounds.height;
    if (box) {
        if (w != 0 && h != 0) {
            collider["_size"] = {{"__type__", "cc.Size"}, {"width", std::max(0.0, w)}, {"height", std::max(0.0, h)}};
            collider["_offset"] = colliderPoint((0.5 - bounds.anchorX) * w, (0.5 - bounds.anchorY) * h);
        }
        return;
    }
    if (circle) {
        const double radius = std::max(w, h);
        if (radius != 0) collider["_radius"] = std::max(0.0, radius);
        return;
    }
    if (readColliderContour && !prefabPath.empty()) {
        for (int id : compIds(objects, nodeId)) {
            const auto& component = objects[id];
            if (pr::typeOf(component) != "cc.Sprite") continue;
            const auto& frame = pr::firstNonNull(component, "_spriteFrame", "spriteFrame", "_N$spriteFrame");
            const auto uuid = pr::strOr(pr::member(frame, "__uuid__"), "");
            if (!uuid.empty() && readColliderContour(prefabPath, uuid, bounds, collider["points"])) return;
            break;
        }
    }
    if (w == 0 && h == 0) {
        collider["points"] = {colliderPoint(-50, -50), colliderPoint(50, -50),
                              colliderPoint(50, 50), colliderPoint(-50, 50)};
    } else {
        const double left = -bounds.anchorX * w, bottom = -bounds.anchorY * h;
        collider["points"] = {colliderPoint(left, bottom), colliderPoint(left, bottom + h),
                              colliderPoint(left + w, bottom + h), colliderPoint(left + w, bottom)};
    }
}

} // namespace inspector
