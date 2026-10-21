#include "gui_imgui/spatial_query.h"
#include <iostream>
#include <stdexcept>
using namespace prefab_ai;
using namespace prefab_ai::spatial;
int main(){try {
    int checks=0;auto check=[&](bool ok,const char* why){++checks;if(!ok)throw std::runtime_error(why);};
    auto box=[](double l,double t,double r,double b){Shape s;s.available=true;s.bounds=rectangle(l,t,r,b);return s;};
    const auto anchor=box(0,0,10,10);
    for(auto c:std::vector<std::pair<Shape,ordered_json>>{
        {box(2,2,8,8),{{"inside",true},{"contains",false},{"intersects",true},{"outside",false}}},
        {box(0,0,10,10),{{"inside",true},{"contains",true},{"intersects",true},{"outside",false}}},
        {box(-1,-1,11,11),{{"inside",false},{"contains",true},{"intersects",true},{"outside",true}}},
        {box(10,0,12,2),{{"inside",false},{"contains",false},{"intersects",false},{"outside",true}}},
        {box(9,9,12,12),{{"inside",false},{"contains",false},{"intersects",true},{"outside",true}}}})
        check(relations(anchor,c.first,false)==c.second,"bbox relation");
    auto ring=std::make_shared<PixelMask>(-4,-4,8,8),center=std::make_shared<PixelMask>(-2,-2,4,4);
    for(int y=-4;y<4;++y)for(int x=-4;x<4;++x)if(x==-4||x==3||y==-4||y==3)ring->set(x,y);
    for(int y=-2;y<2;++y)for(int x=-2;x<2;++x)center->set(x,y);
    Shape a=box(-4,-4,4,4);a.pixels=ring;Shape b=box(-2,-2,2,2);b.pixels=center;
    auto r=relations(a,b,true);check(r["intersects"]==false&&r["outside"]==true&&r["inside"]==false,"transparent hole is not filled by AABB");
    check(r["pixels"]["intersection"]==0&&r["pixels"]["outside"]==16,"exact hole counts");
    auto combined=unionMask(ring,center);check(combined->count==44&&!combined->at(-3,0),"union preserves a transparent gap");
    auto remoteA=std::make_shared<PixelMask>(INT32_MIN+1,INT32_MIN+1,1,1),remoteB=std::make_shared<PixelMask>(INT32_MAX-1,INT32_MAX-1,1,1);
    remoteA->set(remoteA->left,remoteA->top);remoteB->set(remoteB->left,remoteB->top);
    check(!unionMask(remoteA,remoteB),"distant union rejects before area multiplication can overflow");
    auto identical=a;check(relations(a,identical,true)["inside"]==true&&relations(a,identical,true)["contains"]==true,"identical pixel shapes");
    auto cell=std::make_shared<PixelMask>(0,0,1,1);cell->set(0,0);Shape c=box(0,0,1,1);c.pixels=cell;
    check(relations(box(.5,.5,1.5,1.5),c,true)["contains"]==true,"fractional rectangle uses pixel centers");
    // Compare the implementation to a direct cell-set oracle for every translation of a sparse shape.
    for(int dy=-6;dy<=6;++dy)for(int dx=-6;dx<=6;++dx) {
        auto translated=std::make_shared<PixelMask>(dx,dy,3,3);translated->set(dx,dy);translated->set(dx+2,dy+2);
        Shape s=box(dx,dy,dx+3,dy+3);s.pixels=translated;
        const unsigned expected=unsigned(ring->at(dx,dy))+unsigned(ring->at(dx+2,dy+2));
        auto facts=relations(a,s,true);check(facts["pixels"]["intersection"]==expected,"translated sparse intersection oracle");
        check(facts["inside"]==(expected==2)&&facts["outside"]==(expected<2),"translated sparse containment oracle");
    }
    std::map<int,Shape> shapes{{100,anchor},{1,box(15,2,20,8)},{2,box(11,1,12,2)},{3,box(-2,1,-1,2)}};
    std::vector<ordered_json> refs;for(int id:{1,2,3,100})refs.push_back({{"id",id},{"token",id+1}});
    size_t reads=0;ShapeReader read=[&](int id,const ordered_json&,bool){++reads;return shapes.at(id);};
    ordered_json p={{"reference",{{"node",{{"id",100},{"token",101}}}}},{"metrics",{{{"field","distance"},{"min",0},{"max",5}}}},{"orderBy","distance"}};
    validate(p);auto result=filter(p,refs,read);
    check(result.matches.size()==3&&result.matches[0].index==1&&result.matches[1].index==2&&result.matches[2].index==0,"distance sort is stable and excludes reference");
    check(result.summary["candidateCount"]==3&&result.summary["complete"]==true,"complete summary");
    p["includeReference"]=true;result=filter(p,refs,read);check(result.matches.size()==4&&result.matches[0].index==3,"include reference opt-in");
    p["metrics"]={{{"field","centerDelta.x"},{"absolute",true},{"min",5.5},{"max",6.5}}};result=filter(p,refs,read);
    check(result.matches.size()==2,"absolute signed metric range");
    Shape unknown;unknown.reason="missing_resource";shapes[2]=unknown;Shape empty;empty.reason="fully_clipped";shapes[3]=empty;
    result=filter(p,refs,read);check(result.summary["emptyCount"]==1&&result.summary["unavailableCount"]==1&&result.summary["complete"]==false,"empty and unknown differ");
    check(result.summary["unavailableExamples"][0]["object"]["id"]==2,"unknown identity retained");
    p["candidateBounds"]={{"kind","visual"}};p["maxCandidates"]=2;reads=0;
    bool refused=false;try{filter(p,refs,read);}catch(const Error& e){refused=e.code=="candidate_limit_exceeded"&&e.details["candidateCount"]==4;}
    check(refused&&reads==0,"budget refuses before any raster probe");
    p.erase("maxCandidates");shapes[100]=unknown;refused=false;
    try{filter(p,refs,read);}catch(const Error& e){refused=e.code=="reference_geometry_unavailable";}check(refused,"unknown reference rejects entire query");
    for(const auto& invalid:std::vector<ordered_json>{
        {{"reference",{{"rect",{{"left",0},{"top",0},{"width",0},{"height",1}}}}},{"relations",{"inside"}}},
        {{"reference",{{"node",{{"id",100},{"token",101}}}}}},
        {{"reference",{{"node",{{"id",100},{"token",101}}}}},{"mode","pixels"},{"relations",{"inside"}}},
        {{"reference",{{"node",{{"id",100},{"token",101}}}}},{"metrics",{{{"field","distance"},{"min",5},{"max",4}}}}}}) {
        bool rejected=false;try{validate(invalid);}catch(const Error&){rejected=true;}check(rejected,"invalid spatial arguments rejected");
    }
    MaskCache cache;std::shared_ptr<const PixelMask> pinned;
    for(int i=0;i<36;++i){auto mask=std::make_shared<PixelMask>(0,0,4000,4000);mask->set(0,0);if(i==0)pinned=mask;cache.put({i,"image","clipped"},mask);}
    check(cache.used<=MaskCache::capacity&&!cache.get({0,"image","clipped"})&&pinned->at(0,0),"LRU bounded, in-flight reference remains valid");
    auto recent=cache.get({10,"image","clipped"});cache.put({40,"image","clipped"},std::make_shared<PixelMask>(0,0,4000,4000));
    check(bool(cache.get({10,"image","clipped"})),"LRU promotes reads");cache.clear();check(cache.used==0&&cache.entries.empty(),"frame invalidation releases cache");
    p={{"reference",{{"rect",{{"left",0},{"top",0},{"width",10},{"height",10}}}}},{"relations",{"inside"}}};
    refs.clear();for(int i=0;i<300;++i)refs.push_back({{"id",i+1000},{"token",i+1}});
    result=filter(p,refs,[&](int,const ordered_json&,bool){return box(1,1,2,2);});
    check(result.matches.size()==300,"control-only candidates are not limited by the pixel budget");
    result=filter(p,refs,[&](int,const ordered_json&,bool){Shape s;s.reason="missing_resource";return s;});
    check(result.summary["unavailableCount"]==300&&result.summary["unavailableExamples"].size()==20,"unknown diagnostics are bounded without losing counts");
    p["reference"]["rect"]={{"left",-1e308},{"top",0},{"width",1},{"height",1}};
    result=filter(p,refs,[&](int,const ordered_json&,bool){return box(1e308,0,1.1e308,1);});
    check(result.matches.empty()&&result.summary["unavailableReasons"]["geometry_overflow"]==300,"nonfinite derived metrics are unknown, not JSON null matches");
    p["reference"]["rect"]={{"left",0},{"top",0},{"width",1e20},{"height",1e20}};p["mode"]="pixels";p["candidateBounds"]={{"kind","image"}};p["maxCandidates"]=1000;
    bool countOverflow=false;try{filter(p,refs,[&](int,const ordered_json&,bool){return c;});}catch(const Error& e){countOverflow=e.code=="reference_geometry_unavailable";}
    check(countOverflow,"oversized reference never returns a fabricated saturated pixel count");
    std::cout<<checks<<" spatial checks passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}}
