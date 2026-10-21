#include "node_query.h"
#include "ai_edit_validation.h"
#include <iostream>
#include <stdexcept>

namespace {
int checks=0;
void check(bool value,const std::string& message){++checks;if(!value)throw std::runtime_error(message);}
ordered_json condition(const char* field,const char* op,ordered_json value){return {{"field",field},{"op",op},{"value",value}};}
}
int main(){try {
    inspector::EditDocument doc;doc.createEmpty();
    const int a=doc.createNode(1).nodeId,b=doc.createNode(1).nodeId,c=doc.createNode(a).nodeId;
    doc.set(a,"/_name","领取");doc.set(b,"/_name","领取");doc.set(c,"/_name","图标");
    int label=-1,label2=-1;check(doc.addComponent(a,"cc.Label",&label).empty(),"Label");
    // A legal serialized duplicate type must be returned independently, not collapsed.
    label2=int(doc.doc.arr.size());auto second=doc.doc.arr[label];doc.doc.arr.push_back(second);doc.doc.arr[a]["_components"].push_back({{"__id__",label2}});
    doc.doc.arr[label]["_string"]="领取奖励";doc.doc.arr[label2]["_string"]="另一文案";
    const int custom=int(doc.doc.arr.size());doc.doc.arr.push_back({{"__type__","Project.Custom"},{"node",{{"__id__",c}}},{"value",17},{"asset",{{"__uuid__","query-asset"}}}});
    doc.doc.arr[c]["_components"].push_back({{"__id__",custom}});doc.doc.arr[b]["_active"]=false;doc.set(1,"/_name","Root");
    reference::Scene scene;reference::Node image;image.id=-2;image.name="参考图";image.parentId=a;image.parentToken=doc.objectToken(a);image.path="reference.png";image.width=120;image.height=80;
    scene.nodes[-2]=image;
    prefab_ai::query::Environment env{doc,scene};prefab_ai::query::Cache cache;int layouts=0;
    env.layout=[&](int id){++layouts;return ordered_json{{"position",{{"x",id},{"y",0},{"z",0}}},{"contentSize",{{"width",120},{"height",80}}}};};
    auto query=[&](ordered_json p){return prefab_ai::query::run(prefab_ai::query::parse(p),env,cache);};
    const auto original=doc.doc.arr;const auto revision=doc.revision;const auto orders=scene.orders;
    auto r=query(ordered_json::object());check(r["total"]==5&&r["nodes"].size()==5,"all nodes including reference preorder");
    check(r["nodes"][1]["id"]==a&&r["nodes"][2]["id"]==c&&r["nodes"][3]["id"]==-2&&r["nodes"][4]["id"]==b,"stable preorder");
    check(layouts==0&&!r.contains("frameSerial")&&!r["nodes"][1].contains("components"),"identity queries are cheap and projected");
    r=query({{"select",{{"all",{condition("name","exact","领取"),condition("componentType","exact","cc.Label")}},
        {"any",{condition("text","contains","奖励"),condition("kind","exact","referenceImage")}}}},
        {"properties",{{{"component","cc.Label"},{"keys",{"fontSize","missing"}}}}}});
    check(r["total"]==1&&r["nodes"][0]["id"]==a,"AND with OR, Chinese text and component filters");
    const auto props=r["nodes"][0]["properties"];check(props.size()==4&&props[0]["available"]&&props[0]["path"]=="/_fontSize"&&props[0]["object"]["id"]==label,"aliases and duplicate component property targets");
    check(!props[2]["available"]&&props[2]["reason"]=="property_not_found","missing property reported");
    r=query({{"select",{{"all",{condition("componentType","exact","Project.Custom")}}}},{"include",{"components"}},
        {"properties",{{{"component","Project.Custom"},{"keys",{"value"}}},{{"component","cc.Sprite"},{"keys",{"type"}}}}}});
    check(r["total"]==1&&r["nodes"][0]["components"][0]["id"]==custom,"unmodeled custom component preserved");
    check(r["nodes"][0]["properties"][0]["value"]==17&&r["nodes"][0]["properties"][1]["reason"]=="component_not_found","custom and missing component properties");
    env.resource=[](const std::string&){return ordered_json{{"available",true},{"assetPath","asset.png"}};};
    r=query({{"select",{{"all",{condition("id","exact",c)}}}},{"include",{"resource"}}});
    check(r["nodes"][0]["resource"][0]["uuid"]=="query-asset"&&r["nodes"][0]["resource"][0]["propertyPath"]=="/asset"&&r["nodes"][0]["resource"][0]["assetPath"]=="asset.png","resource paths distinguish property pointers from asset files");
    r=query({{"root",{{"id",a},{"token",doc.objectToken(a)}}},{"offset",1},{"limit",1}});
    check(r["total"]==3&&r["nodes"][0]["id"]==c&&r["hasMore"]&&r["nextOffset"]==2,"subtree pagination");
    r=query({{"offset",50}});check(r["nodes"].empty()&&!r["hasMore"].get<bool>()&&r["nextOffset"].is_null(),"offset after end");
    r=query({{"select",{{"all",{condition("activeInHierarchy","exact",false)}}}}});check(r["total"]==1&&r["nodes"][0]["id"]==b,"static activation");
    auto p=condition("property","exact",17);p["component"]="Project.Custom";p["key"]="value";
    r=query({{"select",{{"all",{p}}}}});check(r["total"]==1&&r["nodes"][0]["id"]==c,"declared custom property matcher");
    r=query({{"select",{{"all",{condition("kind","exact","referenceImage")}}}},{"properties",{{{"keys",{"width"}}}}}});
    check(r["nodes"][0]["properties"][0]["readOnly"]&&r["nodes"][0]["properties"][0]["value"]==120,"reference metadata stays read-only");
    p=condition("property","exact",120);p["component"]="cc.Node";p["key"]="width";
    r=query({{"select",{{"all",{p}}}}});check(r["total"]==0,"declared node filters do not treat reference metadata as a cc.Node");
    r=query({{"include",{"layout"}},{"limit",1}});check(layouts==1&&r["nodes"][0]["layout"]["contentSize"]["width"]==120,"layout facts computed after pagination");
    int boundsCalls=0,textCalls=0;
    env.bounds=[&](int id){++boundsCalls;return ordered_json{{"target",id}};};
    env.textMetrics=[&](int id){++textCalls;return ordered_json{{"target",id}};};
    r=query({{"include",{"bounds","textMetrics"}},{"bounds",{{"kinds",{"textInk"}},{"clips",{"clipped"}}}},{"offset",2},{"limit",1}});
    check(boundsCalls==1&&textCalls==1&&r["nodes"][0]["bounds"]["target"]==c,"pixel facts are computed only after pagination");
    check(r["nodes"][0]["textMetrics"]["target"]==c&&r["evidence"]["geometry"].empty()&&r["evidence"]["properties"].empty(),"pixel and text facts do not substitute verification evidence");
    r=query({{"include",{"text"}},{"limit",1}});check(boundsCalls==1&&textCalls==1,"declared text does not invoke pixel callbacks");
    check(prefab_ai::query::parse({{"include",{"bounds"}}}).needsLayout&&prefab_ai::query::parse({{"include",{"textMetrics"}}}).needsLayout,"pixel facts require the current preview");
    for(const auto& option:ordered_json::array({ordered_json{{"kinds",{"unknown"}}},ordered_json{{"clips",{"wrong"}}}})) {
        bool rejected=false;try{query({{"include",{"bounds"}},{"bounds",option}});}catch(const std::exception&){rejected=true;}
        check(rejected,"unknown probe modes rejected");
    }
    env.spatialShape=[&](int id,const ordered_json&,bool){prefab_ai::spatial::Shape s;s.available=true;s.bounds=prefab_ai::rectangle(id*10,0,id*10+5,5);return s;};
    ordered_json spatial={{"reference",{{"rect",{{"left",0},{"top",0},{"width",1000},{"height",10}}}}},{"relations",{"inside"}},{"orderBy","distance"}};
    r=query({{"spatial",spatial},{"offset",1},{"limit",1},{"include",{"layout"}}});
    check(r["total"]==4&&r["nodes"][0]["id"]==a&&r["hasMore"]&&r["nextOffset"]==2,"spatial filtering precedes stable sorting and pagination");
    check(r["complete"]==true&&r["nodes"][0].contains("spatial")&&!r["nodes"][0]["layout"].empty(),"spatial facts coexist with projected layout");
    spatial["reference"]={{"node",{{"id",1},{"token",doc.objectToken(1)}}}};spatial["relations"]={"outside"};
    r=query({{"root",{{"id",a},{"token",doc.objectToken(a)}}},{"spatial",spatial}});
    check(r["total"]==3&&r["spatial"]["candidateCount"]==3,"reference outside candidate subtree allowed");
    spatial["reference"]["node"]["token"]=999999;bool stale=false;try{query({{"spatial",spatial}});}catch(const prefab_ai::spatial::Error& e){stale=e.code=="stale_object";}
    check(stale,"spatial reference token validation");
    p=condition("effectiveProperty","exact",120);p["key"]="contentSize.width";
    r=query({{"select",{{"all",{p}}}},{"limit",2}});check(r["total"]==5&&!r["nodes"][0].contains("layout"),"effective matching does not imply layout projection");
    scene.nodes[-2].name="新参考图";r=query({{"select",{{"all",{condition("name","exact","新参考图")}}}}});check(r["total"]==1,"reference changes invalidate index without document edits");
    check(doc.doc.arr==original&&doc.revision==revision&&scene.orders.size()==orders.size(),"queries preserve memory, history version and reference ordering");
    for(auto p:ordered_json::array({ordered_json{{"include",{"unknown"}}},ordered_json{{"limit",201}},ordered_json{{"offset",-1}},ordered_json{{"unknown",true}},
        ordered_json{{"select",{{"all",{condition("id","contains",a)}}}}},ordered_json{{"select",{{"all",{condition("name","regex",".*")}}}}}})) {
        bool rejected=false;try{query(p);}catch(const std::exception&){rejected=true;}check(rejected,"invalid parameter rejected");
    }
    // An out-of-band revision change must discard previously read property paths.
    auto d=std::make_shared<inspector::EditDocument>();d->createEmpty();const int target=d->createNode(1).nodeId;
    const auto before=d->previewSnapshot();d->set(target,"/_name","Changed");d->set(target,"/_opacity",200);
    prefab_ai::validation::Verification verification;
    auto changes=ordered_json::array();for(const char* path:{"/_name","/_opacity"})changes.push_back({{"id",target},{"nodeId",target},{"kind","property"},{"type","cc.Node"},{"property",path}});
    verification.changed(d,*before,changes);
    auto observe=[&](const char* path) {
        const auto token=d->objectToken(target);
        ordered_json evidence={{"documentId",d->identity()},{"revision",d->revision},{"renderedRevision",d->revision},
            {"properties",{{{"id",target},{"token",token},{"path",path}}}},
            {"geometry",{{{"id",target},{"token",token},{"position",ordered_json::object()},{"size",ordered_json::object()},{"worldBounds",ordered_json::object()}}}}};
        verification.observed(*d,"node.query",ordered_json::object(),{{"ok",true},{"evidence",evidence}});
    };
    observe("/_name");check(verification.status().value("required",false),"partial property coverage remains pending");
    d->set(target,"/_name","New revision");observe("/_opacity");
    check(verification.status().value("required",false),"old revision property coverage is discarded");
    observe("/_name");check(!verification.status().value("required",true),"fresh complete coverage satisfies properties and geometry");
    std::cout<<"Node query: "<<checks<<" checks passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}}
