#pragma once
#include "json.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace prefab_ai {
enum class InteractionMode { Execute, Plan };
inline const char* modeName(InteractionMode mode) { return mode == InteractionMode::Plan ? "plan" : "execute"; }
enum class CompletionKind { Command, Skill, Local };
struct Completion {
    std::string id, name, description, trigger, path;
    CompletionKind kind = CompletionKind::Command;
    std::string invocation;
    std::vector<std::string> aliases;
    bool isSkill() const { return kind == CompletionKind::Skill || (trigger == "$" && !path.empty()); }
    bool operator==(const Completion& other) const {
        return id==other.id && name==other.name && description==other.description && trigger==other.trigger &&
            path==other.path && kind==other.kind && invocation==other.invocation && aliases==other.aliases;
    }
};
inline Completion completionFromJson(const nlohmann::ordered_json& item) {
    Completion result{item.value("id",""),item.value("name",""),item.value("description",""),item.value("trigger","/"),item.value("path","")};
    const auto kind=item.value("kind","");
    result.kind=kind=="skill" || (result.trigger=="$" && !result.path.empty()) ? CompletionKind::Skill : CompletionKind::Command;
    result.invocation=item.value("invocation",result.trigger+result.name);
    if(item.contains("aliases") && item["aliases"].is_array()) for(const auto& alias:item["aliases"]) if(alias.is_string()) result.aliases.push_back(alias.get<std::string>());
    return result;
}
inline bool localCommand(const std::string& name) { return name=="plan" || name=="execute" || name=="default" || name=="new" || name=="model"; }
inline std::vector<Completion> completionCatalog(const std::vector<Completion>& native) {
    std::vector<Completion> result={
        {"local:plan","plan","进入计划模式：只查询和规划","/","",CompletionKind::Local},
        {"local:execute","execute","切回执行模式","/","",CompletionKind::Local,"",{"default"}},
        {"local:new","new","新建对话，保留当前对话","/","",CompletionKind::Local},
        {"local:model","model","选择模型与推理档位","/","",CompletionKind::Local}};
    for(const auto& entry:native) if(entry.isSkill() || !localCommand(entry.name)) result.push_back(entry);
    return result;
}
struct CompletionToken {
    int begin = -1, end = -1;
    std::string trigger, query;
    explicit operator bool() const { return begin >= 0; }
};
inline bool completionSpace(unsigned char c) { return c < 128 && std::isspace(c); }
inline bool completionName(unsigned char c) {
    return c >= 128 || std::isalnum(c) || c == '_' || c == '-' || c == ':' || c == '.';
}
inline CompletionToken completionToken(const std::string& text, int cursor) {
    CompletionToken result;
    if(cursor < 0 || cursor > int(text.size())) return result;
    int start=cursor;
    while(start>0 && completionName(static_cast<unsigned char>(text[start-1]))) --start;
    if(start==0 || (text[start-1]!='/' && text[start-1]!='$')) return result;
    --start;
    if(text[start]=='/') {
        for(int i=0;i<start;++i) if(!completionSpace(text[i])) return result;
    } else if(start>0 && !completionSpace(text[start-1])) return result;
    int end=cursor;
    while(end<int(text.size()) && completionName(static_cast<unsigned char>(text[end]))) ++end;
    result.begin=start; result.end=end; result.trigger=text.substr(start,1);
    result.query=text.substr(start+1,cursor-start-1); return result;
}
inline bool mentionsSkill(const std::string& text,const std::string& name) {
    for(const auto& marker:{"$"+name,"/skill:"+name})
    for(size_t at=0;(at=text.find(marker,at))!=std::string::npos;++at)
        if((at==0 || completionSpace(text[at-1])) &&
           (at+marker.size()==text.size() || !completionName(text[at+marker.size()]))) return true;
    return false;
}
inline std::string completionLower(std::string value) {
    for(auto& c:value) if(static_cast<unsigned char>(c)<128) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}
inline std::vector<Completion> filterCompletions(const std::vector<Completion>& entries,const CompletionToken& token) {
    std::vector<Completion> result;
    if(!token) return result;
    auto query=completionLower(token.query);
    const bool skillsOnly=token.trigger=="$" || query.rfind("skill:",0)==0;
    if(query.rfind("skill:",0)==0) query.erase(0,6);
    for(const auto& entry:entries) {
        if(skillsOnly && !entry.isSkill()) continue;
        bool matches=completionLower(entry.name).find(query)!=std::string::npos || completionLower(entry.description).find(query)!=std::string::npos;
        for(const auto& alias:entry.aliases) matches|=completionLower(alias).find(query)!=std::string::npos;
        if(matches) result.push_back(entry);
    }
    std::stable_sort(result.begin(),result.end(),[&](const Completion& a,const Completion& b) {
        const auto group=[](const Completion& c){return c.isSkill()?2:c.kind==CompletionKind::Local?0:1;};
        if(group(a)!=group(b)) return group(a)<group(b);
        if(a.kind==CompletionKind::Local && b.kind==CompletionKind::Local && query.empty()) return false;
        const bool ap=completionLower(a.name).find(query)==0, bp=completionLower(b.name).find(query)==0;
        return ap!=bp ? ap : a.name!=b.name ? a.name<b.name : a.path<b.path;
    });
    return result;
}
// Display tokens are translated only after resolving the exact catalog entry.
inline std::string replaceSkillToken(std::string text,const Completion& skill,const std::string& replacement) {
    for(const auto& marker:{"/skill:"+skill.name,"$"+skill.name}) {
        for(size_t at=0;(at=text.find(marker,at))!=std::string::npos;) {
            if((at==0 || completionSpace(text[at-1])) && (at+marker.size()==text.size() || !completionName(text[at+marker.size()]))) {
                text.replace(at,marker.size(),replacement);at+=replacement.size();
            } else at+=marker.size();
        }
    }
    return text;
}
inline bool resolveSkills(const std::string& input,const std::vector<Completion>& catalog,const std::vector<Completion>& selected,
                          bool codex,std::string& text,std::vector<Completion>& skills,std::string& error) {
    text=input; skills.clear();
    std::vector<std::string> names;
    for(size_t at=0;at<input.size();++at) {
        if(at && !completionSpace(input[at-1])) continue;
        const size_t prefix=input.compare(at,7,"/skill:")==0?7:input[at]=='$'?1:0;
        if(!prefix) continue;
        size_t end=at+prefix;while(end<input.size() && completionName(input[end])) ++end;
        const auto name=input.substr(at+prefix,end-at-prefix);
        if(name.empty()) {if(prefix==7) {error="请先选择一个 Skill。";return false;}continue;}
        if(prefix==1) {
            bool known=false;for(const auto& entry:catalog) if(entry.isSkill() && entry.name==name)known=true;
            for(const auto& entry:selected) if(entry.name==name)known=true;
            if(!known) {at=end-1;continue;} // Currency and shell variables are ordinary text.
        }
        if(std::find(names.begin(),names.end(),name)==names.end()) names.push_back(name);
        if(!codex && input.find_first_not_of(" \t\r\n")!=at) {error="当前通道的 Skill 必须放在需求开头，且每轮只能调用一个。";return false;}
        at=end-1;
    }
    for(const auto& name:names) {
        std::vector<Completion> matches;
        for(const auto& entry:catalog) if(entry.isSkill() && entry.name==name) matches.push_back(entry);
        if(matches.empty()) {error="所选 Skill 已不可用，请重新选择："+name;return false;}
        const Completion* chosen=nullptr;bool hadSelection=false;
        for(const auto& ref:selected) if(ref.name==name) {hadSelection=true;for(const auto& entry:matches) if(entry.id==ref.id && entry.path==ref.path) chosen=&entry;}
        if(hadSelection && !chosen) {error="所选 Skill 来源已不可用，请重新选择："+name;return false;}
        if(!chosen && matches.size()==1) chosen=&matches.front();
        if(!chosen) {error="Skill 名称重复，请从候选列表选择具体来源："+name;return false;}
        if(!codex && matches.size()>1) for(const auto& entry:matches) if(entry.id!=chosen->id && entry.invocation==chosen->invocation) {
            error="CLI 未提供同名 Skill 的独立调用名称，无法确定来源："+name;return false;
        }
        skills.push_back(*chosen);
        const auto invocation=codex?"$"+name:chosen->invocation.empty()?chosen->trigger+name:chosen->invocation;
        text=replaceSkillToken(text,*chosen,invocation);
    }
    return true;
}
}
