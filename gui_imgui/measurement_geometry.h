#pragma once
#include "json_util.h"
#include <algorithm>
#include <cmath>

namespace prefab_ai {
inline ordered_json rectangle(double l,double t,double r,double b) {
    return {{"left",l},{"top",t},{"right",r},{"bottom",b},{"width",r-l},{"height",b-t}};
}
inline ordered_json measurementGeometry(const ordered_json& a,const ordered_json& b) {
    const double al=a.at("left"),at=a.at("top"),ar=a.at("right"),ab=a.at("bottom");
    const double bl=b.at("left"),bt=b.at("top"),br=b.at("right"),bb=b.at("bottom");
    const double ox=std::min(ar,br)-std::max(al,bl),oy=std::min(ab,bb)-std::max(at,bt);
    const bool ac=al<=bl&&at<=bt&&ar>=br&&ab>=bb,bc=bl<=al&&bt<=at&&br>=ar&&bb>=ab;
    const char* relation=ac&&bc?"equal":ac?"a_contains_b":bc?"b_contains_a":
        ox<0||oy<0?"separated":ox==0||oy==0?"touching":"overlapping";
    return {{"relation",relation},{"gap",{{"x",std::max(0.,-ox)},{"y",std::max(0.,-oy)}}},
        {"overlap",{{"width",std::max(0.,ox)},{"height",std::max(0.,oy)},{"area",std::max(0.,ox)*std::max(0.,oy)}}},
        {"centerDelta",{{"x",(bl+br-al-ar)/2},{"y",(bt+bb-at-ab)/2}}},
        {"edgeDelta",{{"left",bl-al},{"right",br-ar},{"top",bt-at},{"bottom",bb-ab}}},
        {"insets",{{"aOuter",{{"left",bl-al},{"right",ar-br},{"top",bt-at},{"bottom",ab-bb}}},
                   {"bOuter",{{"left",al-bl},{"right",br-ar},{"top",at-bt},{"bottom",bb-ab}}}}}};
}
}
