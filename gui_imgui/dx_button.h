#pragma once
#include "dx_hover_tips.h"
#include "prefab_edit.h"
#include <algorithm>
#include <sstream>
#include <string_view>

namespace inspector::dxbutton {

inline Property field(const char* key, const char* label, const char* type, ordered_json initial) {
    Property p;
    p.key = p.name = key; p.label = label; p.type = type; p.fallback = std::move(initial);
    p.integer = p.type == "Integer";
    return p;
}

struct State { const char* name; const char* scheme; const char* color; const char* effect; };
inline constexpr State states[] = {
    {"Normal", "normalFontSchemeId", "_labelTextColor_normal", "normalSFX"},
    {"Hover", "hoverFontSchemeId", "_labelTextColor_hover", "hoverSFX"},
    {"Pressed", "pressedFontSchemeId", "_labelTextColor_click", "pressedSFX"},
    {"Disabled", "disabledFontSchemeId", "_labelTextColor_disable", "disabledSFX"}
};

inline bool schemeField(const std::string& name) {
    return std::any_of(std::begin(states), std::end(states), [&](const State& s){ return name == s.scheme; });
}

inline bool effectField(const std::string& key) {
    return std::any_of(std::begin(states), std::end(states), [&](const State& s){ return key == s.effect; });
}

inline Property schemeProperty(const char* key, const char* label) {
    auto property = field(key, label, "Integer", -1);
    property.min = -1;
    property.max = INT32_MAX;
    return property;
}

inline constexpr char hoverAnimationEnabled[] = "hoverFrameAnimEnabled";
inline constexpr char hoverAnimationAtlas[] = "hoverFrameAnimAtlas";
inline constexpr char hoverAnimationGroup[] = "hoverFrameAnimGroup";
inline constexpr char hoverAnimationCount[] = "hoverFrameAnimPlayCount";
inline constexpr char hoverAnimationSpeed[] = "hoverFrameAnimSpeed";

inline bool hasHoverAnimation(const std::string& type) {
    return type == "cc.Button" || type == "cc.Toggle";
}

inline bool hoverAnimationField(const std::string& key) {
    return key == hoverAnimationEnabled || key == hoverAnimationAtlas || key == hoverAnimationGroup ||
        key == hoverAnimationCount || key == hoverAnimationSpeed;
}

inline void addHoverAnimationProperties(std::vector<Property>& fields, bool dx) {
    fields.erase(std::remove_if(fields.begin(), fields.end(), [](const Property& p) {
        return hoverAnimationField(p.name);
    }), fields.end());
    if (!dx) return;

    const auto position = std::find_if(fields.begin(), fields.end(), [](const Property& p) {
        return p.name == "buttonHitPolygonEnabled";
    });
    auto group = field(hoverAnimationGroup, "动画组", "String", "");
    group.tooltip = "按帧名末尾的数字顺序播放";
    auto count = field(hoverAnimationCount, "播放次数", "Integer", 1);
    count.tooltip = "默认 1 次，小于等于 0 时循环播放";
    count.min = INT32_MIN;
    count.max = INT32_MAX;
    auto speed = field(hoverAnimationSpeed, "播放速度", "Number", 1);
    speed.tooltip = "基础帧率为 30 FPS，2 为两倍速";
    speed.min = std::numeric_limits<float>::denorm_min();
    speed.max = std::numeric_limits<float>::max();
    speed.wheelStep = 0.1;
    fields.insert(position, {field(hoverAnimationEnabled, "HoverFrameAnim", "Boolean", false),
        field(hoverAnimationAtlas, "图集", "cc.SpriteAtlas", nullptr), group, count, speed});
}

inline bool tipField(std::string_view name) {
    static const std::set<std::string_view> fields{
        "buttonTipsEnabled", "buttonTipsTable", "buttonTipsKey", "buttonTipsText",
        "buttonTipsPosition", "buttonTipsAlignment", "buttonTipsOffsetX", "buttonTipsOffsetY"
    };
    return fields.count(name) != 0;
}

inline bool ownsField(const std::string& name) {
    if (name == "labelTransTarget" || name == "buttonSFXEnabled" || name == "buttonHitPolygonEnabled" ||
        name == "buttonHitPolygon" || tipField(name) || schemeField(name) || effectField(name)) return true;
    return std::any_of(std::begin(states), std::end(states), [&](const State& state) { return name == state.color; });
}

inline void orderTransitionProperties(std::vector<Property>& fields) {
    for (const auto* kind : {"Color", "Sprite"}) {
        const auto pressed = std::find_if(fields.begin(), fields.end(), [&](const Property& p){ return p.name == std::string("pressed") + kind; });
        const auto hover = std::find_if(fields.begin(), fields.end(), [&](const Property& p){ return p.name == std::string("hover") + kind; });
        if (pressed != fields.end() && hover != fields.end() && pressed < hover) std::iter_swap(pressed, hover);
    }
}

inline void addTipProperties(std::vector<Property>& fields) {
    fields.push_back(field("buttonTipsEnabled","HoverTips","Boolean",false));
    for (const auto& k : {"buttonTipsTable","buttonTipsKey"}) fields.push_back(field(k,"多语言","String",""));
    auto content = field("buttonTipsText","内容","String",""); content.multiline = true;
    fields.push_back(content);
    using Position = pr::DxHoverTipPosition;
    using Direction = pr::DxHoverTipAlignment;
    auto position = field("buttonTipsPosition", "显示位置", "Integer", int(Position::MouseSide));
    position.enums = {{"鼠标旁边", int(Position::MouseSide)}, {"跟随鼠标", int(Position::FollowMouse)},
        {"固定位置", int(Position::Fixed)}, {"按方向", int(Position::ByDirection)}};
    fields.push_back(position);
    auto direction = field("buttonTipsAlignment", "方向", "Integer", int(Direction::Auto));
    direction.enums = {{"自动", int(Direction::Auto)}, {"左上", int(Direction::TopLeft)},
        {"中上", int(Direction::TopCenter)}, {"右上", int(Direction::TopRight)},
        {"左中", int(Direction::LeftCenter)}, {"右中", int(Direction::RightCenter)},
        {"左下", int(Direction::BottomLeft)}, {"中下", int(Direction::BottomCenter)},
        {"右下", int(Direction::BottomRight)}, {"居中", int(Direction::Middle)}};
    fields.push_back(direction);
    for (const auto* axis : {"X","Y"}) {
        const auto key = std::string("buttonTipsOffset") + axis, label = std::string(axis) + " 偏移";
        auto offset = field(key.c_str(),label.c_str(),"Number",0);
        offset.min = -std::numeric_limits<float>::max();
        offset.max = std::numeric_limits<float>::max();
        fields.push_back(std::move(offset));
    }
}

inline void addProperties(std::vector<Property>& fields, bool dx) {
    // Remove raw fallback rows even on older files. Their editor depends on the project.
    fields.erase(std::remove_if(fields.begin(), fields.end(), [](const Property& p) {
        return ownsField(p.name);
    }), fields.end());
    if (!dx) return;
    orderTransitionProperties(fields);
    auto click = std::find_if(fields.begin(), fields.end(), [](const Property& p){ return p.name == "clickEvents"; });
    std::vector<Property> text{field("labelTransTarget", "TargetLabel", "cc.Node", nullptr)};
    for (const auto& s : states) text.push_back(schemeProperty(s.scheme, s.name));
    fields.insert(click, text.begin(), text.end());
    fields.push_back(field("buttonSFXEnabled", "SFX", "Boolean", false));
    for (const auto& s : states) fields.push_back(field(s.effect, s.name, "cc.Node", nullptr));
    addTipProperties(fields);
    fields.push_back(field("buttonHitPolygonEnabled","Polygon Area","Boolean",false));
    fields.push_back(field("buttonHitPolygon","轮廓","String",""));
}

inline int component(const ordered_json& objects, int node, const char* type) {
    if (node < 0 || node >= int(objects.size()) || !isNode(objects[node])) return -1;
    for (int id : compIds(objects, node))
        if (id >= 0 && id < int(objects.size()) && objectType(objects[id]) == type) return id;
    return -1;
}

inline std::string effectReferenceError(const ordered_json& objects, int button, int target) {
    const int owner = nodeOfComponent(objects, button);
    const int sfx = component(objects, target, "cc.SFX");
    if (target == owner || sfx < 0 || !objects[sfx].value("_enabled", true))
        return "请选择按钮子树中挂有启用的 SFX 组件的节点";
    static const std::set<std::string> incompatible{"cc.Button","cc.ProgressBar","cc.ScrollView","cc.Layout",
        "cc.EditBox","cc.Label","sp.Skeleton","cc.Sprite","cc.ParticleSystem","cc.TiledMap","cc.Canvas","cc.RichText",
        "cc.VideoPlayer","cc.WebView","cc.Slider","cc.Toggle","cc.ToggleGroup","cc.PageView","cc.Mask",
        "dragonBones.ArmatureDisplay","cc.LuaTableView","cc.MiniScene"};
    for (int c : compIds(objects, target)) {
        if (c < 0 || c >= int(objects.size())) return "特效节点的组件引用无效";
        const auto type = objectType(objects[c]);
        if (incompatible.count(type) || (type == "cc.SFX" && c != sfx)) return "该节点无法导出为独立 SFX 节点";
    }
    std::set<int> visited;
    for (int id = target; id != owner;) {
        if (id < 0 || id >= int(objects.size()) || !visited.insert(id).second) return "状态特效必须在当前按钮子树内";
        const int parent = parentNodeId(objects, id);
        if (parent < 0 || parent >= int(objects.size())) return "状态特效必须在当前按钮子树内";
        const auto name = objects[id].value("_name", "");
        if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\") != std::string::npos)
            return "特效节点的路径名称无效";
        const auto siblings = childIds(objects, parent);
        if (std::count_if(siblings.begin(), siblings.end(), [&](int n) {
            return n >= 0 && n < int(objects.size()) && objects[n].value("_name","") == name;
        }) != 1 || component(objects, id, "cc.MotionStreak") >= 0) return "特效路径存在同名节点";
        if (component(objects, parent, "cc.ScrollView") >= 0 || component(objects, parent, "cc.PageView") >= 0)
            return "状态特效路径不能跨越 ScrollView 或 PageView";
        id = parent;
    }
    // Nested buttons may otherwise claim the same effect through two valid relative paths.
    for (const auto& other : objects) {
        if (!other.is_object() || &other == &objects[button]) continue;
        const auto type = objectType(other);
        if (type == "cc.Button" && other.value("buttonSFXEnabled",false)) {
            for (const auto& s : states) if (refId(other.value(s.effect,ordered_json{})) == target)
                return "该特效节点已被另一个按钮使用";
        } else if ((type == "cc.Toggle" || type == "cc.ButtonExt") && other.value("stateSFXEnabled",false)) {
            if (type == "cc.ButtonExt" && component(objects,refId(other.value("node",ordered_json{})),"cc.Button") >= 0) continue;
            for (auto it = other.begin(); it != other.end(); ++it)
                if (it.key().size() >= 3 && it.key().compare(it.key().size()-3,3,"SFX") == 0 && refId(it.value()) == target)
                    return "该特效节点已被另一个控件使用";
        }
    }
    return {};
}

inline std::string referenceError(const ordered_json& objects, int button, const std::string& key, int target) {
    if (key == "labelTransTarget" && component(objects, target, "cc.Label") < 0)
        return "TargetLabel 请选择挂有 Label 的节点";
    return effectField(key) ? effectReferenceError(objects, button, target) : std::string{};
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
