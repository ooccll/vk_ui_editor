#pragma once
#include "prefab_edit.h"
#include <algorithm>
#include <sstream>

namespace inspector::dxbutton {

inline Property field(const char* key, const char* label, const char* type, ordered_json initial) {
    Property p;
    p.key = p.name = key; p.label = label; p.type = type; p.fallback = std::move(initial);
    p.integer = p.type == "Integer";
    return p;
}

struct State { const char* name; const char* scheme; const char* color; };
inline constexpr State states[] = {
    {"Normal", "normalFontSchemeId", "_labelTextColor_normal"},
    {"Hover", "hoverFontSchemeId", "_labelTextColor_hover"},
    {"Pressed", "pressedFontSchemeId", "_labelTextColor_click"},
    {"Disabled", "disabledFontSchemeId", "_labelTextColor_disable"}
};

inline bool schemeField(const std::string& name) {
    return std::any_of(std::begin(states), std::end(states), [&](const State& s){ return name == s.scheme; });
}

inline void addProperties(std::vector<Property>& fields, bool dx) {
    // Remove raw fallback rows even on older files. Their editor depends on the project.
    fields.erase(std::remove_if(fields.begin(), fields.end(), [](const Property& p) {
        if (p.name == "labelTransTarget" || schemeField(p.name)) return true;
        for (const auto& s : states) if (p.name == s.color) return true;
        return false;
    }), fields.end());
    if (!dx) return;
    for (const auto* kind : {"Color", "Sprite"}) {
        const auto pressed = std::find_if(fields.begin(), fields.end(), [&](const Property& p){ return p.name == std::string("pressed") + kind; });
        const auto hover = std::find_if(fields.begin(), fields.end(), [&](const Property& p){ return p.name == std::string("hover") + kind; });
        if (pressed != fields.end() && hover != fields.end() && pressed < hover) std::iter_swap(pressed, hover);
    }
    auto click = std::find_if(fields.begin(), fields.end(), [](const Property& p){ return p.name == "clickEvents"; });
    std::vector<Property> text{field("labelTransTarget", "TargetLabel", "cc.Node", nullptr)};
    for (const auto& s : states) text.push_back(field(s.scheme, s.name, "Integer", -1));
    fields.insert(click, text.begin(), text.end());
}

inline int component(const ordered_json& objects, int node, const char* type) {
    if (node < 0 || node >= int(objects.size()) || !isNode(objects[node])) return -1;
    for (int id : compIds(objects, node))
        if (id >= 0 && id < int(objects.size()) && objectType(objects[id]) == type) return id;
    return -1;
}

inline std::string referenceError(const ordered_json& objects, int button, const std::string& key, int target) {
    if (key == "labelTransTarget" && component(objects, target, "cc.Label") < 0)
        return "TargetLabel 请选择挂有 Label 的节点";
    return {};
}

inline std::string schemeTargetError(const ordered_json& objects, int button, int target) {
    const int label = component(objects, target, "cc.Label");
    if (label < 0) return "请先绑定 TargetLabel";
    const int owner = nodeOfComponent(objects, button);
    int node = target;
    std::set<int> visited;
    while (node != owner && node >= 0 && node < int(objects.size()) && visited.insert(node).second)
        node = parentNodeId(objects, node);
    if (target == owner || node != owner) return "字体方案的目标必须位于按钮子树内";
    const int ext = component(objects, target, "cc.LabelExt");
    if (ext >= 0 && objects[ext].value("_enabled", true) && objects[ext].value("fontSchemeId", -1) >= 0) return {};
    if (objects[label].value("_isSystemFontUsed", false) || !objects[label].value("_N$file", ordered_json{}).is_object())
        return "字体方案的目标需要使用 TTF 字体或有效的 LabelExt 字体方案";
    return {};
}

inline std::string trim(const std::string& value) {
    const auto begin = value.find_first_not_of(" \t\r\n");
    return begin == std::string::npos ? "" : value.substr(begin, value.find_last_not_of(" \t\r\n") - begin + 1);
}

inline ordered_json fontChoices(const fs::path& file, std::string& error) {
    ordered_json choices{{"None", -1}};
    std::string data;
    if (!pr::readDxTableText(file, data, error)) return choices;
    std::istringstream lines(data);
    std::map<int,std::string> names;
    std::string line;
    int id = -1;
    while (std::getline(lines, line)) {
        line = trim(line);
        if (line.empty() || line.front() == ';' || line.front() == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            id = -1;
            const auto section = line.substr(1, line.size()-2);
            if (section.find_first_not_of("0123456789") == std::string::npos && parseIntStrict(section, id, 0))
                names[id] = {};
        } else if (id >= 0) {
            const auto eq = line.find('=');
            if (eq == std::string::npos || trim(line.substr(0, eq)) != "Name") continue;
            auto name = trim(line.substr(eq + 1));
            const auto comment = name.find_first_of(";#");
            if (comment > 0 && comment != std::string::npos && std::isspace(static_cast<unsigned char>(name[comment-1])))
                name = trim(name.substr(0, comment));
            names[id] = name;
        }
    }
    for (const auto& entry : names) choices[std::to_string(entry.first) + "  " + entry.second] = entry.first;
    return choices;
}

} // namespace inspector::dxbutton
