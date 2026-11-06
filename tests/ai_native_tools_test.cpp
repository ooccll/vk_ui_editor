#include "ai_completion.h"
#include "editor_commands.h"
#include <iostream>
#include <stdexcept>
#include <chrono>

static void check(bool ok,const char* message) {if(!ok) throw std::runtime_error(message);}
int main() {
    try {
        using namespace prefab_ai;
        check(bool(completionToken("/",1)),"slash start");
        check(!completionToken("C:/folder",9),"path is not a command");
        check(!completionToken("https://host/skill",18),"URL is not a command");
        check(!completionToken("text /skill",11),"slash only at command start");
        check(bool(completionToken("do $skill",9)),"dollar at word start");
        check(!completionToken("foo$skill",9),"embedded dollar");
        check(mentionsSkill("用 $title 完成","title") && !mentionsSkill("$title-extra","title"),"exact skill mentions");
        std::vector<Completion> entries={{"a","title","A","$","a"},{"b","subtitle","B","$","b"},{"c","title","C","/",""}};
        const auto filtered=filterCompletions(entries,completionToken("$tit",4));
        check(filtered.size()==2 && filtered[0].name=="title","prefix ordering and provider syntax");
        const auto root=fs::current_path()/"tests"/"out"/("external-unit-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root); const auto file=root/fs::u8path("中文预制.prefab");
        auto doc=std::make_shared<inspector::EditDocument>();doc->createEmpty();
        check(doc->saveAs(file,false).empty(),"initial save");
        const auto initial=doc->doc.arr;
        check(doc->set(1,"/_name","local unsaved").empty(),"local edit");
        const auto local=doc->doc.arr; const auto oldRevision=doc->revision,oldToken=doc->objectToken(1);
        EditorCommands commands;commands.bind(doc,{1},root.u8string());commands.configureTurn("test",Permission::AutoEdit);
        auto import=[&](const char* name) {
            auto value=initial;value[1]["_name"]=name;
            const auto bytes=value.dump();std::string error;
            check(writeFileBin(file,bytes,error),"external write");
            PrefabDoc next;check(next.loadBytes(bytes,file).empty(),"parse external snapshot");
            check(doc->applyExternalSnapshot(std::move(next),bytes).empty(),"apply external snapshot");
            commands.externalDocumentChanged(doc->identity());
        };
        import("external one");
        check(!doc->dirty() && doc->objectToken(1)!=oldToken && doc->revision>oldRevision,"new disk baseline and tokens");
        const auto externalOne=doc->doc.arr;
        const auto stale=commands.call("prefab_apply_operations",{{"turnId","test"},{"documentId",doc->identity()},{"expectedRevision",oldRevision},{"requestId","old"},{"operations",ordered_json::array({{{"op","set_property"},{"object",{{"id",1},{"token",oldToken}}},{"path","/_name"},{"value","wrong"}}})}});
        check(!stale.value("ok",true),"old MCP edit rejected");
        check(commands.verificationStatus().value("required",false),"external changes invalidate evidence");
        check(doc->undo() && doc->doc.arr==local && doc->dirty(),"undo restores unsaved local state");
        std::string disk,error;check(readFileBin(file,disk,error) && disk==doc->sourceBytes,"undo does not write disk");
        const auto undoRevision=doc->revision;PrefabDoc same;check(same.loadBytes(disk,file).empty(),"same parse");
        check(doc->applyExternalSnapshot(std::move(same),disk).empty() && doc->revision==undoRevision && doc->doc.arr==local,"same disk version does not undo the undo");
        check(doc->redo() && doc->doc.arr==externalOne && !doc->dirty(),"redo external one");
        import("external two");const auto externalTwo=doc->doc.arr;
        check(doc->undo() && doc->doc.arr==externalOne,"second reload is separate undo step");
        check(doc->undo() && doc->doc.arr==local,"first reload remains in history");
        check(doc->undo() && doc->doc.arr==initial,"original edit history retained");
        check(doc->redo() && doc->redo() && doc->redo() && doc->doc.arr==externalTwo,"redo all versions");
        check(doc->undo() && doc->save().empty() && !doc->dirty(),"save undone version against latest disk baseline");
        PrefabDoc invalid;invalid.path=file;invalid.arr=ordered_json::array();
        const auto before=doc->revision;
        check(!doc->applyExternalSnapshot(std::move(invalid),"[]").empty() && doc->revision==before,"invalid reload preserves state");
        std::cout<<"PASS native completion and external snapshot/undo scenarios\n";
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
