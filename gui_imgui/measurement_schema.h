#pragma once
#include "json_util.h"
namespace prefab_ai {
inline ordered_json boundsSelectionSchema() {
    return {{"type","object"},{"additionalProperties",false},{"properties",{
        {"kind",{{"type","string"},{"enum",{"control","image","textInk","textVisual","visual"}}}},
        {"clip",{{"type","string"},{"enum",{"unclipped","clipped"}}}},
        {"fallback",{{"type","string"},{"enum",{"none","control"}}}}}}};
}
inline ordered_json measurementSchema(const ordered_json& ref) {
    auto pair=ordered_json{{"type","object"},{"additionalProperties",false},{"required",{"a","b"}},
        {"properties",{{"a",ref},{"b",ref},{"aBounds",boundsSelectionSchema()},{"bBounds",boundsSelectionSchema()}}}};
    auto batch=ordered_json{{"type","object"},{"additionalProperties",false},{"required",{"pairs"}},
        {"properties",{{"pairs",{{"type","array"},{"minItems",1},{"maxItems",100},{"items",pair}}}}}};
    auto empty=ordered_json{{"type","object"},{"additionalProperties",false},{"properties",ordered_json::object()}};
    auto result=pair;result.erase("required");result["properties"]["pairs"]=batch["properties"]["pairs"];
    result["oneOf"]=ordered_json::array({empty,pair,batch});return result;
}
}
