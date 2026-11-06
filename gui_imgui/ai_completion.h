#pragma once
#include "json.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace prefab_ai {
struct Completion {
    std::string id, name, description, trigger, path;
};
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
    const std::string marker="$"+name;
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
    const auto query=completionLower(token.query);
    for(const auto& entry:entries) if(entry.trigger==token.trigger &&
        (completionLower(entry.name).find(query)!=std::string::npos || completionLower(entry.description).find(query)!=std::string::npos)) result.push_back(entry);
    std::stable_sort(result.begin(),result.end(),[&](const Completion& a,const Completion& b) {
        const bool ap=completionLower(a.name).find(query)==0, bp=completionLower(b.name).find(query)==0;
        return ap!=bp ? ap : a.name!=b.name ? a.name<b.name : a.path<b.path;
    });
    return result;
}
}
