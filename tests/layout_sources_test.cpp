#include "layout_sources.h"
#include "ai_edit_validation.h"
#include "layout_world.h"
#include "progress_bar.h"
#include <atomic>
#include <iostream>
#include <thread>

namespace {
int checks=0;
void check(bool v,const char* m){++checks;if(!v)throw std::runtime_error(m);}
bool controlled(const ordered_json& c,const char* axis){return !c[axis]["directEditable"].get<bool>();}
void dimensions(inspector::EditDocument& d,int id,double w,double h){d.doc.arr[id]["_contentSize"]={{"width",w},{"height",h}};}
int add(inspector::EditDocument& d,int node,const char* type){int id=-1;const auto error=d.addComponent(node,type,&id);if(!error.empty())throw std::runtime_error(std::string(type)+": "+error);++checks;return id;}
}
int main(){try {
    using namespace prefab_ai;
    pr::LayoutTrace outer,inner;
    {
        pr::ScopedLayoutTrace scope(&outer);
        try{pr::ScopedLayoutTrace nested(&inner);pr::traceLayoutWrite(1,"x","test","",-1,"",0,1);throw std::runtime_error("test");}catch(...){}
        check(pr::activeLayoutTrace()==&outer,"nested exception restores collector");
        {pr::ScopedLayoutTrace off(nullptr);pr::traceLayoutWrite(1,"x","off","",-1,"",0,1);}
        pr::traceLayoutWrite(1,"x","outer","",-1,"",0,1);
    }
    check(pr::activeLayoutTrace()==nullptr&&outer.writes.size()==1&&inner.writes.size()==1,"scope restores null and supports disabling");
    pr::LayoutTrace a,b;std::atomic<int> ready{0};
    auto worker=[&](pr::LayoutTrace& trace,int node){pr::ScopedLayoutTrace scope(&trace);++ready;while(ready.load()!=2)std::this_thread::yield();for(int i=0;i<100;++i)pr::traceLayoutWrite(node,"width","thread","",-1,"",i,i+1);};
    std::thread t1(worker,std::ref(a),1),t2(worker,std::ref(b),2);t1.join();t2.join();
    check(a.writes.size()==100&&b.writes.size()==100,"thread collectors isolated");
    for(const auto& w:a.writes)check(w.nodeIndex==1,"thread A identity");for(const auto& w:b.writes)check(w.nodeIndex==2,"thread B identity");

    inspector::EditDocument d;d.createEmpty();const int child=d.createNode(1).nodeId;
    dimensions(d,1,400,200);dimensions(d,child,100,40);
    const int widget=add(d,child,"cc.Widget");d.doc.arr[widget]["_alignFlags"]=45;d.doc.arr[widget]["_isAbsLeft"]=false;d.doc.arr[widget]["_left"]=0.1;
    auto control=validation::positionControl(d,child);
    check(controlled(control,"width")&&controlled(control,"height"),"Widget stretches both axes");
    check(control["width"]["controllers"][0]["parameters"][2]["unit"]=="percentRatio","Widget percentage unit");
    d.doc.arr[widget]["_enabled"]=false;check(!controlled(validation::positionControl(d,child),"width"),"disabled Widget not controlling");
    const int layout=add(d,1,"cc.Layout");
    for(int kind=0;kind<4;++kind)for(int resize=0;resize<3;++resize) {
        d.doc.arr[layout]["_N$layoutType"]=kind;d.doc.arr[layout]["_resize"]=resize;d.doc.arr[layout]["_N$startAxis"]=0;
        const auto own=validation::positionControl(d,1),item=validation::positionControl(d,child);
        check(controlled(own,"width")==bool(resize==1&&(kind==0||kind==1)),"own Layout width modes");
        check(controlled(own,"height")==bool(resize==1&&(kind==0||kind==2||kind==3)),"own Layout height modes");
        check(controlled(item,"width")==bool(resize==2&&(kind==1||kind==3)),"parent Layout width modes");
        check(controlled(item,"height")==bool(resize==2&&(kind==2||kind==3)),"parent Layout height modes");
    }
    d.doc.arr[layout]["_N$layoutType"]=3;d.doc.arr[layout]["_resize"]=1;d.doc.arr[layout]["_N$startAxis"]=1;
    check(controlled(validation::positionControl(d,1),"width")&&!controlled(validation::positionControl(d,1),"height"),"vertical grid container cross axis");
    d.doc.arr[layout]["_enabled"]=false;
    const int sprite=add(d,child,"cc.Sprite");
    for(int mode=0;mode<3;++mode){d.doc.arr[sprite]["_sizeMode"]=mode;control=validation::positionControl(d,child);check(controlled(control,"width")==bool(mode)&&controlled(control,"height")==bool(mode),"Sprite size modes");}
    d.doc.arr[sprite]["_sizeMode"]=0;
    const int labelNode=d.createNode(1).nodeId;
    const int label=add(d,labelNode,"cc.Label");
    for(int mode=0;mode<4;++mode){d.doc.arr[label]["_N$overflow"]=mode;control=validation::positionControl(d,labelNode);check(controlled(control,"width")==bool(mode==0)&&controlled(control,"height")==bool(mode==0||mode==3),"Label overflow modes");}
    d.doc.arr[label]["_N$file"]="font.fnt";d.doc.arr[label]["_N$overflow"]=0;d.doc.arr[label]["_isSystemFontUsed"]=false;
    check(!controlled(validation::positionControl(d,labelNode),"width")&&!controlled(validation::positionControl(d,labelNode),"height"),"BMFont NONE does not resize");
    d.doc.arr[label]["_N$overflow"]=3;check(controlled(validation::positionControl(d,labelNode),"height"),"BMFont ResizeHeight");
    d.doc.arr[label]["_enabled"]=false;
    const int richNode=d.createNode(1).nodeId;
    const int rich=add(d,richNode,"cc.RichText");check(controlled(validation::positionControl(d,richNode),"width")&&controlled(validation::positionControl(d,richNode),"height"),"RichText dimensions");d.doc.arr[rich]["_enabled"]=false;
    const int bar=add(d,1,"cc.ProgressBar");d.doc.arr[bar]["_N$barSprite"]={{"__id__",sprite}};
    for(int mode=0;mode<3;++mode){d.doc.arr[bar]["_N$mode"]=mode;control=validation::positionControl(d,child);check(controlled(control,"width")==bool(mode==0)&&controlled(control,"height")==bool(mode==1),"ProgressBar target dimensions");}
    d.doc.arr[bar]["node"]={{"__id__",999999}};d.doc.arr[bar]["_N$mode"]=0;
    check(!controlled(validation::positionControl(d,child),"width"),"invalid ProgressBar owner does not manufacture a node reference");d.doc.arr[bar]["node"]={{"__id__",1}};
    d.doc.arr[bar]["_enabled"]=false;

    pr::PrefabTree tree;std::string error;check(pr::parsePrefabTreeData(d.doc.arr,tree,error),"parse fixture");
    reference::Scene refs;StaticLayoutSources capture;
    captureLayoutDeclarations(capture,tree,d);
    {pr::ScopedLayoutTrace scope(&capture.trace);pr::traceLayoutWrite(child,"width","sprite-size","cc.Sprite",sprite,"_sizeMode",100,80);tree.byIdx[child]->width=80;
        pr::traceLayoutWrite(child,"width","widget","cc.Widget",widget,"_alignFlags",80,80);}
    captureStaticLayoutResult(capture,tree);
    auto report=describeLayoutSources(capture,d,refs,tree,child,900);
    check(report["declared"]["width"]==100&&report["effective"]["width"]==80&&report["writes"].size()==2,"declared and ordered effective writes");
    check(report["finalSource"]["width"]["stage"]=="widget"&&!report["finalSource"]["width"]["changed"].get<bool>(),"unchanged last writer remains final source");
    check(report["finalSource"]["width"]["object"]["token"]==d.objectToken(widget)&&report["finalSource"]["width"]["triggerPath"]=="/_alignFlags","source references and editable paths");
    check(report["finalSource"]["height"]["stage"]=="declared","no writes retain declaration");
    tree.byIdx[child]->width=90;captureStaticLayoutResult(capture,tree);report=describeLayoutSources(capture,d,refs,tree,child,900);
    check(report["finalSource"]["width"]["stage"]=="unknown","unrecorded later mutation is not attributed to last writer");
    capture.trace.writes.clear();tree.byIdx[child]->height=60;captureStaticLayoutResult(capture,tree);report=describeLayoutSources(capture,d,refs,tree,child,900);
    check(report["finalSource"]["height"]["stage"]=="unknown","unrecorded mutation is unknown");
    capture.animation.push_back({{"nodeId",1},{"kind","animation"},{"tracked",false}});tree.byIdx[child]->width=110;
    report=describeLayoutSources(capture,d,refs,tree,child,900);check(!report["previewMatchesStatic"].get<bool>()&&report["postLayoutInfluences"].size()==1,"ancestor animation explicitly outside static trace");
    capture.revision++;check(!describeLayoutSources(capture,d,refs,tree,child,900)["available"].get<bool>(),"stale capture rejected");
    std::cout<<"Layout sources: "<<checks<<" checks passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}}
