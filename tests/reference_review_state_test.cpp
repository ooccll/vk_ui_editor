#include "gui_imgui/ai_reference_review.h"
#include <iostream>
int main() {
    using J=ordered_json;
    prefab_ai::ReferenceReviews reviews;
    std::map<std::string,std::string> stamps{{"a","a1"},{"b","b1"}};
    auto stamp=[&](const std::string& doc){return stamps.at(doc);};
    auto host=[](const J& a)->J {
        if(a["action"]=="register") {
            J group={{"key","text"},{"nodes",J::array({J{{"id",2},{"token",3}}})},{"checks",J::array({"position"})}};
            return {{"ok",true},{"groups",J::array({group})}};
        }
        return {{"ok",true},{"rect",{{"left",0},{"top",0},{"width",100},{"height",100}}}};
    };
    auto run=[&](const std::string& doc,const std::string& action,const J& p){return reviews.execute(doc,"reference.review."+action,p,host,stamp);};
    auto expect=[](bool ok){if(!ok)throw std::runtime_error("reference review assertion failed");};
    auto rejected=[&](auto f){bool threw=false;try{f();}catch(const std::exception&){threw=true;}expect(threw);};
    reviews.beginRegistration("a");
    expect(reviews.registrationPending("a")&&!reviews.registrationPending("b"));
    expect(reviews.status(stamp,"a")["required"]==true);
    auto failed=[](const J&)->J{return {{"ok",false},{"error",{{"code","reference_review_incomplete"},{"message","empty group"}}}};};
    reviews.execute("a","reference.review.register",J::object(),failed,stamp);
    expect(reviews.registrationPending("a"));
    expect(reviews.status(stamp,"a")["pendingRegistrations"][0]["error"]["code"]=="reference_review_incomplete");
    run("a","register",J::object());run("b","register",J::object());
    expect(!reviews.registrationPending("a")&&!reviews.registrationPending("b"));
    auto p=J{{"reviewId","review-1"},{"group","text"}};
    rejected([&]{run("b","capture",p);});
    auto cap=run("a","capture",p);p["evidenceIds"]=J::array({cap["evidenceId"]});
    p["assessments"]=J::array({{{"check","position"},{"verdict","unknown"},{"basis","Cannot confirm"},{"deviation",{{"x",nullptr},{"y",nullptr},{"spacing",nullptr}}}}});
    for(int i=0;i<3;++i)expect(run("a","submit",p).value("needsUserInput",false)==(i==2));
    expect(reviews.status(stamp,"a")["required"]==true);
    p["assessments"][0]["verdict"]="matched";p["assessments"][0]["deviation"]["x"]=2;
    rejected([&]{run("a","submit",p);});
    p["assessments"][0]["deviation"]["x"]=0;run("a","submit",p);
    expect(reviews.status(stamp,"a")["required"]==false);
    expect(reviews.status(stamp)["required"]==true); // b still pending
    stamps["a"]="resource-refresh";expect(reviews.status(stamp,"a")["required"]==true);
    rejected([&]{run("a","submit",p);});
    reviews.clear();expect(reviews.status(stamp)["required"]==false);
    rejected([&]{run("a","capture",p);});
    std::cout<<"PASS reference state: document isolation, unknown, nonzero, repeated failures, stale resources, turn reset\n";
}
