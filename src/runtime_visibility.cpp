// runtime_visibility.cpp — 复现 cc.ToggleObject 的显隐语义
//
// 引擎实现见 tools/CocosCreator/engine/cocos2d/core/components/CCToggleObject.js：
//   toggleCallback() {
//     for (const n of this.activateList)   n.active = this._toggle.isChecked;
//     for (const n of this.deactivateList) n.active = !this._toggle.isChecked;
//   }
// 该回调在 start() 里执行一次、并在 toggle 事件里再次执行。静态预览只读序列化的
// _active，遇到“未选中”那一侧未同步的预制会同时显示两组节点，故在此做等价覆盖。
#include "runtime_visibility.h"
#include "dx_toggle.h"
#include "json_util.h"

#include <vector>

namespace pr {
namespace {

// 沿父链判断节点是否处于激活层级。调用时 tree 尚未被覆盖，读到的是序列化 _active。
bool activeInHierarchy(const Node* node) {
    for (const Node* n = node; n != nullptr; n = n->parent) {
        if (!n->active) return false;
    }
    return true;
}

// 从 ToggleObject 的 _toggle 引用解析出 cc.Toggle 的 isChecked
bool resolveToggleChecked(const PrefabTree& tree, const ordered_json& toggleObject,
                          bool dxProject, const DxTogglePreview* preview, bool& outChecked) {
    const int toggleId = refId(member(toggleObject, "_toggle"));
    if (toggleId < 0) return false;
    auto it = tree.componentObjects.find(toggleId);
    if (it == tree.componentObjects.end()) return false;
    if (typeOf(it->second) != "cc.Toggle") return false;
    outChecked = dxProject ? effectiveDxToggleState(it->second, refId(member(it->second, "node")), preview).checked
                           : truthy(member(it->second, "_N$isChecked"));
    return true;
}

// 按给定布尔值改写列表中每个引用节点的 active；null 槽与失效引用原样跳过
void applyList(PrefabTree& tree, const ordered_json& list, bool value) {
    if (!list.is_array()) return;
    for (const ordered_json& ref : list) {
        const int id = refId(ref);
        if (id < 0) continue;
        auto it = tree.byIdx.find(id);
        if (it == tree.byIdx.end() || it->second == nullptr) continue;
        it->second->active = value;
    }
}

void applyOverridesForTree(PrefabTree& tree, bool dxProject, const DxTogglePreview* preview) {
    if (tree.root == nullptr) return;

    // 先冻结待处理的 ToggleObject：判断激活层级必须基于覆盖前的状态，否则先应用的
    // 覆盖会改变后续判定（引擎里 start() 也只在节点首次激活时触发）。
    std::vector<Comp*> pending;
    for (const std::unique_ptr<Node>& nodePtr : tree.storage) {
        Node* node = nodePtr.get();
        if (node == nullptr) continue;
        Comp* comp = node->getComponent("cc.ToggleObject");
        if (comp == nullptr || !comp->enabled()) continue;
        if (!activeInHierarchy(node)) continue;
        pending.push_back(comp);
    }

    for (Comp* comp : pending) {
        bool checked = false;
        if (!resolveToggleChecked(tree, comp->json(), dxProject, preview, checked)) continue;
        applyList(tree, member(comp->json(), "activateList"), checked);
        applyList(tree, member(comp->json(), "deactivateList"), !checked);
    }

    // 注入的动态子控件各有独立的解析树，同样处理
    for (const std::unique_ptr<PrefabTree>& injected : tree.injectedTrees) {
        if (injected != nullptr) applyOverridesForTree(*injected, dxProject, nullptr);
    }
}

} // namespace

void applyRuntimeVisibilityOverrides(PrefabTree& tree, bool dxProject, const DxTogglePreview* preview) {
    applyOverridesForTree(tree, dxProject, preview);
}

} // namespace pr
