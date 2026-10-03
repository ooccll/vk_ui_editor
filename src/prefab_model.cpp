// prefab_model.cpp — Prefab 加载/保存（格式保真）、节点树模型、深拷贝与 __id__ 重编号
#include "prefab_cli.h"
#include <sstream>
#include <charconv>
#include <cmath>
#include <algorithm>
#include <unordered_set>
#include <limits>

// ---------------- PrefabDoc ----------------
std::string PrefabDoc::load(const fs::path& p) {
    std::string raw, err;
    if (!readFileBin(p, raw, err)) return err;
    return loadBytes(raw, p);
}

std::string PrefabDoc::loadBytes(const std::string& raw, const fs::path& p) {
    try {
        arr = ordered_json::parse(raw);
    } catch (const std::exception& e) {
        return "JSON 解析失败: " + std::string(e.what());
    }
    if (!arr.is_array() || arr.empty()) return "不是合法的 prefab 文件（应为非空 JSON 数组）";
    crlf = raw.find("\r\n") != std::string::npos;
    path = p;
    return "";
}

std::string PrefabDoc::serialize() const {
    // 保真回写：2 空格缩进、UTF-8 原样、按原文件换行风格输出 CRLF/LF
    std::string out = dumpPrefab(arr);
    if (crlf) {
        std::string crlfOut;
        crlfOut.reserve(out.size() + out.size() / 16);
        for (char c : out) {
            if (c == '\n') crlfOut += "\r\n"; else crlfOut += c;
        }
        out.swap(crlfOut);
    }
    return out;
}

std::string PrefabDoc::save() {
    std::string err;
    if (!writeFileBin(path, serialize(), err)) return err;
    return "";
}

// ---------------- 节点树 ----------------
bool isNode(const ordered_json& o) {
    return o.is_object() && o.value("__type__", "") == "cc.Node";
}
bool isComponent(const ordered_json& o) {
    return o.is_object() && o.contains("__type__") && !o.contains("data")
           && o["__type__"].is_string()
           && (o["__type__"].get<std::string>().rfind("cc.", 0) == 0 ||
               (o.contains("node") && refId(o["node"]) >= 0))
           && o["__type__"].get<std::string>() != "cc.Node"
           && o["__type__"].get<std::string>() != "cc.Prefab"
           && o["__type__"].get<std::string>() != "cc.PrefabInfo";
}
int refId(const ordered_json& v) {
    if (!v.is_object() || !v.contains("__id__") || !v["__id__"].is_number_integer()) return -1;
    const auto& id = v["__id__"];
    if (id.is_number_unsigned()) {
        uint64_t value = id.get<uint64_t>();
        if (value > static_cast<uint64_t>(std::numeric_limits<int>::max())) return -1;
        return static_cast<int>(value);
    }
    int64_t value = id.get<int64_t>();
    if (value < static_cast<int64_t>(std::numeric_limits<int>::min())
        || value > static_cast<int64_t>(std::numeric_limits<int>::max())) return -1;
    return static_cast<int>(value);
}
ordered_json mkRef(int id) {
    ordered_json r;
    r["__id__"] = id;
    return r;
}

std::vector<int> childIds(const ordered_json& arr, int nodeId) {
    std::vector<int> v;
    if (nodeId < 0 || nodeId >= (int)arr.size() || !arr[nodeId].is_object()
        || !arr[nodeId].contains("_children") || !arr[nodeId]["_children"].is_array()) return v;
    for (auto& c : arr[nodeId]["_children"]) {
        int id = refId(c);
        if (id >= 0 && id < (int)arr.size() && isNode(arr[id])) v.push_back(id);
    }
    return v;
}
std::vector<int> compIds(const ordered_json& arr, int nodeId) {
    std::vector<int> v;
    if (nodeId < 0 || nodeId >= (int)arr.size() || !arr[nodeId].is_object()
        || !arr[nodeId].contains("_components") || !arr[nodeId]["_components"].is_array()) return v;
    for (auto& c : arr[nodeId]["_components"]) {
        int id = refId(c);
        if (id >= 0 && id < (int)arr.size() && isComponent(arr[id])) v.push_back(id);
    }
    return v;
}
int rootId(const ordered_json& arr) {
    if (arr.empty() || !arr[0].is_object() || !arr[0].contains("data")) return -1;
    return refId(arr[0]["data"]);
}
int parentNodeId(const ordered_json& arr, int nodeId) {
    if (nodeId < 0 || nodeId >= (int)arr.size()) return -1;
    if (!arr[nodeId].contains("_parent")) return -1;
    return refId(arr[nodeId]["_parent"]);
}
int nodeOfComponent(const ordered_json& arr, int compId) {
    if (compId < 0 || compId >= (int)arr.size()) return -1;
    const ordered_json& o = arr[compId];
    if (o.contains("node")) return refId(o["node"]);
    if (o.contains("_node")) return refId(o["_node"]); // cc.LuaVariable 等自定义组件
    return -1;
}

int findNodeByPath(const ordered_json& arr, const std::string& path) {
    int root = rootId(arr);
    if (root < 0 || root >= (int)arr.size() || !isNode(arr[root])) return -1;
    if (path.empty() || path == "/") return root;
    std::stringstream ss(path);
    std::vector<std::string> segs;
    std::string seg;
    while (std::getline(ss, seg, '/')) if (!seg.empty()) segs.push_back(seg);
    int i = 0;
    if (!segs.empty() && segs[0] == arr[root].value("_name", "")) i = 1;
    int cur = root;
    std::unordered_set<int> visited;
    visited.insert(cur);
    for (; i < (int)segs.size(); i++) {
        int next = -1;
        for (int c : childIds(arr, cur)) {
            if (arr[c].value("_name", "") == segs[i]) { next = c; break; }
        }
        if (next < 0 || !visited.insert(next).second) return -1;
        cur = next;
    }
    return cur;
}

std::string nodePath(const ordered_json& arr, int nodeId) {
    std::vector<std::string> parts;
    std::unordered_set<int> visited;
    int cur = nodeId;
    while (cur >= 0 && cur < (int)arr.size() && isNode(arr[cur]) && visited.insert(cur).second) {
        parts.push_back(arr[cur].value("_name", ""));
        cur = parentNodeId(arr, cur);
    }
    if (cur >= 0 && cur < (int)arr.size() && isNode(arr[cur])) return "";
    std::string s;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        if (!s.empty()) s += "/";
        s += *it;
    }
    return s;
}

std::string nodeLabelText(const ordered_json& arr, int nodeId) {
    for (int c : compIds(arr, nodeId)) {
        if (arr[c].value("__type__", "") == "cc.Label" && arr[c].contains("_string")
            && arr[c]["_string"].is_string())
            return arr[c]["_string"].get<std::string>();
    }
    return "";
}

int resolveNodeRef(const ordered_json& arr, const std::string& s, std::string& err) {
    // 纯数字 → id；否则按路径
    bool numeric = !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
    if (numeric) {
        int id = -1;
        if (!parseIntStrict(s, id, 0, (int)arr.size() - 1)) {
            err = "id 超出范围或格式无效: " + s;
            return -1;
        }
        if (!isNode(arr[id])) {
            err = "id " + s + " 不是有效的 cc.Node";
            return -1;
        }
        return id;
    }
    int id = findNodeByPath(arr, s);
    if (id < 0) err = "找不到节点路径: " + s;
    return id;
}

bool validateNodeGraph(const ordered_json& arr, std::string& err) {
    if (!arr.is_array() || arr.empty()) {
        err = "Prefab 根对象不是非空数组";
        return false;
    }
    int root = rootId(arr);
    if (root < 0 || root >= (int)arr.size() || !isNode(arr[root])) {
        err = "无效 prefab：找不到根节点";
        return false;
    }
    std::vector<char> seen(arr.size(), 0);
    std::vector<int> stack{root};
    while (!stack.empty()) {
        int node = stack.back();
        stack.pop_back();
        if (node < 0 || node >= (int)arr.size() || !isNode(arr[node])) {
            err = "节点引用无效: " + std::to_string(node);
            return false;
        }
        if (seen[node]) {
            err = "节点父子关系存在循环或重复引用: " + std::to_string(node);
            return false;
        }
        seen[node] = 1;
        const ordered_json& rawChildren = arr[node].contains("_children") ? arr[node]["_children"] : ordered_json::array();
        if (!rawChildren.is_array()) {
            err = "节点 " + std::to_string(node) + " 的 _children 不是数组";
            return false;
        }
        std::set<int> directChildren;
        for (const auto& ref : rawChildren) {
            int child = refId(ref);
            if (child < 0 || child >= (int)arr.size() || !isNode(arr[child])) {
                err = "节点 " + std::to_string(node) + " 的 _children 引用无效";
                return false;
            }
            if (!directChildren.insert(child).second) {
                err = "节点 " + std::to_string(node) + " 重复引用子节点 " + std::to_string(child);
                return false;
            }
            if (parentNodeId(arr, child) != node) {
                err = "节点 " + std::to_string(child) + " 的 _parent 与 _children 不一致";
                return false;
            }
            stack.push_back(child);
        }
        if (arr[node].contains("_components")) {
            if (!arr[node]["_components"].is_array()) {
                err = "节点 " + std::to_string(node) + " 的 _components 不是数组";
                return false;
            }
            std::set<int> components;
            for (const auto& ref : arr[node]["_components"]) {
                int component = refId(ref);
                if (component < 0 || component >= (int)arr.size() || !isComponent(arr[component])) {
                    err = "节点 " + std::to_string(node) + " 的组件引用无效";
                    return false;
                }
                if (!components.insert(component).second) {
                    err = "节点 " + std::to_string(node) + " 重复引用组件 " + std::to_string(component);
                    return false;
                }
            }
        }
    }
    return true;
}

// ---------------- 子树收集 / 引用改写 / 重编号 ----------------
std::vector<int> collectSubtree(const ordered_json& arr, int nodeId) {
    std::vector<int> out;
    std::vector<int> stack{nodeId};
    std::unordered_set<int> visited;
    while (!stack.empty()) {
        int n = stack.back(); stack.pop_back();
        if (n < 0 || n >= (int)arr.size() || !isNode(arr[n]) || !visited.insert(n).second) continue;
        out.push_back(n);
        for (int c : compIds(arr, n)) {
            if (visited.insert(c).second) out.push_back(c);
        }
        if (arr[n].contains("_prefab")) {
            int p = refId(arr[n]["_prefab"]);
            if (p >= 0 && p < (int)arr.size() && visited.insert(p).second) out.push_back(p);
        }
        for (int c : childIds(arr, n)) stack.push_back(c);
    }
    return out;
}

// 递归改写 {"__id__":n}：在 m 中 → 新 id；不在且 nullOutside → null；不在且 !nullOutside → 保留原值
void rewriteRefsMap(ordered_json& j, const std::map<int,int>& m, bool nullOutside) {
    if (j.is_array()) {
        for (auto& e : j) rewriteRefsMap(e, m, nullOutside);
    } else if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.key() == "__id__" && it.value().is_number_integer()) {
                ordered_json ref = ordered_json::object();
                ref["__id__"] = it.value();
                int old = refId(ref);
                if (old < 0) {
                    if (nullOutside) it.value() = nullptr;
                } else {
                    auto f = m.find(old);
                    if (f != m.end()) it.value() = f->second;
                    else if (nullOutside) it.value() = nullptr;
                }
            } else {
                rewriteRefsMap(it.value(), m, nullOutside);
            }
        }
    }
}

ordered_json compactAndRemap(const ordered_json& arr, const std::vector<int>& keep) {
    std::map<int,int> m;
    for (int i = 0; i < (int)keep.size(); i++) m[keep[i]] = i;
    ordered_json out;
    out = ordered_json::array();
    for (int old : keep) {
        ordered_json o = arr[old]; // 深拷贝
        rewriteRefsMap(o, m, false);
        out.push_back(std::move(o));
    }
    return out;
}

// ---------------- 保真序列化 ----------------
// 浮点用 std::to_chars 最短往返表示（与 Creator/JS 的输出一致），
// nlohmann 内置的 Grisu2 偶尔多输出 1 位（如 10.921000000000049），会造成无谓 diff。
static void dumpStr(std::string& out, const std::string& s) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c; // UTF-8 原样
                }
        }
    }
    out += '"';
}

static void dumpNum(std::string& out, const ordered_json& j) {
    char buf[64];
    if (j.is_number_float()) {
        double d = j.get<double>();
        if (std::isnan(d) || std::isinf(d)) { out += "null"; return; }
        if (d == 0) { out += "0"; return; } // JS: JSON.stringify(-0) === "0"
        auto r = std::to_chars(buf, buf + sizeof(buf), d);
        if (r.ec == std::errc()) { out.append(buf, r.ptr - buf); return; }
        snprintf(buf, sizeof(buf), "%.17g", d);
        out += buf;
    } else if (j.is_number_unsigned()) {
        auto r = std::to_chars(buf, buf + sizeof(buf), j.get<uint64_t>());
        if (r.ec == std::errc()) out.append(buf, r.ptr - buf);
    } else if (j.is_number_integer()) {
        auto r = std::to_chars(buf, buf + sizeof(buf), j.get<int64_t>());
        if (r.ec == std::errc()) out.append(buf, r.ptr - buf);
    }
}

static void dumpVal(std::string& out, const ordered_json& j, int indent) {
    if (j.is_object()) {
        if (j.empty()) { out += "{}"; return; }
        out += "{\n";
        std::string pad(indent * 2, ' ');
        std::string pad1((indent + 1) * 2, ' ');
        size_t i = 0;
        for (auto it = j.begin(); it != j.end(); ++it, ++i) {
            out += pad1;
            dumpStr(out, it.key());
            out += ": ";
            dumpVal(out, it.value(), indent + 1);
            if (i + 1 < j.size()) out += ',';
            out += '\n';
        }
        out += pad;
        out += '}';
    } else if (j.is_array()) {
        if (j.empty()) { out += "[]"; return; }
        out += "[\n";
        std::string pad(indent * 2, ' ');
        std::string pad1((indent + 1) * 2, ' ');
        for (size_t i = 0; i < j.size(); i++) {
            out += pad1;
            dumpVal(out, j[i], indent + 1);
            if (i + 1 < j.size()) out += ',';
            out += '\n';
        }
        out += pad;
        out += ']';
    } else if (j.is_string()) {
        dumpStr(out, j.get<std::string>());
    } else if (j.is_boolean()) {
        out += j.get<bool>() ? "true" : "false";
    } else if (j.is_number()) {
        dumpNum(out, j);
    } else { // null
        out += "null";
    }
}

std::string dumpPrefab(const ordered_json& j) {
    std::string out;
    out.reserve(j.dump().size() + 64); // 预分配避免反复扩容
    dumpVal(out, j, 0);
    return out;
}

// ---------------- 模板（字段顺序/默认值与 Creator 2.4.9 实际产物一致）----------------
ordered_json prefabInfoTemplate(int root, const std::string& fileId) {
    ordered_json o;
    o["__type__"] = "cc.PrefabInfo";
    o["root"] = mkRef(root);
    o["asset"] = mkRef(0);
    o["fileId"] = fileId;
    o["sync"] = false;
    return o;
}

ordered_json nodeTemplate(const std::string& name, int parentId, int prefabInfoId) {
    ordered_json color; color["__type__"] = "cc.Color";
    color["r"] = 255; color["g"] = 255; color["b"] = 255; color["a"] = 255;
    ordered_json size; size["__type__"] = "cc.Size"; size["width"] = 0; size["height"] = 0;
    ordered_json anchor; anchor["__type__"] = "cc.Vec2"; anchor["x"] = 0.5; anchor["y"] = 0.5;
    ordered_json trsArr = ordered_json::array({0, 0, 0, 0, 0, 0, 1, 1, 1, 1});
    ordered_json trs; trs["__type__"] = "TypedArray"; trs["ctor"] = "Float64Array"; trs["array"] = trsArr;
    ordered_json euler; euler["__type__"] = "cc.Vec3"; euler["x"] = 0; euler["y"] = 0; euler["z"] = 0;

    ordered_json o;
    o["__type__"] = "cc.Node";
    o["_name"] = name;
    o["_objFlags"] = 0;
    o["_parent"] = mkRef(parentId);
    o["_children"] = ordered_json::array();
    o["_active"] = true;
    o["_components"] = ordered_json::array();
    o["_prefab"] = mkRef(prefabInfoId);
    o["_opacity"] = 255;
    o["_color"] = color;
    o["_contentSize"] = size;
    o["_anchorPoint"] = anchor;
    o["_trs"] = trs;
    o["_eulerAngles"] = euler;
    o["_skewX"] = 0;
    o["_skewY"] = 0;
    o["_is3DNode"] = false;
    o["_groupIndex"] = 0;
    o["groupIndex"] = 0;
    o["_id"] = "";
    return o;
}

ordered_json componentTemplate(const std::string& type, int nodeId, std::string& err) {
    ordered_json o;
    auto nodeRef = [&]() { return mkRef(nodeId); };
    if (type == "cc.Sprite") {
        o["__type__"] = type; o["_name"] = ""; o["_objFlags"] = 0; o["node"] = nodeRef();
        o["_enabled"] = true;
        ordered_json mats = ordered_json::array();
        ordered_json mat; mat["__uuid__"] = "eca5d2f2-8ef6-41c2-bbe6-f9c79d09c432";
        mats.push_back(mat);
        o["_materials"] = mats;
        o["_srcBlendFactor"] = 770; o["_dstBlendFactor"] = 771; o["_spriteFrame"] = nullptr;
        o["_type"] = 0; o["_sizeMode"] = 1; o["_fillType"] = 0;
        ordered_json fc; fc["__type__"] = "cc.Vec2"; fc["x"] = 0; fc["y"] = 0;
        o["_fillCenter"] = fc;
        o["_fillStart"] = 0; o["_fillRange"] = 0; o["_isTrimmedMode"] = true;
        o["_atlas"] = nullptr; o["_id"] = "";
    } else if (type == "cc.Label") {
        o["__type__"] = type; o["_name"] = ""; o["_objFlags"] = 0; o["node"] = nodeRef();
        o["_enabled"] = true;
        ordered_json mats = ordered_json::array();
        ordered_json mat; mat["__uuid__"] = "eca5d2f2-8ef6-41c2-bbe6-f9c79d09c432";
        mats.push_back(mat);
        o["_materials"] = mats;
        o["_srcBlendFactor"] = 770; o["_dstBlendFactor"] = 771;
        o["_string"] = ""; o["_N$string"] = "";
        o["_fontSize"] = 20; o["_lineHeight"] = 20; o["_enableWrapText"] = true;
        o["_clampSize"] = 0; o["_isSystemFontUsed"] = true; o["_spacingX"] = 0;
        o["_batchAsBitmap"] = false; o["_styleFlags"] = 0; o["_underlineHeight"] = 0;
        o["_N$horizontalAlign"] = 1; o["_N$verticalAlign"] = 1; o["_N$fontFamily"] = "Arial";
        o["_N$overflow"] = 0; o["_N$cacheMode"] = 0; o["_id"] = "";
    } else if (type == "cc.Widget") {
        o["__type__"] = type; o["_name"] = ""; o["_objFlags"] = 0; o["node"] = nodeRef();
        o["_enabled"] = true; o["alignMode"] = 1; o["_target"] = nullptr; o["_alignFlags"] = 0;
        o["_left"] = 0; o["_right"] = 0; o["_top"] = 0; o["_bottom"] = 0;
        o["_verticalCenter"] = 0; o["_horizontalCenter"] = 0;
        o["_isAbsLeft"] = true; o["_isAbsRight"] = true; o["_isAbsTop"] = true; o["_isAbsBottom"] = true;
        o["_isAbsHorizontalCenter"] = true; o["_isAbsVerticalCenter"] = true;
        o["_originalWidth"] = 0; o["_originalHeight"] = 0; o["_id"] = "";
    } else if (type == "cc.Button") {
        auto colorObj = [](int r, int g, int b, int a) {
            ordered_json c; c["__type__"] = "cc.Color";
            c["r"] = r; c["g"] = g; c["b"] = b; c["a"] = a; return c;
        };
        o["__type__"] = type; o["_name"] = ""; o["_objFlags"] = 0; o["node"] = nodeRef();
        o["_enabled"] = true; o["_normalMaterial"] = nullptr; o["_grayMaterial"] = nullptr;
        o["duration"] = 0.1; o["zoomScale"] = 0.9; o["clickEvents"] = ordered_json::array();
        o["_N$interactable"] = true; o["_N$enableAutoGrayEffect"] = false;
        o["_N$transition"] = 3; o["transition"] = 3;
        o["_N$normalColor"] = colorObj(255, 255, 255, 255);
        o["_N$pressedColor"] = colorObj(211, 211, 211, 255);
        o["pressedColor"] = colorObj(211, 211, 211, 255);
        o["_N$hoverColor"] = colorObj(255, 255, 255, 255);
        o["hoverColor"] = colorObj(255, 255, 255, 255);
        o["_N$disabledColor"] = colorObj(124, 124, 124, 255);
        o["_N$normalSprite"] = nullptr; o["_N$pressedSprite"] = nullptr; o["pressedSprite"] = nullptr;
        o["_N$hoverSprite"] = nullptr; o["hoverSprite"] = nullptr; o["_N$disabledSprite"] = nullptr;
        o["_N$target"] = nodeRef(); o["_id"] = "";
    } else if (type == "cc.Layout") {
        auto sizeObj = [](double w, double h) {
            ordered_json s; s["__type__"] = "cc.Size"; s["width"] = w; s["height"] = h; return s;
        };
        o["__type__"] = type; o["_name"] = ""; o["_objFlags"] = 0; o["node"] = nodeRef();
        o["_enabled"] = true; o["_layoutSize"] = sizeObj(0, 0); o["_resize"] = 1;
        o["_N$layoutType"] = 0; o["_N$cellSize"] = sizeObj(40, 40); o["_N$startAxis"] = 0;
        o["_N$paddingLeft"] = 0; o["_N$paddingRight"] = 0; o["_N$paddingTop"] = 0; o["_N$paddingBottom"] = 0;
        o["_N$spacingX"] = 0; o["_N$spacingY"] = 0;
        o["_N$verticalDirection"] = 1; o["_N$horizontalDirection"] = 0;
        o["_N$affectedByScale"] = false; o["_id"] = "";
    } else if (type == "cc.LuaVariable") {
        o["__type__"] = type;
        o["_node"] = nodeRef();
        o["_removeCallBack"] = nullptr;
        o["name"] = "";
        o["type"] = 0;
    } else {
        err = "不支持的组件类型: " + type +
              "（内置模板: cc.Sprite/cc.Label/cc.Widget/cc.Button/cc.Layout/cc.LuaVariable）";
        return o;
    }
    return o;
}

// ---------------- 属性路径 ----------------
std::vector<std::string> splitPath(const std::string& s) {
    std::vector<std::string> segs;
    std::stringstream ss(s);
    std::string seg;
    while (std::getline(ss, seg, '.')) if (!seg.empty()) segs.push_back(seg);
    return segs;
}

std::string setAttrByPath(ordered_json& obj, const std::vector<std::string>& segs,
                          const ordered_json& val, ordered_json& oldOut) {
    if (segs.empty()) return "属性路径为空";
    ordered_json* cur = &obj;
    for (size_t i = 0; i + 1 < segs.size(); i++) {
        const std::string& seg = segs[i];
        bool isIdx = seg.find_first_not_of("0123456789") == std::string::npos;
        if (cur->is_array()) {
            if (!isIdx) return "数组段需要数字下标，得到: " + seg;
            int idx = -1;
            if (!parseIntStrict(seg, idx, 0, (int)cur->size() - 1)) return "数组下标无效: " + seg;
            cur = &(*cur)[idx];
        } else if (cur->is_object()) {
            if (!cur->contains(seg)) return "路径不存在: " + seg;
            cur = &(*cur)[seg];
        } else {
            return "路径中途遇到标量: " + seg;
        }
    }
    const std::string& last = segs.back();
    bool isIdx = last.find_first_not_of("0123456789") == std::string::npos;
    if (cur->is_array()) {
        if (!isIdx) return "数组段需要数字下标，得到: " + last;
        int idx = -1;
        if (!parseIntStrict(last, idx, 0, (int)cur->size() - 1)) return "数组下标无效: " + last;
        oldOut = (*cur)[idx];
        (*cur)[idx] = val;
    } else if (cur->is_object()) {
        oldOut = cur->contains(last) ? (*cur)[last] : ordered_json(nullptr);
        (*cur)[last] = val;
    } else {
        return "目标不是对象/数组，无法设置: " + last;
    }
    return "";
}

ordered_json parseValueOrString(const std::string& s) {
    try {
        return ordered_json::parse(s);
    } catch (...) {
        ordered_json v = s; // 当作字符串
        return v;
    }
}
