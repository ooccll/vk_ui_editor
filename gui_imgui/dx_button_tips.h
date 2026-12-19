#pragma once
#include "dx_button.h"
#include "dx_localization.h"
#include "json_util.h"
#include <set>

namespace inspector::dxbutton {

inline constexpr char localizationType[] = "cc.Localization";
inline constexpr std::size_t prefabStringTableLimit = 5;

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

inline std::string storedStringTable(const ordered_json& component) {
    const auto type = objectType(component);
    if (type == localizationType && !pr::strOr(pr::member(component, "key"), "").empty())
        return pr::strOr(pr::member(component, "tablePath"), "");
    if ((type == "cc.Button" || type == "cc.Toggle") &&
        !trim(pr::strOr(pr::member(component, "buttonTipsKey"), "")).empty())
        return trim(pr::strOr(pr::member(component, "buttonTipsTable"), ""));
    return {};
}

inline std::string activeStringTable(const ordered_json& component) {
    if (pr::member(component, "_enabled") == false ||
        (objectType(component) != localizationType && pr::member(component, "buttonTipsEnabled") != true)) return {};
    return storedStringTable(component);
}

inline std::set<std::string> storedStringTables(const ordered_json& objects, int changed = -1, const std::string& table = {}) {
    std::set<std::string> used;
    for (const int id : collectSubtree(objects, rootId(objects))) {
        auto name = id == changed ? table : storedStringTable(objects[id]);
        if (!name.empty()) used.insert(std::move(name));
    }
    return used;
}

inline std::string tableLimit(const ordered_json& before, const std::set<std::string>& projected) {
    if (projected.size() <= prefabStringTableLimit) return {};
    const auto current = storedStringTables(before);
    if (std::includes(current.begin(), current.end(), projected.begin(), projected.end())) return {};
    return "一个预制最多使用 " + std::to_string(prefabStringTableLimit) + " 张字符串表";
}

} // namespace inspector::dxbutton
