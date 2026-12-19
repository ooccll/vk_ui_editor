#include "node_query.h"
#include "ai_property_info.h"
#include "ai_edit_validation.h"
#include "editor_capabilities.h"
#include <set>

namespace prefab_ai::query {
namespace {
ordered_json ref(const inspector::EditDocument& doc, const reference::Scene& refs, int id) {
    return {{"id",id},{"token",refs.token(doc,id)}};
}
ordered_json referenceData(const reference::Node& n) {
    return {{"name",n.name},{"path",n.path},{"x",n.x},{"y",n.y},{"width",n.width},{"height",n.height},
        {"opacity",n.opacity},{"visible",n.visible},{"imageWidth",n.image?n.image->width:0},{"imageHeight",n.image?n.image->height:0}};
}
ordered_json declared(const Environment& env, int id) {
    auto it=env.references.nodes.find(id);
    return it==env.references.nodes.end() ? env.document.doc.arr[id] : referenceData(it->second);
}
std::string textValue(const ordered_json& o) {
    auto p=inspector::propertyFor(o,"string"); auto value=inspector::propertyValue(o,p);
    return value.is_string()?value.get<std::string>():std::string();
}
void index(const Environment& env, Cache& cache) {
    // Reconcile a copy: reads must not modify the temporary scene or its ordering.
    auto scene=env.references;scene.reconcile(env.document);
    auto fingerprint=ordered_json::array();
    for(const auto& p:scene.nodes)fingerprint.push_back({{"id",p.first},{"parent",p.second.parentId},
        {"parentToken",p.second.parentToken},{"data",referenceData(p.second)}});
    for(const auto& p:scene.orders) {auto ids=ordered_json::array();for(const auto& id:p.second)ids.push_back({id.id,id.token});fingerprint.push_back({{"parent",p.first},{"children",ids}});}
    const auto key=fingerprint.dump();
    if(cache.document==&env.document&&cache.documentId==env.document.identity()&&cache.revision==env.document.revision&&cache.references==key)return;
    cache.rows.clear();cache.document=&env.document;cache.documentId=env.document.identity();cache.revision=env.document.revision;cache.references=key;
    struct Pending {int id,parent;std::string parentPath;bool active;};
    std::vector<Pending> pending{{rootId(env.document.doc.arr),-1,"",true}};std::set<int> visited;
    while(!pending.empty()) {
        auto next=pending.back();pending.pop_back();const int id=next.id;
        if(!visited.insert(id).second)continue;
        const auto temporary=scene.nodes.find(id);const bool isRef=temporary!=scene.nodes.end();
        if(!isRef&&(!env.document.validObject(id)||!isNode(env.document.doc.arr[id])))continue;
        const auto o=isRef?referenceData(temporary->second):env.document.doc.arr[id];
        const auto name=isRef?temporary->second.name:o.value("_name","");
        const auto path=next.parentPath.empty()?name:next.parentPath+"/"+name;
        const bool active=next.active&&(isRef?temporary->second.visible:o.value("_active",true));
        auto row=ref(env.document,scene,id);row["name"]=name;row["path"]=path;
        row["type"]=isRef?"referenceImage":inspector::objectType(o);row["kind"]=isRef?"referenceImage":"prefab";
        row["parent"]=next.parent==-1?ordered_json():ref(env.document,scene,next.parent);
        row["parentName"]=next.parent==-1?ordered_json():scene.nodes.count(next.parent)?ordered_json(scene.nodes.at(next.parent).name):ordered_json(env.document.doc.arr[next.parent].value("_name",""));
        row["parentSourceObjectIndex"]=next.parent==-1?ordered_json():ordered_json(next.parent);
        row["activeInHierarchy"]=active;row["components"]=ordered_json::array();
        if(!isRef)for(int c:compIds(env.document.doc.arr,id))if(env.document.validObject(c)) {
            const auto& comp=env.document.doc.arr[c];auto summary=ref(env.document,scene,c);
            summary["type"]=inspector::objectType(comp);summary["sourceObjectIndex"]=c;summary["enabled"]=validation::enabled(comp);
            if(summary["type"]=="cc.Label"||summary["type"]=="cc.RichText")summary["string"]=textValue(comp);
            if(comp.contains("_spriteFrame")&&comp["_spriteFrame"].is_object())summary["spriteFrame"]={{"uuid",comp["_spriteFrame"].value("__uuid__","")}};
            row["components"].push_back(std::move(summary));
        }
        auto children=scene.children(env.document,id);row["children"]=children;cache.rows.push_back(std::move(row));
        for(auto it=children.rbegin();it!=children.rend();++it)pending.push_back({*it,id,path,active});
    }
}
ordered_json property(const Environment& env,int id,const std::string& key) {
    auto out=ordered_json{{"object",ref(env.document,env.references,id)},{"requestedKey",key},{"available",false}};
    const auto o=declared(env,id);
    if(id<0) {
        if(!o.contains(key)){out["reason"]="property_not_found";return out;}
        const auto& value=o[key];out["available"]=true;out["name"]=key;out["path"]="/"+propertyPointerKey(key);
        out["value"]=value;out["type"]=value.is_boolean()?"boolean":value.is_number()?"number":"string";out["readOnly"]=true;return out;
    }
    const auto p=env.document.describeProperty(id,key);bool found=key=="_name"||(isNode(o)?key=="_active":key=="_enabled");
    for(const auto& candidate:env.document.listProperties(id))if(candidate.key==p.key)found=true;
    if(!found){out["reason"]="property_not_found";return out;}
    out.update(propertyInfo(o,p));out["available"]=true;return out;
}
}
Request parse(const ordered_json& p) {
    validateCommandValue(p,schema());Request out;out.parameters=p;
    if(p.contains("spatial")){spatial::validate(p["spatial"]);out.needsLayout=true;}
    auto input=ordered_json::object();
    if(p.contains("select")&&(!p["select"].value("all",ordered_json::array()).empty()||!p["select"].value("any",ordered_json::array()).empty()))input["select"]=p["select"];
    std::string code,message;
    if(!pr::parseQueryRequest(input,out.filter,code,message))throw std::invalid_argument(message);
    for(const auto* conditions:{&out.filter.all,&out.filter.any})for(const auto& c:*conditions) {
        const bool scalar=c.field=="property"||c.field=="effectiveProperty"||c.field=="activeInHierarchy"||c.field=="sourceObjectIndex"||c.field=="parentSourceObjectIndex"||c.field=="id";
        if(scalar&&c.op!="exact"&&c.op!="exists")throw std::invalid_argument("标量条件只支持 exact/exists");
        if(c.hasValue&&scalar&&!c.value.is_string()&&!c.value.is_number()&&!c.value.is_boolean())throw std::invalid_argument("条件值必须是标量");
        if(c.field=="id"&&c.hasValue&&!c.value.is_number_integer())throw std::invalid_argument("节点 id 必须是整数");
        if(c.field=="effectiveProperty")out.needsLayout=out.effectiveFilter=true;
    }
    for(const auto& g:p.value("include",ordered_json::array())) {
        if(g=="layout")out.needsLayout=true;
        if(g=="layoutSources")out.needsLayout=out.needsSources=true;
        if(g=="bounds"||g=="textMetrics")out.needsLayout=true;
    }
    return out;
}
ordered_json run(const Request& req,const Environment& env,Cache& cache) {
    index(env,cache);
    int root=rootId(env.document.doc.arr);
    if(req.parameters.contains("root")) {
        const auto& r=req.parameters["root"];root=r["id"].get<int>();
        if(!r["token"].get<uint64_t>()||env.references.token(env.document,root)!=r["token"].get<uint64_t>())throw std::invalid_argument("树根引用已失效");
    }
    std::set<int> scope;bool found=false;
    for(const auto& row:cache.rows) {
        const int id=row["id"],parent=row["parent"].is_object()?row["parent"]["id"].get<int>():-1;
        if(id==root){found=true;scope.insert(id);}else if(scope.count(parent))scope.insert(id);
    }
    if(!found)throw std::invalid_argument("树根必须为目标视图中的有效节点");
    ordered_json result={{"ok",true},{"documentId",env.document.identity()},{"revision",env.document.revision},{"nodes",ordered_json::array()}};
    auto evidence=ordered_json{{"documentId",env.document.identity()},{"revision",env.document.revision},
        {"properties",ordered_json::array()},{"geometry",ordered_json::array()}};
    if(req.needsLayout){result["renderedRevision"]=env.renderedRevision;result["frameSerial"]=env.frameSerial;evidence["renderedRevision"]=env.renderedRevision;}
    std::set<std::string> include;for(const auto& g:req.parameters.value("include",ordered_json::array()))include.insert(g.get<std::string>());
    const size_t offset=req.parameters.value("offset",size_t(0)),limit=req.parameters.value("limit",size_t(50));size_t total=0;
    std::vector<const ordered_json*> candidates;
    std::map<int,std::vector<std::string>> matchReasons;
    for(const auto& row:cache.rows) {
        const int id=row["id"];if(!scope.count(id))continue;
        auto state=row;ordered_json geometry;
        if(req.effectiveFilter&&env.layout) {geometry=env.layout(id);for(auto it=geometry.begin();it!=geometry.end();++it)state[it.key()]=it.value();}
        const auto referenceRaw=id<0?declared(env,id):ordered_json();const auto& raw=id<0?referenceRaw:env.document.doc.arr[id];
        pr::QueryNodeView view;view.state=&state;view.sourceObjectIndex=id;view.document=&env.document.doc.arr;view.declaredNode=&raw;
        std::vector<std::string> reasons;
        if(req.filter.selectApplied&&!pr::matchNode(view,req.filter,reasons))continue;
        candidates.push_back(&row);matchReasons[id]=std::move(reasons);
    }
    std::vector<spatial::Match> matches;
    if(req.parameters.contains("spatial")) {
        const auto& params=req.parameters["spatial"];const auto& reference=params["reference"];
        if(reference.contains("node")) {
            const auto& r=reference["node"];const int id=r["id"];
            bool foundNode=false;for(const auto& row:cache.rows)if(row["id"]==id){foundNode=true;break;}
            if(!foundNode)throw spatial::Error("invalid_reference","参照必须为当前视图中的有效节点");
            if(env.references.token(env.document,id)!=r["token"].get<uint64_t>())throw spatial::Error("stale_object","参照节点令牌过期");
        }
        if(!env.spatialShape)throw spatial::Error("probe_unavailable","空间事实接口不可用");
        std::vector<ordered_json> refs;for(const auto* row:candidates)refs.push_back({{"id",(*row)["id"]},{"token",(*row)["token"]}});
        auto filtered=spatial::filter(params,refs,env.spatialShape);matches=std::move(filtered.matches);
        result["spatial"]=std::move(filtered.summary);result["complete"]=result["spatial"]["complete"];
        result["spatial"]["revision"]=env.document.revision;result["spatial"]["frameSerial"]=env.frameSerial;
    } else for(size_t i=0;i<candidates.size();++i)matches.push_back({i,0,ordered_json()});
    total=matches.size();
    auto page=[&](const char* limited){
        auto out=result;const size_t end=std::min(total,offset+out["nodes"].size());
        out["total"]=total;out["hasMore"]=end<total;out["nextOffset"]=end<total?ordered_json(end):ordered_json();
        out["returnedCount"]=out["nodes"].size();out["pageLimitedBy"]=limited;out["evidence"]=evidence;
        return out;
    };
    auto bytes=[&](const ordered_json& out){return env.measureResponse?env.measureResponse(out):formatResponse(out,req.parameters)["responseBytes"].get<size_t>();};
    if(bytes(page("none"))>responseBudget(req.parameters))return budgetError(req.parameters,result);
    const char* limited="none";
    for(size_t ordinal=offset;ordinal<matches.size();++ordinal) {
        if(result["nodes"].size()>=limit){limited="limit";break;}
        const auto& match=matches[ordinal];
        const size_t propertyCount=evidence["properties"].size(),geometryCount=evidence["geometry"].size();
        const auto& row=*candidates[match.index];const int id=row["id"];ordered_json geometry;
        const auto referenceRaw=id<0?declared(env,id):ordered_json();const auto& raw=id<0?referenceRaw:env.document.doc.arr[id];
        ordered_json node;for(const char* key:{"id","token","name","path","parent","type","kind"})node[key]=row[key];node["matchReasons"]=matchReasons[id];
        if(!match.facts.is_null())node["spatial"]=match.facts;
        if(include.count("layout")) {
            if(env.layout)geometry=env.layout(id);
            node["layout"]=geometry;
            node["layout"]["active"]=id<0?raw.value("visible",true):raw.value("_active",true);
            node["layout"]["activeInHierarchy"]=row["activeInHierarchy"];
            if(geometry.contains("geometryEvidence")){evidence["geometry"].push_back(geometry["geometryEvidence"]);node["layout"].erase("geometryEvidence");}
        }
        if(include.count("components")){node["components"]=row["components"];for(auto& c:node["components"]){c.erase("sourceObjectIndex");c.erase("string");c.erase("spriteFrame");}}
        if(include.count("text")) {node["text"]=ordered_json::array();for(const auto& c:row["components"])if(c.contains("string"))node["text"].push_back({{"object",{{"id",c["id"]},{"token",c["token"]}}},{"type",c["type"]},{"value",c["string"]}});}
        if(include.count("positionControl"))node["positionControl"]=id<0?ordered_json():validation::positionControl(env.document,id);
        if(include.count("layoutSources"))node["layoutSources"]=env.layoutSources?env.layoutSources(id):ordered_json{{"available",false},{"reason","source_capture_unavailable"}};
        if(include.count("bounds"))node["bounds"]=env.bounds?env.bounds(id):ordered_json{{"available",false},{"reason","probe_unavailable"}};
        if(include.count("textMetrics"))node["textMetrics"]=env.textMetrics?env.textMetrics(id):ordered_json{{"available",false},{"reason","probe_unavailable"}};
        if(include.count("resource")) {
            node["resource"]=ordered_json::array();
            if(id<0)node["resource"].push_back({{"kind","referenceImage"},{"assetPath",raw["path"]},{"available",bool(env.references.nodes.at(id).image)}});
            else for(const auto& c:row["components"]) {
                const int object=c["id"];const auto& data=env.document.doc.arr[object];
                auto visit=[&](auto&& self,const ordered_json& v,const std::string& path)->void {
                    if(v.is_object()&&v.contains("__uuid__")&&v["__uuid__"].is_string()) {
                        const auto uuid=v["__uuid__"].get<std::string>();auto r=env.resource?env.resource(uuid):ordered_json{{"available",false},{"reason","resolver_unavailable"}};
                        r["uuid"]=uuid;r["object"]={{"id",c["id"]},{"token",c["token"]}};r["propertyPath"]=path;node["resource"].push_back(std::move(r));
                    } else if(v.is_structured())for(auto it=v.begin();it!=v.end();++it)self(self,it.value(),path+"/"+propertyPointerKey(v.is_array()?std::to_string(it-v.begin()):it.key()));
                };visit(visit,data,"");
            }
        }
        if(req.parameters.contains("properties")) {
            node["properties"]=ordered_json::array();
            for(const auto& request:req.parameters["properties"]) {
                std::vector<int> targets;
                if(!request.contains("component"))targets.push_back(id);
                else for(const auto& c:row["components"])if(c["type"]==request["component"])targets.push_back(c["id"].get<int>());
                for(const auto& key:request["keys"]) {
                    if(targets.empty())node["properties"].push_back({{"component",request["component"]},{"requestedKey",key},{"available",false},{"reason","component_not_found"}});
                    for(int target:targets) {
                        auto p=property(env,target,key.get<std::string>());
                        if(p.value("available",false))evidence["properties"].push_back({{"id",target},{"token",env.references.token(env.document,target)},{"path",p["path"]}});
                        node["properties"].push_back(std::move(p));
                    }
                }
            }
        }
        if(compact(req.parameters))compactNode(node);
        result["nodes"].push_back(node);
        const char* provisional=ordinal+1==total?"none":result["nodes"].size()==limit?"limit":"maxResponseBytes";
        if(bytes(page(provisional))>responseBudget(req.parameters)) {
            result["nodes"].erase(result["nodes"].end()-1);
            while(evidence["properties"].size()>propertyCount)evidence["properties"].erase(evidence["properties"].end()-1);
            while(evidence["geometry"].size()>geometryCount)evidence["geometry"].erase(evidence["geometry"].end()-1);
            if(result["nodes"].empty())return budgetError(req.parameters,result,node);
            limited="maxResponseBytes";break;
        }
    }
    auto out=page(limited);
    out["responseBytes"]=bytes(out);
    // Full evidence stays internal until EditorCommands commits the returned page.
    return out;
}
}
