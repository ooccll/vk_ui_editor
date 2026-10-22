#pragma once
#include "prefab_edit.h"
#include <algorithm>

namespace prefab_ai::query {
inline bool compact(const ordered_json& p) {return p.value("detail",std::string("full"))=="compact";}
inline size_t responseBudget(const ordered_json& p) {return p.value("maxResponseBytes",size_t(16384));}
inline size_t responseBytes(const ordered_json& r) {
    // Exactly the text-only MCP result produced by aiToolResponse, including the
    // escaped JSON text and content/isError wrapper, not just nodes[].
    return ordered_json{{"content",ordered_json::array({{{"type","text"},{"text",r.dump()}}})},
                        {"isError",!r.value("ok",false)}}.dump().size();
}
inline void measureResponse(ordered_json& r) {
    r["responseBytes"]=0;
    for(int i=0;i<8;++i){const auto bytes=responseBytes(r);if(r["responseBytes"]==bytes)return;r["responseBytes"]=bytes;}
}
inline ordered_json compactVerification(const ordered_json& source) {
    // Idempotent on receipts. Full details remain available through get_context.
    if(source.value("detailsOmitted",false))return source;
    auto counts=ordered_json::object();size_t pending=0;
    for(const auto& doc:source.value("documents",ordered_json::array()))
        for(const auto& need:doc.value("pending",ordered_json::array())) {
            const auto kind=need.value("kind",std::string("unknown"));counts[kind]=counts.value(kind,size_t(0))+1;++pending;
        }
    const auto review=source.value("referenceReview",ordered_json::object());size_t groups=0;
    for(const auto& g:review.value("groups",ordered_json::array()))if(!g.value("complete",false))++groups;
    return {{"required",source.value("required",false)},{"status",source.value("status",std::string("notNeeded"))},
        {"pendingCount",pending},{"pendingCounts",counts},{"detailsOmitted",true},{"detailsTool","prefab_get_context"},
        {"referenceReview",{{"required",review.value("required",false)},{"pendingGroupCount",groups},
            {"pendingRegistrationCount",review.value("pendingRegistrations",ordered_json::array()).size()}}}};
}
inline void compactNode(ordered_json& node) {
    if(node.contains("layout")) {
        auto& layout=node["layout"];
        for(const char* key:{"world","contentSize","color","opacity","eulerAngles"})layout.erase(key);
    }
    if(node.contains("positionControl")&&node["positionControl"].is_object()) {
        auto& control=node["positionControl"];
        for(const char* key:{"path","note","sizeNote","ancestorInfluences"})control.erase(key);
        for(const char* axis:{"x","y","width","height"})if(control.contains(axis))
            for(auto& item:control[axis]["controllers"]) {item.erase("hint");item.erase("path");}
    }
    if(node.contains("properties"))for(auto& p:node["properties"])
        for(const char* key:{"name","label","tooltip"})p.erase(key);
}
inline ordered_json formatResponse(ordered_json r,const ordered_json& p) {
    if(compact(p)) {
        if(r.contains("evidence")) {
            auto& e=r["evidence"];
            if(e.contains("properties")){e["propertyCount"]=e["properties"].size();e.erase("properties");}
            if(e.contains("geometry")){e["geometryCount"]=e["geometry"].size();e.erase("geometry");}
            e["detailsOmitted"]=true;
        }
        if(r.contains("verification"))r["verification"]=compactVerification(r["verification"]);
    }
    measureResponse(r);return r;
}
inline ordered_json budgetError(const ordered_json& p,const ordered_json& page,const ordered_json& node=ordered_json()) {
    auto fields=ordered_json::array();
    if(node.is_object()) {
        std::vector<std::pair<size_t,std::string>> sizes;
        for(auto it=node.begin();it!=node.end();++it)sizes.emplace_back(it.value().dump().size(),it.key());
        std::sort(sizes.rbegin(),sizes.rend());
        for(size_t i=0;i<std::min(size_t(5),sizes.size());++i)fields.push_back({{"field",sizes[i].second},{"bytes",sizes[i].first}});
    }
    ordered_json details={{"budget",responseBudget(p)},{"offset",p.value("offset",size_t(0))},
        {"reason",node.is_null()?"fixed_metadata":"single_node"},{"largestFields",fields},
        {"hint","缩小 include/properties，使用 detail=compact，或显式提高 maxResponseBytes（最多65536）。本次未返回节点、未推进分页或验收。"}};
    if(node.is_object())details["object"]={{"id",node["id"]},{"token",node["token"]}};
    return {{"ok",false},{"revision",page.value("revision",uint64_t(0))},
        {"error",{{"code","query_response_too_large"},{"message","完整查询项或固定元数据超过响应预算"},{"details",details}}}};
}
}
