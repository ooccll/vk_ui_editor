#pragma once
#include "prefab_edit.h"
#include "layout_world.h"
#include "raster_image.h"
#include <algorithm>
#include <cmath>
#include <functional>

namespace reference {
struct Node {
    int id = -1, parentId = -1;
    uint64_t parentToken = 0;
    std::string path, name;
    std::shared_ptr<const pr::Image> image;
    float x = 0, y = 0, width = 0, height = 0, opacity = .5f;
    bool visible = true;
};
struct Identity {
    int id;
    uint64_t token;
};
// Per-workspace, per-document preview state; never serialized into EditDocument.
struct Scene {
    // Keep object identities alive while this workspace temporarily visits another prefab.
    std::shared_ptr<inspector::EditDocument> owner;
    std::map<int, Node> nodes;
    std::map<int, std::vector<Identity>> orders;
    // 参考图 token 必须能被 AI 客户端的 JSON 数字（IEEE double）精确表示：
    // 2^52 以上再叠加大整数会丢精度，导致模型回传 token 与服务端不一致。
    static uint64_t temporaryToken(int id) {
        return (UINT64_C(1) << 52) | (static_cast<uint64_t>(-static_cast<int64_t>(id)) & 0xffffffffULL);
    }
    uint64_t token(const inspector::EditDocument& doc, int id) const {
        return nodes.count(id) ? temporaryToken(id) : doc.objectToken(id);
    }
    int parent(const inspector::EditDocument& doc, int id) const {
        auto it = nodes.find(id);
        return it == nodes.end() ? parentNodeId(doc.doc.arr, id) : it->second.parentId;
    }
    void remove(int id) {
        std::vector<int> children;
        for (const auto& pair : nodes) if (pair.second.parentId == id) children.push_back(pair.first);
        for (int child : children) remove(child);
        nodes.erase(id); orders.erase(id);
        if (nodes.empty()) owner.reset();
        for (auto& pair : orders) {
            auto& list = pair.second;
            list.erase(std::remove_if(list.begin(), list.end(), [id](const Identity& entry) { return entry.id == id; }), list.end());
        }
    }
    void reconcile(const inspector::EditDocument& doc) {
        std::vector<int> retired;
        for (const auto& pair : nodes) {
            const auto& n = pair.second;
            if (!n.parentToken || token(doc, n.parentId) != n.parentToken ||
                (!nodes.count(n.parentId) && (!doc.validObject(n.parentId) || !isNode(doc.doc.arr[n.parentId]))))
                retired.push_back(n.id);
        }
        for (int id : retired) remove(id);
        std::set<int> parents;
        for (const auto& pair : nodes) parents.insert(pair.second.parentId);
        for (auto it = orders.begin(); it != orders.end();) {
            if (!parents.count(it->first)) it = orders.erase(it);
            else ++it;
        }
        for (int p : parents) {
            std::vector<int> real = nodes.count(p) ? std::vector<int>{} : childIds(doc.doc.arr, p);
            auto& old = orders[p];
            std::vector<Identity> next;
            size_t realIndex = 0;
            std::set<int> used;
            // Preserve temporary slots, while ordinary children always follow the document's order.
            for (const auto& entry : old) {
                if (token(doc, entry.id) != entry.token || parent(doc, entry.id) != p) continue;
                if (nodes.count(entry.id)) { next.push_back(entry); used.insert(entry.id); }
                else if (realIndex < real.size()) {
                    const int id = real[realIndex++]; next.push_back({id, doc.objectToken(id)});
                }
            }
            while (realIndex < real.size()) {
                const int id = real[realIndex++]; next.push_back({id, doc.objectToken(id)});
            }
            // New reference nodes append after all existing children.
            for (auto it = nodes.rbegin(); it != nodes.rend(); ++it)
                if (it->second.parentId == p && !used.count(it->first))
                    next.push_back({it->first, temporaryToken(it->first)});
            old = std::move(next);
        }
    }
    std::vector<int> children(const inspector::EditDocument& doc, int p) const {
        auto it = orders.find(p);
        if (it == orders.end()) return nodes.count(p) ? std::vector<int>{} : childIds(doc.doc.arr, p);
        std::vector<int> result;
        for (const auto& entry : it->second) result.push_back(entry.id);
        return result;
    }
    bool canStep(const inspector::EditDocument& doc, int id, int step) const {
        if (!nodes.count(id)) return false;
        auto list = children(doc, parent(doc, id));
        auto it = std::find(list.begin(), list.end(), id);
        return it != list.end() && (step < 0 ? it != list.begin() : it + 1 != list.end());
    }
    bool step(const inspector::EditDocument& doc, int id, int direction) {
        reconcile(doc);
        if (!canStep(doc, id, direction)) return false;
        auto& list = orders.at(parent(doc, id));
        auto it = std::find_if(list.begin(), list.end(), [id](const Identity& e) { return e.id == id; });
        std::iter_swap(it, it + (direction < 0 ? -1 : 1)); return true;
    }
    std::string canMove(const inspector::EditDocument& doc, int source, int target, inspector::NodeMovePlacement place) const {
        if (!nodes.count(source) || !token(doc, target)) return "移动目标已失效";
        if (source == target) return "不能移动到自身";
        if (target == rootId(doc.doc.arr) && place != inspector::NodeMovePlacement::AsChild) return "不能插入到根节点前后";
        const int p = place == inspector::NodeMovePlacement::AsChild ? target : parent(doc, target);
        std::set<int> visited;
        for (int id = p; id != -1; id = parent(doc, id)) {
            if (id == source || !visited.insert(id).second) return "不能移动到自身的后代";
        }
        return {};
    }
    bool move(const inspector::EditDocument& doc, int source, int target, inspector::NodeMovePlacement place) {
        reconcile(doc);
        if (!canMove(doc, source, target, place).empty()) return false;
        const int p = place == inspector::NodeMovePlacement::AsChild ? target : parent(doc, target);
        auto destination = children(doc, p);
        auto& old = orders[nodes.at(source).parentId];
        old.erase(std::remove_if(old.begin(), old.end(), [source](const Identity& e) { return e.id == source; }), old.end());
        destination.erase(std::remove(destination.begin(), destination.end(), source), destination.end());
        auto at = place == inspector::NodeMovePlacement::AsChild ? destination.end() : std::find(destination.begin(), destination.end(), target);
        if (place == inspector::NodeMovePlacement::After && at != destination.end()) ++at;
        destination.insert(at, source);
        nodes.at(source).parentId = p; nodes.at(source).parentToken = token(doc, p);
        auto& list = orders[p]; list.clear();
        for (int id : destination) list.push_back({id, token(doc, id)});
        return true;
    }
    // Attach AFTER real layout/animation: references must never alter Layout or auto-centering.
    void inject(pr::PrefabTree& tree, const inspector::EditDocument& doc) {
        reconcile(doc);
        std::function<void(pr::Node*)> visit = [&](pr::Node* parentNode) {
            auto found = orders.find(parentNode->idx);
            if (found != orders.end()) {
                std::vector<pr::Node*> merged;
                for (const auto& entry : found->second) {
                    auto ref = nodes.find(entry.id);
                    if (ref != nodes.end()) {
                        const auto& stored = ref->second;
                        auto n = std::make_unique<pr::Node>();
                        n->idx = stored.id; n->name = stored.name; n->parent = parentNode; n->prefabRoot = tree.root;
                        n->width = stored.width; n->height = stored.height;
                        n->posX = stored.x; n->posY = stored.y; n->opacity = stored.opacity * 255.;
                        n->active = stored.visible; n->externalImage = stored.image;
                        n->worldScaleX = parentNode->worldScaleX; n->worldScaleY = parentNode->worldScaleY;
                        n->worldRotationZ = parentNode->worldRotationZ;
                        n->linA = parentNode->linA; n->linB = parentNode->linB;
                        n->linC = parentNode->linC; n->linD = parentNode->linD; n->hasLinear = true;
                        n->worldAnchorX = parentNode->worldAnchorX + n->linA * n->posX + n->linC * n->posY;
                        n->worldAnchorY = parentNode->worldAnchorY + n->linB * n->posX + n->linD * n->posY;
                        pr::updateWorldBounds(n.get());
                        merged.push_back(n.get()); tree.byIdx[n->idx] = n.get(); tree.storage.push_back(std::move(n));
                    } else if (tree.byIdx.count(entry.id)) merged.push_back(tree.byIdx.at(entry.id));
                }
                parentNode->children = std::move(merged);
            }
            for (auto* child : parentNode->children) visit(child);
        };
        if (tree.root) visit(tree.root);
    }
};
} // namespace reference
