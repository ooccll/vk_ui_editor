#include "gui_imgui/measurement_geometry.h"
#include <iostream>
#include <stdexcept>
using namespace prefab_ai;
int main() {
    int checks=0;auto check=[&](bool b){++checks;if(!b)throw std::runtime_error("geometry check "+std::to_string(checks));};
    auto a=rectangle(0,0,100,80);
    struct Case {ordered_json b;const char* relation;double gx,gy,area;};
    for(const auto& c:std::vector<Case>{{rectangle(120,90,150,110),"separated",20,10,0},
        {rectangle(100,0,120,30),"touching",0,0,0},{rectangle(90,70,120,100),"overlapping",0,0,100},
        {rectangle(10,20,70,60),"a_contains_b",0,0,2400},{rectangle(-10,-10,110,90),"b_contains_a",0,0,8000},
        {a,"equal",0,0,8000}}) {
        auto m=measurementGeometry(a,c.b),reverse=measurementGeometry(c.b,a);
        check(m["relation"]==c.relation);check(m["gap"]["x"]==c.gx&&m["gap"]["y"]==c.gy);check(m["overlap"]["area"]==c.area);
        check(m["gap"]==reverse["gap"]&&m["overlap"]==reverse["overlap"]);
        for(const char* axis:{"x","y"})check(double(m["centerDelta"][axis])==-double(reverse["centerDelta"][axis]));
        for(const char* edge:{"left","right","top","bottom"})check(double(m["edgeDelta"][edge])==-double(reverse["edgeDelta"][edge]));
        check(m["insets"]["aOuter"]==reverse["insets"]["bOuter"]);
    }
    auto overflow=measurementGeometry(a,rectangle(-3,12,105,79));
    check(overflow["insets"]["aOuter"]==ordered_json({{"left",-3},{"right",-5},{"top",12},{"bottom",1}}));
    auto fractional=measurementGeometry(a,rectangle(100.25,2,110,6));check(fractional["gap"]["x"]==.25);
    std::cout<<checks<<" geometry checks passed\n";
}
