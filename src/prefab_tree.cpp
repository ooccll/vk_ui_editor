// prefab_tree.cpp — prefab JSON → 节点/组件树（对应 prefab_parser.py）
#include "prefab_tree.h"
#include "dx_text_catalog.h"
#include "json_util.h"
#include "prof.h"

#include <deque>
#include <set>

namespace pr {

namespace {

// _trs.array 的第 i 项；越界或非数返回 def
double trsAt(const ordered_json& trs, size_t i, double def) {
    if (!trs.is_array() || i >= trs.size()) return def;
    const ordered_json& v = trs[i];
    return v.is_number() ? v.get<double>() : def;
}

} // namespace

bool Comp::enabled() const {
    const ordered_json& v = member(*data, "_enabled");
    if (v.is_null()) return true;   // data.get("_enabled", True)
    return truthy(v);
}

std::string Node::effectiveText(const Comp& component) const {
    if (const auto* text = localizedTextFor(component)) return *text;
    return strOr(firstNonNull(component.json(), "_N$string", "_string"), "");
}

std::string Node::displayedLabelText(const Comp& label) const {
    return labelEllipsis ? labelEllipsis->displayText : effectiveText(label);
}

double Node::effectiveScaleX() const {
    return labelFontScheme ? scaleX * labelFontScheme->scale : scaleX;
}

double Node::effectiveScaleY() const {
    return labelFontScheme ? scaleY * labelFontScheme->scale : scaleY;
}

Comp* Node::getComponent(const std::string& type) {
    for (auto& c : comps) {
        if (c.type == type && (c.owner == nullptr || c.owner == this)) return &c;
    }
    return nullptr;
}

Comp* Node::getEnabledComponent(const std::string& type) {
    Comp* c = getComponent(type);
    return (c != nullptr && c->enabled()) ? c : nullptr;
}

std::vector<Comp*> Node::getComponents(const std::string& type) {
    std::vector<Comp*> out;
    for (auto& c : comps) {
        if (c.type == type && (c.owner == nullptr || c.owner == this)) out.push_back(&c);
    }
    return out;
}

bool parsePrefabTree(const std::string& jsonText, PrefabTree& out, std::string& err) {
    ProfScope _p("  parse: nlohmann");
    ordered_json data;
    try {
        data = ordered_json::parse(jsonText);   // nlohmann 默认跳过 UTF-8 BOM
    } catch (const std::exception& e) {
        err = std::string("JSON 解析失败: ") + e.what();
        return false;
    }
    return parsePrefabTreeData(data, out, err);
}

bool parsePrefabTreeData(const ordered_json& data, PrefabTree& out, std::string& err) {
    ProfScope _p("  parse: pass1 nodes/comps");
    if (!data.is_array()) {
        err = "不是合法的 prefab 文件（应为 JSON 数组）";
        return false;
    }

    // 第一遍：建节点对象，收集内置及通过 node 引用绑定的扩展组件对象。
    for (size_t i = 0; i < data.size(); i++) {
        const ordered_json& obj = data[i];
        const std::string t = typeOf(obj);
        if (t == "cc.Node") {
            auto node = std::make_unique<Node>();
            node->idx = static_cast<int>(i);
            node->name = strOr(member(obj, "_name"), "");
            node->active = truthy(member(obj, "_active"));
            node->width = numOr(member(member(obj, "_contentSize"), "width"), 0.0);
            node->height = numOr(member(member(obj, "_contentSize"), "height"), 0.0);
            node->anchorX = numOr(member(member(obj, "_anchorPoint"), "x"), 0.5);
            node->anchorY = numOr(member(member(obj, "_anchorPoint"), "y"), 0.5);

            // Python 侧缺 _trs 时用 [0]*10，因此缺失的 trs 会给出全 0（含 scale）
            const ordered_json& trs = member(member(obj, "_trs"), "array");
            node->posX = trsAt(trs, 0, 0.0);
            node->posY = trsAt(trs, 1, 0.0);
            node->posZ = trsAt(trs, 2, 0.0);
            node->quatX = trsAt(trs, 3, 0.0);
            node->quatY = trsAt(trs, 4, 0.0);
            node->quatZ = trsAt(trs, 5, 0.0);
            node->quatW = trsAt(trs, 6, 1.0);
            node->scaleX = trsAt(trs, 7, 1.0);
            node->scaleY = trsAt(trs, 8, 1.0);
            node->eulerZ = numOr(member(member(obj, "_eulerAngles"), "z"), 0.0);
            node->skewX = numOr(member(obj, "_skewX"), 0.0);
            node->skewY = numOr(member(obj, "_skewY"), 0.0);
            node->opacity = numOr(member(obj, "_opacity"), 255.0);
            const ordered_json& clr = member(obj, "_color");
            node->colorR = intOr(member(clr, "r"), 255);
            node->colorG = intOr(member(clr, "g"), 255);
            node->colorB = intOr(member(clr, "b"), 255);
            node->colorA = intOr(member(clr, "a"), 255);

            // 引擎把显式 null 的 scaleZ 反序列化为 0；无第 10 项时才是 1
            if (trs.is_array() && trs.size() > 9) {
                node->scaleZ = trs[9].is_null() ? 0.0 : trsAt(trs, 9, 0.0);
            } else {
                node->scaleZ = 1.0;
            }
            node->worldScaleZ = node->scaleZ;
            // Python 侧的 getattr 回退语义：未跑布局时世界量退化为局部量
            node->worldScaleX = node->scaleX;
            node->worldScaleY = node->scaleY;
            node->worldRotationZ = node->eulerZ;

            Node* raw = node.get();
            out.byIdx[node->idx] = raw;
            out.storage.push_back(std::move(node));
        } else if (t == "cc.Prefab" || t == "cc.PrefabInfo") {
            continue;
        } else if (t == "cc.LuaVariable") {
            out.luaVariables[static_cast<int>(i)] = obj;
        } else if (t == "cc.LuaVariableTable") {
            out.luaVariableTables[static_cast<int>(i)] = obj;
        } else if (isComponent(obj)) {
            out.componentObjects[static_cast<int>(i)] = obj;
        }
    }
    _p.mark("  parse: pass1 nodes/comps", "  parse: pass2 attach comps");

    // 第二遍：按各节点序列化的 _components 列表挂载（与引擎反序列化同构）。
    // 同一组件对象被两个节点同时引用时，两个节点各得一份实例（不做去重）。
    std::set<int> attached;
    for (size_t i = 0; i < data.size(); i++) {
        const ordered_json& obj = data[i];
        if (typeOf(obj) != "cc.Node") continue;
        auto nit = out.byIdx.find(static_cast<int>(i));
        if (nit == out.byIdx.end()) continue;
        Node* node = nit->second;
        const ordered_json& refs = member(obj, "_components");
        if (!refs.is_array()) continue;
        for (const ordered_json& ref : refs) {
            const int cid = refId(ref);
            if (cid < 0) continue;
            auto cit = out.componentObjects.find(cid);
            if (cit == out.componentObjects.end()) continue;
            const ordered_json& cd = cit->second;
            Comp c;
            c.type = typeOf(cd);
            c.sourceIndex = cid;
            c.data = &cit->second;   // 共享序列化对象（std::map 节点稳定）
            const int ownerId = refId(member(cd, "node"));
            Node* owner = nullptr;
            if (ownerId >= 0) {
                auto oit = out.byIdx.find(ownerId);
                if (oit != out.byIdx.end()) owner = oit->second;
            }
            c.owner = (owner != nullptr && owner != node) ? owner : nullptr;
            node->comps.push_back(std::move(c));
            attached.insert(cid);
        }
    }
    // 未被任何节点 _components 列出的组件，回退到它自己的 node 引用
    for (auto& kv : out.componentObjects) {   // std::map 有序 → 等价 sorted(component_objects)
        if (attached.count(kv.first)) continue;
        auto nit = out.byIdx.find(refId(member(kv.second, "node")));
        if (nit == out.byIdx.end()) continue;
        Comp c;
        c.type = typeOf(kv.second);
        c.sourceIndex = kv.first;
        c.data = &kv.second;
        nit->second->comps.push_back(std::move(c));
    }
    _p.mark("  parse: pass2 attach comps", "  parse: pass3 children");

    // 第三遍：按 _children 建立父子关系
    for (size_t i = 0; i < data.size(); i++) {
        const ordered_json& obj = data[i];
        if (typeOf(obj) != "cc.Node") continue;
        auto nit = out.byIdx.find(static_cast<int>(i));
        if (nit == out.byIdx.end()) continue;
        Node* node = nit->second;
        const ordered_json& children = member(obj, "_children");
        if (!children.is_array()) continue;
        for (const ordered_json& ref : children) {
            const int cid = refId(ref);
            if (cid < 0) continue;
            auto cit = out.byIdx.find(cid);
            if (cit == out.byIdx.end()) continue;
            cit->second->parent = node;
            node->children.push_back(cit->second);
        }
    }
    _p.mark("  parse: pass3 children", "  parse: pass4 lua bind");

    // 第四遍：建立 LuaBind 变量 → 节点映射（对应 prefab_parser 的 lua_variable_nodes）
    for (auto& kv : out.byIdx) {
        Node* node = kv.second;
        for (Comp* lb : node->getComponents("cc.LuaBind")) {
            const ordered_json& variables = member(lb->json(), "variables");
            if (!variables.is_array()) continue;
            for (const ordered_json& ref : variables) {
                const int vid = refId(ref);
                if (vid < 0) continue;
                auto vit = out.luaVariables.find(vid);
                if (vit == out.luaVariables.end()) continue;
                const std::string variableName = strOr(member(vit->second, "name"), "");
                const int targetId = refId(member(vit->second, "_node"));
                if (!variableName.empty() && targetId >= 0) {
                    auto tit = out.byIdx.find(targetId);
                    if (tit != out.byIdx.end()) node->luaVariableNodes[variableName] = tit->second;
                }
            }
        }
    }
    // LuaVariableTable：tableName → 第一个子变量的目标节点（已存在同名则跳过）
    for (auto& kv : out.byIdx) {
        Node* node = kv.second;
        for (Comp* lb : node->getComponents("cc.LuaBind")) {
            const ordered_json& tables = member(lb->json(), "variablesTable");
            if (!tables.is_array()) continue;
            for (const ordered_json& ref : tables) {
                const int tid = refId(ref);
                if (tid < 0) continue;
                auto tit = out.luaVariableTables.find(tid);
                if (tit == out.luaVariableTables.end()) continue;
                const ordered_json& table = tit->second;
                const std::string tableName = strOr(member(table, "tableName"), "");
                if (tableName.empty() || node->luaVariableNodes.count(tableName)) continue;
                const ordered_json& children = member(table, "luaVariableTable");
                if (!children.is_array()) continue;
                for (const ordered_json& childRef : children) {
                    const int childId = refId(childRef);
                    if (childId < 0) continue;
                    auto vit = out.luaVariables.find(childId);
                    if (vit == out.luaVariables.end()) continue;
                    const int childTarget = refId(member(vit->second, "_node"));
                    if (childTarget < 0) continue;
                    auto nit = out.byIdx.find(childTarget);
                    if (nit != out.byIdx.end()) {
                        node->luaVariableNodes[tableName] = nit->second;
                        break;
                    }
                }
            }
        }
    }
    _p.mark("  parse: pass4 lua bind", "  parse: root");

    // 根节点：cc.Prefab 的 data 指向、且没有父节点的那个
    Node* root = nullptr;
    for (const ordered_json& obj : data) {
        if (typeOf(obj) != "cc.Prefab") continue;
        auto nit = out.byIdx.find(refId(member(obj, "data")));
        if (nit != out.byIdx.end() && nit->second->parent == nullptr) {
            root = nit->second;
            break;
        }
    }
    if (root == nullptr) {
        err = "找不到根节点（cc.Prefab.data 未指向无父节点的 cc.Node）";
        return false;
    }
    for (auto& kv : out.byIdx) kv.second->prefabRoot = root;
    out.root = root;
    return true;
}

bool loadPrefabTree(const fs::path& path, PrefabTree& out, std::string& err) {
    std::string raw;
    if (!readFileBin(path, raw, err)) return false;
    return parsePrefabTree(raw, out, err);
}

Node* findVariableNode(Node* root, const std::string& varName) {
    if (root == nullptr) return nullptr;
    auto it = root->luaVariableNodes.find(varName);
    if (it != root->luaVariableNodes.end()) return it->second;
    std::deque<Node*> queue{root};
    while (!queue.empty()) {
        Node* n = queue.front();
        queue.pop_front();
        if (n->name == varName) return n;
        for (Node* child : n->children) queue.push_back(child);
    }
    return nullptr;
}

} // namespace pr
