#pragma once
#include "prefab_edit.h"
#include "ai_property_info.h"
#include "dx_layout.h"
#include "dx_widget.h"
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
inline ordered_json parameter(const ordered_json& o, const char* name, bool dxProject = false) {
    const auto p = inspector::propertyFor(o, name, dxProject);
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
        {"width", {{"directEditable",true},{"controllers",ordered_json::array()}}},
        {"height", {{"directEditable",true},{"controllers",ordered_json::array()}}},
        {"ancestorInfluences",ordered_json::array()},
        {"note","描述配置中的局部坐标约束；隐藏后重新激活仍会生效。祖先整体移动不等于接管本节点局部坐标；动画/Lua 运行时影响需另外查证。"}};
    auto add = [&](const char* axis, ordered_json control) { out[axis]["directEditable"] = false; out[axis]["controllers"].push_back(std::move(control)); };
    const int widget = component(d,node,"cc.Widget");
    const bool dxProject = d.isDxProject();
    const int alignFlags = widget >= 0 ? pr::widgetPositionAlignFlags(d.doc.arr[widget], dxProject) : 0;
    if (widget >= 0) {
        const auto& o = d.doc.arr[widget];
        const char* keys[] = {"left","right","horizontalCenter","bottom","top","verticalCenter"};
        const char* units[] = {"isAbsLeft","isAbsRight","isAbsHorizontalCenter","isAbsBottom","isAbsTop","isAbsVerticalCenter"};
        const int masks[] = {8,32,16,4,1,2};
        for (int axis=0; axis<2; ++axis) {
            auto c = ordered_json{{"kind","Widget"},{"object",ref(d,widget)},{"node",ref(d,node)},
                {"parameters",ordered_json::array()},{"target",parameter(o,"target")},
                {"hint","修改启用的边距/居中偏移，保留原对齐方式和 px/百分比单位"}};
            if (dxProject && pr::dxwidget::fullscreen(o,pr::dxwidget::positionType))
                c["target"] = "Fullscreen";
            for (int i=axis*3; i<axis*3+3; ++i) if (alignFlags & masks[i]) {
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
        for(const char* key:{"_N$layoutType","_resize","_N$spacingX","_N$spacingY","_N$paddingLeft","_N$paddingRight","_N$paddingTop","_N$paddingBottom","_N$horizontalDirection","_N$verticalDirection"}) c["parameters"].push_back(parameter(o,key,dxProject));
        if (dxProject) {
            if (kind == 1 || kind == 3) c["parameters"].push_back(parameter(o,pr::dxlayout::spacingModeX,true));
            if (kind == 2 || kind == 3) c["parameters"].push_back(parameter(o,pr::dxlayout::spacingModeY,true));
        }
        const bool wrap = dxProject && kind == pr::dxlayout::wrap;
        if (wrap) {
            c["parameters"].push_back(parameter(o, pr::dxlayout::wrapRowReverse, true));
            c["parameters"].push_back(parameter(o, pr::dxlayout::wrapItemAlign, true));
        }
        if(kind==1||kind==3||wrap)add("x",c);
        if(kind==2||kind==3||wrap)add("y",c);
    }
    // 尺寸摘要仅描述配置，不扩大已有坐标修改拦截范围。
    auto sizeController=[&](int id,const char* kind,std::initializer_list<const char*> keys,const char* hint) {
        const int sourceNode=owner(d,id);
        ordered_json c={{"kind",kind},{"object",ref(d,id)},{"node",sourceNode>=0?ref(d,sourceNode):ordered_json()},{"parameters",ordered_json::array()},{"hint",hint}};
        for(const char* key:keys)c["parameters"].push_back(parameter(d.doc.arr[id],key,dxProject));
        return c;
    };
    if(widget>=0) {
        const auto& o = d.doc.arr[widget];
        const auto& sizeTarget = pr::member(o, pr::dxwidget::target);
        const int targetId = refId(sizeTarget);
        const bool screenSize = dxProject && pr::dxwidget::fullscreen(o,pr::dxwidget::sizeType);
        const bool validSizeTarget = dxProject && targetId >= 0 &&
                                     inspector::widgetSizeTargetError(d.doc.arr,widget,targetId).empty();
        for(int axis=0;axis<2;++axis) {
            const char* dimension = axis ? "height" : "width";
            const char* follow = axis ? pr::dxwidget::height : pr::dxwidget::width;
            if ((validSizeTarget || screenSize) && pr::dxwidget::enabled(o,follow)) {
                const char* offset = axis ? pr::dxwidget::heightOffset : pr::dxwidget::widthOffset;
                auto c = sizeController(widget,"Widget",{pr::dxwidget::target,follow,offset},
                    "尺寸取目标节点的内容尺寸加本轴增量，下限为 0");
                c["target"] = screenSize ? ordered_json("Fullscreen") : ref(d,targetId);
                if (screenSize) c["hint"] = "尺寸跟随全屏设计框及本轴增量";
                add(dimension,std::move(c));
                continue;
            }
            const int bothEdges = axis ? 5 : 40;
            if ((alignFlags & bothEdges) != bothEdges) continue;
            auto c=sizeController(widget,"Widget",{"_alignFlags","target"},"尺寸由双边挂靠计算，调整两边边距及目标，保留 px/百分比单位");
            const char* sides[][2]={{"left","right"},{"top","bottom"}};
            for(const char* key:sides[axis]) {
                auto p=parameter(o,key);const auto unit=parameter(o,(std::string("isAbs")+(key[0]=='l'?"Left":key[0]=='r'?"Right":key[0]=='t'?"Top":"Bottom")).c_str());
                p["unit"]=unit["value"]==false?"percentRatio":"px";p["unitProperty"]=unit;c["parameters"].push_back(std::move(p));
            }
            add(dimension,std::move(c));
        }
    }
    for(const auto site:{std::pair<int,bool>{layout,false},std::pair<int,bool>{component(d,node,"cc.Layout"),true}})if(site.first>=0) {
        const auto& o=d.doc.arr[site.first];const int kind=layoutType(o),resize=o.value("_resize",0);
        auto c=sizeController(site.first,"Layout",{"_N$layoutType","_resize","_N$startAxis","_N$cellSize","_N$spacingX","_N$spacingY","_N$paddingLeft","_N$paddingRight","_N$paddingTop","_N$paddingBottom","_N$affectedByScale"},
            site.second?"容器尺寸按活跃子项和 padding/spacing 计算；Basic Layout 也可调整尺寸和锚点":"尺寸由父级 Layout 的 CHILDREN 模式计算，调整容器、间距或 cellSize");
        const auto start=parameter(o,"startAxis")["value"];const bool horizontal=!start.is_number()||start.get<int>()==0;
        if(site.second&&resize==1) {
            if(kind==0||kind==1||(kind==3&&!horizontal))add("width",c);
            if(kind==0||kind==2||(kind==3&&horizontal)||(dxProject&&kind==pr::dxlayout::wrap))add("height",c);
        } else if(!site.second&&resize==2) {
            if(kind==1||kind==3)add("width",c);
            if(kind==2||kind==3)add("height",c);
        }
    }
    const int sprite=component(d,node,"cc.Sprite");
    if(sprite>=0) {
        const auto mode=parameter(d.doc.arr[sprite],"sizeMode")["value"];
        if(mode.is_number()&&(mode.get<int>()==1||mode.get<int>()==2)) {
            auto c=sizeController(sprite,"Sprite",{"sizeMode","spriteFrame"},"自动尺寸来自 SpriteFrame；资源未解析时可能没有实际写入，请核对 layoutSources");
            add("width",c);add("height",c);
        }
    }
    const int rich=component(d,node,"cc.RichText"),label=component(d,node,"cc.Label");
    if(rich>=0) {
        auto c=sizeController(rich,"RichText",{"string","maxWidth","fontSize","lineHeight","font"},"尺寸由富文本排版计算，调整文案、字体或 maxWidth；隐藏或资源缺失时可能跳过");
        add("width",c);add("height",c);
    } else if(label>=0) {
        const auto& o=d.doc.arr[label];const auto v=parameter(o,"overflow")["value"];const int overflow=v.is_number()?v.get<int>():0;
        auto c=sizeController(label,"Label",{"string","overflow","fontSize","lineHeight","enableWrapText","font"},"自动尺寸依赖文字/字体和 overflow；BMFont 仅 ResizeHeight 写高度，实际执行以 layoutSources 为准");
        bool bitmap=false,known=false;
        for(const char* key:{"_N$file","_font"})if(o.contains(key)) {
            const auto& f=o[key];
            if(f.is_string()){const auto path=f.get<std::string>();bitmap=path.size()>=4&&path.substr(path.size()-4)==".fnt";known=true;}
            if(f.is_object()&&f.contains("__id__")){const int id=f.value("__id__",-1);if(d.validObject(id)){bitmap=inspector::objectType(d.doc.arr[id])=="cc.BitmapFont";known=true;}}
        }
        if(o.value("_isSystemFontUsed",false))known=true;
        if(!known)c["applicability"]="font-kind-dependent";
        if(overflow==0&&!bitmap){add("width",c);add("height",c);}else if(overflow==3)add("height",c);
    }
    if(sprite>=0&&d.doc.arr[sprite].value("_type",0)!=3)for(int id=0;id<int(d.doc.arr.size());++id)if(d.validObject(id)&&inspector::objectType(d.doc.arr[id])=="cc.ProgressBar"&&enabled(d.doc.arr[id])) {
        if(owner(d,id)<0)continue;
        const auto& o=d.doc.arr[id];const auto r=parameter(o,"barSprite")["value"];
        if(!r.is_object()||r.value("__id__",-1)!=sprite)continue;
        const auto value=parameter(o,"mode")["value"];const int mode=value.is_number()?value.get<int>():0;
        if(mode!=0&&mode!=1)continue;
        auto c=sizeController(id,"ProgressBar",{"barSprite","mode","progress","totalLength","reverse"},"进度条在普通布局后按 totalLength × progress 覆盖目标尺寸，FILLED 模式不改变宽高");
        add(mode==0?"width":"height",std::move(c));
    }
    out["sizeNote"]="width/height 是局部 contentSize 的配置控制说明，不增加尺寸修改拦截；实际写入、资源失败和动画影响查询 layoutSources，世界包围盒还受缩放/旋转影响。";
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
    void externalChanged(const std::shared_ptr<inspector::EditDocument>& doc) {
        auto& state=states_[doc->identity()]; state={}; state.document=doc; state.revision=doc->revision;
        const int root=rootId(doc->doc.arr);
        state.needs.push_back({"tree",root,doc->objectToken(root),false});
        for(int id=0;id<int(doc->doc.arr.size());++id) if(isNode(doc->doc.arr[id]) && active(*doc,id)) {
            state.needs.push_back({"geometry",id,doc->objectToken(id),false});
            if(hasOwnVisual(*doc,id)) state.needs.push_back({"image",id,doc->objectToken(id),false});
        }
    }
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
