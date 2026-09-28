// diagnostics.cpp — 结构化诊断的 JSON 与 stderr 投影
#include "diagnostics.h"

namespace pr {

ordered_json diagnosticToJson(const Diagnostic& d, const NodeIdentityMap* identities) {
    ordered_json o = ordered_json::object();
    o["level"] = d.level;
    o["code"] = d.code;
    o["phase"] = d.phase;
    o["message"] = d.message;

    if (d.sourceObjectIndex >= 0) {
        ordered_json node = ordered_json::object();
        if (identities != nullptr) {
            auto it = identities->find(d.sourceObjectIndex);
            if (it != identities->end()) {
                node["id"] = it->second.id;
                node["path"] = it->second.path;
                node["pathOccurrence"] = it->second.pathOccurrence;
            }
        }
        node["sourceObjectIndex"] = d.sourceObjectIndex;
        o["node"] = node;
    }
    if (!d.componentType.empty() || d.componentIndex >= 0 || d.sourceComponentIndex >= 0) {
        ordered_json c = ordered_json::object();
        if (!d.componentType.empty()) c["type"] = d.componentType;
        if (d.componentIndex >= 0) c["componentIndex"] = d.componentIndex;
        if (d.sourceComponentIndex >= 0) c["sourceObjectIndex"] = d.sourceComponentIndex;
        o["component"] = c;
    }
    if (!d.property.empty()) o["property"] = d.property;
    if (!d.details.is_null()) o["details"] = d.details;
    return o;
}

std::string diagnosticLine(const Diagnostic& d) {
    return d.message;
}

} // namespace pr