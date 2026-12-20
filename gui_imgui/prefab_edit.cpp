#include "prefab_edit.h"
#include "component_materials.h"
#include "collider_creation.h"
#include "dx_button_tips.h"
#include "dx_button_polygon.h"
#include "dx_editor_components.h"
#include "dx_hover_tips.h"
#include "dx_layout.h"
#include "dx_toggle.h"
#include "dx_widget.h"
#include "inspector_schema_data.h"
#include "inspector_order_data.h"
#include "cocos_clipboard.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cctype>
#include <cmath>
#include <functional>
#include <ctime>
#include <limits>
#include <set>

namespace inspector {
namespace {
constexpr const char* kSpriteExtType = "cc.SpriteExt";
constexpr const char* kBackgroundBlurKey = "bBackgroundBlur";
constexpr const char* kLabelType = "cc.Label";
constexpr const char* kLabelExtType = "cc.LabelExt";
constexpr const char* kAutoEtc = "autoEtc";
constexpr const char* kAutoTip = "autoTip";
constexpr const char* kLabelFontScheme = "fontSchemeId";
constexpr const char* kLabelColorScheme = "fontSchemeColorName";
constexpr const char* kLabelUseNodeColor = "fontSchemeUseNodeColor";
constexpr const char* kScrollViewType = "cc.ScrollView";
constexpr const char* kScrollbarType = "cc.Scrollbar";

bool isLabelOverflowOption(std::string_view key) {
    if (key.rfind("_N$", 0) == 0) key.remove_prefix(3);
    else if (!key.empty() && key.front() == '_') key.remove_prefix(1);
    return key == kAutoEtc || key == kAutoTip;
}
bool isLabelSchemeField(std::string_view key) {
    return key == kLabelFontScheme || key == kLabelColorScheme || key == kLabelUseNodeColor;
}

bool nodeActiveInHierarchy(const ordered_json& objects, int nodeId) {
    const int root = rootId(objects);
    for (size_t count = 0; count < objects.size() && nodeId >= 0 && nodeId < int(objects.size()); ++count) {
        const auto& node = objects[nodeId];
        if (!isNode(node) || node.value("_active", ordered_json(true)) == false) return false;
        if (nodeId == root) return true;
        nodeId = parentNodeId(objects, nodeId);
    }
    return false;
}

bool enablePersistentUuid(ordered_json& component) {
    if (objectType(component) != "cc.PersistentUUID" || component.value("_enabled", ordered_json(true)) == false)
        return false;
    const auto key = storageKey(component, propertyFor(component, "PersistentUUID"));
    auto& value = component[key];
    if (!value.is_null() && value != "") return false;
    value = genCreatorUuid();
    return true;
}

// Called only for a branch that has just become active in the document hierarchy.
bool enableBranchComponents(ordered_json& objects, int root) {
    bool changed = false;
    std::vector<int> nodes{root};
    std::set<int> visited;
    while (!nodes.empty()) {
        const int node = nodes.back();
        nodes.pop_back();
        if (!visited.insert(node).second || node < 0 || node >= int(objects.size()) || !isNode(objects[node]) ||
            objects[node].value("_active", ordered_json(true)) == false) continue;
        for (int id : compIds(objects, node))
            if (enablePersistentUuid(objects[id])) changed = true;
        for (int child : childIds(objects, node)) nodes.push_back(child);
    }
    return changed;
}

void preloadMaterial(ordered_json& component, const char* uuid) {
    // Respect stored aliases and all later slots when initializing an empty first slot.
    bool found = false;
    for (const char* key : {"_materials", "_N$materials", "materials"}) {
        auto it = component.find(key);
        if (it == component.end()) continue;
        if (!it->is_null() && (!it->is_array() || (!it->empty() && !(*it)[0].is_null()))) return;
        found = true;
    }
    const ordered_json material = {{"__uuid__", uuid}};
    if (!found) component["_materials"] = ordered_json::array({material});
    else for (const char* key : {"_materials", "_N$materials", "materials"}) {
        auto it = component.find(key);
        if (it != component.end()) (*it)[0] = material;
    }
}

bool needsLabelStringAlias(const ordered_json& object) {
    return object.is_object() && object.value("__type__", "") == "cc.Label" &&
        !object.contains("_N$string") && object.contains("_string") && object["_string"].is_string();
}
void writeWithExistingAliases(ordered_json& object, const char* canonical, const char* alias,
                              const char* legacy, const ordered_json& value) {
    object[canonical] = value;
    for (const auto* key : {alias, legacy})
        if (object.contains(key)) object[key] = value;
}
void completeLabelStringAliases(ordered_json& objects) {
    // Creator 2.4 reads the formerlySerializedAs key without falling back to _string.
    // Repair only output snapshots: loading/saving must not rewrite edit history.
    for (auto& object : objects) if (needsLabelStringAlias(object))
        object["_N$string"] = object["_string"];
}
bool needsHoverTipAlignmentUpdate(const ordered_json& object) {
    if (pr::member(object, "buttonTipsAlignment") != 0) return false;
    const auto& type = pr::member(object, "__type__");
    return type == "cc.Button" || type == "cc.Toggle";
}
void completeHoverTipAlignments(ordered_json& objects) {
    for (auto& object : objects) if (needsHoverTipAlignmentUpdate(object))
        object["buttonTipsAlignment"] = pr::normalizeDxHoverTipAlignment(0);
}
void prepareSaveSnapshot(ordered_json& objects, bool dxProject) {
    completeLabelStringAliases(objects);
    if (dxProject) completeHoverTipAlignments(objects);
}
const ordered_json& schema() {
    static const auto data = [] {
        auto metadata = ordered_json::parse(kInspectorSchemaJson);
        metadata[dxbutton::localizationType] = {
            {"parent", "cc.Component"}, {"disallowMultiple", true},
            {"fields", ordered_json::array({
                {{"name", "tablePath"}, {"label", "字符串表"}, {"type", "String"}, {"default", ""}},
                {{"name", "key"}, {"label", "词条 ID"}, {"type", "String"}, {"default", ""}}
            })}
        };
        for (const auto type : {dxcomponent::buttonDrag, dxcomponent::followAlpha, dxcomponent::loadPrefab,
                                pr::dxlayout::cellMarginType})
            metadata[type] = {{"parent", "cc.Component"}, {"disallowMultiple", true}, {"fields", ordered_json::array()}};
        metadata[dxcomponent::buttonDrag]["requireComponent"] = "cc.Button";
        metadata[dxcomponent::buttonDrag]["fields"].push_back({
            {"name", "dragTarget"}, {"label", "拖动目标"}, {"type", "cc.Node"}, {"default", nullptr},
            {"tooltip", "留空时拖动所属界面根，也可指定当前预制内的节点。导出时预制根需要恰好一个已填写脚本路径的 LuaBind。"}
        });
        metadata[dxcomponent::loadPrefab]["fields"] = ordered_json::array({
            {{"name", "prefabPath"}, {"label", "预制路径"}, {"type", "String"}, {"default", ""},
             {"tooltip", "相对于当前工程 assets 的路径，仅用作编辑器标注。"}},
            {{"name", "iniSource"}, {"label", "INI来源"}, {"type", "String"}, {"default", ""},
             {"tooltip", "填写 ui/Config/Default/xxx.ini#SectionName，留空表示未标注来源。"}}
        });
        auto& margins = metadata[pr::dxlayout::cellMarginType]["fields"];
        const auto addMargin = [&](const char* key, const char* label, const char* tooltip) {
            margins.push_back({{"name", key + 3}, {"key", key}, {"label", label}, {"tooltip", tooltip},
                {"type", "Number"}, {"default", 0}, {"min", 0}, {"max", std::numeric_limits<float>::max()}});
        };
        addMargin(pr::dxlayout::marginLeft, "Left", "在子节点左侧预留的空间，单位为像素。");
        addMargin(pr::dxlayout::marginRight, "Right", "在子节点右侧预留的空间，单位为像素。");
        addMargin(pr::dxlayout::marginTop, "Top", "在子节点上方预留的空间，单位为像素。");
        addMargin(pr::dxlayout::marginBottom, "Bottom", "在子节点下方预留的空间，单位为像素。");
        return metadata;
    }();
    return data;
}
Property fromJson(const ordered_json& j) {
    Property p;
    p.name = j.value("name", ""); p.key = j.value("key", p.name);
    p.label = j.value("label", p.name); p.type = j.value("type", "");
    p.tooltip = j.value("tooltip", "");
    if (j.contains("default")) p.fallback = j["default"];
    if (j.contains("enum")) p.enums = j["enum"];
    if (j.contains("aliases")) p.aliases = j["aliases"].get<std::vector<std::string>>();
    p.multiline = j.value("multiline", false); p.readOnly = j.value("readOnly", false);
    p.array = j.value("array", false);
    p.storedOnly = j.value("storedOnly", false);
    p.integer = p.type == "cc.Integer" || p.type == "Integer";
    if (j.contains("min")) p.min = j["min"].get<double>();
    if (j.contains("max")) p.max = j["max"].get<double>();
    if (!p.integer && p.min == 0 && p.max == 1) p.wheelStep = 0.1;
    return p;
}
const std::vector<Property>& dxScrollbarProperties(std::string_view type) {
    static const std::vector<Property> scrollViewFields = {
        fromJson({{"name", "horizontalScrollBar"}, {"key", "_N$horizontalScrollBar"},
            {"label", "Horizontal Scroll Bar"}, {"type", kScrollbarType},
            {"tooltip", "水平滚动条。滚动条节点必须是该 ScrollView 的直接子节点。"}}),
        fromJson({{"name", "verticalScrollBar"}, {"key", "_N$verticalScrollBar"},
            {"label", "Vertical Scroll Bar"}, {"type", kScrollbarType},
            {"tooltip", "垂直滚动条。滚动条节点必须是该 ScrollView 的直接子节点。"}}),
    };
    static const std::vector<Property> scrollbarFields = {
        fromJson({{"name", "handleButton"}, {"label", "Handle Button"}, {"type", "cc.Button"},
            {"tooltip", "交互滑块。图片及各状态在该 Button 中设置。"}}),
        fromJson({{"name", "fixedHandleLength"}, {"label", "Fixed Handle Length"}, {"type", "Boolean"},
            {"default", false}, {"tooltip", "保持预制中的滑块尺寸，不按内容比例缩放。"}}),
        fromJson({{"name", "wheelScrollStep"}, {"label", "Wheel Scroll Step"}, {"type", "Number"},
            {"default", 0}, {"tooltip", "每格滚轮移动的界面单位。0 使用原生默认步长。"}}),
        fromJson({{"name", "decrementButton"}, {"label", "Decrement Button"}, {"type", "cc.Button"}}),
        fromJson({{"name", "incrementButton"}, {"label", "Increment Button"}, {"type", "cc.Button"}}),
        fromJson({{"name", "scrollStep"}, {"label", "Scroll Step"}, {"type", "Number"},
            {"default", 0}, {"tooltip", "箭头单次滚动距离。0 表示一屏。"}}),
    };
    return type == kScrollViewType ? scrollViewFields : scrollbarFields;
}

const std::vector<Property>& widgetSizeProperties() {
    using namespace pr::dxwidget;
    static const std::vector<Property> fields = {
        fromJson({{"name", "targetType"}, {"key", positionType}, {"label", "位置目标类型"}, {"default", 0},
                  {"type", "Integer"}, {"enum", {{"节点", 0}, {"全屏", 1}}}}),
        fromJson({{"name", "sizeAnchorTargetType"}, {"key", sizeType}, {"label", "尺寸目标类型"}, {"default", 0},
                  {"type", "Integer"}, {"enum", {{"节点", 0}, {"全屏", 1}}}}),
        fromJson({{"name", target}, {"label", "尺寸目标"}, {"type", "cc.Node"}, {"default", nullptr}}),
        fromJson({{"name", width}, {"label", "跟随宽度"}, {"type", "Boolean"}, {"default", false}}),
        fromJson({{"name", height}, {"label", "跟随高度"}, {"type", "Boolean"}, {"default", false}}),
        fromJson({{"name", widthOffset}, {"label", "宽度增量"}, {"type", "Number"}, {"default", 0}}),
        fromJson({{"name", heightOffset}, {"label", "高度增量"}, {"type", "Number"}, {"default", 0}})
    };
    return fields;
}
void applyExtraTooltip(std::string type, Property& p) {
    if (!p.tooltip.empty()) return;
    static const ordered_json tips = ordered_json::parse(kInspectorExtraTooltipsJson);
    std::set<std::string> visited;
    while (!type.empty() && visited.insert(type).second) {
        if (tips.contains(type)) for (const auto& key : {p.name, p.key}) {
            if (tips[type].contains(key)) { p.tooltip = tips[type][key].get<std::string>(); return; }
        }
        if (!schema().contains(type)) break;
        type = schema()[type].value("parent", "");
    }
}
void collectProperties(const std::string& type, std::vector<Property>& out, std::set<std::string>& visited) {
    if (!visited.insert(type).second || !schema().contains(type)) return;
    const auto& s = schema()[type];
    collectProperties(s.value("parent", ""), out, visited);
    for (const auto& f : s["fields"]) {
        if (f.value("hidden", false)) continue;
        Property p = fromJson(f);
        auto it = std::find_if(out.begin(), out.end(), [&](const Property& x) { return x.name == p.name; });
        if (it == out.end()) out.push_back(std::move(p)); else *it = std::move(p);
    }
}
void applyDisplayOrder(const std::string& objectType, std::vector<Property>& properties, PropertyList list) {
    static const auto orders = [] {
        std::map<std::string, std::map<std::string, size_t>> result;
        const auto data = ordered_json::parse(kInspectorDisplayOrderJson);
        for (auto it = data.begin(); it != data.end(); ++it) {
            auto& ranks = result[it.key()];
            for (size_t i = 0; i < it.value().size(); ++i)
                ranks.emplace(it.value()[i].get<std::string>(), i);
        }
        // DX extends the VK SpriteExt inspector with one property after its existing fields.
        auto& spriteExtRanks = result.at(kSpriteExtType);
        spriteExtRanks.emplace(kBackgroundBlurKey, spriteExtRanks.size());
        return result;
    }();
    std::set<std::string> visited;
    std::string type = objectType;
    while (!type.empty() && visited.insert(type).second) {
        const auto it = orders.find(type);
        if (it != orders.end()) {
            const auto& ranks = it->second;
            const auto rank = [&](const Property& p) {
                auto found = ranks.find(p.name);
                // Custom Inspectors also expose fields (e.g. normalMaterial)
                // that arrive through the private-field fallback editor.
                if (found == ranks.end() && p.name == p.key) {
                    const auto prefix = p.name.rfind("_N$", 0) == 0 ? 3u : p.name.rfind("_", 0) == 0 ? 1u : 0u;
                    if (prefix) found = ranks.find(p.name.substr(prefix));
                }
                return found == ranks.end() ? ranks.size() : found->second;
            };
            // An exact Creator panel is authoritative, including a panel with no fields.
            // An ancestor's order alone cannot describe a project's unknown subclass.
            if (list == PropertyList::Inspector && type == objectType)
                properties.erase(std::remove_if(properties.begin(), properties.end(),
                    [&](const Property& p) { return rank(p) == ranks.size(); }), properties.end());
            std::stable_sort(properties.begin(), properties.end(), [&](const Property& a, const Property& b) {
                return rank(a) < rank(b);
            });
            return;
        }
        if (!schema().contains(type)) return;
        type = schema()[type].value("parent", "");
    }
}
int flagMask(const std::string& key) {
    static const std::map<std::string, int> masks = {{"@enableBold", 1}, {"@enableItalic", 2},
        {"@enableUnderline", 4}, {"@isAlignTop", 1}, {"@isAlignVerticalCenter", 2},
        {"@isAlignBottom", 4}, {"@isAlignLeft", 8}, {"@isAlignHorizontalCenter", 16}, {"@isAlignRight", 32}};
    auto it = masks.find(key); return it == masks.end() ? 0 : it->second;
}
std::string flagsKey(const std::string& key) {
    return key.find("@enable") == 0 ? "_styleFlags" : "_alignFlags";
}
ordered_json vec(const std::string& type, double x, double y, double z = 0) {
    ordered_json j = {{"__type__", type}, {"x", x}, {"y", y}};
    if (type == "cc.Vec3") j["z"] = z;
    return j;
}
std::string cleanLabel(std::string key) {
    if (key.rfind("_N$", 0) == 0) key.erase(0, 3);
    else if (!key.empty() && key[0] == '_') key.erase(0, 1);
    std::string out;
    for (char c : key) {
        if (c >= 'A' && c <= 'Z' && !out.empty()) out += ' ';
        out += c;
    }
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] -= 'a' - 'A';
    return out;
}
bool finite(const ordered_json& v) {
    if (v.is_number_float() && !std::isfinite(v.get<double>())) return false;
    if (v.is_structured()) for (const auto& x : v) if (!finite(x)) return false;
    return true;
}

// 属性值的语义校验属于文档模型，而不是某个调用入口。GUI、AI 和脚本最终都
// 经过 EditDocument::set/setProperty，因此这里必须覆盖完整属性替换、嵌套字段
// 合成后的值以及属性别名。
std::string validatePropertyValue(const ordered_json& object, const Property& property,
                                  const ordered_json& value) {
    if (!finite(value)) return "数值必须是有限数";
    if (property.readOnly) return "该属性只读";
    if (property.array && !value.is_array()) return "数组属性必须使用数组值";
    if (!property.array && value.is_array()) return "非数组属性不能使用数组值";
    if (property.enums.is_object() && !property.enums.empty()) {
        bool known = false;
        for (const auto& item : property.enums) known |= item == value;
        if (!known) return "枚举值不在允许范围内";
    }

    std::string type = property.type;
    if (type.empty() && property.fallback.is_object())
        type = property.fallback.value("__type__", "");
    if (type.empty() && object.contains(property.key) && object[property.key].is_object())
        type = object[property.key].value("__type__", "");

    const auto requireNumber = [&](const char* field) -> std::string {
        if (!value.is_object() || !value.contains(field) || !value[field].is_number())
            return std::string("结构属性缺少数值字段：") + field;
        return {};
    };
    if (type == "cc.Size" || type == "cc.Vec2" || type == "cc.Vec3" ||
        type == "cc.Vec4" || type == "cc.Color") {
        static const char* fields[] = {"x", "y", "z", "w"};
        const int count = type == "cc.Size" || type == "cc.Vec2" ? 2
                        : type == "cc.Vec3" ? 3 : type == "cc.Vec4" ? 4 : 4;
        const bool color = type == "cc.Color";
        const bool size = type == "cc.Size";
        static const char* sizeFields[] = {"width", "height"};
        const char* colorFields[] = {"r", "g", "b", "a"};
        for (int i = 0; i < count; ++i) {
            const std::string error = requireNumber(color ? colorFields[i] : size ? sizeFields[i] : fields[i]);
            if (!error.empty()) return error;
            if (color && (value[colorFields[i]].get<double>() < 0.0 ||
                          value[colorFields[i]].get<double>() > 255.0))
                return "颜色通道必须在 0 到 255 之间";
        }
    }

    if (type == "Boolean" || type == "cc.Boolean") {
        if (!value.is_boolean()) return "需要布尔值";
    } else if (type == "String" || type == "cc.String") {
        if (!value.is_string()) return "需要字符串";
    } else if (type == "Number" || type == "cc.Float" || type == "cc.Double") {
        if (!value.is_number()) return "需要数值";
    } else if (type == "Integer" || type == "cc.Integer") {
        if (!value.is_number_integer()) return "需要整数";
    }
    if (property.integer && !value.is_null() && !value.is_number_integer()) return "需要整数";
    if (value.is_number() && (value.get<double>() < property.min || value.get<double>() > property.max))
        return "数值超出允许范围";
    return {};
}
std::string pointerToken(const std::string& token) {
    std::string out;
    for (char c : token) { if (c == '~') out += "~0"; else if (c == '/') out += "~1"; else out += c; }
    return out;
}
} // namespace

std::string objectType(const ordered_json& object) {
    return object.is_object() && object.contains("__type__") && object["__type__"].is_string()
        ? object["__type__"].get<std::string>() : "";
}
bool isInternalField(const std::string& key) {
    static const std::set<std::string> keys = {"__type__", "_objFlags", "_id", "_parent", "_children", "_components",
        "_prefab", "_trs", "_eulerAngles", "node", "_enabled", "_name", "_originalWidth", "_originalHeight",
        "_layoutSize", "_atlas", "_removeCallBack", "_removeCallback", "_descendantBaseline"};
    return keys.count(key) || key.rfind("_handle", 0) == 0 || key.rfind("_bind", 0) == 0 ||
           key == "_bSortPostive" || key.rfind("tempAdd", 0) == 0;
}
bool isValueObjectType(const std::string& type) {
    return type == "cc.LuaVariable" || type == "cc.LuaVariableTable" || type == "cc.LuaConstVariable" ||
           type == "cc.Component.EventHandler" || type == "cc.ClickEvent";
}
bool isAssetType(const std::string& type) {
    static const std::set<std::string> types = {"cc.Asset", "cc.SpriteFrame", "cc.SpriteAtlas", "cc.Font",
        "cc.TTFFont", "cc.BitmapFont", "cc.Material", "cc.Texture2D", "cc.TextureCube", "cc.AnimationClip",
        "cc.AudioClip", "cc.Prefab", "cc.JsonAsset", "cc.TextAsset", "cc.VideoClip", "cc.Mesh",
        "sp.SkeletonData", "dragonBones.DragonBonesAsset", "dragonBones.DragonBonesAtlasAsset"};
    return types.count(type) != 0 || type == "cc.RawAsset" || isAssignable(type, "cc.Asset");
}
bool isAssignable(const std::string& actual, const std::string& expected) {
    std::string type = actual;
    std::set<std::string> seen;
    while (!type.empty() && seen.insert(type).second) {
        if (type == expected) return true;
        if (!schema().contains(type)) break;
        type = schema()[type].value("parent", "");
    }
    return false;
}
const std::vector<ComponentChoice>& componentCatalog(bool dxProject) {
    static const auto choices = [] {
        std::vector<ComponentChoice> out;
        for (const auto& entry : ordered_json::parse(kInspectorComponentsJson))
            out.push_back({entry.at("type"), entry.at("name"), entry.at("category"), entry.at("defaults")});
        return out;
    }();
    if (!dxProject) return choices;
    static const auto dxChoices = [] {
        auto out = choices;
        for (auto& choice : out) {
            if (choice.type == "cc.Widget") {
                for (const auto& field : widgetSizeProperties()) choice.defaults[field.key] = field.fallback;
            } else if (choice.type == "cc.Layout") {
                choice.defaults[pr::dxlayout::spacingModeX] = pr::dxlayout::fixed;
                choice.defaults[pr::dxlayout::spacingModeY] = pr::dxlayout::fixed;
            } else if (choice.type == kLabelExtType) {
                choice.defaults[kLabelFontScheme] = 0;
            } else if (choice.type == "cc.Button") {
                for (const auto& state : dxbutton::states) choice.defaults[state.scheme] = 0;
            } else if (choice.type == "cc.Toggle" || choice.type == "cc.ButtonExt") {
                for (const auto& state : dxtoggle::fonts) choice.defaults[state.key] = 0;
            } else if (choice.type == kScrollbarType) {
                for (const auto& field : dxScrollbarProperties(choice.type)) choice.defaults[field.key] = field.fallback;
            }
        }
        const auto position = std::find_if(out.begin(), out.end(), [](const ComponentChoice& choice) {
            return choice.type == "cc.LuaBind";
        });
        out.insert(position, {dxbutton::localizationType, "Localization 多语言", "Lua组件", {{"tablePath", ""}, {"key", ""}}});
        for (const auto type : {dxcomponent::buttonDrag, dxcomponent::followAlpha, dxcomponent::loadPrefab,
                                pr::dxlayout::cellMarginType}) {
            auto defaults = ordered_json::object();
            for (const auto& field : schema().at(type).at("fields"))
                defaults[field.value("key", field.at("name").get<std::string>())] = field.at("default");
            if (std::string_view(type) == dxcomponent::loadPrefab) defaults["_objFlags"] = 16; // cc.Object.Flags.EditorOnly
            out.push_back({type, dxcomponent::displayName(type), "DX组件", std::move(defaults)});
        }
        return out;
    }();
    return dxChoices;
}
namespace {
std::string dxComponentRestriction(const EditDocument& document, int nodeId, const std::string& type) {
    if (!dxcomponent::displayName(type)) return {};
    if (!document.isDxProject()) return "仅 DX 支持该组件：" + type;
    const auto& node = document.doc.arr[nodeId];
    if (node.contains("_components")) return {};
    // DX identifies linked prefab instances by the absence of _components.
    const int info = refId(pr::member(node, "_prefab"));
    if (document.validObject(info) && pr::member(document.doc.arr[info], "asset").contains("__uuid__"))
        return "请打开源 Prefab 添加组件，以保留嵌套实例的源内容";
    return {};
}
void keepPrefabNotesLast(ordered_json& objects, int nodeId) {
    // Creator's nested Toggle exporter reads the background node's first component.
    auto& refs = objects[nodeId].at("_components");
    std::stable_partition(refs.begin(), refs.end(), [&](const ordered_json& ref) {
        const int id = refId(ref);
        return id < 0 || id >= int(objects.size()) || objectType(objects[id]) != dxcomponent::loadPrefab;
    });
}
std::string inheritedComponentField(std::string type, const char* field) {
    std::set<std::string> seen;
    while (schema().contains(type) && seen.insert(type).second) {
        const auto& s = schema()[type];
        if (s.contains(field)) return std::string(field) == "disallowMultiple" ? type : s[field].get<std::string>();
        type = s.value("parent", "");
    }
    return {};
}

constexpr const char* kDragHostError = "需要同节点有一个普通 Button，且不能是 Toggle、ScrollView、PageView、EditBox 或 Slider";

bool isDragHandleHost(const ordered_json& objects, int nodeId) {
    int buttons = 0;
    for (const int id : compIds(objects, nodeId)) {
        const auto type = objectType(objects[id]);
        if (type == "cc.Button") ++buttons;
        else if (isAssignable(type, "cc.Button") || type == "cc.ScrollView" || type == "cc.PageView" ||
                 type == "cc.EditBox" || type == "cc.Slider") return false;
    }
    return buttons == 1;
}

bool dragModeEnabled(const ordered_json& component) {
    if (objectType(component) == dxcomponent::buttonDrag)
        return component.value("_enabled", ordered_json(true)) != false;
    return pr::truthy(component.value("_freedrag", pr::member(component, "freedrag")));
}

int otherEnabledDragMode(const ordered_json& objects, int componentId) {
    const auto* peer = objectType(objects[componentId]) == dxcomponent::buttonDrag ? "cc.ButtonExt" : dxcomponent::buttonDrag;
    for (const int id : compIds(objects, nodeOfComponent(objects, componentId)))
        if (objectType(objects[id]) == peer && dragModeEnabled(objects[id])) return id;
    return -1;
}

void disableDragMode(ordered_json& component) {
    if (objectType(component) == dxcomponent::buttonDrag) component["_enabled"] = false;
    else for (const char* key : {"_freedrag", "freedrag"})
        if (component.contains(key)) component[key] = false;
}

bool nodeBelongsToPrefab(const ordered_json& objects, int node) {
    const int root = rootId(objects);
    for (size_t count = 0; count < objects.size() && node >= 0 && node < int(objects.size()) && isNode(objects[node]); ++count) {
        if (node == root) return true;
        node = parentNodeId(objects, node);
    }
    return false;
}

bool isNodeAncestor(const ordered_json& objects, int ancestor, int node) {
    for (size_t count = 0; count < objects.size() && node >= 0; ++count) {
        node = parentNodeId(objects, node);
        if (node >= 0 && node == ancestor) return true;
    }
    return false;
}

} // namespace

std::string dxScrollbarReferenceError(const ordered_json& objects, int owner, std::string_view field, int target) {
    if (owner < 0 || owner >= int(objects.size())) return "引用字段已失效";
    if (field.rfind("_N$", 0) == 0) field.remove_prefix(3);
    else if (field.rfind('_', 0) == 0) field.remove_prefix(1);
    const auto type = objectType(objects[owner]);
    const bool track = type == kScrollViewType && (field == "horizontalScrollBar" || field == "verticalScrollBar");
    const bool button = type == kScrollbarType &&
        (field == "handleButton" || field == "decrementButton" || field == "incrementButton");
    const bool sprite = type == kScrollbarType && field == "handle";
    if (!track && !button && !sprite) return {};
    const char* expected = track ? kScrollbarType : button ? "cc.Button" : "cc.Sprite";
    if (target < 0 || target >= int(objects.size()) || !isAssignable(objectType(objects[target]), expected))
        return std::string("需要组件引用：") + expected;
    const int ownerNode = nodeOfComponent(objects, owner);
    const int targetNode = nodeOfComponent(objects, target);
    if (track && (ownerNode < 0 || parentNodeId(objects, targetNode) != ownerNode))
        return "滚动条必须挂在当前 ScrollView 的直接子节点上";
    if (!track && !isNodeAncestor(objects, ownerNode, targetNode))
        return "滑块或箭头按钮必须挂在当前滚动条的子孙节点上";
    return {};
}

namespace {

std::string prepareComponents(const EditDocument& document, const ordered_json& objects, int nodeId, const std::string& requested,
                              std::vector<ordered_json>& added, bool copied = false) {
    const auto valid = [&](int id) { return id >= 0 && id < int(objects.size()) && objects[id].is_object(); };
    if (!valid(nodeId) || !isNode(objects[nodeId])) return "需要选择有效节点";
    const auto restriction = dxComponentRestriction(document, nodeId, requested);
    if (!restriction.empty()) return restriction;
    const auto& node = objects[nodeId];
    if (node.contains("_components") && !node["_components"].is_array()) return "节点的组件列表无效";
    std::vector<std::string> types;
    const auto refs = node.value("_components", ordered_json::array());
    for (const auto& ref : refs) {
        const int id = refId(ref);
        if (!valid(id) || !isComponent(objects[id])) return "节点存在无效组件引用";
        types.push_back(objectType(objects[id]));
    }
    auto has = [&](const std::string& expected) {
        return std::any_of(types.begin(), types.end(), [&](const std::string& t) { return isAssignable(t, expected); });
    };
    std::set<std::string> visiting;
    std::function<std::string(const std::string&)> append = [&](const std::string& type) -> std::string {
        if (type == dxbutton::localizationType) {
            if (!document.isDxProject()) return "仅 DX 支持多语言绑定";
            if (!copied && !has("cc.Label") && !has("cc.RichText")) return "需要同节点的 Label 或 RichText";
        }
        if (type == dxcomponent::buttonDrag && document.isDxProject() && !isDragHandleHost(objects, nodeId))
            return kDragHostError;
        const auto& catalog = componentCatalog(document.isDxProject());
        const auto choice = std::find_if(catalog.begin(), catalog.end(), [&](const ComponentChoice& c) { return c.type == type; });
        if (choice == catalog.end() && !(copied && type == requested)) return "不支持添加组件：" + type;
        if (!visiting.insert(type).second) return "组件依赖存在循环：" + type;
        const auto restriction = inheritedComponentField(type, "disallowMultiple");
        if (!restriction.empty() && has(restriction)) return "已有同类或冲突组件，不能添加 " + (choice == catalog.end() ? type : choice->name);
        const auto dependency = inheritedComponentField(type, "requireComponent");
        if (!dependency.empty() && !has(dependency)) {
            const auto error = append(dependency);
            if (!error.empty()) return error;
        }
        ordered_json object = {{"__type__", type}, {"_name", ""}, {"_objFlags", 0}, {"node", mkRef(nodeId)}, {"_enabled", true}};
        if (choice != catalog.end())
            for (auto it = choice->defaults.begin(); it != choice->defaults.end(); ++it) if (it.key() != "node") object[it.key()] = it.value();
        if (type == kSpriteExtType && document.isDxProject()) object[kBackgroundBlurKey] = false;
        if (type == "cc.ButtonExt" && document.isDxProject()) {
            object.erase("freedrag");
            object["_freedrag"] = false;
        }
        object["_id"] = "";
        added.push_back(std::move(object)); types.push_back(type); visiting.erase(type);
        if (type == kLabelType && document.isDxProject() && (!copied || requested != type) && !has(kLabelExtType))
            return append(kLabelExtType);
        return "";
    };
    return append(requested);
}

void readCanvasPreferences(ordered_json& canvas, const fs::path& prefabDirectory) {
    if (prefabDirectory.empty()) return;
    std::error_code ec;
    auto dir = fs::absolute(prefabDirectory, ec).lexically_normal();
    while (!ec && !dir.empty()) {
        const auto settings = dir / "settings" / "project.json";
        if (fs::is_regular_file(settings, ec)) {
            std::string bytes, error;
            if (!readFileBin(settings, bytes, error)) return;
            const auto profile = ordered_json::parse(bytes, nullptr, false);
            if (!profile.is_object()) return;
            for (const char* dimension : {"width", "height"}) {
                const auto value = profile.find(std::string("design-resolution-") + dimension);
                if (value != profile.end() && value->is_number() && *value > 0)
                    canvas["_designResolution"][dimension] = *value;
            }
            for (const auto& [key, field] : {std::pair{"fit-width", "_fitWidth"}, std::pair{"fit-height", "_fitHeight"}}) {
                const auto value = profile.find(key);
                if (value != profile.end() && value->is_boolean()) canvas[field] = *value;
            }
            return;
        }
        // Stop at this project's boundary, even if its settings were never saved.
        if (fs::is_regular_file(dir / "project.json", ec) || dir == dir.root_path()) return;
        ec.clear();
        dir = dir.parent_path();
    }
}

void fitCanvasNode(ordered_json& objects, int componentId) {
    const auto& canvas = objects[componentId];
    const int nodeId = nodeOfComponent(objects, componentId);
    const auto size = propertyValue(canvas, propertyFor(canvas, "designResolution"));
    if (!size.is_object() || !size.contains("width") || !size["width"].is_number() ||
        !size.contains("height") || !size["height"].is_number()) return;
    auto& node = objects[nodeId];
    node["_contentSize"] = size;
    if (!node.contains("_trs")) node["_trs"] = nodeTemplate("", -1, -1)["_trs"];
    auto& trs = node["_trs"];
    if (trs.is_object() && trs.contains("array") && trs["array"].is_array() && trs["array"].size() >= 2) {
        trs["array"][0] = size["width"].get<double>() * 0.5;
        trs["array"][1] = size["height"].get<double>() * 0.5;
    }
}

void resetCanvasWidget(ordered_json& widget, const ordered_json& node) {
    constexpr int verticalEdges = 1 | 4, horizontalEdges = 8 | 32, centers = 2 | 16;
    const int flags = widget.value("_alignFlags", 0);
    const auto size = node.value("_contentSize", ordered_json::object());
    if ((flags & horizontalEdges) != horizontalEdges) widget["_originalWidth"] = size.value("width", 0.0);
    if ((flags & verticalEdges) != verticalEdges) widget["_originalHeight"] = size.value("height", 0.0);
    widget["_alignFlags"] = (flags & ~centers) | verticalEdges | horizontalEdges;
    for (const char* offset : {"_top", "_bottom", "_left", "_right"}) widget[offset] = 0;
}
} // namespace
std::string EditDocument::canAddComponent(int nodeId, const std::string& type) const {
    std::vector<ordered_json> added;
    return prepareComponents(*this, doc.arr, nodeId, type, added);
}
std::string EditDocument::addComponent(int nodeId, const std::string& type, int* addedId) {
    if (addedId) *addedId = -1;
    HistoryTransaction transaction(*this);
    std::vector<ordered_json> added;
    const auto error = prepareComponents(*this, doc.arr, nodeId, type, added);
    if (!error.empty()) return error;
    const auto requested = std::find_if(added.begin(), added.end(), [&](const auto& object) {
        return objectType(object) == type;
    });
    const int requestedId = int(doc.arr.size() + std::distance(added.begin(), requested));
    int widgetId = -1;
    if (type == "cc.Canvas") {
        readCanvasPreferences(added.back(), isUntitled() ? untitledPrefabDirectory_ : doc.path.parent_path() / ".");
        for (int id : compIds(doc.arr, nodeId)) {
            if (isAssignable(objectType(doc.arr[id]), "cc.Widget")) { widgetId = id; break; }
        }
        if (widgetId < 0) {
            widgetId = requestedId + 1;
            const auto widgetError = prepareComponents(*this, doc.arr, nodeId, "cc.Widget", added);
            if (!widgetError.empty()) return widgetError;
        }
    }
    // Work on a copy: dependencies and their owner references become visible together.
    auto next = doc.arr;
    if (!next[nodeId].contains("_components")) next[nodeId]["_components"] = ordered_json::array();
    const auto assetContext = isUntitled() && !untitledPrefabDirectory_.empty()
        ? untitledPrefabDirectory_ / "Untitled.prefab" : doc.path;
    for (auto& object : added) {
        initializeCollider(doc.arr, nodeId, object, assetContext);
        const int id = int(next.size());
        next[nodeId]["_components"].push_back(mkRef(id)); next.push_back(std::move(object));
    }
    if (isDxProject()) keepPrefabNotesLast(next, nodeId);
    if (type == "cc.Canvas") {
        if (primaryCanvas_ < 0 && nodeActiveInHierarchy(next, nodeId)) fitCanvasNode(next, requestedId);
        resetCanvasWidget(next[widgetId], next[nodeId]);
    }
    if (type == dxcomponent::buttonDrag) {
        const int peer = otherEnabledDragMode(next, requestedId);
        if (peer >= 0) disableDragMode(next[peer]);
    }
    doc.arr = std::move(next);
    if (addedId) *addedId = requestedId;
    dirtyAll = true;
    updateDirty();
    return "";
}
uint64_t ComponentClipboard::store(ComponentSnapshot snapshot) {
    ++revision_;
    for (auto& entry : entries_) if (entry.sourcePath == snapshot.sourcePath &&
        entry.sourceNode == snapshot.sourceNode && entry.sourceComponent == snapshot.sourceComponent) {
        snapshot.entryId = entry.entryId;
        entry = std::move(snapshot);
        return entry.entryId;
    }
    snapshot.entryId = nextId_++;
    entries_.push_back(std::move(snapshot));
    return entries_.back().entryId;
}
void ComponentClipboard::erase(uint64_t entryId) {
    const auto size = entries_.size();
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
        [&](const ComponentSnapshot& entry) { return entry.entryId == entryId; }), entries_.end());
    if (size != entries_.size()) ++revision_;
}
namespace {
std::string componentPathKey(const fs::path& path) {
    std::error_code error;
    auto normalized = fs::weakly_canonical(path, error);
    if (error) normalized = fs::absolute(path, error).lexically_normal();
    auto key = normalized.generic_u8string();
    for (auto& c : key) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return key;
}
bool internalComponentObject(const ordered_json& arr, int id) {
    if (id < 0 || id >= int(arr.size()) || !arr[id].is_object()) return false;
    const auto type = objectType(arr[id]);
    if (type == "cc.Node" || type == "cc.Prefab" || type == "cc.PrefabInfo" || isAssetType(type)) return false;
    if (isValueObjectType(type)) return true;
    if (nodeOfComponent(arr, id) >= 0) return false;
    for (const auto& object : arr) if (isNode(object))
        for (const auto& ref : object.value("_components", ordered_json::array())) if (refId(ref) == id) return false;
    return true;
}
void collectInternalObjects(const ordered_json& arr, const ordered_json& value, std::set<int>& objects) {
    const int id = refId(value);
    if (internalComponentObject(arr, id) && objects.insert(id).second) collectInternalObjects(arr, arr[id], objects);
    if (value.is_structured()) for (const auto& child : value) collectInternalObjects(arr, child, objects);
}
void clearObjectReferences(ordered_json& value, const std::set<int>& removed) {
    if (removed.count(refId(value))) { value = nullptr; return; }
    if (value.is_structured()) for (auto& child : value) clearObjectReferences(child, removed);
}
std::string compactSaveSnapshot(const ordered_json& source, ordered_json& snapshot) {
    if (!source.is_array()) return "预制对象列表无效";
    std::set<int> live;
    std::vector<int> keep;
    keep.reserve(source.size());
    for (int id = 0; id < int(source.size()); ++id) {
        if (!source[id].is_null()) { live.insert(id); keep.push_back(id); }
    }
    std::string error;
    std::function<void(const ordered_json&, int)> validate = [&](const ordered_json& value, int owner) {
        if (!error.empty()) return;
        if (value.is_object()) {
            for (auto it = value.begin(); it != value.end(); ++it) {
                if (it.key() == "__id__" && it.value().is_number_integer()) {
                    const auto rawId = it.value().get<int64_t>();
                    const int id = rawId < std::numeric_limits<int>::min() ||
                        rawId > std::numeric_limits<int>::max() ? -1 : int(rawId);
                    if (rawId >= int64_t(source.size()) || (id >= 0 && !live.count(id))) {
                        error = "预制包含指向已删除对象的引用：对象 " + std::to_string(id) +
                            (owner >= 0 ? "（对象 " + std::to_string(owner) + "）" : "");
                        return;
                    }
                } else validate(it.value(), owner);
            }
        } else if (value.is_array()) {
            for (const auto& child : value) validate(child, owner);
        }
    };
    for (int id : keep) validate(source[id], id);
    if (!error.empty()) return error;
    snapshot = compactAndRemap(source, keep);
    return {};
}
std::set<int> retireInternalObjects(ordered_json& arr, const std::set<int>& candidates) {
    std::set<int> live;
    std::function<void(const ordered_json&)> trace = [&](const ordered_json& value) {
        const int id = refId(value);
        if (candidates.count(id) && live.insert(id).second) trace(arr[id]);
        if (value.is_structured()) for (const auto& child : value) trace(child);
    };
    for (int id = 0; id < int(arr.size()); ++id) if (!candidates.count(id)) trace(arr[id]);
    std::set<int> removed;
    for (int id : candidates) if (!live.count(id)) { arr[id] = nullptr; removed.insert(id); }
    return removed;
}
ComponentPasteResult prepareComponentPaste(const EditDocument& document, int nodeId,
    const std::vector<ComponentSnapshot>& entries, ordered_json& next) {
    ComponentPasteResult result;
    if (!document.validObject(nodeId) || !isNode(document.doc.arr[nodeId])) {
        result.error = "需要选择有效节点"; return result;
    }
    next = document.doc.arr;
    std::set<std::string> types;
    std::set<int> retired;
    const auto originalComponents = compIds(document.doc.arr, nodeId);
    // Allocate all destination components before rewriting cross-component references.
    std::vector<size_t> allocationOrder;
    allocationOrder.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) allocationOrder.push_back(i);
    // Validate the drag host after the other components selected in this paste are available.
    if (document.isDxProject())
        std::stable_partition(allocationOrder.begin(), allocationOrder.end(), [&](size_t i) {
            return entries[i].type != dxcomponent::buttonDrag;
        });
    result.items.resize(entries.size());
    for (const size_t index : allocationOrder) {
        const auto& entry = entries[index];
        ComponentPasteItem item;
        item.entryId = entry.entryId; item.type = entry.type;
        const auto source = entry.objects.find(entry.sourceComponent);
        if (source == entry.objects.end() || objectType(source->second) != entry.type ||
            entry.type.empty() || !finite(source->second)) item.error = "复制数据无效";
        else if (!types.insert(entry.type).second) item.error = "每种组件类型只能选择一条";
        else if (entry.type == dxbutton::localizationType && !document.isDxProject())
            item.error = "仅 DX 支持多语言绑定";
        else item.error = dxComponentRestriction(document, nodeId, entry.type);
        if (item.error.empty()) {
            for (int id : compIds(next, nodeId)) if (objectType(next[id]) == entry.type) { item.targetId = id; break; }
            const bool present = item.targetId >= 0;
            item.overwritten = std::find(originalComponents.begin(), originalComponents.end(), item.targetId) != originalComponents.end();
            std::vector<ordered_json> added;
            if (present && entry.type == dxcomponent::buttonDrag && !isDragHandleHost(next, nodeId)) {
                item.error = kDragHostError;
            } else if (present) {
                const auto dependency = inheritedComponentField(entry.type, "requireComponent");
                bool hasDependency = dependency.empty();
                for (int id : compIds(next, nodeId)) hasDependency |= isAssignable(objectType(next[id]), dependency);
                if (!hasDependency) item.error = prepareComponents(document, next, nodeId, dependency, added);
            } else item.error = prepareComponents(document, next, nodeId, entry.type, added, true);
            if (item.error.empty()) {
                if (!next[nodeId].contains("_components")) next[nodeId]["_components"] = ordered_json::array();
                for (auto& object : added) {
                    const int id = int(next.size());
                    next[nodeId]["_components"].push_back(mkRef(id)); next.push_back(std::move(object));
                }
                if (!present) item.targetId = int(next.size()) - 1;
                else collectInternalObjects(next, next[item.targetId], retired);
            } else item.targetId = -1;
        }
        result.items[index] = std::move(item);
    }
    std::map<uint64_t, int> pastedComponents;
    for (size_t i = 0; i < entries.size(); ++i) if (result.items[i].targetId >= 0) {
        const auto token = entries[i].sourceTokens.find(entries[i].sourceComponent);
        if (token != entries[i].sourceTokens.end()) pastedComponents[token->second] = result.items[i].targetId;
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& entry = entries[i]; auto& item = result.items[i];
        if (item.targetId < 0) continue;
        std::map<int, int> localIds{{entry.sourceNode, nodeId}, {entry.sourceComponent, item.targetId}};
        for (const auto& object : entry.objects) if (object.first != entry.sourceComponent) {
            localIds[object.first] = int(next.size()); next.push_back(nullptr);
        }
        const bool samePrefab = entry.sourceIdentity.empty()
            ? !document.doc.path.empty() && entry.sourcePath == componentPathKey(document.doc.path)
            : entry.sourceIdentity == document.identity();
        std::function<ordered_json(const ordered_json&)> remap = [&](const ordered_json& value) -> ordered_json {
            const int id = refId(value);
            if (id >= 0) {
                const auto local = localIds.find(id);
                if (local != localIds.end()) return mkRef(local->second);
                const auto token = entry.sourceTokens.find(id);
                if (token != entry.sourceTokens.end()) {
                    const auto pasted = pastedComponents.find(token->second);
                    if (pasted != pastedComponents.end()) return mkRef(pasted->second);
                    if (samePrefab && document.validObject(id) && document.objectToken(id) == token->second) return value;
                }
                ++item.clearedReferences; return nullptr;
            }
            auto copy = value;
            if (copy.is_structured()) for (auto& child : copy) child = remap(child);
            return copy;
        };
        const auto identity = next[item.targetId];
        for (const auto& object : entry.objects) {
            auto payload = object.second;
            const bool root = object.first == entry.sourceComponent;
            if (root) for (const auto* key : {"__type__", "node", "_id", "_objFlags", "_prefab"}) payload.erase(key);
            auto copied = remap(payload);
            if (root) {
                for (const auto* key : {"__type__", "node", "_id", "_objFlags", "_prefab"}) {
                    if (identity.contains(key)) copied[key] = identity[key]; else copied.erase(key);
                }
                if (copied.contains("_node")) copied["_node"] = mkRef(nodeId);
                // A valid source target can become the owner when the Widget is pasted onto that node.
                if (document.isDxProject() && item.type == "cc.Widget" && refId(pr::member(copied, pr::dxwidget::target)) == nodeId) {
                    copied[pr::dxwidget::target] = nullptr;
                    ++item.clearedReferences;
                }
            }
            next[localIds.at(object.first)] = std::move(copied);
        }
    }
    result.removedObjects = retireInternalObjects(next, retired);
    if (document.isDxProject()) {
        for (auto& item : result.items) {
            if (item.targetId < 0 || (item.type != kScrollViewType && item.type != kScrollbarType)) continue;
            auto& object = next[item.targetId];
            for (auto field = object.begin(); field != object.end(); ++field) {
                if (!field->is_null() && !dxScrollbarReferenceError(next, item.targetId, field.key(), refId(*field)).empty()) {
                    *field = nullptr;
                    ++item.clearedReferences;
                }
            }
        }
        if (std::any_of(result.items.begin(), result.items.end(), [](const auto& item) { return item.targetId >= 0; }))
            keepPrefabNotesLast(next, nodeId);
        const auto activeDrag = std::find_if(result.items.rbegin(), result.items.rend(), [&](const auto& item) {
            return item.targetId >= 0 && (item.type == dxcomponent::buttonDrag || item.type == "cc.ButtonExt") &&
                dragModeEnabled(next[item.targetId]);
        });
        if (activeDrag != result.items.rend()) {
            const int peer = otherEnabledDragMode(next, activeDrag->targetId);
            if (peer >= 0) disableDragMode(next[peer]);
        }
    }
    if (!dxbutton::hasTextComponent(next, nodeId) && std::any_of(result.items.begin(), result.items.end(), [](const auto& item) {
        return item.targetId >= 0 && item.type == dxbutton::localizationType;
    })) {
        result.error = "需要同节点的 Label 或 RichText";
        return result;
    }
    const bool changesBindings = std::any_of(result.items.begin(), result.items.end(), [&](const auto& item) {
        if (item.targetId < 0 || !dxbutton::usesStringBinding(item.type)) return false;
        const auto previous = document.validObject(item.targetId) ?
            dxbutton::storedStringTable(document.doc.arr[item.targetId]) : std::string{};
        const auto current = dxbutton::storedStringTable(next[item.targetId]);
        return !current.empty() && current != previous;
    });
    if (changesBindings && document.isDxProject())
        result.error = dxbutton::tableLimit(document.doc.arr, dxbutton::storedStringTables(next));
    return result;
}
} // namespace
uint64_t EditDocument::objectToken(int id) const {
    return validObject(id) && id < int(objectTokens_.size()) ? objectTokens_[id] : 0;
}
void EditDocument::claimPrimaryCanvas(const std::vector<int>& candidates, bool fitNode) {
    if (primaryCanvas_ >= 0 || candidates.empty()) return;
    if (candidates.size() == 1) primaryCanvas_ = candidates.front();
    else {
        // Creator preloads children in hierarchy order, which can differ from serialized object IDs.
        std::set<int> eligible(candidates.begin(), candidates.end());
        std::vector<int> stack{rootId(doc.arr)};
        std::vector<bool> visited(doc.arr.size(), false);
        while (!stack.empty() && primaryCanvas_ < 0) {
            const int node = stack.back(); stack.pop_back();
            if (!validObject(node) || visited[node]) continue;
            visited[node] = true;
            for (int id : compIds(doc.arr, node))
                if (eligible.count(id)) { primaryCanvas_ = id; break; }
            const auto children = childIds(doc.arr, node);
            stack.insert(stack.end(), children.rbegin(), children.rend());
        }
    }
    if (fitNode && primaryCanvas_ >= 0) fitCanvasNode(doc.arr, primaryCanvas_);
}
void EditDocument::refreshObjectTokens(bool reset, bool instantiate) {
    static std::atomic<uint64_t> serial{1};
    if (reset) {
        objectTokens_.clear();
        pendingComponentPreloads_.clear();
    }
    // A deactivated primary keeps the singleton until its component is destroyed.
    if (reset || !validObject(primaryCanvas_) || objectType(doc.arr[primaryCanvas_]) != "cc.Canvas")
        primaryCanvas_ = -1;
    std::vector<int> canvases;
    objectTokens_.resize(doc.arr.size(), 0);
    pendingComponentPreloads_.erase(pendingComponentPreloads_.lower_bound(int(doc.arr.size())), pendingComponentPreloads_.end());
    for (int id = 0; id < int(doc.arr.size()); ++id) {
        if (!validObject(id)) {
            if (objectTokens_[id]) pendingComponentPreloads_.erase(id);
            objectTokens_[id] = 0;
        } else if (!objectTokens_[id]) {
            objectTokens_[id] = serial.fetch_add(1);
            const auto type = objectType(doc.arr[id]);
            const auto* material = defaultMaterialUuid(type);
            if (material || type == "cc.Canvas") {
                if (!nodeActiveInHierarchy(doc.arr, nodeOfComponent(doc.arr, id))) pendingComponentPreloads_.insert(id);
                else if (!material) canvases.push_back(id);
                else if (instantiate) preloadMaterial(doc.arr[id], material);
            } else if (instantiate && type == "cc.PersistentUUID" && nodeActiveInHierarchy(doc.arr, nodeOfComponent(doc.arr, id))) {
                enablePersistentUuid(doc.arr[id]);
            }
        }
    }
    claimPrimaryCanvas(canvases, instantiate);
}
std::string EditDocument::copyComponent(int nodeId, int componentId, ComponentSnapshot& snapshot) const {
    const auto components = compIds(doc.arr, nodeId);
    if (!validObject(nodeId) || !isNode(doc.arr[nodeId]) ||
        std::find(components.begin(), components.end(), componentId) == components.end()) return "组件不属于当前节点";
    ComponentSnapshot next;
    next.sourcePath = isUntitled() ? "untitled:" + identity_ : componentPathKey(doc.path);
    next.sourceIdentity = identity_; next.sourceNodePath = nodePath(doc.arr, nodeId);
    next.sourceNode = nodeId; next.sourceComponent = componentId; next.type = objectType(doc.arr[componentId]);
    std::set<int> objects;
    collectInternalObjects(doc.arr, doc.arr[componentId], objects);
    objects.insert(componentId);
    next.sourceTokens[nodeId] = objectToken(nodeId);
    next.sourceTokens[componentId] = objectToken(componentId);
    std::function<void(const ordered_json&)> references = [&](const ordered_json& value) {
        const int id = refId(value);
        if (validObject(id)) next.sourceTokens[id] = objectToken(id);
        if (value.is_structured()) for (const auto& child : value) references(child);
    };
    for (int id : objects) { next.objects[id] = doc.arr[id]; references(doc.arr[id]); }
    snapshot = std::move(next);
    return {};
}
std::string validateNodeSnapshot(const NodeSnapshot& snapshot) {
    const auto& objects = snapshot.objects;
    if (!objects.is_array() || objects.empty() || !isNode(objects[0]) || !finite(objects))
        return "复制的节点数据无效";
    if (refId(objects[0].value("_parent", ordered_json())) >= 0) return "复制的根节点不能包含父节点";
    std::string error;
    std::function<void(const ordered_json&)> refs = [&](const ordered_json& value) {
        if (!error.empty()) return;
        if (value.is_object() && value.contains("__id__")) {
            const int id = refId(value);
            if (value.size() != 1 || id < 0 || id >= int(objects.size()) || !objects[id].is_object())
                error = "复制的节点包含无效对象引用";
        } else if (value.is_structured()) for (const auto& child : value) refs(child);
    };
    refs(objects);
    if (!error.empty()) return error;
    // The existing graph validator expects a cc.Prefab header, unlike bridge snapshots.
    std::map<int, int> shifted;
    for (int id = 0; id < int(objects.size()); ++id) shifted[id] = id + 1;
    auto graph = ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(1)}}});
    for (auto object : objects) { rewriteRefsMap(object, shifted, false); graph.push_back(std::move(object)); }
    if (!validateNodeGraph(graph, error)) return error;
    const auto subtree = collectSubtree(objects, 0);
    const std::set<int> reachable(subtree.begin(), subtree.end());
    for (int id = 0; id < int(objects.size()); ++id) {
        if (isNode(objects[id]) && !reachable.count(id)) return "复制数据包含子树外节点";
        if (isNode(objects[id])) for (int component : compIds(objects, id))
            if (nodeOfComponent(objects, component) != id)
                return "复制的组件不属于对应节点";
    }
    return {};
}
std::string EditDocument::copyNode(int nodeId, NodeSnapshot& snapshot) const {
    if (!validObject(nodeId) || !isNode(doc.arr[nodeId])) return "请选择有效节点";
    try {
        NodeSnapshot next;
        std::error_code ec;
        next.sourcePath = isUntitled() ? "untitled:" + identity_ : fs::absolute(doc.path, ec).lexically_normal().u8string();
        next.sourceNode = nodeId; next.sourceNodePath = nodePath(doc.arr, nodeId);
        next.nodeName = doc.arr[nodeId].value("_name", "");
        next.objects = pr::buildNodeSubtreePayloadFromDocument(doc.arr, std::to_string(nodeId));
        std::time_t now = std::time(nullptr); std::tm local{};
        localtime_s(&local, &now);
        char stamp[32]; std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
        next.copiedAt = stamp;
        const auto error = validateNodeSnapshot(next);
        if (!error.empty()) return error;
        snapshot = std::move(next);
        return {};
    } catch (const std::exception& e) { return e.what(); }
}
std::string EditDocument::saveNodeAsPrefab(int nodeId, const fs::path& path, bool overwrite) const {
    if (!validObject(nodeId) || !isNode(doc.arr[nodeId])) return "请选择有效节点";
    if (path.empty()) return "保存路径为空";
    std::string graphError;
    if (!validateNodeGraph(doc.arr, graphError)) return graphError;

    std::error_code ec;
    const auto absolute = fs::absolute(path, ec).lexically_normal();
    if (ec) return "保存路径无效：" + ec.message();
    const bool exists = fs::exists(absolute, ec);
    if (ec) return "无法检查保存路径：" + ec.message();
    if (exists && !overwrite) return "目标 prefab 已存在，未覆盖文件";
    if (!fs::is_directory(absolute.parent_path(), ec)) {
        if (ec) return "无法检查保存目录：" + ec.message();
        return "保存目录不存在";
    }

    try {
        ordered_json result;
        if (nodeId == rootId(doc.arr)) {
            // 完整预制另存保留文件头、对象顺序及节点标识；只压缩删除留下的空槽。
            const auto error = compactSaveSnapshot(doc.arr, result);
            if (!error.empty()) return error;
        } else {
            // 该负载已经包含节点子树、组件和组件内部引用对象，并把导出根的父级置空。
            const auto payload = pr::buildNodeSubtreePayloadFromDocument(doc.arr, std::to_string(nodeId));
            if (payload.empty() || !isNode(payload.front())) return "节点子树数据为空";

            // 丢弃来源 prefab 的 PrefabInfo，再为新文件中的每个节点建立独立 metadata。
            std::map<int, int> idMap;
            int nextId = 1; // 0 是 cc.Prefab 文件头
            for (int old = 0; old < static_cast<int>(payload.size()); ++old) {
                if (!payload[old].is_object() || payload[old].value("__type__", "") == "cc.Prefab" ||
                    payload[old].value("__type__", "") == "cc.PrefabInfo") continue;
                idMap[old] = nextId++;
            }
            result = ordered_json::array();
            result.push_back(ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(idMap.at(0))}});
            std::vector<int> nodeIds;
            for (int old = 0; old < static_cast<int>(payload.size()); ++old) {
                if (!idMap.count(old)) continue;
                auto object = payload[old];
                rewriteRefsMap(object, idMap, true);
                if (isNode(object)) {
                    if (old == 0) object["_parent"] = nullptr;
                    object["_prefab"] = nullptr;
                    nodeIds.push_back(idMap.at(old));
                }
                result.push_back(std::move(object));
            }
            const int root = idMap.at(0);
            for (int node : nodeIds) {
                const int info = static_cast<int>(result.size());
                result[node]["_prefab"] = mkRef(info);
                result.push_back(prefabInfoTemplate(root, genFileId()));
            }
        }
        if (!validateNodeGraph(result, graphError)) return "导出 prefab 图无效：" + graphError;
        prepareSaveSnapshot(result, isDxProject());
        std::string error;
        if (!writeFileBin(absolute, dumpPrefab(result), error)) return error;
        return {};
    } catch (const std::exception& e) {
        return "导出节点失败：" + std::string(e.what());
    }
}
NodeCreateResult EditDocument::createNode(int parentId) {
    if (!validObject(parentId) || !isNode(doc.arr[parentId])) return {"请选择有效的父节点", -1};
    auto node = nodeTemplate("New Node", -1, -1);
    node["_parent"] = nullptr;
    node["_prefab"] = nullptr;
    NodeSnapshot snapshot;
    snapshot.objects = ordered_json::array({std::move(node)});
    // Reuse atomic insertion, fresh PrefabInfo identities and a single undo transaction.
    const auto result = pasteNodeSnapshotsAt(parentId, {snapshot}, -1);
    return {result.error, result.roots.empty() ? -1 : result.roots.front()};
}
NodeCreateResult EditDocument::createDxDragArea(int parentId) {
    if (!isDxProject()) return {"仅 DX 支持创建拖动区域", -1};
    if (!nodeBelongsToPrefab(doc.arr, parentId)) return {"请选择当前预制中的父节点", -1};

    const auto siblings = childIds(doc.arr, parentId);
    std::set<std::string> names;
    for (const int sibling : siblings) {
        if (!validObject(sibling)) return {"父节点含无效的子节点引用", -1};
        names.insert(pr::strOr(pr::member(doc.arr[sibling], "_name"), ""));
    }
    std::string name = "DragArea";
    for (int suffix = 2; names.count(name); ++suffix) name = "DragArea" + std::to_string(suffix);

    int node = -1;
    const auto error = applyAtomic([&](EditDocument& staged) -> std::string {
        const auto created = staged.createNode(parentId);
        if (!created.error.empty()) return created.error;
        node = created.nodeId;
        if (auto message = staged.set(node, "/_name", name); !message.empty()) return message;
        const ordered_json size = {{"__type__", "cc.Size"}, {"width", 300}, {"height", 40}};
        if (auto message = staged.set(node, "/_contentSize", size); !message.empty()) return message;

        if (auto message = staged.addComponent(node, "cc.Button"); !message.empty()) return message;
        int extension = -1;
        if (auto message = staged.addComponent(node, "cc.ButtonExt", &extension); !message.empty()) return message;
        if (auto message = staged.set(extension, "/clickSound", ""); !message.empty()) return message;
        if (auto message = staged.addComponent(node, dxcomponent::buttonDrag); !message.empty()) return message;
        return siblings.empty() ? "" : staged.moveNode(node, siblings.front(), NodeMovePlacement::Before).error;
    });
    return {error, error.empty() ? node : -1};
}
NodePasteResult EditDocument::pasteNodes(int parentId, const std::vector<NodeSnapshot>& snapshots) {
    return pasteNodeSnapshotsAt(parentId, snapshots, -1);
}
std::string EditDocument::canDuplicateNode(int nodeId) const {
    if (!validObject(nodeId) || !isNode(doc.arr[nodeId])) return "请选择有效节点";
    if (nodeId == rootId(doc.arr)) return "不能为预制的根节点创建同层级副本";
    try {
        std::string error;
        if (!validateNodeGraph(doc.arr, error)) return error;
        std::vector<int> connected{rootId(doc.arr)};
        for (size_t index = 0; index < connected.size(); ++index) {
            if (connected[index] == nodeId) return {};
            for (int child : childIds(doc.arr, connected[index])) connected.push_back(child);
        }
        return "节点不属于当前预制树";
    } catch (const std::exception& e) { return e.what(); }
}
NodePasteResult EditDocument::duplicateNode(int nodeId) {
    NodePasteResult result;
    result.error = canDuplicateNode(nodeId);
    if (!result.error.empty()) return result;
    NodeSnapshot snapshot;
    result.error = copyNode(nodeId, snapshot);
    if (!result.error.empty()) return result;
    return pasteNodeSnapshotsAt(parentNodeId(doc.arr, nodeId), {snapshot}, nodeId);
}
NodePasteResult EditDocument::pasteNodeSnapshotsAt(int parentId, const std::vector<NodeSnapshot>& snapshots, int afterNodeId) {
    HistoryTransaction transaction(*this);
    NodePasteResult result;
    if (!validObject(parentId) || !isNode(doc.arr[parentId])) { result.error = "请选择有效的粘贴父节点"; return result; }
    if (snapshots.empty()) { result.error = "没有选中要粘贴的节点"; return result; }
    try {
        auto next = doc.arr;
        size_t insertPosition = 0;
        if (afterNodeId >= 0) {
            const auto& siblings = next[parentId]["_children"];
            const auto anchor = std::find_if(siblings.begin(), siblings.end(),
                [&](const ordered_json& child) { return refId(child) == afterNodeId; });
            if (!siblings.is_array() || anchor == siblings.end()) { result.error = "副本的插入位置已失效"; return result; }
            insertPosition = size_t(anchor - siblings.begin()) + 1;
        }
        for (const auto& snapshot : snapshots) {
            result.error = validateNodeSnapshot(snapshot);
            if (!result.error.empty()) { result.roots.clear(); return result; }
            const auto& objects = snapshot.objects;
            // Only clone runtime data reachable from the root; source Prefab/PrefabInfo metadata is replaced.
            std::set<int> live;
            std::function<void(int)> visit;
            std::function<void(const ordered_json&)> refs = [&](const ordered_json& value) {
                const int id = refId(value);
                if (id >= 0) visit(id);
                else if (value.is_structured()) for (auto it = value.begin(); it != value.end(); ++it) {
                    if (value.is_object() && it.key() == "_prefab") continue;
                    refs(it.value());
                }
            };
            visit = [&](int id) {
                const auto type = objectType(objects[id]);
                if (type == "cc.Prefab" || type == "cc.PrefabInfo" || !live.insert(id).second) return;
                refs(objects[id]);
            };
            visit(0);
            std::map<int, int> mapping;
            for (int id : live) mapping[id] = int(next.size()) + int(mapping.size());
            const int pastedRoot = mapping.at(0);
            std::function<void(ordered_json&)> remap = [&](ordered_json& value) {
                const int old = refId(value);
                if (old >= 0) {
                    const auto found = mapping.find(old);
                    value = found == mapping.end() ? ordered_json() : mkRef(found->second);
                } else if (value.is_structured()) for (auto& child : value) remap(child);
            };
            for (int id : live) {
                auto object = objects[id];
                if (dxcomponent::displayName(objectType(object)) && !isDxProject()) {
                    result.error = "粘贴的节点含有仅 DX 支持的组件：" + objectType(object);
                    result.roots.clear();
                    return result;
                }
                remap(object);
                if (isNode(object) || object.contains("node")) object["_id"] = "";
                if (object.contains("_prefab")) object["_prefab"] = nullptr;
                if (id == 0) object["_parent"] = mkRef(parentId);
                next.push_back(std::move(object));
            }
            for (int id : live) if (isNode(objects[id])) {
                const int target = mapping.at(id), info = int(next.size());
                next[target]["_prefab"] = mkRef(info);
                next.push_back(prefabInfoTemplate(rootId(next), genFileId()));
            }
            if (!next[parentId].contains("_children")) next[parentId]["_children"] = ordered_json::array();
            auto& children = next[parentId]["_children"];
            if (afterNodeId < 0) children.push_back(mkRef(pastedRoot));
            else children.insert(children.begin() + insertPosition++, mkRef(pastedRoot));
            result.roots.push_back(pastedRoot);
        }
        if (!validateNodeGraph(next, result.error)) { result.roots.clear(); return result; }
        if (isDxProject()) {
            const auto first = next.begin() + doc.arr.size();
            const bool copiesBindings = std::any_of(first, next.end(), [](const auto& object) {
                return !dxbutton::storedStringTable(object).empty();
            });
            if (copiesBindings) {
                result.error = dxbutton::tableLimit(doc.arr, dxbutton::storedStringTables(next));
                if (!result.error.empty()) { result.roots.clear(); return result; }
            }
        }
        doc.arr = std::move(next); dirtyAll = true; updateDirty();
    } catch (const std::exception& e) { result.error = e.what(); result.roots.clear(); }
    return result;
}
std::string EditDocument::canRemoveNode(int nodeId) const {
    if (!validObject(nodeId) || !isNode(doc.arr[nodeId])) return "请选择有效节点";
    if (nodeId == rootId(doc.arr)) return "不能删除预制的根节点";
    const int parent = parentNodeId(doc.arr, nodeId);
    if (!validObject(parent) || !isNode(doc.arr[parent])) return "节点的父节点无效";
    return {};
}
NodeRemoval EditDocument::removeNode(int nodeId) {
    HistoryTransaction transaction(*this);
    NodeRemoval result;
    result.error = canRemoveNode(nodeId);
    if (!result.error.empty()) return result;
    try {
        if (!validateNodeGraph(doc.arr, result.error)) return result;
        result.parent = parentNodeId(doc.arr, nodeId);
        for (int id : collectSubtree(doc.arr, nodeId)) if (isNode(doc.arr[id])) result.nodes.insert(id);
        result.removedObjects = result.nodes;
        std::set<int> retired;
        for (int node : result.nodes) {
            const auto components = compIds(doc.arr, node);
            result.removedObjects.insert(components.begin(), components.end());
            const int info = refId(doc.arr[node].value("_prefab", ordered_json()));
            if (validObject(info) && objectType(doc.arr[info]) == "cc.PrefabInfo") retired.insert(info);
        }
        // Custom components can own a node without appearing in its _components array.
        for (int id = 0; id < int(doc.arr.size()); ++id) if (doc.arr[id].is_object() &&
            result.nodes.count(refId(doc.arr[id].value("node", ordered_json())))) result.removedObjects.insert(id);
        auto next = doc.arr;
        for (int id : result.removedObjects) { collectInternalObjects(next, next[id], retired); }
        for (int id : result.removedObjects) next[id] = nullptr;
        auto& siblings = next[result.parent]["_children"];
        for (auto it = siblings.begin(); it != siblings.end();)
            if (refId(*it) == nodeId) it = siblings.erase(it); else ++it;
        for (auto& object : next) if (isNode(object) && object.contains("_components") && object["_components"].is_array()) {
            auto& components = object["_components"];
            for (auto it = components.begin(); it != components.end();)
                if (result.removedObjects.count(refId(*it))) it = components.erase(it); else ++it;
        }
        clearObjectReferences(next, result.removedObjects);
        const auto reclaimed = retireInternalObjects(next, retired);
        result.removedObjects.insert(reclaimed.begin(), reclaimed.end());
        if (!validateNodeGraph(next, result.error)) return result;
        doc.arr = std::move(next);
        removedObjects.insert(result.removedObjects.begin(), result.removedObjects.end());
        dirtyAll = true; updateDirty();
    } catch (const std::exception& e) { result.error = e.what(); }
    return result;
}
std::string EditDocument::canMoveNode(int nodeId, int targetId, NodeMovePlacement placement) const {
    if (!validObject(nodeId) || !isNode(doc.arr[nodeId]) ||
        !validObject(targetId) || !isNode(doc.arr[targetId])) return "请选择有效节点";
    const int root = rootId(doc.arr);
    if (nodeId == root) return "不能移动预制的根节点";
    if (nodeId == targetId) return "不能移动到节点自身";
    if (placement != NodeMovePlacement::Before && placement != NodeMovePlacement::After &&
        placement != NodeMovePlacement::AsChild) return "节点移动方式无效";
    if (targetId == root && placement != NodeMovePlacement::AsChild) return "不能插入到根节点前后";
    std::string error;
    if (!validateNodeGraph(doc.arr, error)) return error;
    // 只沿父子关系查找：组件或 _prefab 引用不能把孤立节点视作树中的节点。
    std::vector<int> connected{root};
    for (size_t index = 0; index < connected.size(); ++index)
        for (int child : childIds(doc.arr, connected[index])) connected.push_back(child);
    if (std::find(connected.begin(), connected.end(), nodeId) == connected.end() ||
        std::find(connected.begin(), connected.end(), targetId) == connected.end()) return "节点不属于当前预制树";
    const int parent = placement == NodeMovePlacement::AsChild ? targetId : parentNodeId(doc.arr, targetId);
    for (int id = parent; id >= 0 && id != root; id = parentNodeId(doc.arr, id))
        if (id == nodeId) return "不能将节点移入自身或自身的后代";
    return {};
}
NodeMoveResult EditDocument::moveNode(int nodeId, int targetId, NodeMovePlacement placement) {
    NodeMoveResult result;
    result.error = canMoveNode(nodeId, targetId, placement);
    if (!result.error.empty()) return result;
    try {
        auto next = doc.arr;
        const int oldParent = parentNodeId(next, nodeId);
        const int newParent = placement == NodeMovePlacement::AsChild ? targetId : parentNodeId(next, targetId);
        auto& oldChildren = next[oldParent]["_children"];
        auto source = std::find_if(oldChildren.begin(), oldChildren.end(), [&](const ordered_json& ref) { return refId(ref) == nodeId; });
        auto reference = *source;
        oldChildren.erase(source);
        if (!next[newParent].contains("_children")) next[newParent]["_children"] = ordered_json::array();
        auto& newChildren = next[newParent]["_children"];
        auto position = newChildren.end();
        if (placement != NodeMovePlacement::AsChild) {
            position = std::find_if(newChildren.begin(), newChildren.end(), [&](const ordered_json& ref) { return refId(ref) == targetId; });
            if (placement == NodeMovePlacement::After) ++position;
        }
        newChildren.insert(position, std::move(reference));
        if (oldParent != newParent) next[nodeId]["_parent"] = mkRef(newParent);
        if (!validateNodeGraph(next, result.error) || next == doc.arr) return result;
        if (!nodeActiveInHierarchy(doc.arr, nodeId) && nodeActiveInHierarchy(next, nodeId))
            enableBranchComponents(next, nodeId);
        HistoryTransaction transaction(*this);
        doc.arr = std::move(next); dirtyAll = true; updateDirty(oldParent != newParent);
        result.changed = true;
    } catch (const std::exception& e) { result.error = e.what(); }
    return result;
}
std::string EditDocument::nodeRoots(const std::vector<int>& ids, std::vector<int>& roots) const {
    roots.clear();
    if (ids.empty()) return "请选择有效节点";
    std::string error;
    if (!validateNodeGraph(doc.arr, error)) return error;
    std::set<int> wanted(ids.begin(), ids.end());
    std::function<void(int, bool)> visit = [&](int id, bool covered) {
        const bool selected = wanted.erase(id) != 0;
        if (selected && !covered) roots.push_back(id);
        for (int child : childIds(doc.arr, id)) visit(child, covered || selected);
    };
    visit(rootId(doc.arr), false);
    if (!wanted.empty()) { roots.clear(); return "节点不存在或不属于当前预制树"; }
    return {};
}
std::string EditDocument::copyNodes(const std::vector<int>& ids, std::vector<NodeSnapshot>& snapshots) const {
    snapshots.clear();
    std::vector<int> roots;
    auto error = nodeRoots(ids, roots);
    if (!error.empty()) return error;
    std::vector<NodeSnapshot> next;
    for (int id : roots) {
        NodeSnapshot snapshot;
        error = copyNode(id, snapshot);
        if (!error.empty()) return error;
        next.push_back(std::move(snapshot));
    }
    snapshots = std::move(next);
    return {};
}
EditDocument EditDocument::stageNodes() const {
    EditDocument next;
    next.doc = doc; next.saved = saved;
    next.identity_ = identity_; next.untitled_ = untitled_;
    next.untitledPrefabDirectory_ = untitledPrefabDirectory_;
    next.projectContextPath_ = projectContextPath_;
    next.isDxProject_ = isDxProject_;
    next.objectTokens_ = objectTokens_;
    next.pendingComponentPreloads_ = pendingComponentPreloads_;
    next.primaryCanvas_ = primaryCanvas_;
    // 临时文档只用于构造候选结果，不创建每个节点的历史快照或发出编辑通知。
    next.historyDepth_ = 1;
    return next;
}
std::string EditDocument::applyAtomic(const std::function<std::string(EditDocument&)>& edit) {
    if (historyDepth_) return "正在编辑，请等待当前操作完成";
    auto next = stageNodes();
    next.revision = revision;
    std::string error;
    try {
        error = edit(next);
        if (!error.empty()) return error;
        if (!validateNodeGraph(next.doc.arr, error)) return error;
    } catch (const std::exception& e) { return std::string("批量编辑无效：") + e.what(); }
    if (next.doc.arr == doc.arr) {
        // A batch can preload a component and then restore its original serialized values.
        // Only consume the preload for instances that survived the batch.
        for (auto it = pendingComponentPreloads_.begin(); it != pendingComponentPreloads_.end();) {
            const int id = *it;
            if (objectToken(id) == next.objectToken(id) && !next.pendingComponentPreloads_.count(id))
                it = pendingComponentPreloads_.erase(it);
            else ++it;
        }
        if (next.primaryCanvas_ < 0 || objectToken(next.primaryCanvas_) == next.objectToken(next.primaryCanvas_))
            primaryCanvas_ = next.primaryCanvas_;
        return {};
    }
    HistoryTransaction transaction(*this);
    // 通知所有共享视图清除已删除对象，并更新 active 的预览覆盖状态。
    for (int id = 0; id < int(doc.arr.size()); ++id) {
        if (validObject(id) && (!next.validObject(id) || objectToken(id) != next.objectToken(id))) removedObjects.insert(id);
        if (isNode(doc.arr[id]) && next.validObject(id) && isNode(next.doc.arr[id]) &&
            doc.arr[id].value("_active", ordered_json()) != next.doc.arr[id].value("_active", ordered_json()))
            activeChanges.insert(id);
    }
    doc.arr = std::move(next.doc.arr);
    objectTokens_ = std::move(next.objectTokens_);
    pendingComponentPreloads_ = std::move(next.pendingComponentPreloads_);
    primaryCanvas_ = next.primaryCanvas_;
    refreshObjectTokens();
    modified = doc.arr != saved;
    dirtyNodeIds.clear(); dirtyAll = true; ++revision;
    return {};
}
NodeMoveResult EditDocument::commitNodeBatch(ordered_json next, const std::set<int>& removed, bool reparented) {
    NodeMoveResult result;
    if (!validateNodeGraph(next, result.error) || next == doc.arr) return result;
    HistoryTransaction transaction(*this);
    doc.arr = std::move(next);
    removedObjects.insert(removed.begin(), removed.end());
    dirtyAll = true; updateDirty(reparented); result.changed = true;
    return result;
}
std::string EditDocument::canRemoveNodes(const std::vector<int>& ids) const {
    std::vector<int> roots;
    auto error = nodeRoots(ids, roots);
    if (!error.empty()) return error;
    for (int id : roots) { error = canRemoveNode(id); if (!error.empty()) return error; }
    return {};
}
NodeRemoval EditDocument::removeNodes(const std::vector<int>& ids) {
    NodeRemoval result;
    result.error = canRemoveNodes(ids);
    if (!result.error.empty()) return result;
    std::vector<int> roots; nodeRoots(ids, roots);
    auto next = stageNodes();
    for (int id : roots) {
        const auto removed = next.removeNode(id);
        if (!removed.error.empty()) { result.error = removed.error; return result; }
        if (result.parent < 0) result.parent = removed.parent;
        result.nodes.insert(removed.nodes.begin(), removed.nodes.end());
        result.removedObjects.insert(removed.removedObjects.begin(), removed.removedObjects.end());
    }
    result.error = commitNodeBatch(std::move(next.doc.arr), result.removedObjects).error;
    return result;
}
std::string EditDocument::canDuplicateNodes(const std::vector<int>& ids) const {
    std::vector<int> roots;
    auto error = nodeRoots(ids, roots);
    if (!error.empty()) return error;
    for (int id : roots) { error = canDuplicateNode(id); if (!error.empty()) return error; }
    return {};
}
NodePasteResult EditDocument::duplicateNodes(const std::vector<int>& ids) {
    NodePasteResult result;
    result.error = canDuplicateNodes(ids);
    if (!result.error.empty()) return result;
    std::vector<int> roots; nodeRoots(ids, roots);
    // 在插入任何副本之前捕获所有源，避免先插入的副本污染后续快照。
    std::vector<NodeSnapshot> snapshots;
    result.error = copyNodes(roots, snapshots);
    if (!result.error.empty()) return result;
    auto next = stageNodes();
    for (size_t i = 0; i < roots.size(); ++i) {
        const auto pasted = next.pasteNodeSnapshotsAt(parentNodeId(doc.arr, roots[i]), {snapshots[i]}, roots[i]);
        if (!pasted.error.empty()) { result.error = pasted.error; result.roots.clear(); return result; }
        result.roots.insert(result.roots.end(), pasted.roots.begin(), pasted.roots.end());
    }
    result.error = commitNodeBatch(std::move(next.doc.arr)).error;
    if (!result.error.empty()) result.roots.clear();
    return result;
}
std::string EditDocument::canMoveNodes(const std::vector<int>& ids, int target, NodeMovePlacement placement) const {
    std::vector<int> roots;
    auto error = nodeRoots(ids, roots);
    if (!error.empty()) return error;
    for (int id : roots) {
        error = canMoveNode(id, target, placement);
        if (!error.empty()) return error;
        for (int ancestor = target; ancestor >= 0; ancestor = parentNodeId(doc.arr, ancestor))
            if (ancestor == id) return "不能移动到所选节点或其后代";
    }
    return {};
}
NodeMoveResult EditDocument::moveNodes(const std::vector<int>& ids, int target, NodeMovePlacement placement) {
    const auto error = canMoveNodes(ids, target, placement);
    if (!error.empty()) return {error, false};
    std::vector<int> roots; nodeRoots(ids, roots);
    auto next = doc.arr;
    for (int id : roots) {
        auto& children = next[parentNodeId(doc.arr, id)]["_children"];
        for (auto it = children.begin(); it != children.end();)
            if (refId(*it) == id) it = children.erase(it); else ++it;
    }
    const int parent = placement == NodeMovePlacement::AsChild ? target : parentNodeId(doc.arr, target);
    if (!next[parent].contains("_children")) next[parent]["_children"] = ordered_json::array();
    auto& children = next[parent]["_children"];
    auto at = children.end();
    if (placement != NodeMovePlacement::AsChild) {
        at = std::find_if(children.begin(), children.end(), [&](const ordered_json& value) { return refId(value) == target; });
        if (placement == NodeMovePlacement::After) ++at;
    }
    size_t position = size_t(at - children.begin());
    for (int id : roots) {
        children.insert(children.begin() + position++, mkRef(id));
        next[id]["_parent"] = mkRef(parent);
        if (!nodeActiveInHierarchy(doc.arr, id) && nodeActiveInHierarchy(next, id))
            enableBranchComponents(next, id);
    }
    return commitNodeBatch(std::move(next), {}, true);
}
bool EditDocument::canStepNodes(const std::vector<int>& ids, int step) const {
    if (step != -1 && step != 1) return false;
    std::vector<int> roots;
    if (!nodeRoots(ids, roots).empty() || !canRemoveNodes(roots).empty()) return false;
    const std::set<int> selected(roots.begin(), roots.end());
    for (int id : roots) {
        const auto siblings = childIds(doc.arr, parentNodeId(doc.arr, id));
        const int index = int(std::find(siblings.begin(), siblings.end(), id) - siblings.begin()) + step;
        if (index >= 0 && index < int(siblings.size()) && !selected.count(siblings[index])) return true;
    }
    return false;
}
NodeMoveResult EditDocument::stepNodes(const std::vector<int>& ids, int step) {
    if (step != -1 && step != 1) return {"节点移动方向无效", false};
    auto error = canRemoveNodes(ids);
    if (!error.empty()) return {error, false};
    std::vector<int> roots; nodeRoots(ids, roots);
    const std::set<int> selected(roots.begin(), roots.end());
    std::set<int> parents;
    for (int id : roots) parents.insert(parentNodeId(doc.arr, id));
    auto next = doc.arr;
    for (int parent : parents) {
        auto& children = next[parent]["_children"];
        if (step < 0) {
            for (int i = 1; i < int(children.size()); ++i)
                if (selected.count(refId(children[i])) && !selected.count(refId(children[i - 1])))
                    std::swap(children[i], children[i - 1]);
        } else {
            for (int i = int(children.size()) - 2; i >= 0; --i)
                if (selected.count(refId(children[i])) && !selected.count(refId(children[i + 1])))
                    std::swap(children[i], children[i + 1]);
        }
    }
    return commitNodeBatch(std::move(next));
}
ComponentPasteResult EditDocument::inspectPasteComponents(int nodeId, const std::vector<ComponentSnapshot>& entries) const {
    ordered_json next;
    return prepareComponentPaste(*this, nodeId, entries, next);
}
ComponentPasteResult EditDocument::pasteComponents(int nodeId, const std::vector<ComponentSnapshot>& entries) {
    HistoryTransaction transaction(*this);
    ordered_json next;
    auto result = prepareComponentPaste(*this, nodeId, entries, next);
    if (!result.error.empty()) return result;
    std::string error;
    if (!validateNodeGraph(next, error)) { result.error = error; return result; }
    if (next != doc.arr) {
        doc.arr = std::move(next);
        removedObjects.insert(result.removedObjects.begin(), result.removedObjects.end());
        dirtyAll = true;
        updateDirty();
    }
    return result;
}
ComponentRemoval EditDocument::inspectRemoveComponent(int nodeId, int componentId) const {
    ComponentRemoval result;
    const auto components = compIds(doc.arr, nodeId);
    if (!validObject(nodeId) || !isNode(doc.arr[nodeId]) ||
        std::find(components.begin(), components.end(), componentId) == components.end()) {
        result.error = "组件不属于当前节点"; return result;
    }
    std::set<int> removed{componentId};
    bool changed = true;
    while (changed) {
        changed = false;
        for (int id : components) if (!removed.count(id)) {
            if (objectType(doc.arr[id]) == dxbutton::localizationType) {
                if (dxbutton::hasTextComponent(doc.arr, nodeId)) {
                    const bool hasRemainingText = std::any_of(components.begin(), components.end(), [&](int candidate) {
                        const auto type = objectType(doc.arr[candidate]);
                        return !removed.count(candidate) && (type == "cc.Label" || type == "cc.RichText");
                    });
                    if (!hasRemainingText) { removed.insert(id); changed = true; }
                }
                continue;
            }
            const auto required = inheritedComponentField(objectType(doc.arr[id]), "requireComponent");
            if (required.empty()) continue;
            bool removedProvider = false, available = false;
            for (int provider : components) if (isAssignable(objectType(doc.arr[provider]), required)) {
                if (removed.count(provider)) removedProvider = true; else available = true;
            }
            if (removedProvider && !available) { removed.insert(id); changed = true; }
        }
    }
    for (int id : components) if (removed.count(id)) result.components.push_back(id);
    return result;
}
ComponentRemoval EditDocument::removeComponent(int nodeId, int componentId) {
    HistoryTransaction transaction(*this);
    auto result = inspectRemoveComponent(nodeId, componentId);
    if (!result.error.empty()) return result;
    auto next = doc.arr;
    std::set<int> retired;
    result.removedObjects.insert(result.components.begin(), result.components.end());
    for (int id : result.components) { collectInternalObjects(next, next[id], retired); next[id] = nullptr; }
    for (auto& object : next) if (isNode(object) && object.contains("_components") && object["_components"].is_array()) {
        auto& refs = object["_components"];
        for (auto it = refs.begin(); it != refs.end();) {
            if (result.removedObjects.count(refId(*it))) it = refs.erase(it); else ++it;
        }
    }
    clearObjectReferences(next, result.removedObjects);
    const auto internal = retireInternalObjects(next, retired);
    result.removedObjects.insert(internal.begin(), internal.end());
    std::string error;
    if (!validateNodeGraph(next, error)) { result.error = error; return result; }
    doc.arr = std::move(next);
    removedObjects.insert(result.removedObjects.begin(), result.removedObjects.end());
    dirtyAll = true;
    updateDirty();
    return result;
}
std::string storageKey(const ordered_json& object, const Property& p) {
    if (!p.key.empty() && p.key[0] == '@') return p.key;
    if (pr::dxwidget::isSizeAnchorField(p.name) && objectType(object) == "cc.Widget") return p.key;
    if (p.key != p.name && pr::dxlayout::isCellMarginField(p.key) && objectType(object) == pr::dxlayout::cellMarginType)
        return p.key;
    for (const auto& k : std::vector<std::string>{p.key, "_" + p.name, "_N$" + p.name, p.name})
        if (object.contains(k)) return k;
    for (const auto& k : p.aliases) if (object.contains(k)) return k;
    return p.key;
}
ordered_json propertyValue(const ordered_json& o, const Property& p) {
    if ((p.name == pr::dxwidget::width || p.name == pr::dxwidget::height) &&
        p.type == "Boolean" && objectType(o) == "cc.Widget")
        return pr::dxwidget::enabled(o, p.name.c_str());
    if (p.name == kAutoEtc && objectType(o) == kLabelType) return labelAutoEllipsisEnabled(o);
    if (p.name == kAutoTip && objectType(o) == kLabelType)
        return pr::firstNonNull(o, "_autoTip", "_N$autoTip", kAutoTip) == true;
    if (p.name == "buttonTipsAlignment" && p.enums.is_object() && needsHoverTipAlignmentUpdate(o))
        return pr::normalizeDxHoverTipAlignment(0);
    if (p.key != p.name && pr::dxlayout::isCellMarginField(p.key) && objectType(o) == pr::dxlayout::cellMarginType) {
        const auto& value = pr::firstNonNull(o, p.key.c_str(), p.name.c_str());
        return value.is_number() ? value : p.fallback;
    }
    if (p.name == "wrapRowReverse" && objectType(o) == "cc.Layout")
        return pr::dxlayout::wrapRowsReversed(o);
    const std::string key = storageKey(o, p);
    const int mask = flagMask(key);
    if (mask) return (o.value(flagsKey(key), 0) & mask) != 0;
    if (key == "@position" || key == "@scale") {
        const int offset = key == "@position" ? 0 : 7;
        const double def = offset == 0 ? 0 : 1;
        const auto it = o.find("_trs");
        if (it == o.end() || !it->contains("array") || !(*it)["array"].is_array()) return vec("cc.Vec3", def, def, def);
        const auto& a = (*it)["array"];
        auto n = [&](int i) {
            if (offset == 7 && i == 9 && i < int(a.size()) && a[i].is_null()) return 0.0;
            return i < int(a.size()) && a[i].is_number() ? a[i].get<double>() : def;
        };
        return vec("cc.Vec3", n(offset), n(offset + 1), n(offset + 2));
    }
    if (key == "@rotation") return o.value("_eulerAngles", vec("cc.Vec3", 0, 0, 0));
    if (o.contains(key)) return o[key];
    return p.fallback;
}
std::vector<Property> properties(const ordered_json& o, PropertyList list, bool dxProject) {
    std::vector<Property> out;
    const std::string t = objectType(o);
    if (!dxProject && (t == dxbutton::localizationType || dxcomponent::displayName(t))) return out;
    if (t == "cc.Node") {
        for (auto j : ordered_json::array({
            {{"name", "position"}, {"key", "@position"}, {"label", "Position"}},
            {{"name", "rotation"}, {"key", "@rotation"}, {"label", "Rotation"}},
            {{"name", "scale"}, {"key", "@scale"}, {"label", "Scale"}},
            {{"name", "contentSize"}, {"key", "_contentSize"}, {"label", "Size"}, {"type", "cc.Size"}},
            {{"name", "anchorPoint"}, {"key", "_anchorPoint"}, {"label", "Anchor"}, {"type", "cc.Vec2"}},
            {{"name", "color"}, {"key", "_color"}, {"label", "Color"}, {"type", "cc.Color"}, {"min", 0}, {"max", 255}},
            {{"name", "opacity"}, {"key", "_opacity"}, {"label", "Opacity"}, {"type", "cc.Integer"}, {"default", 255}, {"min", 0}, {"max", 255}},
            {{"name", "skewX"}, {"key", "_skewX"}, {"label", "Skew X"}, {"default", 0}},
            {{"name", "skewY"}, {"key", "_skewY"}, {"label", "Skew Y"}, {"default", 0}},
            {{"name", "is3DNode"}, {"key", "_is3DNode"}, {"label", "3D"}, {"default", false}},
            {{"name", "groupIndex"}, {"key", "_groupIndex"}, {"label", "Group"}, {"default", 0}}
        })) out.push_back(fromJson(j));
    } else {
        std::set<std::string> seen;
        collectProperties(t, out, seen);
        out.erase(std::remove_if(out.begin(), out.end(), [&](const Property& p) {
            return ((isInternalField(p.name) || isInternalField(p.key)) && !(t == "cc.LuaVariable" && p.name == "node")) ||
                   ((p.storedOnly || p.name == "materials" || p.name == "srcBlendFactor" || p.name == "dstBlendFactor") && !o.contains(storageKey(o, p))) ||
                   (p.readOnly && !o.contains(storageKey(o, p)));
        }), out.end());
        if (dxProject && t == kSpriteExtType)
            out.push_back(fromJson({{"name", kBackgroundBlurKey}, {"label", "实时背景模糊"}, {"type", "Boolean"},
                {"tooltip", "按精灵贴图的 Alpha 模糊下层内容。预览游戏场景时，可将场景截图作为临时参考图排在此节点之前。"}, {"default", false}}));
    }
    const bool dxLayout = dxProject && t == "cc.Layout";
    const bool wrap = dxLayout && pr::dxlayout::layoutType(o) == pr::dxlayout::wrap;
    std::set<std::string> used;
    for (auto& p : out) {
        applyExtraTooltip(t, p);
        if (dxProject && t == "cc.ButtonExt" && p.name == "freedrag") {
            p.key = "_freedrag";
            p.type = "Boolean";
            p.tooltip = "自由拖动按钮自身。与 Button Target Drag 互斥，最后启用的模式生效。";
        }
        if ((t == "cc.Node" && (p.name == "anchorPoint" || p.name == "scale")) ||
            (isAssignable(t, "cc.Sprite") && (p.name == "fillCenter" || p.name == "fillStart" || p.name == "fillRange")))
            p.wheelStep = 0.1;
        if (p.enums.is_null() && schema().contains("cc." + p.type)) p.type = "cc." + p.type;
        if (p.type == "AnimationClip") p.type = "cc.AnimationClip";
        if (t == "cc.LuaBind") {
            if (p.name == "bFirstOnEnter") p.label = "FirstOnEnter";
            if (p.name == "scriptPath") p.label = "ScriptPath";
            if (p.name == "variables") p.label = "绑定变量";
            if (p.name == "variablesTable") p.label = "绑定数组";
            if (p.name == "constVariables") p.label = "绑定常量";
            if (p.name == "animNode") p.label = "动画节点";
        }
        if (p.type == "cc.HorizontalAlign") p.enums = {{"LEFT", 0}, {"CENTER", 1}, {"RIGHT", 2}};
        if (p.type == "cc.VerticalAlign") p.enums = {{"TOP", 0}, {"CENTER", 1}, {"BOTTOM", 2}};
        if (dxLayout && p.name == "type") p.enums["WRAP"] = pr::dxlayout::wrap;
        if (dxLayout && (p.name == "horizontalDirection" || p.name == "verticalDirection")) {
            p.enums["CENTER"] = pr::dxlayout::center;
            p.tooltip = p.name == "horizontalDirection"
                ? "居中时从左到右排列。横向起排的网格各行独立居中，纵向起排的网格将所有列一起居中。"
                : "居中时从上到下排列。纵向起排的网格各列独立居中，横向起排的网格将所有行一起居中。";
            if (wrap) {
                const bool horizontal = p.name == "horizontalDirection";
                p.label = horizontal ? "行水平对齐" : "整组垂直对齐";
                p.type = horizontal ? "WrapHorizontalAlign" : "WrapContentVerticalAlign";
                p.enums = horizontal ? ordered_json{{"LEFT", 0}, {"CENTER", 2}, {"RIGHT", 1}}
                                     : ordered_json{{"TOP", 1}, {"CENTER", 2}, {"BOTTOM", 0}};
                p.tooltip = horizontal ? "设置每一行在容器中的水平位置。" : "设置所有行在容器中的垂直位置。";
            }
        }
        const auto k = storageKey(o, p);
        for (const auto& s : {k, p.key, p.name, "_" + p.name, "_N$" + p.name}) used.insert(s);
        used.insert(p.aliases.begin(), p.aliases.end());
    }
    if (t == "cc.Label" || t == "cc.RichText") used.insert("_styleFlags");
    if (t == "cc.Widget") used.insert("_alignFlags");
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (used.count(it.key()) || isInternalField(it.key())) continue;
        if (t == "cc.Widget" && pr::dxwidget::isSizeAnchorField(it.key())) continue;
        if (t == "cc.Layout" && (pr::dxlayout::isSpacingModeField(it.key()) ||
            it.key() == pr::dxlayout::wrapRowReverse || it.key() == pr::dxlayout::wrapItemAlign)) continue;
        if (t == kSpriteExtType && it.key() == kBackgroundBlurKey) continue;
        if (t == kLabelExtType && isLabelSchemeField(it.key())) continue;
        if ((t == kLabelType || t == kLabelExtType) && isLabelOverflowOption(it.key())) continue;
        if (t == "cc.Node" && it.key() == "_active") continue;
        Property p; p.name = p.key = it.key(); p.label = cleanLabel(p.key); p.fallback = it.value();
        p.array = it.value().is_array();
        p.integer = it.value().is_number_integer();
        if (it.key() == "_materials") { p.type = "cc.Material"; p.label = "Materials"; }
        if (it.key() == "_normalMaterial" || it.key() == "_grayMaterial") p.type = "cc.Material";
        if (it.key() == "_srcBlendFactor" || it.key() == "_dstBlendFactor")
            p.enums = {{"ZERO", 0}, {"ONE", 1}, {"SRC_COLOR", 768}, {"ONE_MINUS_SRC_COLOR", 769},
                {"SRC_ALPHA", 770}, {"ONE_MINUS_SRC_ALPHA", 771}, {"DST_ALPHA", 772},
                {"ONE_MINUS_DST_ALPHA", 773}, {"DST_COLOR", 774}, {"ONE_MINUS_DST_COLOR", 775}};
        applyExtraTooltip(t, p);
        out.push_back(std::move(p));
    }
    applyDisplayOrder(t, out, list);
    if (dxLayout) {
        out.push_back(fromJson({{"name", "wrapItemVerticalAlign"}, {"key", pr::dxlayout::wrapItemAlign},
            {"label", "同行垂直对齐"}, {"type", "WrapItemVerticalAlign"}, {"default", 2},
            {"enum", {{"TOP", 0}, {"CENTER", 1}, {"BOTTOM", 2}}}}));
        out.push_back(fromJson({{"name", "wrapRowReverse"}, {"key", pr::dxlayout::wrapRowReverse},
            {"label", "从下往上换行"}, {"type", "Boolean"}, {"default", false}}));
        for (const auto axis : {'X', 'Y'}) {
            const auto gap = std::string("spacing") + axis;
            const auto after = std::find_if(out.begin(), out.end(), [&](const Property& p) { return p.name == gap; });
            out.insert(after == out.end() ? after : std::next(after), fromJson({
                {"name", std::string("spacingMode") + axis},
                {"key", axis == 'X' ? pr::dxlayout::spacingModeX : pr::dxlayout::spacingModeY},
                {"label", std::string("Spacing Mode ") + axis}, {"type", "SpacingMode"},
                {"default", pr::dxlayout::fixed},
                {"enum", {{"FIXED", pr::dxlayout::fixed}, {"SPACE_AROUND", pr::dxlayout::spaceAround}}},
                {"tooltip", "固定使用设定间距。平均分布保留设定间距，再均分剩余空间，排列两端各留半份。"}
            }));
        }
    }
    if (dxProject && t == "cc.Widget") {
        const auto& sizeFields = widgetSizeProperties();
        out.insert(out.end(), sizeFields.begin(), sizeFields.end());
    }
    if (dxProject && t == kLabelType && labelAutoEllipsisEnabled(o)) {
        const auto overflow = std::find_if(out.begin(), out.end(), [](const Property& field) {
            return field.name == "overflow";
        });
        if (overflow != out.end()) {
            overflow->readOnly = true;
            overflow->tooltip = "自动省略号开启时，Overflow 固定为 CLAMP";
        }
    }
    if (dxProject && t == kLabelType && list == PropertyList::All) {
        out.push_back(fromJson({{"name", kAutoEtc}, {"key", "_autoEtc"}, {"label", "自动省略号"},
            {"type", "Boolean"}, {"default", false},
            {"tooltip", "开启后自动设为 CLAMP 并关闭自动换行。使用字体资源或字体方案的横排单行文字超宽时显示省略号。"}}));
        out.push_back(fromJson({{"name", kAutoTip}, {"key", "_autoTip"}, {"label", "Tips 全显"},
            {"type", "Boolean"}, {"default", false},
            {"tooltip", "使用字体资源或字体方案的横排单行 Label，在 CLAMP 且关闭自动换行时，超宽显示省略号，悬停显示原文。"}}));
    }
    if (dxProject && t == kLabelExtType) {
        auto fontScheme = fromJson({{"name", kLabelFontScheme}, {"label", "Font Scheme"},
            {"type", "Integer"}, {"default", -1}, {"min", -1}, {"max", INT32_MAX},
            {"tooltip", "设置同节点 Label 的字体方案"}});
        auto colorScheme = fromJson({{"name", kLabelColorScheme}, {"label", "Color Scheme"},
            {"type", "String"}, {"default", ""},
            {"tooltip", "优先使用颜色方案，其次使用字体方案字色或节点颜色"}});
        const auto fontId = std::find_if(out.begin(), out.end(), [](const Property& p) { return p.name == "fontID"; });
        out.insert(fontId == out.end() ? fontId : std::next(fontId), {std::move(fontScheme), std::move(colorScheme)});
        if (list == PropertyList::All)
            out.push_back(fromJson({{"name", kLabelUseNodeColor}, {"type", "Boolean"}, {"default", false}}));
    }
    if (dxProject && (t == kScrollViewType || t == kScrollbarType)) {
        const auto& fields = dxScrollbarProperties(t);
        for (const auto& field : fields) {
            out.erase(std::remove_if(out.begin(), out.end(), [&](const Property& property) {
                return property.name == field.name || property.key == field.key ||
                    property.key == "_" + field.name || property.key == "_N$" + field.name;
            }), out.end());
        }
        const auto previous = std::find_if(out.begin(), out.end(), [&](const Property& property) {
            return property.name == (t == kScrollViewType ? "bounceDuration" : "handle");
        });
        out.insert(previous == out.end() ? previous : std::next(previous), fields.begin(), fields.end());
    }
    if (t == "cc.Button") dxbutton::addProperties(out, dxProject);
    if (t == "cc.Toggle") dxtoggle::addProperties(out, dxProject, list == PropertyList::All);
    if (dxProject && t == "cc.ButtonExt") dxtoggle::addLegacyProperties(out, list == PropertyList::All);
    if (dxbutton::hasHoverAnimation(t)) dxbutton::addHoverAnimationProperties(out, dxProject);
    return out;
}
Property propertyFor(const ordered_json& o, const std::string& key, bool dxProject) {
    if (key == "_name" || key == "_active" || key == "_enabled") {
        Property p; p.name = p.key = key; p.label = cleanLabel(key);
        p.readOnly = !dxProject && dxcomponent::displayName(objectType(o));
        p.fallback = key == "_name" ? ordered_json("") : ordered_json(true);
        applyExtraTooltip(key == "_enabled" ? "cc.Component" : objectType(o), p);
        return p;
    }
    for (const auto& p : properties(o, PropertyList::All, dxProject))
        if (p.key == key || p.name == key || storageKey(o, p) == key || "_" + p.name == key || "_N$" + p.name == key ||
            std::find(p.aliases.begin(), p.aliases.end(), key) != p.aliases.end()) return p;
    Property p; p.name = p.key = key; p.label = cleanLabel(key);
    if (o.contains(key)) p.fallback = o[key];
    const auto type = objectType(o);
    p.readOnly = (!dxProject && (dxcomponent::displayName(type) || (type == "cc.Button" && dxbutton::ownsField(key)) ||
                 (type == "cc.Toggle" && dxtoggle::ownsField(key)) ||
                 (type == "cc.Widget" && pr::dxwidget::isSizeAnchorField(key)) ||
                 (type == "cc.Layout" && (pr::dxlayout::isSpacingModeField(key) ||
                    key == pr::dxlayout::wrapRowReverse || key == pr::dxlayout::wrapItemAlign)) ||
                 (dxbutton::hasHoverAnimation(type) && dxbutton::hoverAnimationField(key)))) ||
                 (isInternalField(key) && key != "_name" && key != "_enabled") ||
                 (!dxProject && key == kBackgroundBlurKey && type == kSpriteExtType) ||
                 (!dxProject && type == kLabelExtType && isLabelSchemeField(key)) ||
                 ((!dxProject || type == kLabelExtType) && (type == kLabelType || type == kLabelExtType) &&
                    isLabelOverflowOption(key)) ||
                 (!dxProject && type == dxbutton::localizationType && (key == "tablePath" || key == "key"));
    applyExtraTooltip(objectType(o), p);
    return p;
}
std::string widgetSizeTargetError(const ordered_json& objects, int widget, int target) {
    const int owner = nodeOfComponent(objects, widget);
    if (owner == target) return "尺寸目标不能是当前节点";
    if (!nodeBelongsToPrefab(objects, owner) || !nodeBelongsToPrefab(objects, target))
        return "尺寸目标必须是同一预制内的节点";
    return {};
}
std::string widgetPositionTargetError(const ordered_json& objects, int widget, int target, bool dxProject) {
    const int owner = nodeOfComponent(objects, widget);
    if (!dxProject)
        return isNodeAncestor(objects, target, owner) ? "" : "Widget Target 必须是当前节点的祖先";
    if (owner == target && owner >= 0) return "Widget Target 不能是当前节点";
    if (!nodeBelongsToPrefab(objects, owner) || !nodeBelongsToPrefab(objects, target))
        return "Widget Target 必须是同一预制内的节点";
    return {};
}
bool labelAutoEllipsisEnabled(const ordered_json& label) {
    return pr::firstNonNull(label, "_autoEtc", "_N$autoEtc", kAutoEtc) == true;
}
ordered_json labelOverflowForWritingMode(const ordered_json& label, const ordered_json& overflow) {
    if (overflow != 3 && overflow != 5) return overflow;
    const auto direction = propertyValue(label, propertyFor(label, "writingMode"));
    if (direction == 1 && overflow == 3) return 5; // VERTICAL: RESIZE_HEIGHT -> RESIZE_WIDTH.
    if (direction == 0 && overflow == 5) return 3; // HORIZONTAL: RESIZE_WIDTH -> RESIZE_HEIGHT.
    return overflow;
}
EditDocument::HistoryTransaction::HistoryTransaction(EditDocument& document, uint64_t mergeGroup) : document_(document) {
    document_.beginHistoryTransaction(mergeGroup);
}
EditDocument::HistoryTransaction::~HistoryTransaction() noexcept(false) { document_.endHistoryTransaction(); }
void EditDocument::beginHistoryTransaction(uint64_t mergeGroup) {
    if (historyDepth_ == 0) {
        historyMergeGroup_ = mergeGroup;
        if (!mergeGroup) lastHistoryMergeGroup_ = 0;
        refreshObjectTokens();
        historyBefore_ = {doc.arr, objectTokens_, pendingComponentPreloads_, primaryCanvas_};
    }
    ++historyDepth_;
}
void EditDocument::endHistoryTransaction() {
    if (--historyDepth_ != 0) return;
    const bool changed = historyBefore_.objects != doc.arr;
    if (changed) {
        if (!historyMergeGroup_ || historyMergeGroup_ != lastHistoryMergeGroup_ || undoHistory_.empty())
            undoHistory_.push_back(std::move(historyBefore_));
        lastHistoryMergeGroup_ = historyMergeGroup_;
        if (historyMergeGroup_ && undoHistory_.back().objects == doc.arr) {
            undoHistory_.pop_back();
            lastHistoryMergeGroup_ = 0;
        }
        if (undoHistory_.size() > kHistoryLimit) undoHistory_.pop_front();
        redoHistory_.clear();
    }
    historyBefore_ = {};
    if (changed && onEdited) onEdited(*this);
}
void EditDocument::clearHistory() {
    historyMergeGroup_ = lastHistoryMergeGroup_ = 0;
    undoHistory_.clear(); redoHistory_.clear(); historyBefore_ = {};
}
bool EditDocument::restoreHistory(std::deque<HistoryState>& from, std::deque<HistoryState>& to) {
    lastHistoryMergeGroup_ = 0;
    if (historyDepth_ || from.empty()) return false;
    auto target = std::move(from.back()); from.pop_back();
    to.push_back({std::move(doc.arr), std::move(objectTokens_), std::move(pendingComponentPreloads_), primaryCanvas_});
    const auto& previous = to.back().objects;
    doc.arr = std::move(target.objects); objectTokens_ = std::move(target.tokens);
    pendingComponentPreloads_ = std::move(target.pendingComponentPreloads);
    primaryCanvas_ = target.primaryCanvas;
    for (int id = 0; id < int(previous.size()); ++id) {
        if (previous[id].is_object() && !validObject(id)) removedObjects.insert(id);
        if (isNode(previous[id]) && validObject(id) && isNode(doc.arr[id]) &&
            previous[id].value("_active", ordered_json()) != doc.arr[id].value("_active", ordered_json())) activeChanges.insert(id);
    }
    // 刚被恢复的对象不应继续携带上一编辑留下的删除通知。
    for (auto it = removedObjects.begin(); it != removedObjects.end();) {
        if (validObject(*it)) it = removedObjects.erase(it); else ++it;
    }
    // 保存基准与历史状态的对象数量可能不同，不走 updateDirty，避免裁剪历史中的尾部对象。
    modified = doc.arr != saved;
    dirtyNodeIds.clear(); dirtyAll = true; ++revision;
    if (onEdited) onEdited(*this);
    return true;
}
bool EditDocument::undo() { return restoreHistory(undoHistory_, redoHistory_); }
bool EditDocument::redo() { return restoreHistory(redoHistory_, undoHistory_); }
void EditDocument::updateDirty(bool hierarchyActivated) {
    // New tables may reference new variables after unlinking; trace from existing records.
    if (doc.arr.size() > saved.size()) {
        std::vector<bool> live(doc.arr.size(), false);
        std::vector<int> queue;
        for (size_t i = 0; i < saved.size(); ++i) queue.push_back(int(i));
        auto scan = [&](auto&& self, const ordered_json& j) -> void {
            const int id = refId(j);
            if (id >= 0 && id < int(live.size()) && !live[id]) queue.push_back(id);
            if (j.is_structured()) for (const auto& v : j) self(self, v);
        };
        while (!queue.empty()) {
            const int id = queue.back(); queue.pop_back();
            if (live[id]) continue;
            live[id] = true; scan(scan, doc.arr[id]);
        }
        while (doc.arr.size() > saved.size() && !live[doc.arr.size() - 1]) doc.arr.erase(doc.arr.end() - 1);
    }
    refreshObjectTokens(false, true);
    if (hierarchyActivated) {
        std::vector<int> canvases;
        for (auto it = pendingComponentPreloads_.begin(); it != pendingComponentPreloads_.end();) {
            const int id = *it;
            if (nodeActiveInHierarchy(doc.arr, nodeOfComponent(doc.arr, id))) {
                if (const auto* material = defaultMaterialUuid(objectType(doc.arr[id]))) preloadMaterial(doc.arr[id], material);
                else canvases.push_back(id);
                markDirtyId(id);
                it = pendingComponentPreloads_.erase(it);
            } else ++it;
        }
        claimPrimaryCanvas(canvases, true);
    }
    modified = doc.arr != saved;
    ++revision;
}
void EditDocument::markDirtyId(int id) {
    if (dirtyAll) return;
    if (!validObject(id)) { dirtyAll = true; return; }
    if (isNode(doc.arr[id])) { dirtyNodeIds.insert(id); return; }
    // 组件对象：折算到持有它的节点；值对象（如 cc.LuaVariable）等无法直接定位的
    // 一律退回整图重绘，宁可多画也不漏画。
    const int owner = nodeOfComponent(doc.arr, id);
    if (owner >= 0) { dirtyNodeIds.insert(owner); return; }
    dirtyAll = true;
}
bool EditDocument::validObject(int id) const { return id >= 0 && id < int(doc.arr.size()) && doc.arr[id].is_object(); }
bool EditDocument::isDxProject() const {
    const auto& path = isUntitled() ? untitledPrefabDirectory_ : doc.path;
    if (path != projectContextPath_) {
        isDxProject_ = !pr::hdProjectRoot(path.u8string()).empty();
        projectContextPath_ = path;
    }
    return isDxProject_;
}
std::vector<Property> EditDocument::listProperties(int id, PropertyList list) const {
    if (!validObject(id)) return {};
    return properties(doc.arr[id], list, isDxProject());
}
Property EditDocument::describeProperty(int id, const std::string& key) const {
    if (!validObject(id)) return {};
    return propertyFor(doc.arr[id], key, isDxProject());
}
void EditDocument::setUntitledPrefabDirectory(const fs::path& dir) {
    untitledPrefabDirectory_ = dir;
}
void EditDocument::createEmpty(const fs::path& prefabDirectory) {
    auto root = nodeTemplate("NewPrefab", -1, 2);
    root["_parent"] = nullptr;
    doc = PrefabDoc{};
    doc.arr = ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"_name", ""},
        {"_objFlags", 0}, {"_native", ""}, {"data", mkRef(1)}, {"optimizationPolicy", 0},
        {"asyncLoadAssets", false}}, root, prefabInfoTemplate(1, genFileId())});
    identity_ = genFileId();
    std::replace(identity_.begin(), identity_.end(), '/', '_');
    std::replace(identity_.begin(), identity_.end(), '+', '-');
    untitled_ = true;
    setUntitledPrefabDirectory(prefabDirectory);
    saved = doc.arr; sourceBytes.clear(); modified = false;
    activeChanges.clear(); removedObjects.clear(); dirtyNodeIds.clear();
    refreshObjectTokens(true); ++revision; clearHistory(); dirtyAll = true;
}
std::string EditDocument::load(const fs::path& p) {
    // 一次读盘、一次解析：直接以读到的字节作为 sourceBytes（save 的「外部改动」基准），
    // 因此 doc 与该基准必然一致，无需再读一次并逐字段比对校验。
    PrefabDoc next;
    std::string bytes, err;
    if (!readFileBin(p, bytes, err)) return err;
    const auto error = next.loadBytes(bytes, p);
    if (!error.empty()) return error;
    doc = std::move(next); saved = doc.arr; sourceBytes = std::move(bytes); modified = false;
    identity_ = componentPathKey(p);
    untitled_ = false;
    projectContextPath_.clear();
    isDxProject_ = false;
    activeChanges.clear(); removedObjects.clear(); refreshObjectTokens(true); ++revision;
    clearHistory();
    dirtyAll = true;
    return "";
}
void EditDocument::completeSavedHoverTipAlignments() {
    if (std::none_of(doc.arr.begin(), doc.arr.end(), needsHoverTipAlignmentUpdate)) return;
    completeHoverTipAlignments(doc.arr);
    // Zero and three denote the same direction. Apply the change to history so undoing
    // an unrelated edit does not make an equivalent direction look like an unsaved change.
    for (auto& state : undoHistory_) completeHoverTipAlignments(state.objects);
    for (auto& state : redoHistory_) completeHoverTipAlignments(state.objects);
    if (historyDepth_) completeHoverTipAlignments(historyBefore_.objects);
}
std::string EditDocument::save() {
    lastHistoryMergeGroup_ = 0;
    if (isUntitled()) return "未命名预制需要先选择保存位置";
    const bool dxProject = isDxProject();
    if (!modified && std::none_of(doc.arr.begin(), doc.arr.end(), [&](const ordered_json& object) {
        return needsLabelStringAlias(object) || (dxProject && needsHoverTipAlignmentUpdate(object));
    })) return "";
    ordered_json snapshot;
    auto err = compactSaveSnapshot(doc.arr, snapshot);
    if (!err.empty()) return err;
    prepareSaveSnapshot(snapshot, dxProject);
    PrefabDoc output = doc;
    output.arr = std::move(snapshot);
    const auto bytes = output.serialize();
    if (!modified && bytes == sourceBytes) return "";
    std::string now;
    if (!readFileBin(doc.path, now, err)) return err;
    if (now != sourceBytes) return "源 prefab 已被外部修改，未覆盖文件；请保留修改并处理冲突";
    if (!writeFileBin(doc.path, bytes, err)) return err;
    if (dxProject) completeSavedHoverTipAlignments();
    saved = doc.arr; sourceBytes = bytes; modified = false;
    return "";
}
std::string EditDocument::applyExternalSnapshot(PrefabDoc next, std::string bytes) {
    if (isUntitled() || componentPathKey(next.path) != componentPathKey(doc.path)) return "外部版本与当前文档不匹配";
    if (historyBusy()) return "等待当前编辑事务完成";
    if (bytes == sourceBytes) return {};
    if (!next.arr.is_array() || rootId(next.arr) < 0 || rootId(next.arr) >= int(next.arr.size()) || !isNode(next.arr[rootId(next.arr)]))
        return "外部预制缺少有效根节点";
    // Keep the document instance/callbacks and all previous undo entries. A new
    // external version branches history just like an ordinary committed edit.
    HistoryTransaction transaction(*this);
    doc = std::move(next);
    saved = doc.arr; sourceBytes = std::move(bytes); modified = false;
    activeChanges.clear(); removedObjects.clear();
    refreshObjectTokens(true); ++revision;
    dirtyNodeIds.clear(); dirtyAll = true;
    return {};
}
std::string EditDocument::saveAs(const fs::path& path, bool overwrite) {
    lastHistoryMergeGroup_ = 0;
    if (!isUntitled()) return "只有未命名预制需要首次选择保存位置";
    if (path.empty()) return "保存路径为空";
    std::error_code ec;
    const auto absolute = fs::absolute(path, ec).lexically_normal();
    if (ec) return "保存路径无效：" + ec.message();
    const bool exists = fs::exists(absolute, ec);
    if (ec) return "无法检查保存路径：" + ec.message();
    if (exists && !overwrite) return "目标 prefab 已存在，未覆盖文件";
    ordered_json snapshot;
    const auto compactError = compactSaveSnapshot(doc.arr, snapshot);
    if (!compactError.empty()) return compactError;
    const bool dxProject = isDxProject();
    prepareSaveSnapshot(snapshot, dxProject);
    PrefabDoc output = doc;
    output.arr = std::move(snapshot);
    const auto bytes = output.serialize();
    std::string error;
    if (!writeFileBin(absolute, bytes, error)) return error;
    if (dxProject) completeSavedHoverTipAlignments();
    doc.path = absolute; saved = doc.arr; sourceBytes = bytes; modified = false; untitled_ = false;
    return {};
}
void EditDocument::discard() {
    if (isUntitled()) { doc = PrefabDoc{}; saved = ordered_json(); sourceBytes.clear(); identity_.clear(); untitled_ = false; }
    doc.arr = saved; modified = false; activeChanges.clear(); removedObjects.clear(); refreshObjectTokens(true); ++revision;
    clearHistory();
    dirtyAll = true;
}
ordered_json EditDocument::value(int id, const std::string& pointer) const {
    if (!validObject(id)) return nullptr;
    try { return doc.arr[id].at(ordered_json::json_pointer(pointer)); } catch (...) { return nullptr; }
}
int EditDocument::editBoxPlaceholderLabel(int id) const {
    if (!validObject(id) || objectType(doc.arr[id]) != "cc.EditBox") return -1;
    const auto& box = doc.arr[id];
    const int target = refId(propertyValue(box, propertyFor(box, "placeholderLabel")));
    return validObject(target) && isAssignable(objectType(doc.arr[target]), "cc.Label") ? target : -1;
}
std::string EditDocument::setProperty(int id, const Property& p, const ordered_json& value) {
    HistoryTransaction transaction(*this);
    if (!validObject(id)) return "属性对象不存在";
    auto property = p;
    // 不信任调用方携带的 Property 描述：重新从当前对象解析，确保别名、只读、
    // 枚举和结构类型始终采用同一份 Inspector 元数据。
    if (!p.key.empty()) {
        const auto resolved = describeProperty(id, p.key);
        if (!resolved.key.empty()) property = resolved;
    }
    const auto validation = validatePropertyValue(doc.arr[id], property, value);
    if (!validation.empty()) return validation;
    const bool widgetSizeTarget = property.name == pr::dxwidget::target && objectType(doc.arr[id]) == "cc.Widget";
    if (widgetSizeTarget && !value.is_null()) {
        const auto message = widgetSizeTargetError(doc.arr, id, refId(value));
        if (!message.empty()) return message;
    }
    // Migrate the legacy text alongside the label edit, as Creator does on load.
    if (property.name == "placeholder" && objectType(doc.arr[id]) == "cc.EditBox" && value.is_string() &&
        doc.arr[id].contains("_N$placeholder") && doc.arr[id]["_N$placeholder"].is_string() &&
        isDxProject()) {
        const int target = editBoxPlaceholderLabel(id);
        if (target >= 0) {
            const auto error = setProperty(target, propertyFor(doc.arr[target], "string"), value);
            if (!error.empty()) return error;
            doc.arr[id].erase("_N$placeholder");
        } else {
            if (doc.arr[id]["_N$placeholder"] == value) return "";
            doc.arr[id]["_N$placeholder"] = value;
        }
        markDirtyId(id);
        updateDirty();
        return "";
    }
    auto& o = doc.arr[id];
    const bool label = objectType(o) == kLabelType;
    const bool labelOverflow = label && property.name == "overflow";
    if (label && isLabelOverflowOption(property.name) && isDxProject()) {
        const auto previous = o;
        const bool autoEtc = property.name == kAutoEtc;
        writeWithExistingAliases(o, property.key.c_str(), autoEtc ? "_N$autoEtc" : "_N$autoTip",
                                 property.name.c_str(), value);
        if (autoEtc && value == true) {
            writeWithExistingAliases(o, "_N$overflow", "_overflow", "overflow", 1);
            writeWithExistingAliases(o, "_enableWrapText", "_N$enableWrapText", "enableWrapText", false);
        }
        if (o != previous) {
            markDirtyId(id);
            updateDirty();
        }
        return {};
    }
    const auto normalizedOverflow = labelOverflow ? labelOverflowForWritingMode(o, value) : ordered_json{};
    const auto& v = labelOverflow ? normalizedOverflow : value;
    // Lua variable arrays store references to separate serialized objects.  Validate
    // those references here, where the complete document is available; the generic
    // value validator intentionally has no document-wide context.
    if (property.array && v.is_array() &&
        (property.type == "cc.LuaVariable" || property.type == "cc.LuaConstVariable" ||
         property.type == "cc.LuaVariableTable")) {
        for (const auto& item : v) {
            const int ref = refId(item);
            if (!validObject(ref) || objectType(doc.arr[ref]) != property.type)
                return "数组元素引用类型无效";
        }
    }
    const auto before = propertyValue(o, property);
    const auto type = objectType(o);
    const bool dxLayout = type == "cc.Layout" && isDxProject();
    if (dxLayout && property.name == "wrapRowReverse") {
        if (before != v) {
            o[pr::dxlayout::wrapRowReverse] = v == true ? 1 : 0;
            markDirtyId(id);
            updateDirty();
        }
        return {};
    }
    const bool dxScrollbar = (type == kScrollViewType || type == kScrollbarType) && isDxProject();
    const bool dxScrollbarField = dxScrollbar && std::any_of(dxScrollbarProperties(type).begin(),
        dxScrollbarProperties(type).end(), [&](const Property& field) { return field.name == property.name; });
    const bool turnOnDragMode = v == true &&
        ((type == dxcomponent::buttonDrag && property.name == "_enabled") ||
         (type == "cc.ButtonExt" && property.name == "freedrag")) && isDxProject();
    const int dragPeer = turnOnDragMode ? otherEnabledDragMode(doc.arr, id) : -1;
    const bool labelString = label && property.name == "string";
    const bool completeLabelString = labelString &&
        (!o.contains("_string") || o["_string"] != v || !o.contains("_N$string") || o["_N$string"] != v);
    if (before == v && !completeLabelString && dragPeer < 0) return "";
    const std::string k = dxScrollbarField ? property.key : storageKey(o, property);
    if (dxScrollbar && !v.is_null()) {
        const auto error = dxScrollbarReferenceError(doc.arr, id, property.name, refId(v));
        if (!error.empty()) return error;
    }
    if (!widgetSizeTarget) {
        if (before.is_boolean() && !v.is_boolean()) return "需要布尔值";
        if (before.is_string() && !v.is_string()) return "需要字符串";
        if (before.is_number() && !v.is_number()) return "需要数值";
    }
    if (!property.array && !property.type.empty() && property.enums.is_null() && !v.is_null()) {
        if (isAssetType(property.type) && (!v.is_object() || !v.contains("__uuid__") || !v["__uuid__"].is_string() || v["__uuid__"].get<std::string>().empty()))
            return "需要资源引用";
        if (property.type == "cc.Node" && refId(v) < 0) return "需要节点引用";
    }
    if (v.is_object() && v.contains("__id__")) {
        int ref = refId(v);
        if (!validObject(ref)) return "节点或组件引用无效";
        const auto targetType = objectType(doc.arr[ref]);
        if (property.type == "cc.Node" && targetType != "cc.Node") return "需要节点引用";
        if (type == dxcomponent::buttonDrag && property.name == "dragTarget" && !nodeBelongsToPrefab(doc.arr, ref))
            return "拖动目标必须属于当前预制";
        if (!property.type.empty() && property.type != "cc.Node" && !isValueObjectType(property.type) &&
            property.type.rfind("cc.", 0) == 0 && !isAssetType(property.type) && !isAssignable(targetType, property.type) &&
            !(property.type == "cc.Component" && nodeOfComponent(doc.arr, ref) >= 0))
            return "组件引用类型不匹配";
        if (type == "cc.Widget" && property.name == "target") {
            const auto message = widgetPositionTargetError(doc.arr, id, ref, isDxProject());
            if (!message.empty()) return message;
        }
    }
    const bool localization = type == dxbutton::localizationType;
    const bool tips = type == "cc.Button" || type == "cc.Toggle";
    if ((localization || tips) && (property.name == "_enabled" ||
        (localization && (property.name == "tablePath" || property.name == "key")) ||
        (tips && (property.name == "buttonTipsEnabled" || property.name == "buttonTipsTable" ||
                  property.name == "buttonTipsKey"))) && isDxProject()) {
        auto proposed = o;
        proposed[property.name] = v;
        if ((localization && property.name == "tablePath") || (tips && property.name == "buttonTipsTable")) {
            const auto value = pr::strOr(v, "");
            const auto table = localization ? value : dxbutton::trim(value);
            if (!table.empty() && !pr::isDxStringTable(table)) return "无效的 DX 字符串表";
        }
        if (localization && !dxbutton::activeStringTable(proposed).empty() &&
            !dxbutton::hasTextComponent(doc.arr, nodeOfComponent(doc.arr, id)))
            return "需要同节点的 Label 或 RichText";
        const auto table = dxbutton::storedStringTable(proposed);
        if (!table.empty() && table != dxbutton::storedStringTable(o)) {
            const auto message = dxbutton::tableLimit(doc.arr, dxbutton::storedStringTables(doc.arr, id, table));
            if (!message.empty()) return message;
        }
    }
    const bool dxButton = type == "cc.Button" && isDxProject();
    const bool dxToggle = type == "cc.Toggle" && isDxProject();
    const bool legacyToggle = type == "cc.ButtonExt" && isDxProject() &&
        dxbutton::component(doc.arr, nodeOfComponent(doc.arr, id), "cc.Toggle") >= 0;
    if (dxButton || dxToggle || legacyToggle) {
        if (dxButton && property.name == "buttonHitPolygon" && !v.get_ref<const std::string&>().empty()) {
            try {
                const auto normalized = polygon::storage(polygon::read(v.get_ref<const std::string&>()));
                if (normalized != v) return setProperty(id,property,normalized);
            } catch (const std::exception& ex) { return ex.what(); }
        }
        const auto effectEnabled = dxButton ? "buttonSFXEnabled" : dxtoggle::effectsEnabled;
        const bool enablingEffects = property.name == effectEnabled && v == true;
        const bool settingEffect = dxButton ? dxbutton::effectField(property.name) : dxtoggle::effectField(property.name);
        if (settingEffect && !v.is_null()) {
            const auto message = dxbutton::effectReferenceError(doc.arr, id, refId(v));
            if (!message.empty()) return message;
        }
        if (enablingEffects) {
            if (!dxButton) {
                const int peer = dxToggle ? dxtoggle::buttonExtension(doc.arr, id)
                    : dxbutton::component(doc.arr, nodeOfComponent(doc.arr, id), "cc.Toggle");
                if (peer >= 0 && pr::member(doc.arr[peer], dxtoggle::effectsEnabled) == true)
                    return "同一个 Toggle 只能在本组件或 ButtonExt 上配置状态特效";
            }
            for (auto slot = o.begin(); slot != o.end(); ++slot) {
                const bool effect = dxButton ? dxbutton::effectField(slot.key()) : dxtoggle::effectField(slot.key());
                if (!effect || slot->is_null()) continue;
                const auto message = dxbutton::effectReferenceError(doc.arr, id, refId(*slot));
                if (!message.empty()) return message;
            }
        }
        const auto useScheme = [&](const std::string& key) {
            return dxButton ? dxbutton::schemeField(key) : dxtoggle::fontField(key);
        };
        if (property.name == "labelTransTarget") {
            const int target = refId(v);
            // New Toggle labels keep their preconfigured states on the first bind.
            const bool resetStates = v.is_null() || (dxButton && before.is_null());
            if (!v.is_null()) {
                auto message = dxbutton::referenceError(doc.arr, id, property.name, target);
                if (!message.empty()) return message;
                bool styled = false;
                for (auto item = o.begin(); item != o.end(); ++item)
                    styled |= useScheme(item.key()) && pr::numOr(*item, -1) >= 0;
                if (!resetStates && styled) {
                    message = dxbutton::schemeTargetError(doc.arr, id, target);
                    if (!message.empty()) return message;
                }
            }
            if (resetStates) {
                for (auto item = o.begin(); item != o.end(); ++item)
                    if (useScheme(item.key())) *item = -1;
                if (dxButton) for (const auto& state : dxbutton::states)
                    if (o.contains(state.color)) o[state.color] = {{"__type__", "cc.Color"}, {"r",255},{"g",255},{"b",255},{"a",255}};
            }
        }
        if (useScheme(property.name) && v != -1) {
            auto message = dxbutton::schemeTargetError(doc.arr, id, refId(o.value("labelTransTarget", ordered_json{})));
            if (!message.empty()) return message;
            const auto path = isUntitled() ? untitledPrefabDirectory_ : doc.path;
            const auto root = pr::hdProductUiRoot(pr::hdProjectRoot(path.u8string()));
            if (root.empty()) return "未设置 DX 资源目录";
            const auto choices = dxbutton::fontChoices(u8path(root) / "Scheme/Elem/Font.ini", message);
            if (!message.empty()) return message;
            if (std::none_of(choices.begin(), choices.end(), [&](const auto& entry){ return entry == v; }))
                return "字体方案已不存在";
        }
    }
    if (k == "@position" || k == "@scale" || k == "@rotation") {
        if (!v.is_object() || !v.contains("x") || !v.contains("y") || !v.contains("z") ||
            !v["x"].is_number() || !v["y"].is_number() || !v["z"].is_number()) return "需要 XYZ 数值";
        if (!o.contains("_trs") || !o["_trs"].contains("array") || o["_trs"]["array"].size() < 10)
            return "节点变换数据无效";
        auto& a = o["_trs"]["array"];
        if (k != "@rotation") {
            int offset = k == "@position" ? 0 : 7;
            a[offset] = v["x"]; a[offset + 1] = v["y"]; a[offset + 2] = v["z"];
        } else {
            o["_eulerAngles"] = v;
            const double rad = 3.14159265358979323846 / 360.0;
            const double x = o.value("_is3DNode", false) ? v["x"].get<double>() * rad : 0;
            const double y = o.value("_is3DNode", false) ? v["y"].get<double>() * rad : 0;
            const double z = v["z"].get<double>() * rad;
            const double sx = std::sin(x), cx = std::cos(x), sy = std::sin(y), cy = std::cos(y), sz = std::sin(z), cz = std::cos(z);
            a[3] = sx * cy * cz + cx * sy * sz;
            a[4] = cx * sy * cz + sx * cy * sz;
            a[5] = cx * cy * sz - sx * sy * cz;
            a[6] = cx * cy * cz - sx * sy * sz;
            if (id < int(saved.size()) && !saved[id].contains("_eulerAngles") && v == vec("cc.Vec3", 0, 0, 0)) o.erase("_eulerAngles");
        }
    } else if (const int mask = flagMask(k)) {
        int flags = o.value(flagsKey(k), 0);
        if (v.get<bool>()) {
            if (k == "@isAlignVerticalCenter") flags &= ~5;
            if (k == "@isAlignHorizontalCenter") flags &= ~40;
            if (k == "@isAlignTop" || k == "@isAlignBottom") flags &= ~2;
            if (k == "@isAlignLeft" || k == "@isAlignRight") flags &= ~16;
            flags |= mask;
        } else flags &= ~mask;
        o[flagsKey(k)] = flags;
        if (id < int(saved.size()) && !saved[id].contains(flagsKey(k)) && flags == 0) o.erase(flagsKey(k));
    } else {
        if (type == "cc.Widget" && property.name == "target" && isDxProject()) {
            const int owner = nodeOfComponent(doc.arr, id);
            if (!v.is_null() && isNodeAncestor(doc.arr, owner, refId(v))) {
                const auto& source = doc.arr[owner];
                const auto position = propertyValue(source, propertyFor(source, "@position"));
                const auto& size = pr::member(source, "_contentSize");
                o["_descendantBaseline"] = {{"x", pr::numOr(pr::member(position, "x"), 0)},
                    {"y", pr::numOr(pr::member(position, "y"), 0)},
                    {"width", std::max(0.0, pr::numOr(pr::member(size, "width"), 0))},
                    {"height", std::max(0.0, pr::numOr(pr::member(size, "height"), 0))}};
            } else {
                o.erase("_descendantBaseline");
            }
        }
        if (dxLayout && property.name == "verticalDirection" &&
            pr::dxlayout::layoutType(o) == pr::dxlayout::wrap &&
            pr::intOr(pr::member(o, pr::dxlayout::wrapRowReverse), -1) == -1) {
            o[pr::dxlayout::wrapRowReverse] = pr::dxlayout::wrapRowsReversed(o) ? 1 : 0;
        }
        o[k] = v;
        if (k == "_active") activeChanges.insert(id);
        for (const auto& alias : std::vector<std::string>{property.key, property.name, "_" + property.name, "_N$" + property.name})
            if (o.contains(alias) && alias != k && (dxScrollbarField || o[alias].type() == v.type() ||
                (o[alias].is_number() && v.is_number()))) o[alias] = v;
        for (const auto& alias : property.aliases) if (o.contains(alias)) o[alias] = v;
        if ((objectType(o) == "cc.Label" || objectType(o) == "cc.RichText") && property.name == "font")
            o["_isSystemFontUsed"] = v.is_null();
        if (label && property.name == "writingMode") {
            const auto overflow = propertyFor(o, "overflow");
            const auto previous = propertyValue(o, overflow);
            const auto replacement = labelOverflowForWritingMode(o, previous);
            if (replacement != previous) {
                o[storageKey(o, overflow)] = replacement;
                for (const auto* key : {"_N$overflow", "_overflow", "overflow"}) {
                    const auto alias = o.find(key);
                    if (alias != o.end() && alias->is_number()) *alias = replacement;
                }
            }
        }
        if (labelString) {
            o["_string"] = v;
            o["_N$string"] = v;
        } else if (id < int(saved.size()) && !saved[id].contains(k) && v == property.fallback) o.erase(k);
        if (id < int(saved.size()) && property.name == "font" && v.is_null() && !saved[id].contains("_isSystemFontUsed")) o.erase("_isSystemFontUsed");
    }
    markDirtyId(id);
    if (dragPeer >= 0) {
        disableDragMode(doc.arr[dragPeer]);
        markDirtyId(dragPeer);
    }
    if (k == "_active" && v == true && isNode(o) && nodeActiveInHierarchy(doc.arr, id)) {
        if (enableBranchComponents(doc.arr, id)) dirtyAll = true;
    } else if (k == "_enabled" && v == true && objectType(o) == "cc.PersistentUUID" &&
               nodeActiveInHierarchy(doc.arr, nodeOfComponent(doc.arr, id))) {
        enablePersistentUuid(o);
    }
    updateDirty(k == "_active" && v == true);
    return "";
}
uint64_t EditDocument::newHistoryGroup() {
    static std::atomic<uint64_t> serial{1};
    return serial.fetch_add(1);
}
std::string EditDocument::setTextDuringEdit(int id, const std::string& pointer, const std::string& value, uint64_t& session) {
    if (!validObject(id)) return "属性对象不存在";
    const auto type = objectType(doc.arr[id]);
    if ((type != "cc.Label" && type != "cc.RichText") || pointer.empty() ||
        pointer.find('/', 1) != std::string::npos || propertyFor(doc.arr[id], pointer.substr(1)).name != "string")
        return "需要 Label 或 RichText 的文字属性";
    if (!session) session = newHistoryGroup();
    HistoryTransaction transaction(*this, session);
    return set(id, pointer, value);
}
std::string EditDocument::setDxStringBinding(int id, const std::string& table, const std::string& key) {
    if (!isDxProject() || !validObject(id)) return "需要有效的 DX 多语言绑定组件";
    const auto type = objectType(doc.arr[id]);
    if (!dxbutton::usesStringBinding(type)) return "组件不支持多语言词条";
    if (table.empty() != key.empty()) return "需要同时选择字符串表和词条";
    if (!table.empty() && !pr::isDxStringTable(table)) return "无效的 DX 字符串表";

    const bool localization = type == dxbutton::localizationType;
    if (localization && !table.empty()) {
        const int node = nodeOfComponent(doc.arr, id);
        if (!dxbutton::hasTextComponent(doc.arr, node)) return "需要同节点的 Label 或 RichText";
        if (dxbutton::component(doc.arr, node, "cc.ClearFlag") >= 0) return "ClearFlag 节点无法绑定词条";
    }

    const auto* tableProperty = localization ? "/tablePath" : "/buttonTipsTable";
    const auto* keyProperty = localization ? "/key" : "/buttonTipsKey";
    if (value(id, tableProperty) == table && value(id, keyProperty) == key) return {};
    return applyAtomic([&](EditDocument& next) {
        if (key.empty() || (!localization && dxbutton::trim(key).empty())) {
            if (auto error = next.set(id, keyProperty, key); !error.empty()) return error;
            return next.set(id, tableProperty, table);
        }
        if (auto error = next.set(id, tableProperty, table); !error.empty()) return error;
        return next.set(id, keyProperty, key);
    });
}

std::string EditDocument::set(int id, const std::string& pointer, const ordered_json& v) {
    if (!validObject(id)) return "属性对象不存在";
    if (!finite(v)) return "数值必须是有限数";
    try {
        ordered_json::json_pointer p(pointer);
        if (pointer.empty()) return "不允许替换对象";
        auto top = p;
        while (!top.parent_pointer().empty()) top = top.parent_pointer();
        const auto root = top.back();
        const Property prop = describeProperty(id, root);
        const std::string suffix = pointer.substr(1 + pointerToken(root).size());
        if (suffix.empty()) return setProperty(id, prop, v);
        auto object = propertyValue(doc.arr[id], prop);
        const ordered_json::json_pointer nested(suffix);
        if (!object.contains(nested)) return "属性路径不存在";
        object[nested] = v;
        if (nested.back() == "component" && v.is_string()) {
            auto& event = object[nested.parent_pointer()];
            if (objectType(event) == "cc.ClickEvent") event["_componentId"] = v;
        }
        return setProperty(id, prop, object);
    } catch (const std::exception&) { return "属性路径无效"; }
}
std::string EditDocument::setPositionMove(int nodeId, const ordered_json& trs, int widgetId,
                                         const ordered_json& margins) {
    if (!validObject(nodeId) || !isNode(doc.arr[nodeId])) return "移动目标节点已失效";
    if (!trs.is_object() || !trs.contains("array") || !trs["array"].is_array() || trs["array"].size() < 10)
        return "节点变换数据无效";
    for (int i = 0; i < 3; ++i)
        if (!trs["array"][i].is_number() || !finite(trs["array"][i])) return "位置必须是有限数";
    static const std::set<std::string> keys = {
        "_left", "_right", "_horizontalCenter", "_bottom", "_top", "_verticalCenter"};
    if (!margins.is_object()) return "Widget 边距数据无效";
    if (widgetId >= 0) {
        if (!validObject(widgetId) || objectType(doc.arr[widgetId]) != "cc.Widget" ||
            nodeOfComponent(doc.arr, widgetId) != nodeId) return "移动目标 Widget 已失效";
        for (auto it = margins.begin(); it != margins.end(); ++it)
            if (!keys.count(it.key()) || (!it.value().is_null() &&
                (!it.value().is_number() || !finite(it.value())))) return "Widget 边距必须是有限数";
    } else if (!margins.empty()) return "移动目标 Widget 不存在";
    bool changed = doc.arr[nodeId].value("_trs", ordered_json()) != trs;
    if (widgetId >= 0) for (auto it = margins.begin(); it != margins.end(); ++it) {
        const auto& widget = doc.arr[widgetId];
        changed |= it.value().is_null() ? widget.contains(it.key())
            : !widget.contains(it.key()) || widget[it.key()] != it.value();
    }
    if (!changed) return "";
    HistoryTransaction transaction(*this);
    doc.arr[nodeId]["_trs"] = trs;
    if (widgetId >= 0) for (auto it = margins.begin(); it != margins.end(); ++it) {
        if (it.value().is_null()) doc.arr[widgetId].erase(it.key());
        else doc.arr[widgetId][it.key()] = it.value();
    }
    markDirtyId(nodeId);
    updateDirty();
    return "";
}
std::string EditDocument::setWidgetOffset(int id, const std::string& name, const std::string& text) {
    HistoryTransaction transaction(*this);
    static const std::map<std::string, std::string> units = {{"top", "isAbsoluteTop"}, {"bottom", "isAbsoluteBottom"},
        {"left", "isAbsoluteLeft"}, {"right", "isAbsoluteRight"},
        {"horizontalCenter", "isAbsoluteHorizontalCenter"}, {"verticalCenter", "isAbsoluteVerticalCenter"}};
    const auto unit = units.find(name);
    if (!validObject(id) || objectType(doc.arr[id]) != "cc.Widget" || unit == units.end()) return "Widget 边距属性无效";
    const auto offsetProperty = propertyFor(doc.arr[id], name);
    const auto unitProperty = propertyFor(doc.arr[id], unit->second);
    const auto currentUnit = propertyValue(doc.arr[id], unitProperty);
    const auto currentOffset = propertyValue(doc.arr[id], offsetProperty);
    if (!currentUnit.is_boolean() || !currentOffset.is_number()) return "Widget 边距数据无效";
    bool absolute = currentUnit.get<bool>();
    std::string number = text;
    auto trim = [&]() {
        const auto first = number.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) { number.clear(); return; }
        number = number.substr(first, number.find_last_not_of(" \t\r\n") - first + 1);
    };
    trim();
    if (!number.empty() && number.back() == '%') { absolute = false; number.pop_back(); }
    else if (number.size() >= 2 && std::tolower(static_cast<unsigned char>(number[number.size() - 2])) == 'p' &&
             std::tolower(static_cast<unsigned char>(number.back())) == 'x') {
        absolute = true; number.resize(number.size() - 2);
    }
    trim();
    if (!number.empty() && number.front() == '+') {
        number.erase(0, 1);
        if (!number.empty() && (number.front() == '+' || number.front() == '-')) return "边距的正负号无效";
    }
    double value = 0;
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), value);
    if (number.empty() || parsed.ec != std::errc() || parsed.ptr != number.data() + number.size() || !std::isfinite(value))
        return "请输入有效边距，例如 10px、-2.5px 或 25%";
    if (!absolute) value /= 100.0;
    if (value < offsetProperty.min || value > offsetProperty.max) return "边距超出允许范围";
    // 先生成完整候选对象，数值与单位一起提交；校验失败不修改其中任一字段。
    auto next = doc.arr[id];
    auto assign = [&](const Property& p, const ordered_json& v) {
        const auto key = storageKey(next, p);
        if (propertyValue(next, p) == v) return;
        next[key] = v;
        for (const auto& alias : {p.key, p.name, "_" + p.name, "_N$" + p.name})
            if (next.contains(alias) && (next[alias].type() == v.type() || (next[alias].is_number() && v.is_number()))) next[alias] = v;
        for (const auto& alias : p.aliases) if (next.contains(alias)) next[alias] = v;
        if (id < int(saved.size()) && !saved[id].contains(key) && v == p.fallback) next.erase(key);
    };
    assign(offsetProperty, value);
    assign(unitProperty, absolute);
    if (next != doc.arr[id]) { doc.arr[id] = std::move(next); markDirtyId(id); updateDirty(); }
    return "";
}
std::string EditDocument::resizeArray(int id, const std::string& pointer, int removeIndex, const std::string& type) {
    HistoryTransaction transaction(*this);
    if (!validObject(id)) return "属性对象不存在";
    const auto original = doc.arr;
    const auto originalDirtyNodes = dirtyNodeIds;
    const bool originalDirtyAll = dirtyAll;
    auto a = value(id, pointer);
    if (!a.is_array()) a = ordered_json::array();
    if (removeIndex >= 0) {
        if (removeIndex >= int(a.size())) return "数组下标不存在";
        a.erase(a.begin() + removeIndex);
    } else if (isValueObjectType(type) && type != "cc.Component.EventHandler" && type != "cc.ClickEvent") {
        ordered_json o = {{"__type__", type}};
        if (type == "cc.LuaVariable") { o["_node"] = nullptr; o["name"] = ""; o["type"] = 0; }
        if (type == "cc.LuaConstVariable") { o["name"] = ""; o["value"] = ""; }
        if (type == "cc.LuaVariableTable") { o["tableName"] = ""; o["luaVariableTable"] = ordered_json::array(); }
        const int nextId = int(doc.arr.size());
        doc.arr.push_back(std::move(o)); a.push_back(mkRef(nextId));
    } else if (type == "cc.Component.EventHandler" || type == "cc.ClickEvent")
        a.push_back(ordered_json{{"__type__", "cc.ClickEvent"}, {"target", nullptr}, {"component", ""},
            {"_componentId", ""}, {"handler", ""}, {"customEventData", ""}});
    else if (type == "String" || (type.empty() && !a.empty() && a[0].is_string())) a.push_back("");
    else if (type == "Number" || type == "cc.Float" || type == "cc.Integer" || (type.empty() && !a.empty() && a[0].is_number())) a.push_back(0);
    else if (type == "Boolean" || (type.empty() && !a.empty() && a[0].is_boolean())) a.push_back(false);
    else a.push_back(nullptr);
    // 数组增删会改变对象数量（可能新增值对象），无法安全地折算成单节点脏区，整图重绘。
    dirtyAll = true;
    const std::string error = set(id, pointer, a);
    if (!error.empty()) {
        // set() 校验失败时撤销临时值对象；HistoryTransaction 只记录历史，
        // 不会自动回滚已经追加到 doc.arr 的对象。
        doc.arr = original;
        dirtyNodeIds = originalDirtyNodes;
        dirtyAll = originalDirtyAll;
        return error;
    }
    return {};
}
std::shared_ptr<const ordered_json> EditDocument::snapshot() const { return std::make_shared<const ordered_json>(doc.arr); }

std::shared_ptr<EditDocument> EditDocument::previewSnapshot() const {
    auto result = std::make_shared<EditDocument>();
    result->doc = doc;
    result->revision = revision;
    result->identity_ = identity_;
    result->untitled_ = untitled_;
    result->untitledPrefabDirectory_ = untitledPrefabDirectory_;
    result->projectContextPath_ = projectContextPath_;
    result->isDxProject_ = isDxProject_;
    result->modified = modified;
    result->objectTokens_ = objectTokens_;
    return result;
}

namespace {
// 返回 JSON 值除内联 sizeof(ordered_json) 之外的保留空间。
// ordered_json 的 object_t 是有序 vector，同样按 capacity 计入空余槽位。
size_t previewJsonAllocation(const ordered_json& value) {
    if (value.is_string()) {
        const auto& text = value.get_ref<const ordered_json::string_t&>();
        return sizeof(text) + text.capacity() + 1;
    }
    if (value.is_array()) {
        const auto& array = value.get_ref<const ordered_json::array_t&>();
        size_t result = sizeof(array) + array.capacity() * sizeof(ordered_json);
        for (const auto& item : array) result += previewJsonAllocation(item);
        return result;
    }
    if (value.is_object()) {
        const auto& object = value.get_ref<const ordered_json::object_t&>();
        size_t result = sizeof(object) + object.capacity() * sizeof(ordered_json::object_t::value_type);
        for (const auto& item : object)
            result += item.first.capacity() + 1 + previewJsonAllocation(item.second);
        return result;
    }
    if (value.is_binary()) {
        const auto& bytes = value.get_binary();
        return sizeof(bytes) + bytes.capacity();
    }
    return 0;
}
}

size_t EditDocument::previewSnapshotBytes() const {
    return sizeof(EditDocument) + previewJsonAllocation(doc.arr) +
        doc.path.native().capacity() * sizeof(fs::path::value_type) + identity_.capacity() + 1 +
        objectTokens_.capacity() * sizeof(uint64_t);
}

} // namespace inspector
