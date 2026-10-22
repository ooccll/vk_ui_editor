#pragma once
#include "prefab_edit.h"
#include <functional>
#include <map>

namespace prefab_ai {
// Separate from ordinary read evidence: only a fresh, covered pair and an explicit
// per-check model judgement can complete a registered reference task.
class ReferenceReviews {
    struct Group { ordered_json spec, captures=ordered_json::array(), assessment; std::string stamp, lastUnresolved; int failures=0; };
    struct Review { std::string document; ordered_json registration; std::map<std::string,Group> groups; };
    std::map<std::string,Review> reviews_;
    unsigned serial_=0, evidence_=0;
    static void check(bool ok,const char* message) { if(!ok)throw std::runtime_error(message); }
public:
    using Callback=std::function<ordered_json(const ordered_json&)>;
    using Stamp=std::function<std::string(const std::string&)>;
    void clear(){reviews_.clear();serial_=evidence_=0;}
    ordered_json status(const Stamp& stamp,const std::string& document="")const {
        auto rows=ordered_json::array();bool pending=false;
        for(const auto& entry:reviews_) {
            const auto& r=entry.second;if(!document.empty()&&r.document!=document)continue;
            std::string current;try{if(stamp)current=stamp(r.document);}catch(...){ }
            for(const auto& pair:r.groups) {
                const auto& g=pair.second;
                bool fresh=!current.empty()&&g.stamp==current;
                bool done=fresh&&!g.assessment.is_null()&&g.assessment.value("matched",false);
                pending|=!done;
                rows.push_back({{"reviewId",entry.first},{"documentId",r.document},{"group",pair.first},
                    {"checks",g.spec["checks"]},{"targets",g.spec["nodes"]},{"complete",done},{"fresh",fresh},
                    {"status",done?"modelJudgedMatched":g.captures.empty()?"captureRequired":!fresh?"stale":"assessmentRequired"},
                    {"assessment",g.assessment},{"consecutiveUnresolved",g.failures},{"needsUserInput",g.failures>=3}});
            }
        }
        return {{"required",pending},{"groups",rows},{"note","局部图与覆盖由工具核验；是否符合由 AI 判断，不是自动像素一致证明。"}};
    }
    ordered_json execute(const std::string& document,const std::string& command,const ordered_json& p,
                         const Callback& host,const Stamp& stamp) {
        check(bool(host)&&bool(stamp),"参考图复核宿主未连接");
        if(command=="reference.review.register") {
            auto registered=host({{"action","register"},{"documentId",document},{"parameters",p}});
            if(!registered.value("ok",false))return registered;
            Review review;review.document=document;review.registration=registered;
            for(const auto& group:registered.at("groups")) {
                auto key=group.at("key").get<std::string>();check(!review.groups.count(key),"复核区域 key 重复");
                review.groups[key].spec=group;
            }
            auto id="review-"+std::to_string(++serial_);reviews_[id]=std::move(review);
            registered["reviewId"]=id;return registered;
        }
        const auto id=p.at("reviewId").get<std::string>();auto it=reviews_.find(id);
        check(it!=reviews_.end()&&it->second.document==document,"复核任务不存在或不属于当前文档");
        auto& r=it->second;const auto key=p.at("group").get<std::string>();auto found=r.groups.find(key);
        check(found!=r.groups.end(),"未登记该复核区域");auto& g=found->second;
        if(command=="reference.review.capture") {
            auto result=host({{"action","capture"},{"documentId",document},{"parameters",p},
                {"registration",r.registration},{"group",g.spec}});
            if(!result.value("ok",false))return result;
            const auto current=stamp(document);check(!current.empty(),"无法取得复核帧标识");
            if(g.stamp!=current){g.captures=ordered_json::array();g.assessment=nullptr;}
            check(g.captures.size()<64,"该区域截图过多，请开始新的复核轮次");
            g.stamp=current;g.assessment=nullptr;
            auto evidence="reference-evidence-"+std::to_string(++evidence_);
            result["evidenceId"]=evidence;result["reviewId"]=id;result["group"]=key;
            // Keep only metadata; images never accumulate in review state.
            auto receipt=result;receipt.erase("content");g.captures.push_back(receipt);
            return result;
        }
        check(command=="reference.review.submit","未知参考图复核命令");
        check(!g.stamp.empty()&&g.stamp==stamp(document),"复核证据已过期，请重新 capture");
        auto evidence=ordered_json::array();
        for(const auto& wanted:p.at("evidenceIds")) {
            bool exists=false;for(const auto& item:g.captures)if(item["evidenceId"]==wanted){evidence.push_back(item);exists=true;break;}
            check(exists,"证据不属于该区域的最新截图");
        }
        auto coverage=host({{"action","coverage"},{"documentId",document},{"registration",r.registration},
            {"group",g.spec},{"captures",evidence}});
        if(!coverage.value("ok",false))return coverage;
        std::set<std::string> checked;bool matched=true;
        for(const auto& item:p.at("assessments")) {
            const auto kind=item.at("check").get<std::string>();
            check(std::find(g.spec["checks"].begin(),g.spec["checks"].end(),kind)!=g.spec["checks"].end(),"提交了未登记检查项");
            check(checked.insert(kind).second,"检查项重复");
            check(!item.at("basis").get<std::string>().empty(),"必须说明局部图判断依据");
            bool zero=true;for(const auto& delta:item.at("deviation"))if(!delta.is_null()&&delta.get<double>()!=0)zero=false;
            check(item["verdict"]!="matched"||zero,"存在已知位置偏差，不能判断符合");
            matched&=item["verdict"]=="matched";
        }
        check(checked.size()==g.spec["checks"].size(),"未提交全部登记检查项");
        auto signature=ordered_json::array();
        for(const auto& item:p["assessments"])signature.push_back({{"check",item["check"]},{"verdict",item["verdict"]},{"deviation",item["deviation"]}});
        const auto unresolved=signature.dump();
        if(!matched){g.failures=g.lastUnresolved==unresolved?g.failures+1:1;g.lastUnresolved=unresolved;}
        else {g.failures=0;g.lastUnresolved.clear();}
        g.assessment={{"matched",matched},{"assessments",p["assessments"]},{"evidenceIds",p["evidenceIds"]}};
        return {{"ok",true},{"matched",matched},{"needsUserInput",g.failures>=3},
            {"note",matched?"已完成局部复核，AI 判断符合":"仍有偏差或无法确认；继续修正，连续三次未解决时向用户说明阻碍。"}};
    }
};
}
