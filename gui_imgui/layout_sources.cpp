#include "layout_sources.h"
#include "ai_edit_validation.h"
#include "ai_property_info.h"
#include <set>

namespace prefab_ai {
namespace {
const char* axes[]={"x","y","width","height","anchorX","anchorY"};
ordered_json values(const pr::Node& n) {
    return {{"x",n.posX},{"y",n.posY},{"width",n.width},{"height",n.height},{"anchorX",n.anchorX},{"anchorY",n.anchorY}};
}
ordered_json margins(pr::Node& n) {
    const auto* w=n.getComponent("cc.Widget");auto out=ordered_json::object();
    if(w)for(const char* k:{"_left","_right","_top","_bottom","_horizontalCenter","_verticalCenter"})if(w->json().contains(k))out[k]=w->json()[k];
    return out;
}
ordered_json nodeRef(const inspector::EditDocument& doc,const reference::Scene& refs,int id) {
    return {{"id",id},{"token",refs.token(doc,id)}};
}
const char* axisPath(const std::string& axis) {
    if(axis=="x")return "/@position/x";if(axis=="y")return "/@position/y";
    if(axis=="width")return "/_contentSize/width";if(axis=="height")return "/_contentSize/height";
    if(axis=="anchorX")return "/_anchorPoint/x";return "/_anchorPoint/y";
}
}
void captureLayoutDeclarations(StaticLayoutSources& out,const pr::PrefabTree& tree,const inspector::EditDocument& doc) {
    out=StaticLayoutSources{};out.documentId=doc.identity();out.revision=doc.revision;
    for(const auto& pair:tree.byIdx) {
        const int id=pair.first;if(!doc.validObject(id)||!isNode(doc.doc.arr[id]))continue;
        auto d=values(*pair.second);const auto& raw=doc.doc.arr[id];
        auto present=ordered_json::object();
        for(const char* axis:axes) {
            const std::string a=axis;bool exists=false;
            if(a=="x"||a=="y")exists=raw.contains("_trs")&&raw["_trs"].contains("array")&&raw["_trs"]["array"].is_array()&&raw["_trs"]["array"].size()>(a=="x"?0:1);
            else {const char* key=(a=="width"||a=="height")?"_contentSize":"_anchorPoint";const char* child=a=="anchorX"?"x":a=="anchorY"?"y":axis;exists=raw.contains(key)&&raw[key].is_object()&&raw[key].contains(child);}
            present[axis]=exists;
        }
        d["present"]=present;d["widgetMargins"]=margins(*pair.second);out.declared[id]=std::move(d);
    }
}
void captureStaticLayoutResult(StaticLayoutSources& out,const pr::PrefabTree& tree) {
    out.writesByNode.clear();
    for(size_t i=0;i<out.trace.writes.size();++i)out.writesByNode[out.trace.writes[i].nodeIndex].push_back(i);
    for(const auto& p:tree.byIdx)if(out.declared.count(p.first)) {
        auto v=values(*p.second);v["calculatedWidgetMargins"]=margins(*p.second);out.effective[p.first]=std::move(v);
    }
    out.captured=true;
}
ordered_json describeLayoutSources(const StaticLayoutSources& capture,const inspector::EditDocument& doc,
    const reference::Scene& refs,const pr::PrefabTree& preview,int id,double canvasHeight) {
    ordered_json out={{"available",false},{"scope","staticLayout"},{"documentId",doc.identity()},
        {"revision",capture.revision},{"frameSerial",capture.frameSerial},{"resourceGeneration",capture.resourceGeneration}};
    if(!capture.captured||capture.documentId!=doc.identity()||capture.revision!=doc.revision){out["reason"]="capture_not_current";return out;}
    const auto it=preview.byIdx.find(id);if(it==preview.byIdx.end()){out["reason"]="node_not_in_preview";return out;}
    const auto& n=*it->second;const auto reference=refs.nodes.find(id);const bool temporary=reference!=refs.nodes.end();
    if(!temporary&&(!capture.declared.count(id)||!capture.effective.count(id))){out["reason"]="not_in_static_layout";return out;}
    out["available"]=true;out["origin"]=temporary?"referenceMetadata":"prefab";
    if(temporary) {
        const auto& r=reference->second;
        out["declared"]={{"x",r.x},{"y",r.y},{"width",r.width},{"height",r.height},{"anchorX",0.5},{"anchorY",0.5}};
        out["effective"]=values(n);out["referenceNote"]="参考图不参与 Prefab Layout；位置尺寸来自参考图元数据，使用 reference.update 修改。";
    } else {out["declared"]=capture.declared.at(id);out["effective"]=capture.effective.at(id);out["configuredControl"]=validation::positionControl(doc,id);}
    out["previewEffective"]=values(n);out["writes"]=ordered_json::array();out["finalSource"]=ordered_json::object();out["sources"]=ordered_json::array();
    std::map<int,size_t> descriptors;
    const auto positions=capture.writesByNode.find(id);const std::vector<size_t> empty;
    for(size_t i:positions==capture.writesByNode.end()?empty:positions->second) {
        const auto& w=capture.trace.writes[i];if(w.nodeIndex!=id)continue;
        ordered_json entry={{"sequence",i+1},{"axis",w.axis},{"stage",w.stage},{"componentType",w.componentType},
            {"field",w.field},{"before",w.before},{"after",w.after},{"changed",w.changed}};
        const int c=w.sourceComponentIndex;
        if(doc.validObject(c)&&inspector::objectType(doc.doc.arr[c])==w.componentType) {
            entry["object"]=nodeRef(doc,refs,c);const int owner=validation::owner(doc,c);
            if(!descriptors.count(c)) {
                auto descriptor=ordered_json{{"object",entry["object"]},{"node",owner>=0?nodeRef(doc,refs,owner):ordered_json()},
                    {"componentType",w.componentType},{"declaredParameters",ordered_json::array()},{"triggerProperties",ordered_json::object()}};
                std::set<std::string> paths;
                if(!temporary)for(const char* axis:{"x","y","width","height"})for(const auto& controller:out["configuredControl"][axis]["controllers"])
                    if(controller["object"]["id"]==c)for(const auto& p:controller["parameters"])if(paths.insert(p["path"].get<std::string>()).second)descriptor["declaredParameters"].push_back(p);
                descriptors[c]=out["sources"].size();out["sources"].push_back(std::move(descriptor));
            }
            auto& descriptor=out["sources"][descriptors[c]];
            if(!descriptor["triggerProperties"].contains(w.field))descriptor["triggerProperties"][w.field]=propertyInfo(doc.doc.arr[c],inspector::propertyFor(doc.doc.arr[c],w.field));
            entry["sourceIndex"]=descriptors[c];entry["triggerPath"]=descriptor["triggerProperties"][w.field]["path"];
        } else entry["sourceUnavailable"]=true;
        out["writes"].push_back(entry);
        if(w.axis!="widgetMargin")out["finalSource"][w.axis]=entry;
    }
    for(const char* axis:axes) {
        auto& source=out["finalSource"][axis];const auto effective=out["effective"][axis];
        if(temporary)source={{"stage","reference-metadata"},{"object",nodeRef(doc,refs,id)},{"property",axis},{"command","reference.update"}};
        else if(source.is_null()) {
            if(out["declared"][axis]==effective)source={{"stage",out["declared"]["present"].value(axis,false)?"declared":"default"},{"object",nodeRef(doc,refs,id)},{"path",axisPath(axis)}};
            else source={{"stage","unknown"},{"reason","no_recorded_write"}};
        } else if(source["after"]!=effective)source={{"stage","unknown"},{"reason","trace_value_mismatch"},{"lastRecordedSource",source}};
    }
    out["postLayoutInfluences"]=ordered_json::array();std::set<int> ancestors;
    for(auto* p=it->second;p&&ancestors.insert(p->idx).second;p=p->parent){}
    for(const auto& a:capture.animation)if(ancestors.count(a.value("nodeId",-1)))out["postLayoutInfluences"].push_back(a);
    out["transform"]={{"worldScale",{{"x",n.worldScaleX},{"y",n.worldScaleY}}},{"worldRotationZ",n.worldRotationZ},
        {"matrix",{{"a",n.linA},{"b",n.linB},{"c",n.linC},{"d",n.linD}}},
        {"worldBounds",{{"left",n.absLeft},{"top",canvasHeight-n.absBottom-n.absHeight},{"width",n.absWidth},{"height",n.absHeight}}},
        {"boundsCoordinateSpace","canvas-top-left-y-down"},{"note","有效宽高是局部 contentSize，世界包围盒还受自身和祖先缩放/旋转、预览摆放影响。"}};
    out["ancestorTransforms"]=ordered_json::array();std::set<int> seen;
    for(auto* p=n.parent;p&&seen.insert(p->idx).second;p=p->parent)if(doc.validObject(p->idx)&&isNode(doc.doc.arr[p->idx]))
        out["ancestorTransforms"].push_back({{"node",nodeRef(doc,refs,p->idx)},{"scale",{{"x",p->scaleX},{"y",p->scaleY}}},{"rotationZ",p->eulerZ}});
    out["unmodeledComponents"]=ordered_json::array();
    if(!temporary)for(int c:compIds(doc.doc.arr,id))if(doc.validObject(c)&&inspector::objectType(doc.doc.arr[c]).rfind("cc.",0)!=0)
        out["unmodeledComponents"].push_back({{"object",nodeRef(doc,refs,c)},{"type",inspector::objectType(doc.doc.arr[c])}});
    out["limitations"]=ordered_json::array({"仅追踪已建模的静态布局；Lua 脚本未执行，动态注入子树与未建模组件的运行时布局不在轨迹内。"});
    if(!out["postLayoutInfluences"].empty())out["limitations"].push_back("当前帧存在节点或祖先动画覆盖，未追踪；effective 为动画前静态值，previewEffective 为最终预览值。");
    out["previewMatchesStatic"]=true;for(const char* axis:axes)if(out["effective"][axis]!=out["previewEffective"][axis])out["previewMatchesStatic"]=false;
    return out;
}
}
