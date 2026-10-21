#pragma once
#include "pixel_shape.h"
#include <functional>
#include <stdexcept>

namespace prefab_ai::spatial {
struct Error:std::runtime_error {
    std::string code;ordered_json details;
    Error(std::string c,std::string message,ordered_json d=ordered_json::object()):std::runtime_error(message),code(std::move(c)),details(std::move(d)){}
};
using ShapeReader=std::function<Shape(int,const ordered_json&,bool)>;
inline ordered_json schemaObject(ordered_json props,ordered_json required=ordered_json::array()) {
    return {{"type","object"},{"properties",props},{"required",required},{"additionalProperties",false}};
}
inline ordered_json schemaChoices(std::initializer_list<const char*> values) {return {{"type","string"},{"enum",values}};}
inline ordered_json schemaBoundsSpec() {return schemaObject({{"kind",schemaChoices({"control","image","textInk","textVisual","visual"})},{"clip",schemaChoices({"unclipped","clipped"})}});}
inline ordered_json schema(const ordered_json& ref) {
    const ordered_json number={{"type","number"}};
    const auto rect=schemaObject({{"left",number},{"top",number},{"width",number},{"height",number}},{"left","top","width","height"});
    auto reference=schemaObject({{"node",ref},{"bounds",schemaBoundsSpec()},{"rect",rect}});
    reference["oneOf"]=ordered_json::array({schemaObject({{"node",ref},{"bounds",schemaBoundsSpec()}},{"node"}),schemaObject({{"rect",rect}},{"rect"})});
    return schemaObject({{"reference",reference},{"candidateBounds",schemaBoundsSpec()},{"mode",schemaChoices({"bbox","pixels"})},
        {"relations",{{"type","array"},{"minItems",1},{"maxItems",4},{"items",schemaChoices({"inside","contains","intersects","outside"})}}},
        {"metrics",{{"type","array"},{"minItems",1},{"maxItems",32},{"items",schemaObject({
            {"field",schemaChoices({"distance","gap.x","gap.y","overlap.width","overlap.height","overlap.area","centerDelta.x","centerDelta.y",
                "edgeDelta.left","edgeDelta.right","edgeDelta.top","edgeDelta.bottom","insets.aOuter.left","insets.aOuter.right","insets.aOuter.top","insets.aOuter.bottom",
                "insets.bOuter.left","insets.bOuter.right","insets.bOuter.top","insets.bOuter.bottom"})},
            {"min",number},{"max",number},{"absolute",{{"type","boolean"}}}},{"field"})}}},
        {"orderBy",schemaChoices({"tree","distance"})},{"includeReference",{{"type","boolean"}}},
        {"maxCandidates",{{"type","integer"},{"minimum",1},{"maximum",1000}}}},{"reference"});
}

void validate(const ordered_json& parameters);
struct Match {size_t index;double distance;ordered_json facts;};
struct Result {std::vector<Match> matches;ordered_json summary;};
Result filter(const ordered_json& parameters,const std::vector<ordered_json>& candidates,const ShapeReader& read);
ordered_json relations(const Shape& a,const Shape& b,bool pixels);
}
