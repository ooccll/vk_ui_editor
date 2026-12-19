#pragma once
#include "dx_button.h"
#include "json_util.h"

namespace inspector::dxtoggle {

struct NamedField { const char* name; const char* key; };

inline constexpr char checkedImagesEnabled[] = "enableCheckedSprites";
inline constexpr char effectsEnabled[] = "stateSFXEnabled";

inline constexpr NamedField images[] = {
    {"Normal", "checkedNormalSprite"}, {"Hover", "checkedHoverSprite"},
    {"Pressed", "checkedPressedSprite"}, {"Disabled", "checkedDisabledSprite"},
};

inline constexpr NamedField fonts[] = {
    {"未选中-常态", "normalFontSchemeId"}, {"未选中-移上", "hoverFontSchemeId"},
    {"未选中-按下", "pressedFontSchemeId"}, {"选中", "checkedNormalFontSchemeId"},
    {"禁用", "disabledFontSchemeId"},
};

inline constexpr NamedField effects[] = {
    {"Normal", "uncheckedNormalSFX"}, {"Hover", "uncheckedHoverSFX"},
    {"Pressed", "uncheckedPressedSFX"}, {"Disabled", "uncheckedDisabledSFX"},
    {"Checked Normal", "checkedNormalSFX"}, {"Checked Hover", "checkedHoverSFX"},
    {"Checked Pressed", "checkedPressedSFX"}, {"Checked Disabled", "checkedDisabledSFX"},
};

// The native parser still consumes these slots on older prefabs. The DX inspector
// uses the eight slots above, and existing disabled-hover data stays serialized.
inline constexpr NamedField legacyEffects[] = {
    {"Disabled Hover", "uncheckedDisabledHoverSFX"},
    {"Checked Disabled Hover", "checkedDisabledHoverSFX"},
};

template<size_t N>
inline bool hasKey(const NamedField (&fields)[N], std::string_view key) {
    return std::any_of(std::begin(fields), std::end(fields), [&](const NamedField& field) {
        return key == field.key;
    });
}

inline bool imageField(std::string_view key) { return hasKey(images, key); }
inline bool fontField(std::string_view key) { return hasKey(fonts, key); }
inline bool effectField(std::string_view key) { return hasKey(effects, key) || hasKey(legacyEffects, key); }

inline std::string_view bareField(std::string_view key) {
    if (key.rfind("_N$", 0) == 0) key.remove_prefix(3);
    else if (!key.empty() && key.front() == '_') key.remove_prefix(1);
    return key;
}

inline bool ownsField(std::string_view key) {
    key = bareField(key);
    return key == checkedImagesEnabled || key == effectsEnabled || key == "labelTransTarget" ||
        imageField(key) || fontField(key) || effectField(key) || dxbutton::tipField(key);
}

inline Property checkedSpriteProperty(const char* key, const char* caption, const char* type, ordered_json fallback) {
    auto property = dxbutton::field(key, caption, type, std::move(fallback));
    property.key = std::string("_N$") + key;
    property.aliases = {key};
    return property;
}

inline void addLabelProperties(std::vector<Property>& fields) {
    fields.push_back(dxbutton::field("labelTransTarget", "TargetLabel", "cc.Node", nullptr));
    for (const auto& state : fonts) fields.push_back(dxbutton::schemeProperty(state.key, state.name));
}

inline void addEffectProperties(std::vector<Property>& fields, bool includeLegacy) {
    fields.push_back(dxbutton::field(effectsEnabled, "SFX", "Boolean", false));
    for (const auto& state : effects) fields.push_back(dxbutton::field(state.key, state.name, "cc.Node", nullptr));
    if (includeLegacy)
        for (const auto& state : legacyEffects) fields.push_back(dxbutton::field(state.key, state.name, "cc.Node", nullptr));
}

inline void addProperties(std::vector<Property>& fields, bool dx, bool includeLegacy) {
    fields.erase(std::remove_if(fields.begin(), fields.end(), [](const Property& property) {
        return ownsField(property.name);
    }), fields.end());
    if (!dx) return;
    dxbutton::orderTransitionProperties(fields);
    addLabelProperties(fields);
    fields.push_back(checkedSpriteProperty(checkedImagesEnabled, "Checked Transition", "Boolean", false));
    for (const auto& state : images)
        fields.push_back(checkedSpriteProperty(state.key, state.name, "cc.SpriteFrame", nullptr));
    addEffectProperties(fields, includeLegacy);
    dxbutton::addTipProperties(fields);
}

inline void addLegacyProperties(std::vector<Property>& fields, bool include) {
    fields.erase(std::remove_if(fields.begin(), fields.end(), [=](const Property& property) {
        const auto key = bareField(property.name);
        return (include && key == "labelTransTarget") || fontField(key) || key == effectsEnabled || effectField(key);
    }), fields.end());
    if (!include) return;
    addLabelProperties(fields);
    addEffectProperties(fields, true);
}

inline int buttonExtension(const ordered_json& objects, int toggle) {
    return dxbutton::component(objects, nodeOfComponent(objects, toggle), "cc.ButtonExt");
}

inline int labelOwner(const ordered_json& objects, int toggle) {
    const int extension = buttonExtension(objects, toggle);
    if (extension >= 0 && pr::member(objects[toggle], "labelTransTarget").is_null() &&
        !pr::member(objects[extension], "labelTransTarget").is_null()) return extension;
    return toggle;
}

inline int effectOwner(const ordered_json& objects, int toggle) {
    const int extension = buttonExtension(objects, toggle);
    return extension >= 0 && pr::member(objects[extension], effectsEnabled) == true ? extension : toggle;
}

inline std::string referenceError(const ordered_json& objects, int toggle, const std::string& key, int target) {
    return effectField(key) ? dxbutton::effectReferenceError(objects, toggle, target)
                            : dxbutton::referenceError(objects, toggle, key, target);
}

} // namespace inspector::dxtoggle
