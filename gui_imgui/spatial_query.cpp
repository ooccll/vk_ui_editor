#include "spatial_query.h"
#include <cmath>
#include <limits>

namespace prefab_ai::spatial {
namespace {
void validateBounds(const ordered_json& spec) {
    if(spec.value("kind","control")=="control"&&spec.value("clip","unclipped")!="unclipped")throw Error("invalid_arguments","控件框只支持 unclipped");
}
ordered_json normalized(const ordered_json& spec) {return {{"kind",spec.value("kind","control")},{"clip",spec.value("clip","unclipped")}};}
double metric(const ordered_json& metrics,const std::string& field) {
    const ordered_json* value=&metrics;size_t start=0;
    do {const auto end=field.find('.',start);value=&value->at(field.substr(start,end==std::string::npos?end:end-start));
        if(end==std::string::npos)break;start=end+1;}while(true);
    return value->get<double>();
}
uint64_t cells(const ordered_json& rect) {
    const double w=std::max(0.,std::ceil(double(rect["right"])-.5)-std::ceil(double(rect["left"])-.5));
    const double h=std::max(0.,std::ceil(double(rect["bottom"])-.5)-std::ceil(double(rect["top"])-.5));
    const long double area=static_cast<long double>(w)*h;
    if(!std::isfinite(area)||area>=static_cast<long double>(UINT64_MAX))
        throw Error("reference_geometry_unavailable","参照矩形像素数超出可计数范围");
    return uint64_t(area);
}
bool containsCell(const Shape& shape,int x,int y) {
    if(shape.pixels)return shape.pixels->at(x,y);
    return x+.5>=double(shape.bounds["left"])&&x+.5<double(shape.bounds["right"])
        &&y+.5>=double(shape.bounds["top"])&&y+.5<double(shape.bounds["bottom"]);
}
bool finiteFacts(const ordered_json& value) {
    if(value.is_number_float())return std::isfinite(value.get<double>());
    if(value.is_structured())for(const auto& child:value)if(!finiteFacts(child))return false;
    return true;
}
}
void validate(const ordered_json& p) {
    if(!p.contains("relations")&&!p.contains("metrics"))throw Error("invalid_arguments","spatial 需要 relations 或 metrics 条件");
    const auto spec=p.value("candidateBounds",ordered_json::object());validateBounds(spec);
    if(p.value("mode","bbox")=="pixels"&&spec.value("kind","control")=="control")throw Error("invalid_arguments","pixels 模式需明确指定候选像素边界类型");
    const auto& reference=p.at("reference");
    if(reference.contains("rect")) {
        const auto& r=reference["rect"];for(const char* k:{"left","top","width","height"})if(!std::isfinite(r.at(k).get<double>()))throw Error("invalid_arguments","矩形必须使用有限数值");
        const double right=double(r["left"])+double(r["width"]),bottom=double(r["top"])+double(r["height"]);
        if(double(r["width"])<=0||double(r["height"])<=0||!std::isfinite(right)||!std::isfinite(bottom)||right<=double(r["left"])||bottom<=double(r["top"]))
            throw Error("invalid_arguments","矩形宽高必须为正且边界可表示为有限非退化数值");
    } else validateBounds(reference.value("bounds",ordered_json::object()));
    for(const auto& f:p.value("metrics",ordered_json::array())) {
        if(!f.contains("min")&&!f.contains("max"))throw Error("invalid_arguments","指标必须提供 min 或 max");
        for(const char* key:{"min","max"})if(f.contains(key)&&!std::isfinite(f[key].get<double>()))throw Error("invalid_arguments","指标阈值必须有限");
        if(f.contains("min")&&f.contains("max")&&double(f["min"])>double(f["max"]))throw Error("invalid_arguments","指标 min 不能大于 max");
    }
}
ordered_json relations(const Shape& a,const Shape& b,bool pixels) {
    const auto m=measurementGeometry(a.bounds,b.bounds);const double area=m["overlap"]["area"];
    bool inside=true,contains=true;
    for(const char* side:{"left","right","top","bottom"}) {inside&=double(m["insets"]["aOuter"][side])>=0;contains&=double(m["insets"]["bOuter"][side])>=0;}
    if(!pixels)return {{"inside",inside},{"contains",contains},{"intersects",area>0},{"outside",!inside}};
    if(!b.pixels)throw Error("probe_unavailable","候选像素掩码不可用");
    uint64_t intersection=0;
    const auto& scan=a.pixels&&a.pixels->count<b.pixels->count?a.pixels:b.pixels;
    const Shape& other=scan==b.pixels?a:b;
    // AABB disjointness is a safe rejection, never an acceptance of a pixel relation.
    if(area>0)scan->each([&](int x,int y){if(containsCell(other,x,y))++intersection;});
    const uint64_t aCount=a.pixels?a.pixels->count:cells(a.bounds),bCount=b.pixels->count;
    return {{"inside",bCount>0&&intersection==bCount},{"contains",aCount>0&&intersection==aCount},{"intersects",intersection>0},{"outside",intersection<bCount},
        {"pixels",{{"reference",aCount},{"candidate",bCount},{"intersection",intersection},{"outside",bCount-intersection}}}};
}
Result filter(const ordered_json& p,const std::vector<ordered_json>& candidates,const ShapeReader& read) {
    Result out;const bool pixels=p.value("mode","bbox")=="pixels";
    const auto& ref=p.at("reference");const auto cb=normalized(p.value("candidateBounds",ordered_json::object()));
    const bool hasNode=ref.contains("node");const int referenceId=hasNode?ref["node"]["id"].get<int>():0;
    std::vector<size_t> eligible;for(size_t i=0;i<candidates.size();++i)
        if(!hasNode||p.value("includeReference",false)||candidates[i]["id"]!=referenceId)eligible.push_back(i);
    const size_t budget=p.value("maxCandidates",size_t(200));
    if(cb["kind"]!="control"&&eligible.size()>budget)throw Error("candidate_limit_exceeded","像素候选超过预算，请缩小 root/select 范围或提高 maxCandidates",{{"candidateCount",eligible.size()},{"maxCandidates",budget}});
    Shape anchor;ordered_json reference=ref;
    if(hasNode) {
        const auto rb=normalized(ref.value("bounds",ordered_json::object()));reference["bounds"]=rb;
        anchor=read(referenceId,rb,pixels);
        if(pixels&&rb["kind"]!="control"&&!anchor.pixels){anchor.available=false;if(anchor.reason.empty())anchor.reason="probe_unavailable";}
    } else {const auto& r=ref["rect"];anchor.available=true;anchor.bounds=rectangle(r["left"],r["top"],double(r["left"])+double(r["width"]),double(r["top"])+double(r["height"]));}
    if(!anchor.available||(pixels&&anchor.pixels&&anchor.pixels->count==0))throw Error("reference_geometry_unavailable","空间查询参照没有可用形状",{{"reason",anchor.reason},{"reference",ref}});
    if(pixels&&!anchor.pixels&&cells(anchor.bounds)==0)throw Error("reference_geometry_unavailable","参照矩形不覆盖任何文档像素中心");
    reference["resolvedBounds"]=anchor.bounds;
    auto reasons=ordered_json::object(),examples=ordered_json::array();size_t empty=0,unknown=0;
    auto unavailable=[&](const ordered_json& candidate,const std::string& reason) {
        if(emptyReason(reason))++empty;else {++unknown;reasons[reason]=reasons.value(reason,size_t(0))+1;
            if(examples.size()<20)examples.push_back({{"object",candidate},{"reason",reason}});}
    };
    for(size_t index:eligible) {
        const auto& candidate=candidates[index];const int id=candidate["id"];
        Shape shape=read(id,cb,pixels);
        if(pixels&&shape.available&&(!shape.pixels||!shape.pixels->count)) {
            shape.available=false;shape.reason=shape.pixels?"empty_content":"probe_unavailable";
        }
        if(!shape.available) {
            unavailable(candidate,shape.reason.empty()?"probe_unavailable":shape.reason);
            continue;
        }
        auto metrics=measurementGeometry(anchor.bounds,shape.bounds);
        const double distance=std::hypot(double(metrics["gap"]["x"]),double(metrics["gap"]["y"]));metrics["distance"]=distance;
        if(!finiteFacts(metrics)){unavailable(candidate,"geometry_overflow");continue;}
        bool matched=true;auto metricFacts=ordered_json::array();
        for(const auto& f:p.value("metrics",ordered_json::array())) {
            double value=metric(metrics,f["field"]);if(f.value("absolute",false))value=std::abs(value);
            const bool ok=(!f.contains("min")||value>=double(f["min"]))&&(!f.contains("max")||value<=double(f["max"]));
            matched&=ok;metricFacts.push_back({{"condition",f},{"value",value}});
        }
        if(!matched)continue;
        const auto relation=relations(anchor,shape,pixels);auto hits=ordered_json::array();
        for(const auto& wanted:p.value("relations",ordered_json::array()))if(relation.at(wanted.get<std::string>())==true)hits.push_back(wanted);
        if(p.contains("relations")&&hits.empty())continue;
        ordered_json facts={{"reference",reference},{"candidate",candidate},{"candidateBounds",cb},{"resolvedBounds",shape.bounds},
            {"mode",pixels?"pixels":"bbox"},{"metricsBasis","aabb"},{"relations",relation},{"matchedRelations",hits},{"matchedMetrics",metricFacts},{"metrics",metrics}};
        out.matches.push_back({index,distance,std::move(facts)});
    }
    if(p.value("orderBy","tree")=="distance")std::stable_sort(out.matches.begin(),out.matches.end(),[](const Match& a,const Match& b){return a.distance<b.distance;});
    out.summary={{"reference",reference},{"candidateBounds",cb},{"mode",pixels?"pixels":"bbox"},{"metricsBasis","aabb"},
        {"coordinateSpace","document"},{"unit","px"},{"xDirection","right"},{"yDirection","down"},{"alphaThreshold",32},
        {"candidateCount",eligible.size()},{"emptyCount",empty},{"unavailableCount",unknown},{"unavailableReasons",reasons},{"unavailableExamples",examples},
        {"complete",unknown==0},{"orderBy",p.value("orderBy","tree")},{"maxCandidates",budget}};
    return out;
}
}
