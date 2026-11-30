#pragma once
#include "dx_button.h"
#include "dx_localization.h"
#include "json_util.h"

namespace inspector::dxbutton {

inline constexpr char localizationType[] = "cc.Localization";

inline bool hasTextComponent(const ordered_json& objects, int nodeId) {
    const auto components = compIds(objects, nodeId);
    return std::any_of(components.begin(), components.end(), [&](int id) {
        const auto type = objectType(objects[id]);
        return type == "cc.Label" || type == "cc.RichText";
    });
}

inline bool usesStringBinding(const std::string& type) {
    return type == localizationType || type == "cc.Button" || type == "cc.Toggle";
}

inline std::string activeStringTable(const ordered_json& component) {
    if (pr::member(component, "_enabled") == false) return {};
    const auto type = objectType(component);
    if (type == localizationType && !pr::strOr(pr::member(component, "key"), "").empty())
        return pr::strOr(pr::member(component, "tablePath"), "");
    if ((type == "cc.Button" || type == "cc.Toggle") && pr::member(component, "buttonTipsEnabled") == true &&
        !trim(pr::strOr(pr::member(component, "buttonTipsKey"), "")).empty())
        return trim(pr::strOr(pr::member(component, "buttonTipsTable"), ""));
    return {};
}

inline std::string tableLimit(const ordered_json& objects, int changed = -1, const std::string& table = {}) {
    std::set<std::string> used;
    for (int id = 0; id < int(objects.size()); ++id) {
        const std::string name = id == changed ? table : activeStringTable(objects[id]);
        if (!name.empty()) used.insert(name);
    }
    return used.size() > 5 ? "一个预制最多使用 5 张字符串表" : "";
}

} // namespace inspector::dxbutton
