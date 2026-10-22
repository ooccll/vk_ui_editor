#include "node_query.h"
#include <iostream>
#include <set>
using J=ordered_json;
static int checks=0;
static void check(bool ok,const char* message){++checks;if(!ok)throw std::runtime_error(message);}
int main(){try {
    inspector::EditDocument doc;doc.createEmpty();reference::Scene refs;
    std::vector<int> ids;
    for(int i=0;i<60;++i){int id=doc.createNode(1).nodeId;ids.push_back(id);doc.set(id,"/_name","节点\""+std::to_string(i));}
    int widget=-1;doc.addComponent(ids[0],"cc.Widget",&widget);
    doc.doc.arr[widget]["_alignFlags"]=8;doc.doc.arr[widget]["_left"]=0.125;doc.doc.arr[widget]["_isAbsLeft"]=false;
    reference::Node r;r.id=-2;r.parentId=1;r.parentToken=doc.objectToken(1);r.width=33.5;r.height=20;r.name="参考";refs.nodes[r.id]=r;
    prefab_ai::query::Environment env{doc,refs};prefab_ai::query::Cache cache;size_t reads=0;
    env.renderedRevision=doc.revision;env.frameSerial=77;
    env.layout=[&](int id){++reads;return J{{"available",true},{"position",{{"x",1.125},{"y",-3.5},{"z",0}}},
        {"size",{{"width",32.125},{"height",10}}},{"contentSize",{{"width",32.125},{"height",10}}},
        {"scale",{{"x",1.5},{"y",0.5}}},{"rotation",{{"x",0},{"y",0},{"z",0},{"w",1}}},
        {"anchorPoint",{{"x",0.25},{"y",0.5}}},{"bounds",{{"left",10.25},{"top",20.5},{"width",48.1875},{"height",5}}},
        {"world",{{"matrix",std::vector<double>(16,1.23456789)}}},{"coordinateSpace",{{"position","parent-local-y-up"},{"bounds","canvas-top-left-y-down"}}},
        {"geometryEvidence",{{"id",id},{"token",refs.token(doc,id)},{"position",{{"x",1.125}}},{"size",{{"width",32.125}}},{"worldBounds",{{"left",10.25}}}}}};};
    auto run=[&](const J& p){return prefab_ai::query::run(prefab_ai::query::parse(p),env,cache);};
    J base={{"select",{{"all",J::array({{{"field","id"},{"op","exact"},{"value",ids[0]}}})}}},
        {"include",{"layout","positionControl"}},{"properties",J::array({{{"component","cc.Widget"},{"keys",{"left","isAbsLeft","alignMode","missing"}}}})}};
    auto full=run(base);auto p=base;p["detail"]="compact";auto compact=run(p);
    check(full.value("ok",false)&&compact.value("ok",false),"valid projections");
    const auto& f=full["nodes"][0];const auto& c=compact["nodes"][0];
    for(const char* key:{"position","size","scale","rotation","anchorPoint","bounds","coordinateSpace"})check(c["layout"][key]==f["layout"][key],"geometry precision retained");
    check(f["layout"].contains("world")&&!c["layout"].contains("world"),"world matrix opt-in full");
    const auto& ctrl=c["positionControl"]["x"]["controllers"][0];
    check(ctrl["parameters"][0]["unit"]=="percentRatio"&&ctrl["parameters"][0]["value"]==0.125,"percentage controller is exact");
    check(ctrl["parameters"][0]["unitProperty"]["value"]==false&&!ctrl.contains("hint"),"unit editor path retained, hint omitted");
    for(size_t i=0;i<c["properties"].size();++i)for(auto it=c["properties"][i].begin();it!=c["properties"][i].end();++it)
        check(it.value()==f["properties"][i][it.key()],"property value, type, constraints and reasons unchanged");
    auto wire=prefab_ai::query::formatResponse(compact,p);
    check(!wire["evidence"].contains("geometry")&&wire["evidence"]["geometryCount"]==1,"wire summaries, internal evidence retained");
    check(compact["evidence"]["geometry"].size()==1,"internal geometry evidence");
    p={{"detail","compact"},{"include",{"layout"}},{"maxResponseBytes",4096},{"limit",200}};
    std::set<int> visited;size_t offset=0,pages=0;
    do {
        p["offset"]=offset;reads=0;auto raw=run(p);check(raw.value("ok",false),"page succeeds");
        wire=prefab_ai::query::formatResponse(raw,p);check(wire["responseBytes"]==prefab_ai::query::responseBytes(wire),"exact escaped MCP bytes");
        check(wire["responseBytes"].get<size_t>()<=4096,"budget enforced");
        check(reads<=wire["nodes"].size()+1,"at most one extra projected candidate");
        for(const auto& n:wire["nodes"])check(visited.insert(n["id"].get<int>()).second,"no duplicate nodes");
        check(raw["evidence"]["geometry"].size()==wire["nodes"].size(),"excluded row not in evidence");++pages;
        if(!wire["hasMore"].get<bool>())break;
        check(wire["nextOffset"].get<size_t>()>offset,"page advances");offset=wire["nextOffset"];
    }while(pages<100);
    check(visited.size()==62&&pages>1,"all nodes and reference paged without loss");
    doc.set(ids[0],"/_name",std::string(1400,'"'));
    J boundary={{"select",base["select"]},{"maxResponseBytes",65536}};
    auto exact=run(boundary);auto exactWire=prefab_ai::query::formatResponse(exact,boundary);
    const size_t exactSize=exactWire["responseBytes"];
    check(exactSize>4096&&exactSize<65536,"escaped boundary fixture size");
    boundary["maxResponseBytes"]=exactSize;
    check(run(boundary).value("ok",false),"exact response-byte boundary fits");
    boundary["maxResponseBytes"]=exactSize-1;
    check(!run(boundary).value("ok",true),"one byte below required size fails, never truncates");
    env.layout=[&](int){++reads;return J{{"available",true},{"bounds",{{"reason",std::string(5000,'x')}}}};};
    auto tooBig=run(p);check(!tooBig.value("ok",true)&&tooBig["error"]["details"]["reason"]=="single_node","oversized item explicit error");
    check(!tooBig.contains("evidence")&&!tooBig.contains("nodes")&&!tooBig.contains("nextOffset"),"error grants no evidence and no cursor");
    env.measureResponse=[](const J&){return size_t(70000);};
    tooBig=run(J::object());check(tooBig["error"]["details"]["reason"]=="fixed_metadata","metadata budget checked before projection");
    for(const J& invalid:{J{{"detail","tiny"}},J{{"maxResponseBytes",4095}},J{{"maxResponseBytes",65537}}}) {
        bool rejected=false;try{prefab_ai::query::parse(invalid);}catch(...){rejected=true;}check(rejected,"schema rejects invalid response options");
    }
    std::cout<<"Query budget: "<<checks<<" checks passed\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAIL after "<<checks<<": "<<e.what()<<"\n";return 1;}}
