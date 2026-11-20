#include "lua_analyzer.h"
#include "prefab_id_resolver.h"

#include <cstdio>
#include <fstream>
#include <future>
#include <stdexcept>

namespace {

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void expectWidget(const pr::LuaAnalysis* result, const std::string& name) {
    require(result && result->widgets.size() == 1, "expected one widget");
    const auto& widget = result->widgets.front();
    require(widget.prefabName == name && widget.parentVar == "container", "wrong widget or host");
}

void checkPrefabTables() {
    const pr::PrefabIdResolver partial("project-a");
    require(partial.nameToId().at("Shared") == 10 && partial.idToInfo().empty(), "partial table load");
    const pr::PrefabIdResolver other("project-b");
    require(other.nameToId().at("Shared") == 20 && other.idToInfo().at(20).filePath == "B.prefab.ccreator",
            "tables leaked between projects");

    fs::rename("project-a/Lua/Def/PREFAB_ID.lua", "project-a/moved_ids.lua");
    expectWidget(pr::cachedLuaFileAnalysis("project-a/Lua/Def/PREFAB_ID.lua"), "WidgetFromIdFile");
    std::ofstream("project-a/Lua/Tab/UIPrefabTab.lua")
        << R"([10] = {["szFilePath"] = "A.prefab.ccreator", ["szPrefabName"] = "Shared"})";
    const pr::PrefabIdResolver recovered("PROJECT-A");
    require(recovered.nameToId().at("Shared") == 10 && recovered.idToInfo().at(10).filePath == "A.prefab.ccreator",
            "retrying missing table lost the previously loaded table");
    require(other.idToInfo().at(20).filePath == "B.prefab.ccreator", "other project's mapping changed");
}

} // namespace

// Run through lua_cache.py, which creates the fixtures and checks per-file profile counts.
int main() {
    try {
        const fs::path script = fs::absolute("project-a/Shared.lua");
        const fs::path alias = "PROJECT-A/./SHARED.LUA";
        std::vector<pr::LuaScriptCall> calls{{"sourceHost", "Show", {{1, {"WidgetA"}}}, 12}};

        // Race a background page and the foreground's first read of the same script.
        std::promise<void> ready, start;
        auto gate = start.get_future();
        auto background = std::async(std::launch::async, [&] {
            ready.set_value();
            gate.wait();
            return pr::cachedLuaFileAnalysis(alias, &calls);
        });
        ready.get_future().wait();
        start.set_value();
        expectWidget(pr::cachedLuaFileAnalysis(script, &calls), "WidgetA");
        expectWidget(background.get(), "WidgetA");

        // Even a previously unseen argument must be evaluated against the in-memory source.
        fs::rename(script, script.parent_path() / "moved.lua");
        calls.front().targetVar = "anotherHost";
        calls.front().lineNumber = 24;
        expectWidget(pr::cachedLuaFileAnalysis(alias, &calls), "WidgetA");
        calls.front().prefabArgs[1] = {"WidgetB"};
        expectWidget(pr::cachedLuaFileAnalysis(script, &calls), "WidgetB");
        const auto legacy = pr::analyzeLuaFileDetailed(alias, &calls);
        expectWidget(&legacy, "WidgetB");
        const auto* withoutArgs = pr::cachedLuaFileAnalysis(script);
        require(withoutArgs && withoutArgs->widgets.empty(), "empty context must succeed without widgets");
        require(pr::analyzeLuaFile(alias).empty(), "context leaked into legacy API");

        expectWidget(pr::cachedLuaFileAnalysis("project-b/Shared.lua"), "WidgetOther");
        require(!pr::cachedLuaFileAnalysis("retry.lua"), "missing file must report failure");
        std::ofstream("retry.lua") << "UIHelper.AddPrefab(PREFAB_ID.WidgetRetry, self.container)\n";
        expectWidget(pr::cachedLuaFileAnalysis("retry.lua"), "WidgetRetry");
        checkPrefabTables();
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
