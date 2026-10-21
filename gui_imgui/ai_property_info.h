#pragma once
#include "prefab_edit.h"

namespace prefab_ai {
inline std::string propertyPointerKey(const std::string& value) {
    std::string out;
    for (char c : value) out += c == '~' ? "~0" : c == '/' ? "~1" : std::string(1, c);
    return out;
}
inline ordered_json propertyInfo(const ordered_json& object, const inspector::Property& property) {
    auto result = ordered_json{{"name", property.name}, {"label", property.label},
        {"path", "/" + propertyPointerKey(inspector::storageKey(object, property))}, {"type", property.type},
        {"value", inspector::propertyValue(object, property)}, {"readOnly", property.readOnly},
        {"array", property.array}, {"integer", property.integer}, {"tooltip", property.tooltip}};
    if (std::isfinite(property.min)) result["min"] = property.min;
    if (std::isfinite(property.max)) result["max"] = property.max;
    if (!property.enums.is_null()) result["enum"] = property.enums;
    return result;
}
}
