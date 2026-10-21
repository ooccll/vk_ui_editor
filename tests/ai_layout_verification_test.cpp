#include "editor_commands.h"
#include <cstdio>
#include <stdexcept>
using prefab_ai::EditorCommands;
namespace {
int checks=0,sequence=0;
void check(bool b,const std::string& m){++checks;if(!b)throw std::runtime_error(m);}
void ok(const ordered_json& r){check(r.value("ok",false),r.dump());}
void error(const ordered_json& r,const char* code){check(!r.value("ok",true)&&r["error"]["code"]==code,r.dump());}
ordered_json ref(const inspector::EditDocument& d,int id){return {{"id",id},{"token",d.objectToken(id)}};}
ordered_json set(const inspector::EditDocument& d,int id,const char* path,ordered_json value){return {{"op","set_property"},{"object",ref(d,id)},{"path",path},{"value",value}};}
ordered_json apply(EditorCommands& c,const std::shared_ptr<inspector::EditDocument>& d,ordered_json ops,bool finish=false){return c.call("prefab_apply_operations",{{"documentId",d->identity()},{"expectedRevision",d->revision},{"requestId","batch-"+std::to_string(++sequence)},{"operations",ops},{"finishEditing",finish}});}
ordered_json finish(EditorCommands& c,const inspector::EditDocument& d){return c.call("prefab_finish_editing",{{"documentId",d.identity()},{"expectedRevision",d.revision}});}
void properties(EditorCommands& c,const inspector::EditDocument& d,int id){ok(c.call("prefab_get_properties",{{"documentId",d.identity()},{"object",ref(d,id)}}));}
void geometry(EditorCommands& c,const inspector::EditDocument& d,int id,bool stale=false){
    c.inspectNodeVisual=[&d,id,stale](const ordered_json&){return ordered_json{{"evidence",{{"documentId",d.identity()},{"revision",d.revision},{"renderedRevision",stale?d.revision-1:d.revision},
        {"geometry",ordered_json::array({{{"id",id},{"token",d.objectToken(id)},{"position",{{"x",11},{"y",22}}},{"size",{{"width",30},{"height",40}}},{"worldBounds",{{"left",11},{"bottom",22},{"width",30},{"height",40}}}}})}}}};};
    ok(c.call("prefab_inspect_node_visual",{{"documentId",d.identity()},{"object",ref(d,id)},{"includeImage",false}}));
}
void layoutChecks(){
    auto d=std::make_shared<inspector::EditDocument>();d->createEmpty();
    const int child=d->createNode(1).nodeId,other=d->createNode(1).nodeId;
    int layout=-1,label=-1;ok({{"ok",d->addComponent(1,"cc.Layout",&layout).empty()}});
    check(d->addComponent(child,"cc.Label",&label).empty(),"add Label");
    d->doc.arr[layout]["_N$layoutType"]=1;
    EditorCommands c;c.bind(d,{child},"project");
    auto p=c.call("prefab_get_properties",{{"object",ref(*d,label)}});ok(p);
    check(!p["positionControl"]["x"]["directEditable"].get<bool>()&&p["positionControl"]["y"]["directEditable"].get<bool>(),"querying Label reveals horizontal Layout on its owning node");
    check(p["positionControl"]["x"]["controllers"][0]["object"]==ref(*d,layout),"controller has stable reference");
    auto ctx=c.call("prefab_get_context",ordered_json::object());ok(ctx);check(ctx["selectedNodes"][0].contains("positionControl"),"initial selected context includes layout source");
    const auto original=d->doc.arr;const auto rev=d->revision;const auto history=c.changes();const auto undo=d->canUndo(),redo=d->canRedo();
    auto rejected=apply(c,d,{set(*d,other,"/_name","must roll back"),set(*d,child,"/@position/x",42)});
    error(rejected,"position_controlled");check(rejected["error"]["details"]["x"].contains("controllers"),"failure explains correct parameter entry points");
    check(d->doc.arr==original&&d->revision==rev&&c.changes()==history&&d->canUndo()==undo&&d->canRedo()==redo,"controlled coordinate failure is atomic");
    ok(apply(c,d,{set(*d,child,"/@position/y",15)}));check(d->doc.arr[child]["_trs"]["array"][1]==15,"horizontal Layout leaves Y editable");
    check(d->undo()&&d->doc.arr==original&&d->redo(),"legal position change supports undo/redo");
    d->doc.arr[layout]["_N$layoutType"]=2;
    error(apply(c,d,{set(*d,child,"/@position/y",40)}),"position_controlled");ok(apply(c,d,{set(*d,child,"/@position/x",40)}));
    d->doc.arr[layout]["_N$layoutType"]=3;
    auto alias=set(*d,child,"/@position/x",80);alias["op"]="setProperty";error(apply(c,d,{alias}),"position_controlled");
    error(apply(c,d,{set(*d,child,"/@position",{{"x",80},{"y",90},{"z",0}})}),"position_controlled");
    d->doc.arr[child]["_active"]=false;error(apply(c,d,{set(*d,child,"/@position/x",80)}),"position_controlled");
    d->doc.arr[layout]["_enabled"]=false;ok(apply(c,d,{set(*d,child,"/@position/x",80)}));
    d->doc.arr[layout]["_enabled"]=true;d->doc.arr[layout]["_N$layoutType"]=0;ok(apply(c,d,{set(*d,child,"/@position/x",81)}));
    d->doc.arr[layout].erase("_N$layoutType");d->doc.arr[layout]["_layoutType"]=1;
    error(apply(c,d,{set(*d,child,"/@position/x",90)}),"position_controlled");
    d->doc.arr[child]["_active"]=true;
    ordered_json make={{"op","create_node"},{"parent",ref(*d,1)},{"alias","wrapper"},{"name","WidgetLayoutItem"}};
    auto reparent=ordered_json{{"op","move_node"},{"node",ref(*d,child)},{"target",{{"alias","wrapper"}}},{"placement","child"}};
    // Validate against final hierarchy, even when the coordinate operation came first.
    ok(apply(c,d,{set(*d,child,"/@position/x",90),make,reparent}));
    const auto control=prefab_ai::validation::positionControl(*d,child);
    check(control["x"]["directEditable"].get<bool>()&&!control["ancestorInfluences"].empty(),"new container isolates local offset from ancestor Layout");
    const int wrapper=parentNodeId(d->doc.arr,child);check(d->objectToken(child)==p["positionControl"]["node"]["token"],"wrapping preserves original object identity");
    ordered_json newPosition={{"op","set_property"},{"object",{{"alias","new"}}},{"path","/@position/x"},{"value",5}};
    error(apply(c,d,{{{"op","create_node"},{"parent",ref(*d,1)},{"alias","new"}},newPosition}),"position_controlled");
    int widget=-1;check(d->addComponent(child,"cc.Widget",&widget).empty(),"add Widget");
    d->doc.arr[widget]["_alignFlags"]=8;d->doc.arr[widget]["_isAbsLeft"]=false;d->doc.arr[widget]["_left"]=0.2;
    p=c.call("prefab_get_properties",{{"object",ref(*d,label)}});ok(p);
    check(p["positionControl"]["x"]["controllers"][0]["parameters"][0]["unit"]=="percentRatio","Widget percentage unit retained");
    error(apply(c,d,{set(*d,child,"/@position/x",91)}),"position_controlled");
    ok(apply(c,d,{set(*d,widget,"/_left",0.3)}));
    ok(apply(c,d,{set(*d,child,"/@position/y",16)}));
    d->doc.arr[widget]["_target"]={{"__id__",1}};
    p=c.call("prefab_get_properties",{{"object",ref(*d,child)}});ok(p);check(p["positionControl"]["x"]["controllers"][0]["target"]["value"]["__id__"]==1,"Widget ancestor target is disclosed");
    d->doc.arr[wrapper]["_components"].push_back({{"__id__",layout}}); // shared reference does not change serialized ownership
    check(prefab_ai::validation::positionControl(*d,child)["y"]["directEditable"].get<bool>(),"shared component reference does not misidentify its owner");
    d->doc.arr[wrapper]["_components"].erase(d->doc.arr[wrapper]["_components"].end()-1);
    int ownLayout=-1;check(d->addComponent(wrapper,"cc.Layout",&ownLayout).empty(),"own Layout on wrapper");
    d->doc.arr[ownLayout]["_N$layoutType"]=2;
    auto both=prefab_ai::validation::positionControl(*d,child);
    check(!both["x"]["directEditable"].get<bool>()&&!both["y"]["directEditable"].get<bool>(),"Widget and vertical Layout control separate axes");
    error(apply(c,d,{set(*d,child,"/@position/y",99)}),"position_controlled");
    d->doc.arr[ownLayout]["_N$layoutType"]=3;
    check(prefab_ai::validation::positionControl(*d,child)["x"]["controllers"].size()==2,"same-axis Widget and Layout are both disclosed");
    const auto retired=d->objectToken(child);
    auto replaced=apply(c,d,{set(*d,child,"/@position/x",101),{{"op","delete_node"},{"node",ref(*d,child)}},
        {{"op","create_node"},{"parent",ref(*d,1)},{"alias","replacement"}}});
    ok(replaced);
    check(replaced["aliases"]["replacement"]["token"]!=retired,"retired position writes cannot be applied to a replacement object reusing its id");


}
void verificationChecks(){
    auto d=std::make_shared<inspector::EditDocument>();d->createEmpty();const int child=d->createNode(1).nodeId;
    EditorCommands c;c.bind(d,{child},"project");properties(c,*d,child);
    auto r=apply(c,d,{set(*d,child,"/_name","Changed")},true);ok(r);
    check(!r["editingFinished"].get<bool>()&&r["verification"]["required"].get<bool>(),"finish flag commits but cannot bypass verification");error(finish(c,*d),"verification_required");
    properties(c,*d,1);error(finish(c,*d),"verification_required");properties(c,*d,child);check(!c.verificationStatus().value("required",true),"only relevant fresh property read counts");
    ok(apply(c,d,{set(*d,child,"/@position/x",18)}));properties(c,*d,child);
    geometry(c,*d,child,true);error(finish(c,*d),"verification_required");
    geometry(c,*d,1);error(finish(c,*d),"verification_required");
    geometry(c,*d,child);check(!c.verificationStatus().value("required",true),"current target geometry counts");
    ok(apply(c,d,{set(*d,child,"/_name","Changed again")}));error(finish(c,*d),"verification_required");
    properties(c,*d,child);error(finish(c,*d),"verification_required");geometry(c,*d,child);
    ok(apply(c,d,{set(*d,child,"/_name","Changed again")}));check(!c.verificationStatus().value("required",true),"no-op retains verification");ok(finish(c,*d));
    c.bind(d,{},"project");int label=-1;check(d->addComponent(child,"cc.Label",&label).empty(),"visible text component");
    ok(apply(c,d,{set(*d,label,"/_string","Hello")}));properties(c,*d,label);geometry(c,*d,child);
    error(finish(c,*d),"verification_required");
    auto evidence=[&](bool stale){return ordered_json{{"content",ordered_json::array({{{"type","image"},{"mimeType","image/png"},{"data","fixture"}}})},
        {"evidence",{{"documentId",d->identity()},{"revision",d->revision},{"renderedRevision",stale?d->revision-1:d->revision},{"imageNodes",ordered_json::array({ref(*d,child)})}}}};};
    c.captureNodeScreenshot=[&](const ordered_json&){return evidence(true);};
    ok(c.call("prefab_capture_node_screenshot",{{"object",ref(*d,child)}}));error(finish(c,*d),"verification_required");
    c.captureNodeScreenshot=[&](const ordered_json&){return evidence(false);};
    ok(c.call("prefab_capture_node_screenshot",{{"object",ref(*d,child)}}));ok(finish(c,*d));
    c.bind(d,{},"project");
    ok(apply(c,d,{set(*d,child,"/@rotation",{{"x",0},{"y",0},{"z",45}})}));
    properties(c,*d,child);geometry(c,*d,child);error(finish(c,*d),"verification_required");
    ok(c.call("prefab_capture_node_screenshot",{{"object",ref(*d,child)}}));ok(finish(c,*d));
    c.bind(d,{},"project");int editBox=-1;
    check(d->addComponent(child,"cc.EditBox",&editBox).empty(),"another visible control component");
    const auto maxLength=inspector::propertyFor(d->doc.arr[editBox],"maxLength");
    const auto path="/"+inspector::storageKey(d->doc.arr[editBox],maxLength);
    ok(apply(c,d,{set(*d,editBox,path.c_str(),32)}));properties(c,*d,editBox);geometry(c,*d,child);
    error(finish(c,*d),"verification_required");
    ok(c.call("prefab_capture_node_screenshot",{{"object",ref(*d,child)}}));ok(finish(c,*d));
    c.bind(d,{},"project");d->doc.arr[child]["_active"]=false;
    ok(apply(c,d,{set(*d,label,"/_string","Hidden template")}));properties(c,*d,label);
    check(c.verificationStatus().dump().find("运行时画面未验证")!=std::string::npos,"hidden verification explicitly limits its claim");ok(finish(c,*d));
    c.bind(d,{},"project");auto second=std::make_shared<inspector::EditDocument>();second->createEmpty();c.attachDocument(second);
    ok(apply(c,d,{set(*d,label,"/_string","One")}));ok(apply(c,second,{set(*second,1,"/_name","Two")}));properties(c,*d,label);
    c.taskCallback=[](const ordered_json&){return ordered_json{{"ok",true}};};error(c.call("prefab_finish_task",ordered_json::object()),"verification_required");
    properties(c,*second,1);ok(c.call("prefab_finish_task",ordered_json::object()));
}
}
int main(){try{layoutChecks();verificationChecks();std::printf("Layout and verification: %d checks passed\n",checks);return 0;}catch(const std::exception& e){std::fprintf(stderr,"FAIL after %d: %s\n",checks,e.what());return 1;}}
