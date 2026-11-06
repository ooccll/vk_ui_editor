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
    std::map<std::string,ordered_json> pendingRegistrations_;
    struct LayoutReads { uint64_t revision=0;std::string stamp;std::map<int,uint64_t> nodes; };
    std::map<std::string,LayoutReads> layoutReads_;
    unsigned serial_=0, evidence_=0;
    static void check(bool ok,const char* message) { if(!ok)throw std::runtime_error(message); }
public:
    using Callback=std::function<ordered_json(const ordered_json&)>;
    using Stamp=std::function<std::string(const std::string&)>;
    void clear(){reviews_.clear();pendingRegistrations_.clear();layoutReads_.clear();serial_=evidence_=0;}
    void externalChanged(const std::string& document) {
        bool hadReview=false;
        for(auto it=reviews_.begin();it!=reviews_.end();) {
            if(it->second.document==document) {hadReview=true;it=reviews_.erase(it);} else ++it;
        }
        layoutReads_.erase(document);
        if(hadReview) pendingRegistrations_[document]={{"message","预制已外部重载，请重新登记参考图复核"}};
    }
    void beginRegistration(const std::string& document){pendingRegistrations_[document]=ordered_json();}
    bool registrationPending(const std::string& document)const{return pendingRegistrations_.count(document)!=0;}
    void registrationError(const std::string& document,const ordered_json& error){pendingRegistrations_[document]=error;}
    void observeLayout(const inspector::EditDocument& doc,const ordered_json& result,const Stamp& stamp) {
        if(!stamp||!result.value("ok",false)||result.value("replayed",false))return;
        const auto* payload=&result;
        if(result.contains("data")&&result["data"].is_object())payload=&result["data"];
        if(!payload->contains("evidence"))return;const auto& e=(*payload)["evidence"];
        if(e.value("documentId",std::string())!=doc.identity()||e.value("revision",uint64_t(-1))!=doc.revision||
           e.value("renderedRevision",uint64_t(-1))!=doc.revision)return;
        const auto current=stamp(doc.identity());if(current.empty())return;
        auto& reads=layoutReads_[doc.identity()];
        if(reads.revision!=doc.revision||reads.stamp!=current){reads.nodes.clear();reads.revision=doc.revision;reads.stamp=current;}
        for(const auto& g:e.value("geometry",ordered_json::array()))if(g.contains("position")&&g.contains("size")&&g.contains("worldBounds")) {
            const int id=g.value("id",-1);const auto token=g.value("token",uint64_t(0));
            if(doc.validObject(id)&&doc.objectToken(id)==token)reads.nodes[id]=token;
        }
    }
    // Only affected reference groups require prereads. A partial unrelated query
    // does not lock ordinary work; missing parent/child facts cannot be inferred.
    ordered_json missingLayout(const inspector::EditDocument& doc,const ordered_json& changes,const Stamp& stamp)const {
        std::set<int> changed;
        for(const auto& row:changes) {
            const auto type=row.value("type",std::string()),property=row.value("property",std::string());
            if(type=="cc.Widget"||type=="cc.Layout"||type=="cc.Label"||type=="cc.RichText"||
               (type=="cc.Node"&&(property=="/_trs"||property=="/_position"||property=="/_lpos"||property=="/_scale"||property=="/_rotation"||property=="/_quat"||property=="/_contentSize"||property=="/_anchorPoint"||property=="/_eulerAngles"||property=="/_skewX"||property=="/_skewY")))
                changed.insert(row.value("nodeId",-1));
        }
        std::map<int,uint64_t> required;
        for(const auto& pair:reviews_)if(pair.second.document==doc.identity())for(const auto& entry:pair.second.groups) {
            const auto& spec=entry.second.spec;bool affected=false;
            const auto chain=spec.value("layoutNodes",spec.value("members",ordered_json::array()));
            for(const auto& n:chain)if(changed.count(n.value("id",-1)))affected=true;
            if(affected)for(const auto& n:chain)required[n["id"].get<int>()]=n["token"].get<uint64_t>();
        }
        const auto found=layoutReads_.find(doc.identity());std::string current;if(stamp)current=stamp(doc.identity());
        const bool fresh=found!=layoutReads_.end()&&!current.empty()&&found->second.revision==doc.revision&&found->second.stamp==current;
        auto missing=ordered_json::array();size_t count=0;
        for(const auto& n:required) {
            if(fresh&&doc.validObject(n.first)&&doc.objectToken(n.first)==n.second&&found->second.nodes.count(n.first)&&found->second.nodes.at(n.first)==n.second)continue;
            ++count;if(missing.size()<100)missing.push_back({{"id",n.first},{"token",n.second},
                {"name",doc.validObject(n.first)?doc.doc.arr[n.first].value("_name",std::string()):std::string()},
                {"reason",fresh?"layout_not_read":"layout_stale_or_not_read"}});
        }
        return {{"required",count!=0},{"revision",doc.revision},{"missingCount",count},{"missing",missing},
            {"hint","先用 node.query detail=compact include=[layout] 读取 missing 的全部节点，或查询目标子树及祖先。按 hasMore/nextOffset 补页；也可分别查缺失节点。旧页、身份/属性读取、工具内部布局和截图像素不能替代父子布局事实。"}};
    }
    ordered_json status(const Stamp& stamp,const std::string& document="")const {
        auto rows=ordered_json::array(),registrations=ordered_json::array();bool pending=false;
        for(const auto& r:pendingRegistrations_)if(document.empty()||r.first==document) {
            pending=true;registrations.push_back({{"documentId",r.first},{"status","pendingRegistration"},{"error",r.second},
                {"hint","修正登记错误并取得 ok=true/reviewId 后才能修改；不要将登记和修改放在未经检查的连续调用中。"}});
        }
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
        return {{"required",pending},{"pendingRegistrations",registrations},{"groups",rows},{"note","局部图与覆盖由工具核验；是否符合由 AI 判断，不是自动像素一致证明。"}};
    }
    ordered_json execute(const std::string& document,const std::string& command,const ordered_json& p,
                         const Callback& host,const Stamp& stamp) {
        check(bool(host)&&bool(stamp),"参考图复核宿主未连接");
        if(command=="reference.review.register") {
            beginRegistration(document);
            auto registered=host({{"action","register"},{"documentId",document},{"parameters",p}});
            if(!registered.value("ok",false)){registrationError(document,registered.value("error",ordered_json()));return registered;}
            Review review;review.document=document;review.registration=registered;
            for(const auto& group:registered.at("groups")) {
                auto key=group.at("key").get<std::string>();check(!review.groups.count(key),"复核区域 key 重复");
                review.groups[key].spec=group;
            }
            auto id="review-"+std::to_string(++serial_);reviews_[id]=std::move(review);
            pendingRegistrations_.erase(document);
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
