#pragma once
#include "prefab_edit.h"
#include "ai_property_info.h"
#include <algorithm>
#include <map>
#include <set>

namespace prefab_ai::validation {
inline int owner(const inspector::EditDocument& d, int id) {
    if (!d.validObject(id)) return -1;
    const auto& o = d.doc.arr[id];
    if (isNode(o)) return id;
    const auto n = o.find("node");
    if (n == o.end() || !n->is_object()) return -1;
    const int result = n->value("__id__", -1);
    return d.validObject(result) && isNode(d.doc.arr[result]) ? result : -1;
}
inline ordered_json ref(const inspector::EditDocument& d, int id) {
    return {{"id", id}, {"token", d.objectToken(id)}};
}
inline bool enabled(const ordered_json& o) { return !o.contains("_enabled") || o["_enabled"].is_null() || (o["_enabled"] != false && o["_enabled"] != 0); }
inline int component(const inspector::EditDocument& d, int node, const char* type) {
    if (!d.validObject(node)) return -1;
    for (int id : compIds(d.doc.arr, node)) if (d.validObject(id) && inspector::objectType(d.doc.arr[id]) == type && owner(d,id) == node)
        return enabled(d.doc.arr[id]) ? id : -1;
    return -1;
}
inline ordered_json parameter(const ordered_json& o, const char* name) {
    const auto p = inspector::propertyFor(o, name);
    return {{"path", "/" + inspector::storageKey(o,p)}, {"value", inspector::propertyValue(o,p)}};
}
inline int layoutType(const ordered_json& o) {
    for (const char* key : {"_N$layoutType", "_layoutType", "layoutType"})
        if (o.contains(key) && o[key].is_number()) return o[key].get<int>();
    return 0;
}
inline ordered_json positionControl(const inspector::EditDocument& d, int object) {
    const int node = owner(d,object);
    if (node < 0) return nullptr;
    const int parent = parentNodeId(d.doc.arr,node);
    auto out = ordered_json{{"node", ref(d,node)}, {"path", nodePath(d.doc.arr,node)},
        {"parent", parent >= 0 ? ref(d,parent) : ordered_json()},
        {"active", d.doc.arr[node].value("_active",true)},
        {"x", {{"directEditable",true},{"controllers",ordered_json::array()}}},
        {"y", {{"directEditable",true},{"controllers",ordered_json::array()}}},
        {"ancestorInfluences",ordered_json::array()},
        {"note","描述配置中的局部坐标约束；隐藏后重新激活仍会生效。祖先整体移动不等于接管本节点局部坐标；动画/Lua 运行时影响需另外查证。"}};
    auto add = [&](const char* axis, ordered_json control) { out[axis]["directEditable"] = false; out[axis]["controllers"].push_back(std::move(control)); };
    const int widget = component(d,node,"cc.Widget");
    if (widget >= 0) {
        const auto& o = d.doc.arr[widget]; const int flags = o.value("_alignFlags",0);
        const char* keys[] = {"left","right","horizontalCenter","bottom","top","verticalCenter"};
        const char* units[] = {"isAbsLeft","isAbsRight","isAbsHorizontalCenter","isAbsBottom","isAbsTop","isAbsVerticalCenter"};
        const int masks[] = {8,32,16,4,1,2};
        for (int axis=0; axis<2; ++axis) {
            auto c = ordered_json{{"kind","Widget"},{"object",ref(d,widget)},{"node",ref(d,node)},
                {"parameters",ordered_json::array()},{"target",parameter(o,"target")},
                {"hint","修改启用的边距/居中偏移，保留原对齐方式和 px/百分比单位"}};
            for (int i=axis*3; i<axis*3+3; ++i) if (flags & masks[i]) {
                auto p=parameter(o,keys[i]); const auto unit=parameter(o,units[i]);
                p["unit"] = unit["value"] == false ? "percentRatio" : "px"; p["unitProperty"]=unit;
                c["parameters"].push_back(std::move(p));
            }
            if (!c["parameters"].empty()) add(axis ? "y" : "x",std::move(c));
        }
    }
    const int layout = component(d,parent,"cc.Layout");
    if (layout >= 0) {
        const auto& o=d.doc.arr[layout]; const int kind=layoutType(o);
        auto c=ordered_json{{"kind","Layout"},{"object",ref(d,layout)},{"node",ref(d,parent)},
            {"path",nodePath(d.doc.arr,parent)},{"layoutType",kind},{"parameters",ordered_json::array()},
            {"hint","调整 spacing/padding/排列顺序；单项偏移可在检查绑定后增加容器，不能直接修改被排列轴的坐标"}};
        for(const char* key:{"_N$layoutType","_resize","_N$spacingX","_N$spacingY","_N$paddingLeft","_N$paddingRight","_N$paddingTop","_N$paddingBottom","_N$horizontalDirection","_N$verticalDirection"}) c["parameters"].push_back(parameter(o,key));
        if(kind==1||kind==3)add("x",c);
        if(kind==2||kind==3)add("y",c);
    }
    std::set<int> seen;
    for(int n=parent;d.validObject(n)&&seen.insert(n).second;n=parentNodeId(d.doc.arr,n)) {
        auto a=ordered_json{{"node",ref(d,n)},{"path",nodePath(d.doc.arr,n)},{"components",ordered_json::array()}};
        for(const char* type:{"cc.Widget","cc.Layout"}) {const int id=component(d,n,type);if(id>=0)a["components"].push_back({{"object",ref(d,id)},{"type",type}});}
        if(!a["components"].empty())out["ancestorInfluences"].push_back(std::move(a));
    }
    return out;
}
inline ordered_json position(const inspector::EditDocument& d,int id) {
    return inspector::propertyValue(d.doc.arr[id],inspector::propertyFor(d.doc.arr[id],"@position"));
}
inline bool active(const inspector::EditDocument& d,int node) {
    std::set<int> seen;
    for(int n=node;d.validObject(n)&&seen.insert(n).second;n=parentNodeId(d.doc.arr,n))
        if(!d.doc.arr[n].value("_active",true))return false;
    return d.validObject(node);
}
inline bool hasOwnVisual(const inspector::EditDocument& d,int node) {
    if(!active(d,node))return false;
    for(const char* t:{"cc.Label","cc.RichText","cc.Sprite","cc.Graphics","cc.MiniScene","cc.SFX"})if(component(d,node,t)>=0)return true;
    return false;
}
inline bool hasVisual(const inspector::EditDocument& d,int node) {
    if(!active(d,node))return false;
    std::vector<int> pending{node};std::set<int> seen;
    while(!pending.empty()) {
        const int n=pending.back();pending.pop_back();if(!d.validObject(n)||!seen.insert(n).second||!active(d,n))continue;
        if(hasOwnVisual(d,n))return true;
        for(int c:childIds(d.doc.arr,n))pending.push_back(c);
    }
    return false;
}

// Evidence is collected only by successful host tools, never by model-supplied flags.
class Verification {
    struct Need { std::string kind;int id=-1;uint64_t token=0;bool done=false;std::set<std::string> paths,readPaths;bool fullRead=false; };
    struct State { uint64_t revision=0;std::weak_ptr<inspector::EditDocument> document;std::vector<Need> needs;std::set<std::string> limitations; };
    std::map<std::string,State> states_;
public:
    void clear(){states_.clear();}
    void changed(const std::shared_ptr<inspector::EditDocument>& doc,const inspector::EditDocument& before,const ordered_json& changes) {
        if(changes.empty())return;
        auto& s=states_[doc->identity()];s.document=doc;s.revision=doc->revision;s.limitations.clear();
        for(auto& n:s.needs){n.done=false;n.readPaths.clear();}
        s.needs.erase(std::remove_if(s.needs.begin(),s.needs.end(),[&](const Need& n){return !doc->validObject(n.id)||doc->objectToken(n.id)!=n.token||(n.kind=="geometry"&&!active(*doc,n.id))||(n.kind=="image"&&!hasOwnVisual(*doc,n.id));}),s.needs.end());
        auto add=[&](const char* kind,int id){if(!doc->validObject(id))return;for(const auto& n:s.needs)if(n.kind==kind&&n.id==id&&n.token==doc->objectToken(id))return;s.needs.push_back({kind,id,doc->objectToken(id),false});};
        auto geometry=[&](int id){if(active(*doc,id))add("geometry",id);};
        auto image=[&](int id){
            std::vector<int> pending{id};std::set<int> seen;
            while(!pending.empty()){int n=pending.back();pending.pop_back();if(!doc->validObject(n)||!active(*doc,n)||!seen.insert(n).second)continue;
                if(hasOwnVisual(*doc,n))add("image",n);for(int child:childIds(doc->doc.arr,n))pending.push_back(child);}
        };
        for(const auto& row:changes) {
            const int id=row.value("id",-1),node=row.value("nodeId",-1);const auto type=row.value("type","");
            if(row.value("kind","")=="removed") {
                int survivor=type=="cc.Node"?parentNodeId(before.doc.arr,id):node;std::set<int> seen;
                while(survivor>=0&&!doc->validObject(survivor)&&seen.insert(survivor).second)survivor=parentNodeId(before.doc.arr,survivor);
                if(survivor<0)survivor=rootId(doc->doc.arr);add("tree",survivor);geometry(survivor);image(survivor);
                if(type=="cc.Layout")for(int c:childIds(doc->doc.arr,survivor))geometry(c);
                continue;
            }
            if(!doc->validObject(id))continue;
            const auto property=row.value("property","");
            const bool structural=row.value("kind","")=="added"||property=="/_children"||property=="/_components"||property=="/_parent";
            if(structural) {
                add("tree",node);
                if(type=="cc.Node")add("tree",parentNodeId(doc->doc.arr,id));
                geometry(node);image(node);
            }
            if(property!="/_children"&&property!="/_components"&&property!="/_parent") {
                add("properties",id);
                for(auto& need:s.needs)if(need.kind=="properties"&&need.id==id) {
                    if(property.empty()){need.fullRead=true;continue;}
                    if(property=="/_trs"&&row.contains("before")&&row.contains("after")) {
                        const auto a=row["before"].value("array",ordered_json::array()),b=row["after"].value("array",ordered_json::array());
                        if(a.size()!=10||b.size()!=10){need.fullRead=true;continue;}
                        for(size_t i=0;i<10;++i)if(a[i]!=b[i])need.paths.insert(i<3?"/@position":i<7?"/@rotation":"/@scale");
                    } else if(property=="/_eulerAngles")need.paths.insert("/@rotation");
                    else {
                        const auto key=ordered_json::json_pointer(property).back();
                        need.paths.insert(propertyInfo(doc->doc.arr[id],inspector::propertyFor(doc->doc.arr[id],key))["path"].get<std::string>());
                    }
                }
            }
            if(type=="cc.Layout") {
                geometry(node);for(int c:childIds(doc->doc.arr,node))geometry(c);
            } else if(type=="cc.Widget" || (type=="cc.Node"&&(property=="/_trs"||property=="/_contentSize"||property=="/_anchorPoint"||property=="/_eulerAngles"||property=="/_skewX"||property=="/_skewY"))) {
                geometry(node);
                // Container geometry affects descendants and siblings in its parent's Layout.
                std::vector<int> nodes{node};std::set<int> seen;
                const int parent=parentNodeId(doc->doc.arr,node);
                if(component(*doc,parent,"cc.Layout")>=0)nodes.push_back(parent);
                while(!nodes.empty()){int n=nodes.back();nodes.pop_back();if(!doc->validObject(n)||!seen.insert(n).second)continue;geometry(n);for(int c:childIds(doc->doc.arr,n))nodes.push_back(c);}
            }
            const bool configurationOnly=type.rfind("cc.Lua",0)==0||type=="cc.ClearFlag"||type=="cc.PrefabInfo"||type=="cc.BindPersistent"||type=="cc.PersistentUUID";
            bool transformedAppearance=false;
            if(type=="cc.Node"&&property=="/_trs"&&row.contains("before")&&row.contains("after")) {
                const auto& a=row["before"];const auto& b=row["after"];
                if(a.is_object()&&b.is_object()&&a.contains("array")&&b.contains("array"))
                    for(size_t i=3;i<std::min(a["array"].size(),b["array"].size());++i)transformedAppearance|=a["array"][i]!=b["array"][i];
            }
            if((node>=0&&type!="cc.Node"&&type!="cc.Widget"&&type!="cc.Layout"&&!configurationOnly)||
               (type=="cc.Node"&&(property=="/_color"||property=="/_opacity"||property=="/_active"||property=="/_eulerAngles"||transformedAppearance))) {
                image(node);geometry(node);
                const int parent=parentNodeId(doc->doc.arr,node);
                if(component(*doc,parent,"cc.Layout")>=0){geometry(parent);for(int c:childIds(doc->doc.arr,parent))geometry(c);}
            }
        }
    }
    ordered_json status(const std::string& documentId="") const {
        auto documents=ordered_json::array();bool required=false;
        for(const auto& entry:states_) {
            if(!documentId.empty()&&entry.first!=documentId)continue;
            auto pending=ordered_json::array(),limits=ordered_json::array();auto doc=entry.second.document.lock();
            const bool current=doc&&doc->identity()==entry.first&&doc->revision==entry.second.revision;
            for(const auto& n:entry.second.needs) {
                if(n.done&&current)continue;
                pending.push_back({{"kind",n.kind},{"object",{{"id",n.id},{"token",n.token}}}});
            }
            for(const auto& limit:entry.second.limitations)limits.push_back(limit);
            if(doc)for(const auto& n:entry.second.needs)if(n.kind=="properties") {const int node=owner(*doc,n.id);if(node>=0&&(!active(*doc,node)||!hasVisual(*doc,node))) {limits.push_back("隐藏或非渲染对象仅核验配置/结构；运行时画面未验证");break;}}
            required|=!pending.empty();documents.push_back({{"documentId",entry.first},{"revision",doc?doc->revision:entry.second.revision},{"required",!pending.empty()},{"pending",pending},{"limitations",limits}});
        }
        return {{"required",required},{"status",required?"pending":states_.empty()?"notNeeded":"evidenceCollected"},{"documents",documents},
            {"note","工具只保证已读取最新且覆盖目标的证据；AI 仍须对照需求判断，不符合时继续修正。"}};
    }
    void observed(const inspector::EditDocument& d,const std::string& tool,const ordered_json& args,const ordered_json& result) {
        auto it=states_.find(d.identity());if(it==states_.end()||!result.value("ok",false))return;
        auto& s=it->second;if(s.revision!=d.revision){s.revision=d.revision;for(auto& n:s.needs){n.done=false;n.readPaths.clear();}}
        auto mark=[&](const char* kind,int id,uint64_t token){for(auto& n:s.needs)if(n.kind==kind&&n.id==id&&n.token==token)n.done=true;};
        if(tool=="node.query") {
            if(result.value("replayed",false)||!result.contains("evidence"))return;
            const auto& e=result["evidence"];
            if(e.value("documentId","")!=d.identity()||e.value("revision",uint64_t(-1))!=d.revision)return;
            for(const auto& p:e.value("properties",ordered_json::array()))for(auto& n:s.needs)
                if(n.kind=="properties"&&n.id==p.value("id",-1)&&n.token==p.value("token",uint64_t(0))&&!n.fullRead) {
                    n.readPaths.insert(p.value("path",""));
                    if(!n.paths.empty()&&std::includes(n.readPaths.begin(),n.readPaths.end(),n.paths.begin(),n.paths.end()))n.done=true;
                }
            if(e.value("renderedRevision",uint64_t(-1))==d.revision)
                for(const auto& g:e.value("geometry",ordered_json::array()))if(g.contains("position")&&g.contains("size")&&g.contains("worldBounds"))mark("geometry",g.value("id",-1),g.value("token",uint64_t(0)));
            return;
        }
        if(tool=="prefab_get_properties"&&result.contains("object")) {const auto& o=result["object"];mark("properties",o.value("id",-1),o.value("token",uint64_t(0)));}
        if(tool=="prefab_get_tree"&&result.contains("nodes"))for(const auto& o:result["nodes"])mark("tree",o.value("id",-1),o.value("token",uint64_t(0)));
        if(!result.contains("data")||!result["data"].is_object())return;
        const auto& data=result["data"];if(!data.value("ok",true)||!data.contains("evidence"))return;const auto& e=data["evidence"];
        if(e.value("documentId","")!=d.identity()||e.value("revision",uint64_t(-1))!=d.revision||e.value("renderedRevision",uint64_t(-1))!=d.revision)return;
        if(tool!="prefab_capture_screenshot"&&tool!="prefab_capture_node_screenshot"&&tool!="prefab_inspect_node_visual")return;
        for(const auto& g:e.value("geometry",ordered_json::array()))if(g.contains("position")&&g.contains("size")&&g.contains("worldBounds"))mark("geometry",g.value("id",-1),g.value("token",uint64_t(0)));
        bool renderedImage=false;
        if((tool=="prefab_capture_screenshot"||tool=="prefab_capture_node_screenshot")&&data.contains("content")&&data["content"].is_array())
            for(const auto& content:data["content"])renderedImage|=content.value("type","")=="image"&&!content.value("data","").empty();
        for(const auto& n:e.value("unrendered",ordered_json::array())) {
            mark("image",n.value("id",-1),n.value("token",uint64_t(0)));
            s.limitations.insert("部分目标在当前预览中无渲染区域，仅验证配置/结构和可用几何；画面未验证");
        }
        if(e.value("clipped",false))s.limitations.insert("截图仅验证画布内可见部分；超出画布部分未验证");
        if(renderedImage)for(const auto& n:e.value("imageNodes",ordered_json::array()))mark("image",n.value("id",-1),n.value("token",uint64_t(0)));
    }
};
} // namespace prefab_ai::validation
