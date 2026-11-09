#include "ai_completion.h"
#include <iostream>
#include <stdexcept>
using namespace prefab_ai;
static void check(bool value,const char* message) {if(!value)throw std::runtime_error(message);}
int main() {try {
    std::vector<Completion> entries={
        {"command","zcommand","helper","/",""},
        {"skill-a","alpha","中文 needle","$","C:/a/SKILL.md",CompletionKind::Skill},
        {"skill-b","plan","plan skill","/","C:/b/SKILL.md",CompletionKind::Skill,"/plugin:plan"}};
    const auto catalog=completionCatalog(entries);
    auto list=filterCompletions(catalog,completionToken("/",1));
    check(list.size()==7 && list[0].name=="plan" && list[3].name=="model" && list[4].id=="command" && list[5].isSkill(),"command/skill grouping");
    list=filterCompletions(catalog,completionToken("/skill:pl",9));
    check(list.size()==1 && list[0].id=="skill-b","skill-only prefix and local collision");
    list=filterCompletions(catalog,completionToken("/default",8));
    check(list.size()==1 && list[0].name=="execute","local alias");
    check(filterCompletions(catalog,completionToken("/needle",7)).size()==1,"description match");
    check(filterCompletions(catalog,completionToken("$al",3)).size()==1,"legacy dollar");
    check(!completionToken("C:/alpha",8) && !completionToken("hello /alpha",12),"paths/prose not commands");
    std::string text,error;std::vector<Completion> skills;
    check(resolveSkills("/skill:alpha task",entries,{},true,text,skills,error) && text=="$alpha task" && skills[0].path=="C:/a/SKILL.md","Codex explicit reference");
    check(resolveSkills("/skill:plan task",entries,{},false,text,skills,error) && text=="/plugin:plan task","native invocation");
    entries.push_back({"skill-c","alpha","other","$","C:/c/SKILL.md",CompletionKind::Skill});
    check(!resolveSkills("$alpha task",entries,{},true,text,skills,error),"ambiguous skill rejected");
    check(resolveSkills("$alpha task",entries,{entries.back()},true,text,skills,error) && skills[0].id=="skill-c","selected source retained");
    check(!resolveSkills("/skill:missing task",entries,{},true,text,skills,error),"missing skill rejected");
    check(!resolveSkills("$alpha task",{entries[1]},{entries.back()},true,text,skills,error),"removed source cannot silently switch");
    check(resolveSkills("price $100 and $PATH",entries,{},true,text,skills,error) && skills.empty(),"ordinary dollar text preserved");
    check(!resolveSkills("hello /skill:plan",entries,{},false,text,skills,error),"non-leading native skill rejected");
    check(!mentionsSkill("$alphabet", "alpha") && mentionsSkill("/skill:alpha task","alpha"),"token boundaries");
    std::cout<<"PASS slash filtering, grouping, aliases and exact skill dispatch\n";
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
