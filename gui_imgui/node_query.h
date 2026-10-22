#pragma once
#include "prefab_edit.h"
#include "query_request.h"
#include "reference_scene.h"
#include "spatial_query.h"
#include "query_response.h"
#include <functional>

namespace prefab_ai::query {
inline ordered_json schema() {
    auto object = [](ordered_json fields, ordered_json required = ordered_json::array()) -> ordered_json {
        return {{"type","object"},{"properties",fields},{"required",required},{"additionalProperties",false}};
    };
    const ordered_json text={{"type","string"}}, integer={{"type","integer"}};
    auto ref=object({{"id",{{"type","integer"},{"minimum",-2147483648LL},{"maximum",2147483647}}},
        {"token",{{"type","integer"},{"minimum",1}}}}, {"id","token"});
    auto condition=object({{"field",{{"type","string"},{"enum",{"name","path","parentName","componentType","text","spriteFrameUuid","property","effectiveProperty","activeInHierarchy","id","kind","sourceObjectIndex","parentSourceObjectIndex"}}}},
        {"op",{{"type","string"},{"enum",{"exact","contains","prefix","suffix","exists"}}}},
        {"value",{{"type",{"string","number","boolean","null"}}}},{"component",text},{"key",text}}, {"field","op"});
    auto conditions=ordered_json{{"type","array"},{"items",condition},{"maxItems",128}};
    return object({{"root",ref},{"select",object({{"all",conditions},{"any",conditions}})},{"spatial",spatial::schema(ref)},
        {"include",{{"type","array"},{"maxItems",8},{"items",{{"type","string"},{"enum",{"layout","components","text","resource","positionControl","layoutSources","bounds","textMetrics"}}}}}},
        {"bounds",object({
            {"kinds",{{"type","array"},{"minItems",1},{"maxItems",5},{"items",{{"type","string"},{"enum",{"control","image","textInk","textVisual","visual"}}}}}},
            {"clips",{{"type","array"},{"minItems",1},{"maxItems",2},{"items",{{"type","string"},{"enum",{"unclipped","clipped"}}}}}}})},
        {"properties",{{"type","array"},{"maxItems",64},{"items",object({{"component",text},
            {"keys",{{"type","array"},{"minItems",1},{"maxItems",64},{"items",text}}}}, {"keys"})}}},
        {"detail",{{"type","string"},{"enum",{"full","compact"}},{"default","full"}}},
        {"maxResponseBytes",{{"type","integer"},{"minimum",4096},{"maximum",65536},{"default",16384}}},
        {"offset",{{"type","integer"},{"minimum",0},{"maximum",2147483647}}},
        {"limit",{{"type","integer"},{"minimum",1},{"maximum",200}}}});
}
struct Request {
    pr::QueryRequest filter;
    ordered_json parameters;
    bool needsLayout = false, effectiveFilter = false, needsSources = false;
};
Request parse(const ordered_json& parameters);
struct Cache {
    const inspector::EditDocument* document = nullptr;
    uint64_t revision = 0;
    std::string documentId, references;
    std::vector<ordered_json> rows;
};
struct Environment {
    const inspector::EditDocument& document;
    const reference::Scene& references;
    // Geometry comes from the host's latest in-memory preview, never a disk Prefab.
    std::function<ordered_json(int)> layout;
    std::function<ordered_json(const std::string&)> resource;
    std::function<ordered_json(int)> layoutSources;
    std::function<ordered_json(int)> bounds, textMetrics;
    spatial::ShapeReader spatialShape;
    uint64_t renderedRevision = 0, frameSerial = 0;
    // Pure host callback: includes final command metadata and prospective
    // verification without committing observations for a tentative page.
    std::function<size_t(const ordered_json&)> measureResponse;
};
ordered_json run(const Request& request, const Environment& environment, Cache& cache);
}
