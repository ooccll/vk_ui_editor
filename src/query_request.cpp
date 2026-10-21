// query_request.cpp — 请求解析与严格校验、条件匹配、include 投影（F02）
#include "query_request.h"
#include "json_util.h"

#include <algorithm>
#include <set>

namespace pr {

namespace {

const std::vector<std::string>& kIncludeGroups() {
    static const std::vector<std::string> kGroups = {
        "layout", "world", "components", "children", "text", "resource", "summary",
        "layoutSources",
    };
    return kGroups;
}

bool valueEquals(const ordered_json& a, const ordered_json& b) {
    if (a.is_number() && b.is_number()) return a.get<double>() == b.get<double>();
    if (a.is_string() && b.is_string()) return a.get<std::string>() == b.get<std::string>();
    if (a.is_boolean() && b.is_boolean()) return a.get<bool>() == b.get<bool>();
    return false;
}

bool stringOp(const std::string& actual, const std::string& op, const std::string& expected) {
    if (op == "exact") return actual == expected;
    if (op == "contains") return actual.find(expected) != std::string::npos;
    if (op == "prefix") return actual.compare(0, expected.size(), expected) == 0;
    if (op == "suffix") return actual.size() >= expected.size()
        && actual.compare(actual.size() - expected.size(), expected.size(), expected) == 0;
    return false;
}

std::string describe(const SelectCondition& c) {
    std::string s = c.field;
    if (!c.component.empty()) s += " " + c.component;
    if (!c.key.empty()) s += "." + c.key;
    s += " " + c.op;
    if (c.hasValue) {
        if (c.value.is_string()) s += " \"" + c.value.get<std::string>() + "\"";
        else s += " " + c.value.dump();
    }
    return s;
}

std::string valueString(const ordered_json& v) {
    return v.is_string() ? v.get<std::string>() : std::string();
}

const ordered_json& componentsOf(const ordered_json& entry) {
    return member(entry, "components");
}

// declared 属性：在节点组件里查序列化键
bool matchDeclaredProperty(const QueryNodeView& view, const SelectCondition& cond) {
    if (view.document && view.declaredNode) {
        auto matches = [&](const ordered_json& data) {
            auto it = data.find(cond.key);
            return it != data.end() && (cond.op == "exists" ? !it->is_null() : valueEquals(*it, cond.value));
        };
        if (cond.component == "cc.Node") return member(*view.state,"kind") != "referenceImage" && matches(*view.declaredNode);
        if (cond.component == "referenceImage") return member(*view.state,"kind") == "referenceImage" && matches(*view.declaredNode);
        for (const auto& c : componentsOf(*view.state)) if (c.value("type", "") == cond.component) {
            const int id = c.value("sourceObjectIndex", -1);
            if (id >= 0 && id < int(view.document->size()) && matches((*view.document)[id])) return true;
        }
        return false;
    }
    if (view.node == nullptr) return false;
    for (const Comp& comp : view.node->comps) {
        if (comp.type != cond.component) continue;
        const ordered_json& data = comp.json();
        auto it = data.find(cond.key);
        if (cond.op == "exists") {
            if (it != data.end() && !it->is_null()) return true;
            continue;
        }
        if (it == data.end()) continue;
        if (valueEquals(*it, cond.value)) return true;
    }
    return false;
}

// effective 属性：从 state 节点项按点分路径取值（键已在请求校验阶段限定在支持集合内）
bool effectiveValue(const ordered_json& entry, const std::string& key, ordered_json& out) {
    const std::vector<std::string>& keys = supportedEffectiveKeys();
    if (std::find(keys.begin(), keys.end(), key) == keys.end()) return false;
    const ordered_json* cur = &entry;
    size_t start = 0;
    while (true) {
        const size_t dot = key.find('.', start);
        const std::string seg = key.substr(start, dot == std::string::npos
                                              ? std::string::npos : dot - start);
        cur = &member(*cur, seg.c_str());
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    out = *cur;
    return true;
}

bool matchCondition(const QueryNodeView& view, const SelectCondition& c) {
    const ordered_json& entry = *view.state;

    if (c.field == "id" || c.field == "kind") {
        const auto& value = member(entry, c.field.c_str());
        if (c.op == "exists") return !value.is_null();
        return value.is_string() ? stringOp(value.get<std::string>(), c.op, valueString(c.value)) : valueEquals(value, c.value);
    }

    if (c.field == "sourceObjectIndex") {
        if (c.op == "exists") return true;
        return c.value.is_number()
            && static_cast<double>(view.sourceObjectIndex) == c.value.get<double>();
    }
    if (c.field == "activeInHierarchy") {
        const ordered_json& v = member(entry, "activeInHierarchy");
        if (c.op == "exists") return !v.is_null();
        return !v.is_null() && valueEquals(v, c.value);
    }
    if (c.field == "name" || c.field == "path") {
        const std::string actual = strOr(member(entry, c.field.c_str()), "");
        if (c.op == "exists") return true;
        return stringOp(actual, c.op, valueString(c.value));
    }
    if (c.field == "parentName") {
        Node* parent = view.node != nullptr ? view.node->parent : nullptr;
        if (parent == nullptr) {
            const auto& name = member(entry, "parentName");
            if (!name.is_string()) return false;
            return c.op == "exists" || stringOp(name.get<std::string>(), c.op, valueString(c.value));
        }
        if (c.op == "exists") return true;
        return stringOp(parent->name, c.op, valueString(c.value));
    }
    if (c.field == "parentSourceObjectIndex") {
        Node* parent = view.node != nullptr ? view.node->parent : nullptr;
        if (parent == nullptr) {
            const auto& id = member(entry, "parentSourceObjectIndex");
            return !id.is_null() && (c.op == "exists" || valueEquals(id, c.value));
        }
        if (c.op == "exists") return true;
        return c.value.is_number() && static_cast<double>(parent->idx) == c.value.get<double>();
    }
    if (c.field == "componentType") {
        const ordered_json& comps = componentsOf(entry);
        if (!comps.is_array()) return false;
        if (c.op == "exists") return !comps.empty();
        for (const ordered_json& comp : comps) {
            if (stringOp(strOr(member(comp, "type"), ""), c.op, valueString(c.value))) return true;
        }
        return false;
    }
    if (c.field == "text") {
        const ordered_json& comps = componentsOf(entry);
        if (!comps.is_array()) return false;
        bool hasTextComponent = false;
        for (const ordered_json& comp : comps) {
            if (comp.find("string") == comp.end()) continue;   // 非文本组件
            hasTextComponent = true;
            if (c.op == "exists") continue;
            if (stringOp(strOr(member(comp, "string"), ""), c.op, valueString(c.value))) return true;
        }
        return c.op == "exists" && hasTextComponent;
    }
    if (c.field == "spriteFrameUuid") {
        const ordered_json& comps = componentsOf(entry);
        if (!comps.is_array()) return false;
        for (const ordered_json& comp : comps) {
            auto sp = comp.find("spriteFrame");
            if (sp == comp.end() || !sp->is_object()) continue;
            const std::string uuid = strOr(member(*sp, "uuid"), "");
            if (c.op == "exists") {
                if (!uuid.empty()) return true;
                continue;
            }
            if (stringOp(uuid, c.op, valueString(c.value))) return true;
        }
        return false;
    }
    if (c.field == "property") {
        return matchDeclaredProperty(view, c);
    }
    if (c.field == "effectiveProperty") {
        ordered_json value;
        if (!effectiveValue(entry, c.key, value)) return false;
        if (c.op == "exists") return !value.is_null();
        if (value.is_null()) return false;
        return valueEquals(value, c.value);
    }
    return false;
}

// ------------------------- 请求校验 -------------------------

bool isStringField(const std::string& field) {
    return field == "name" || field == "path" || field == "componentType"
        || field == "text" || field == "spriteFrameUuid" || field == "parentName" || field == "kind";
}

bool isKnownField(const std::string& field) {
    return isStringField(field) || field == "id" || field == "sourceObjectIndex"
        || field == "parentSourceObjectIndex" || field == "activeInHierarchy"
        || field == "property" || field == "effectiveProperty";
}

bool knownOp(const std::string& op) {
    return op == "exact" || op == "contains" || op == "prefix" || op == "suffix"
        || op == "exists";
}

bool parseCondition(const ordered_json& body, SelectCondition& out, std::string& message) {
    if (!body.is_object()) {
        message = "select 的条件必须是对象";
        return false;
    }
    for (auto it = body.begin(); it != body.end(); ++it) {
        const std::string& k = it.key();
        if (k == "field") {
            if (!it->is_string()) { message = "条件的 field 必须是字符串"; return false; }
            out.field = it->get<std::string>();
        } else if (k == "op") {
            if (!it->is_string()) { message = "条件的 op 必须是字符串"; return false; }
            out.op = it->get<std::string>();
        } else if (k == "value") {
            out.value = *it;
            out.hasValue = true;
        } else if (k == "component") {
            if (!it->is_string()) { message = "条件的 component 必须是字符串"; return false; }
            out.component = it->get<std::string>();
        } else if (k == "key") {
            if (!it->is_string()) { message = "条件的 key 必须是字符串"; return false; }
            out.key = it->get<std::string>();
        } else {
            message = "条件里存在未知字段: " + k;
            return false;
        }
    }
    if (out.field.empty()) { message = "条件缺少 field"; return false; }
    if (out.op.empty()) { message = "条件缺少 op"; return false; }
    if (!isKnownField(out.field)) { message = "不支持的 field: " + out.field; return false; }
    if (!knownOp(out.op)) { message = "不支持的 op: " + out.op; return false; }

    if (out.op == "exists") {
        if (out.hasValue) { message = "op=exists 不接受 value"; return false; }
    } else if (!out.hasValue) {
        message = "op=" + out.op + " 需要 value";
        return false;
    }

    if (isStringField(out.field) && out.op != "exists" && !out.value.is_string()) {
        message = "field " + out.field + " 的 value 必须是字符串";
        return false;
    }
    if ((out.field == "sourceObjectIndex" || out.field == "parentSourceObjectIndex")
        && out.op == "exact" && !out.value.is_number()) {
        message = "field " + out.field + " 的 value 必须是数字";
        return false;
    }
    if (out.field == "activeInHierarchy" && out.op == "exact" && !out.value.is_boolean()) {
        message = "field activeInHierarchy 的 value 必须是布尔";
        return false;
    }
    if (out.field == "property") {
        if (out.component.empty()) { message = "field=property 需要 component"; return false; }
        if (out.key.empty()) { message = "field=property 需要 key"; return false; }
    }
    if (out.field == "effectiveProperty") {
        if (out.key.empty()) { message = "field=effectiveProperty 需要 key"; return false; }
        const std::vector<std::string>& keys = supportedEffectiveKeys();
        if (std::find(keys.begin(), keys.end(), out.key) == keys.end()) {
            message = "不支持的 effectiveProperty key: " + out.key;
            return false;
        }
    }
    if (out.field == "id" && out.op != "exists" && !out.value.is_string() && !out.value.is_number_integer()) {
        message = "field id 的 value 必须是整数或字符串"; return false;
    }
    return true;
}

bool parseConditionList(const ordered_json& body, std::vector<SelectCondition>& out,
                        const char* label, std::string& message) {
    if (!body.is_array()) {
        message = std::string("select.") + label + " 必须是数组";
        return false;
    }
    for (const ordered_json& item : body) {
        SelectCondition cond;
        if (!parseCondition(item, cond, message)) return false;
        out.push_back(std::move(cond));
    }
    return true;
}

// 测量端点：选择器三选一（sourceObjectIndex / id / path），basis 只支持 layout
bool parseEndpoint(const ordered_json& body, MeasureEndpoint& out, const char* label,
                   std::string& message) {
    if (!body.is_object()) {
        message = std::string(label) + " 必须是对象";
        return false;
    }
    for (auto it = body.begin(); it != body.end(); ++it) {
        const std::string& k = it.key();
        if (k == "basis") {
            if (!it->is_string()) { message = "basis 必须是字符串"; return false; }
            out.basis = it->get<std::string>();
        } else if (k == "node") {
            if (!it->is_object()) { message = "node 必须是对象"; return false; }
            for (auto n = it->begin(); n != it->end(); ++n) {
                const std::string& nk = n.key();
                if (nk == "sourceObjectIndex") {
                    if (!n->is_number()) { message = "node.sourceObjectIndex 必须是数字"; return false; }
                    out.hasSourceObjectIndex = true;
                    out.sourceObjectIndex = static_cast<int>(n->get<double>());
                } else if (nk == "id") {
                    if (!n->is_string()) { message = "node.id 必须是字符串"; return false; }
                    out.hasId = true;
                    out.id = n->get<std::string>();
                } else if (nk == "path") {
                    if (!n->is_string()) { message = "node.path 必须是字符串"; return false; }
                    out.hasPath = true;
                    out.path = n->get<std::string>();
                } else if (nk == "pathOccurrence") {
                    if (!n->is_number()) { message = "node.pathOccurrence 必须是数字"; return false; }
                    out.hasPathOccurrence = true;
                    out.pathOccurrence = static_cast<int>(n->get<double>());
                } else {
                    message = std::string("node 里存在未知字段: ") + nk;
                    return false;
                }
            }
        } else {
            message = std::string(label) + " 里存在未知字段: " + k;
            return false;
        }
    }
    const int selectors = (out.hasSourceObjectIndex ? 1 : 0) + (out.hasId ? 1 : 0)
        + (out.hasPath ? 1 : 0);
    if (selectors != 1) {
        message = std::string(label) + " 需要且只能给出一种选择器（sourceObjectIndex / id / path）";
        return false;
    }
    if (out.hasPathOccurrence && !out.hasPath) {
        message = std::string(label) + " 的 pathOccurrence 只能与 path 一起使用";
        return false;
    }
    if (out.basis != "layout" && out.basis != "imageVisual"
        && out.basis != "textInk" && out.basis != "textVisual") {
        message = std::string(label) + " 的 basis 不支持: " + out.basis
            + "（支持 layout / imageVisual / textInk / textVisual）";
        return false;
    }
    return true;
}

bool parseMeasureList(const ordered_json& body, std::vector<MeasureRequest>& out,
                      std::string& message) {
    if (!body.is_array()) {
        message = "measure 必须是数组";
        return false;
    }
    std::set<std::string> ids;
    for (const ordered_json& item : body) {
        if (!item.is_object()) {
            message = "measure 的每一项必须是对象";
            return false;
        }
        MeasureRequest m;
        for (auto f = item.begin(); f != item.end(); ++f) {
            const std::string& fk = f.key();
            if (fk == "id") {
                if (!f->is_string() || f->get<std::string>().empty()) {
                    message = "measure 的 id 必须是非空字符串";
                    return false;
                }
                m.id = f->get<std::string>();
            } else if (fk == "a") {
                if (!parseEndpoint(*f, m.a, "measure.a", message)) return false;
            } else if (fk == "b") {
                if (!parseEndpoint(*f, m.b, "measure.b", message)) return false;
            } else {
                message = "measure 里存在未知字段: " + fk;
                return false;
            }
        }
        if (m.id.empty()) {
            message = "measure 的每一项都需要非空 id";
            return false;
        }
        if (!ids.insert(m.id).second) {
            message = "measure 的 id 重复: " + m.id;
            return false;
        }
        out.push_back(std::move(m));
    }
    return true;
}

// layoutSources：声明快照 + 有效值 + 有序写入链 + 逐轴最终来源
ordered_json layoutSourcesJson(const QueryNodeView& view) {
    const ordered_json& n = *view.state;
    ordered_json out = ordered_json::object();
    out["declared"] = view.declared != nullptr ? *view.declared : ordered_json();

    ordered_json effective = ordered_json::object();
    effective["width"] = member(member(n, "contentSize"), "width");
    effective["height"] = member(member(n, "contentSize"), "height");
    effective["x"] = member(member(n, "position"), "x");
    effective["y"] = member(member(n, "position"), "y");
    effective["anchorX"] = member(member(n, "anchorPoint"), "x");
    effective["anchorY"] = member(member(n, "anchorPoint"), "y");
    out["effective"] = effective;

    const ordered_json writes = view.writes != nullptr ? *view.writes : ordered_json::array();
    out["writes"] = writes;

    static const char* kAxes[] = {"width", "height", "x", "y", "anchorX", "anchorY"};
    ordered_json finalSource = ordered_json::object();
    for (const char* axis : kAxes) {
        ordered_json source;   // 默认 null：该轴没有被布局写入（值来自声明）
        if (writes.is_array()) {
            for (const ordered_json& w : writes) {
                if (strOr(member(w, "axis"), "") != axis) continue;
                ordered_json s = ordered_json::object();
                s["stage"] = member(w, "stage");
                s["componentType"] = member(w, "componentType");
                s["sourceComponentIndex"] = member(w, "sourceComponentIndex");
                s["field"] = member(w, "field");
                s["changed"] = member(w, "changed");
                source = std::move(s);   // 保留最后一次写入者
            }
        }
        finalSource[axis] = std::move(source);
    }
    out["finalSource"] = finalSource;
    return out;
}

} // namespace

const std::vector<std::string>& supportedIncludeGroups() { return kIncludeGroups(); }

const std::vector<std::string>& supportedEffectiveKeys() {
    static const std::vector<std::string> kKeys = {
        "contentSize.width", "contentSize.height",
        "anchorPoint.x", "anchorPoint.y",
        "position.x", "position.y", "position.z",
        "scale.x", "scale.y", "scale.z",
        "opacity", "activeInHierarchy",
        "world.position.x", "world.position.y", "world.position.z",
        "world.scale.x", "world.scale.y", "world.scale.z",
        "world.selfBoundingBox.x", "world.selfBoundingBox.y",
        "world.selfBoundingBox.width", "world.selfBoundingBox.height",
        "world.boundingBox.x", "world.boundingBox.y",
        "world.boundingBox.width", "world.boundingBox.height",
    };
    return kKeys;
}

bool parseQueryRequest(const ordered_json& body, QueryRequest& out,
                       std::string& errorCode, std::string& errorMessage) {
    errorCode = "invalid-request";
    out = QueryRequest();
    if (!body.is_object()) {
        errorMessage = "请求体必须是 JSON 对象";
        return false;
    }
    for (auto it = body.begin(); it != body.end(); ++it) {
        const std::string& k = it.key();
        if (k == "select") {
            if (!it->is_object()) { errorMessage = "select 必须是对象"; return false; }
            for (auto s = it->begin(); s != it->end(); ++s) {
                if (s.key() == "all") {
                    if (!parseConditionList(s.value(), out.all, "all", errorMessage)) return false;
                } else if (s.key() == "any") {
                    if (!parseConditionList(s.value(), out.any, "any", errorMessage)) return false;
                } else {
                    errorMessage = "select 里存在未知字段: " + s.key();
                    return false;
                }
            }
            if (out.all.empty() && out.any.empty()) {
                errorMessage = "select 的 all/any 至少需要一个条件（全体节点需显式选择范围）";
                return false;
            }
            out.selectApplied = true;
        } else if (k == "include") {
            if (!it->is_array()) { errorMessage = "include 必须是数组"; return false; }
            out.include.clear();
            std::set<std::string> seen;
            for (const ordered_json& g : *it) {
                if (!g.is_string()) { errorMessage = "include 的每一项必须是字符串"; return false; }
                const std::string name = g.get<std::string>();
                if (name == "identity") continue;   // 身份恒含
                const std::vector<std::string>& groups = supportedIncludeGroups();
                if (std::find(groups.begin(), groups.end(), name) == groups.end()) {
                    errorMessage = "不支持的 include 组: " + name;
                    return false;
                }
                if (seen.insert(name).second) out.include.push_back(name);
            }
        } else if (k == "context") {
            if (!it->is_string()) { errorMessage = "context 必须是字符串"; return false; }
            out.context = it->get<std::string>();
            if (out.context != "none" && out.context != "ancestors" && out.context != "related") {
                errorMessage = "不支持的 context: " + out.context + "（支持 none/ancestors/related）";
                return false;
            }
        } else if (k == "measure") {
            if (!parseMeasureList(*it, out.measures, errorMessage)) return false;
        } else {
            errorMessage = "请求里存在未知字段: " + k;
            return false;
        }
    }
    return true;
}

bool matchNode(const QueryNodeView& view, const QueryRequest& req,
               std::vector<std::string>& reasons) {
    if (!req.selectApplied) return false;
    std::vector<std::string> local;
    for (const SelectCondition& c : req.all) {
        if (!matchCondition(view, c)) return false;
        local.push_back(describe(c));
    }
    if (!req.any.empty()) {
        std::vector<std::string> anyReasons;
        for (const SelectCondition& c : req.any) {
            if (matchCondition(view, c)) anyReasons.push_back(describe(c));
        }
        if (anyReasons.empty()) return false;
        for (std::string& r : anyReasons) local.push_back(std::move(r));
    }
    reasons = std::move(local);
    return true;
}

ordered_json conditionJson(const SelectCondition& cond) {
    ordered_json o = ordered_json::object();
    o["field"] = cond.field;
    o["op"] = cond.op;
    if (cond.hasValue) o["value"] = cond.value;
    if (!cond.component.empty()) o["component"] = cond.component;
    if (!cond.key.empty()) o["key"] = cond.key;
    return o;
}

ordered_json projectNode(const QueryNodeView& view, const QueryRequest& req,
                         const std::vector<std::string>& roles, bool matched,
                         const std::vector<std::string>& reasons,
                         const std::vector<std::string>& childIds) {
    const ordered_json& n = *view.state;
    ordered_json o = ordered_json::object();
    o["id"] = member(n, "id");
    o["uuid"] = member(n, "uuid");
    o["sourceObjectIndex"] = view.sourceObjectIndex;
    o["name"] = member(n, "name");
    o["path"] = member(n, "path");
    o["pathOccurrence"] = member(n, "pathOccurrence");
    o["parentId"] = member(n, "parentId");
    o["siblingIndex"] = member(n, "siblingIndex");
    o["origin"] = member(n, "origin");

    for (const std::string& g : req.include) {
        if (g == "layout") {
            o["active"] = member(n, "active");
            o["activeInHierarchy"] = member(n, "activeInHierarchy");
            ordered_json local = ordered_json::object();
            local["position"] = member(n, "position");
            local["contentSize"] = member(n, "contentSize");
            local["anchorPoint"] = member(n, "anchorPoint");
            local["scale"] = member(n, "scale");
            local["eulerAngles"] = member(n, "eulerAngles");
            local["rotation"] = member(n, "rotation");
            local["opacity"] = member(n, "opacity");
            local["color"] = member(n, "color");
            o["local"] = local;
        } else if (g == "world") {
            const ordered_json& w = member(n, "world");
            ordered_json world = ordered_json::object();
            world["position"] = member(w, "position");
            world["matrix"] = member(w, "matrix");
            world["scale"] = member(w, "scale");
            world["rotation"] = member(w, "rotation");
            world["selfCorners"] = member(w, "selfCorners");
            world["selfBoundingBox"] = member(w, "selfBoundingBox");
            world["boundingBox"] = member(w, "boundingBox");
            o["world"] = world;
        } else if (g == "components") {
            ordered_json comps = ordered_json::array();
            const ordered_json& src = componentsOf(n);
            if (src.is_array()) {
                for (const ordered_json& c : src) {
                    ordered_json ce = ordered_json::object();
                    ce["type"] = member(c, "type");
                    ce["componentIndex"] = member(c, "componentIndex");
                    ce["sourceObjectIndex"] = member(c, "sourceObjectIndex");
                    ce["enabled"] = member(c, "enabled");
                    ce["coverage"] = member(c, "coverage");
                    comps.push_back(ce);
                }
            }
            o["components"] = comps;
        } else if (g == "children") {
            ordered_json arr = ordered_json::array();
            for (const std::string& id : childIds) arr.push_back(id);
            o["children"] = arr;
        } else if (g == "text") {
            o["text"] = view.textFacts != nullptr ? *view.textFacts : ordered_json();
        } else if (g == "resource") {
            o["resource"] = view.resourceFacts != nullptr ? *view.resourceFacts : ordered_json();
        } else if (g == "summary") {
            ordered_json sum = ordered_json::object();
            const ordered_json& src = componentsOf(n);
            sum["componentCount"] = src.is_array() ? src.size() : 0;
            sum["childCount"] = childIds.size();
            sum["activeInHierarchy"] = member(n, "activeInHierarchy");
            o["summary"] = sum;
        } else if (g == "layoutSources") {
            o["layoutSources"] = layoutSourcesJson(view);
        }
    }

    o["roles"] = roles;
    if (matched) o["matchReasons"] = reasons;
    return o;
}

} // namespace pr
