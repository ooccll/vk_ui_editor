#include "editor_commands.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
int checks = 0;
void check(bool value, const std::string& message) { ++checks; if (!value) throw std::runtime_error(message); }
void success(const ordered_json& result) { check(result.value("ok", false), result.dump()); }
void failure(const ordered_json& result, const std::string& code) {
    check(!result.value("ok", true) && result["error"]["code"] == code, result.dump());
}
ordered_json ref(const inspector::EditDocument& d, int id) { return {{"id", id}, {"token", d.objectToken(id)}}; }
ordered_json set(const ordered_json& object, const std::string& path, ordered_json value) {
    return {{"op", "set_property"}, {"object", object}, {"path", path}, {"value", std::move(value)}};
}
void operationNamingChecks() {
    const auto schemas = prefab_ai::editorToolSchemas();
    bool found = false;
    for (const auto& tool : schemas) if (tool["name"] == "prefab_apply_operations") {
        const auto& variants = tool["inputSchema"]["properties"]["operations"]["items"]["oneOf"];
        for (const auto& variant : variants) {
            const auto& names = variant["properties"]["op"]["enum"];
            if (names[0] != "set_property") continue;
            check(names == ordered_json::array({"set_property", "setProperty"}), "schema exposes only the exact property alias");
            check(variant["required"] == ordered_json::array({"object", "path", "value", "op"}), "both spellings require identical fields");
            found = true;
        }
    }
    check(found, "property operation schema exists");
    for (const char* spelling : {"set_property", "setProperty"}) {
        auto d = std::make_shared<inspector::EditDocument>(); d->createEmpty();
        prefab_ai::EditorCommands commands; commands.bind(d, {1}, "project");
        commands.configureTurn("naming", prefab_ai::Permission::AutoEdit);
        int sequence = 0, notifications = 0;
        d->onEdited = [&](const inspector::EditDocument&) { ++notifications; };
        auto property = [&](const std::string& path, ordered_json value) {
            auto operation = set(ref(*d, 1), path, std::move(value)); operation["op"] = spelling; return operation;
        };
        auto request = [&](ordered_json operations) { return ordered_json{{"turnId", "naming"}, {"documentId", d->identity()},
            {"expectedRevision", d->revision}, {"requestId", "naming-" + std::to_string(++sequence)}, {"operations", std::move(operations)}}; };
        auto apply = [&](const ordered_json& args) { return commands.call("prefab_apply_operations", args); };
        const auto baseline = d->doc.arr;
        const auto revision = d->revision;
        auto args = request({property("/_name", "First try"), property("/_opacity", 128)});
        const auto originalArgs = args;
        auto result = apply(args); success(result);
        check(args == originalArgs && d->revision == revision + 1 && notifications == 1, "first call commits once without rewriting request");
        check(result["results"][0]["op"] == "set_property" && result["results"][1]["op"] == "set_property", "results use canonical operation name");
        check(d->doc.arr[1]["_name"] == "First try" && d->doc.arr[1]["_opacity"] == 128 &&
              commands.summary()["propertiesChanged"] == 2 && commands.changes().size() == 1, "both spellings edit and count properties");
        const auto edited = d->doc.arr;
        result = apply(args); success(result);
        check(result["replayed"] && d->revision == revision + 1 && notifications == 1 && commands.changes().size() == 1,
              "identical request replays without duplicate edits or details");
        auto renamed = args; renamed["operations"][0]["op"] = std::string(spelling) == "setProperty" ? "set_property" : "setProperty";
        failure(apply(renamed), "duplicate_request");
        check(d->undo() && d->doc.arr == baseline && d->redo() && d->doc.arr == edited, "either spelling is one undo/redo step");
        success(apply(request({property("/_name", "Second edit")})));
        check(commands.summary()["propertiesChanged"] == 2, "same property remains counted once");
        check(d->undo() && d->doc.arr == edited && d->canRedo(), "failed batches start with redo history available");
        const auto beforeFailure = d->revision;
        const auto beforeNotifications = notifications;
        const auto beforeDetails = commands.changes();
        auto unchanged = [&] {
            check(d->doc.arr == edited && d->revision == beforeFailure && notifications == beforeNotifications &&
                  d->canRedo() && commands.changes() == beforeDetails && commands.summary()["propertiesChanged"] == 2,
                  "rejected batch preserves document, history, details and counts");
        };
        failure(apply(request({property("/_name", "Roll back"), property("/_opacity", 999)})), "operation_failed"); unchanged();
        auto missing = property("/_name", "Missing value"); missing.erase("value");
        failure(apply(request({property("/_opacity", 64), missing})), "invalid_arguments"); unchanged();
        auto wrongField = property("/_name", "Wrong object field"); wrongField["target"] = wrongField["object"]; wrongField.erase("object");
        failure(apply(request({wrongField})), "invalid_arguments"); unchanged();
        for (const char* unknown : {"SetProperty", "setproperty", "set_property_typo"}) {
            auto operation = property("/_name", "Unknown spelling"); operation["op"] = unknown;
            failure(apply(request({property("/_opacity", 64), operation})), "unknown_operation"); unchanged();
        }
        commands.configureTurn("naming", prefab_ai::Permission::Confirm);
        args = request({property("/_name", "Approved spelling")});
        failure(apply(args), "approval_required");
        renamed = args; renamed["operations"][0]["op"] = std::string(spelling) == "setProperty" ? "set_property" : "setProperty";
        failure(commands.approve(renamed), "approval_mismatch");
        check(d->doc.arr == edited, "approval does not normalize the original request");
        success(commands.approve(args));
        check(d->doc.arr[1]["_name"] == "Approved spelling", "exact approved spelling succeeds");
    }
}
void validationChecks() {
    auto d = std::make_shared<inspector::EditDocument>(); d->createEmpty();
    int label = -1, lua = -1;
    check(d->addComponent(1, "cc.Label", &label).empty(), "validation Label");
    check(d->addComponent(1, "cc.LuaBind", &lua).empty(), "validation LuaBind");
    prefab_ai::EditorCommands commands; commands.bind(d, {1}, "project");
    int sequence = 0, notifications = 0;
    d->onEdited = [&](const inspector::EditDocument&) { ++notifications; };
    auto apply = [&](ordered_json ops) { return commands.call("prefab_apply_operations", {
        {"documentId", d->identity()}, {"expectedRevision", d->revision},
        {"requestId", "validation-" + std::to_string(++sequence)}, {"operations", std::move(ops)}}); };
    const auto baseline = d->doc.arr;
    success(apply({set(ref(*d, 1), "/_contentSize", {{"__type__", "cc.Size"}, {"width", 320}, {"height", 180}})}));
    const auto resized = d->doc.arr;
    check(d->undo() && d->doc.arr == baseline && d->canUndo() && d->canRedo(), "AI validation establishes redo history");
    d->clearDirty();
    const auto revision = d->revision;
    const auto notificationCount = notifications;
    auto rejected = [&](int id, const std::string& path, const ordered_json& value) {
        failure(apply({set(ref(*d, 1), "/_name", "must roll back"), set(ref(*d, id), path, value)}), "operation_failed");
        check(d->doc.arr == baseline && d->revision == revision && notifications == notificationCount,
              "invalid property rolls back the entire AI batch without notifying");
        check(d->canUndo() && d->canRedo() && !d->dirtyAll && d->dirtyNodeIds.empty(),
              "invalid AI property preserves history and preview invalidation state");
    };
    rejected(1, "/_contentSize", {{"width", "bad number"}, {"height", 50}});
    rejected(1, "/_anchorPoint", {{"x", false}, {"y", 0.5}});
    rejected(1, "/_color", {{"r", 255}, {"g", "green"}, {"b", 255}, {"a", 255}});
    rejected(1, "/contentSize/width", "bad number");
    rejected(1, "/anchorPoint/x", "bad number");
    rejected(1, "/color/a", false);
    rejected(label, "/_overflow", 999);
    rejected(label, "/overflow", 999);
    rejected(label, "/_N$overflow", 999);
    rejected(lua, "/variables", 42);
    rejected(lua, "/variables", ordered_json::array({mkRef(1)}));
    rejected(lua, "/variables", ordered_json::array({mkRef(999999)}));
    // Missing protocol fields still fail argument validation before editing starts.
    failure(apply({{{"op", "set_property"}, {"object", ref(*d, 1)}, {"path", "/_name"}}}), "invalid_arguments");
    check(d->redo() && d->doc.arr == resized && d->undo() && d->doc.arr == baseline,
          "valid AI whole-property edit retains exact undo and redo after failures");
}
void policyChecks() {
    using namespace prefab_ai;
    auto d = std::make_shared<inspector::EditDocument>(); d->createEmpty();
    EditorCommands commands; commands.bind(d, {1}, "project");
    auto request = [&](const std::string& turn) { return ordered_json{{"turnId", turn}, {"documentId", d->identity()},
        {"expectedRevision", d->revision}, {"requestId", "same-id"}, {"operations", {set(ref(*d, 1), "/_name", "Approved change")}}}; };
    const auto baseline = d->doc.arr;
    commands.configureTurn("readonly", Permission::ReadOnly);
    failure(commands.call("prefab_apply_operations", request("readonly")), "read_only");
    check(d->doc.arr == baseline, "read-only never mutates");
    success(commands.call("prefab_get_tree", {{"turnId", "readonly"}}));
    success(commands.call("prefab_finish_editing", {{"turnId", "readonly"}, {"documentId", d->identity()}, {"expectedRevision", d->revision}}));
    commands.configureTurn("confirm", Permission::Confirm);
    auto args = request("confirm");
    failure(commands.approve(args), "approval_mismatch");
    failure(commands.call("prefab_apply_operations", args), "approval_required");
    check(d->doc.arr == baseline, "approval leaves document unchanged");
    auto altered = args; altered["operations"][0]["value"] = "Not approved";
    failure(commands.approve(altered), "approval_mismatch");
    success(commands.approve(args));
    const auto revision = d->revision;
    failure(commands.approve(args), "approval_mismatch");
    auto replay = commands.call("prefab_apply_operations", args); success(replay);
    check(replay["replayed"] && d->revision == revision, "approved retries only replay receipt");
    args = request("confirm"); args["requestId"] = "expired";
    failure(commands.call("prefab_apply_operations", args), "approval_required");
    check(d->set(1, "/_name", "Manual edit").empty(), "manual revision changes during approval");
    failure(commands.approve(args), "stale_revision");
    check(d->doc.arr[1]["_name"] == "Manual edit", "stale approval cannot overwrite manual edit");
    args = request("confirm"); args["requestId"] = "old-turn";
    failure(commands.call("prefab_apply_operations", args), "approval_required");
    commands.configureTurn("next", Permission::AutoEdit);
    failure(commands.approve(args), "approval_mismatch");
    failure(commands.call("prefab_apply_operations", args), "stale_turn");
    failure(commands.call("prefab_get_tree", {{"turnId", "confirm"}}), "stale_turn");
    failure(commands.call("prefab_get_tree", ordered_json::object()), "stale_turn");
    failure(commands.call("prefab_finish_editing", {{"turnId", "confirm"}, {"documentId", d->identity()}, {"expectedRevision", d->revision}}), "stale_turn");
    const auto context = commands.call("prefab_get_context", ordered_json::object()); success(context);
    check(context["turnId"] == "next" && context["mode"] == "execute", "context reveals active host turn and policy");
    failure(commands.call("prefab_ask_user", {{"turnId", "next"}, {"question", "Choose a layout"}, {"options", {"A", "B"}}}), "user_input_required");
    failure(commands.call("prefab_ask_user", {{"turnId", "next"}, {"question", ""}}), "invalid_arguments");
    failure(commands.call("prefab_ask_user", {{"turnId", "next"}, {"question", "Choose"}, {"options", {42}}}), "invalid_arguments");
    success(commands.call("prefab_apply_operations", request("next")));
    ordered_json finish = {{"turnId", "next"}, {"documentId", d->identity()}, {"expectedRevision", d->revision}};
    success(commands.call("prefab_get_properties", {{"turnId","next"},{"object",ref(*d,1)}}));
    success(commands.call("prefab_finish_editing", finish));
    success(commands.call("prefab_finish_editing", finish));
    failure(commands.call("prefab_get_tree", {{"turnId", "next"}}), "editing_finished");
    commands.clear(); failure(commands.call("prefab_get_context", ordered_json::object()), "document_closed");
}
void boundScriptChecks() {
    using namespace prefab_ai;
    const auto root = std::filesystem::temp_directory_path() / ("prefab-bound-script-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto prefabRoot = root / "tools" / "CocosCreator" / "project" / "assets" / "Prefab";
    const auto luaRoot = root / "client" / "mui" / "Lua" / "UI";
    const auto outside = root / "outside"; std::filesystem::create_directories(prefabRoot); std::filesystem::create_directories(luaRoot); std::filesystem::create_directories(outside);
    { std::ofstream file(luaRoot / "Test.lua"); file << "local x = 1\nUIHelper.ToggleGroupAddToggle(self.ToggleGroup, toggle)\nUIHelper.SetToggleGroupSelectedToggle(self.ToggleGroup, toggle)\n"; }
    { std::ofstream file(outside / "Secret.lua"); file << "outside secret\n"; }
    auto document = std::make_shared<inspector::EditDocument>(); document->createEmpty(); int lua = -1;
    check(document->addComponent(1, "cc.LuaBind", &lua).empty(), "bound script LuaBind");
    document->doc.arr[lua]["scriptPath"] = "Lua\\UI\\Test.lua";
    EditorCommands commands; commands.bind(document, {1}, prefabRoot.u8string()); commands.configureTurn("scripts", Permission::ReadOnly);
    const auto context = commands.call("prefab_get_context", ordered_json::object()); success(context);
    check(context["boundScripts"].size() == 1 && context["boundScripts"][0]["scriptPath"] == "Lua\\UI\\Test.lua", "bound script context");
    auto search = commands.call("prefab_search_bound_script", {{"turnId", "scripts"}, {"query", "ToggleGroupAddToggle"}, {"contextLines", 1}}); success(search);
    check(search["matchCount"] == 1 && search["scripts"][0]["matches"][0]["line"] == 2 && search["scripts"][0]["matches"][0]["after"].size() == 1, "bound script search and context");
    search = commands.call("prefab_search_bound_script", {{"turnId", "scripts"}, {"query", "ToggleGroup"}}); success(search);
    check(search["matchCount"] == 2, "bound script search all matches");
    auto unbound = commands.call("prefab_search_bound_script", {{"turnId", "scripts"}, {"scriptPath", "Lua\\UI\\Missing.lua"}, {"query", "x"}}); failure(unbound, "script_not_bound");
    auto traversal = commands.call("prefab_search_bound_script", {{"turnId", "scripts"}, {"scriptPath", "..\\Secret.lua"}, {"query", "secret"}}); failure(traversal, "script_not_bound");
#ifdef _WIN32
    const auto escape = luaRoot / "Escape.lua";
    if (CreateSymbolicLinkW(escape.c_str(), (outside / "Secret.lua").c_str(), 0)) {
        document->doc.arr[lua]["scriptPath"] = "Lua\\UI\\Escape.lua";
        auto escaped = commands.call("prefab_search_bound_script", {{"turnId", "scripts"}, {"query", "secret"}}); failure(escaped, "script_resource_denied");
    }
#endif
    std::filesystem::remove_all(root);
}
void uiQueryChecks() {
    using namespace prefab_ai;
    const auto root = fs::temp_directory_path() / ("prefab-ui-query-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto vk = root / "tools" / "CocosCreator" / "project";
    const auto dxRoot = root / u8path("独立 DX");
    const auto dx = dxRoot / "JX3Client" / "Tools" / "CocosCreator" / "project_hd";
    const auto guide = u8path("项目大脑/项目智能体/实习生/UI查询/SKILL.md");
    const auto vkFolder = vk / "assets" / "Prefab" / "Bag";
    const auto dxFolder = dx / "assets" / "Prefab";
    fs::create_directories(vkFolder);
    fs::create_directories(dxFolder);
    fs::create_directories(vkFolder / "assets" / "Prefab"); // Not a nested Creator project.
    fs::create_directories(root / "tools" / u8path("项目大脑"));
    fs::create_directories((root / guide).parent_path());
    std::ofstream(root / guide) << "VK guide";
    std::ofstream(vk / "project.json") << R"({"version":"2.4.9"})";
    std::ofstream(dx / "project.json") << R"({"version":"2.4.9","ui_solution":"hd"})";
    EditorCommands commands;
    commands.bind(nullptr, {}, vkFolder.u8string());
    commands.configureTurn("locate", Permission::ReadOnly);
    auto locate = [&](const std::string& id = "") {
        ordered_json args = {{"turnId", "locate"}};
        if (!id.empty()) args["documentId"] = id;
        auto result = commands.call("prefab_locate_ui_query", args);
        success(result);
        return result;
    };
    auto result = locate();
    check(result["available"] && result["project"] == "VK" && result["platform"] == "MUI" &&
          fs::equivalent(u8path(result.at("skillPath")), root / guide) &&
          fs::equivalent(u8path(result.at("workingDirectory")), (root / guide).parent_path()),
          "blank workspace resolves VK guide above partial tools directory");
    failure(commands.call("prefab_locate_ui_query", {{"turnId", "old"}}), "stale_turn");
    const auto first = std::make_shared<inspector::EditDocument>(); first->createEmpty(vkFolder);
    const auto second = std::make_shared<inspector::EditDocument>(); second->createEmpty(dxFolder);
    commands.bind(first, {1}, vkFolder.u8string());
    commands.configureTurn("locate", Permission::AutoEdit);
    failure(commands.call("prefab_locate_ui_query", {{"turnId", "locate"}, {"documentId", "unknown"}}), "unknown_document");
    commands.attachDocument(second, {}, vkFolder.u8string());
    const auto revision = second->revision;
    result = locate(second->identity());
    check(!result["available"].get<bool>() && result["project"] == "DX" && result.contains("reason") &&
          !result.contains("skillPath") && !result.contains("platform"), "DX never borrows the enclosing VK skill or platform");
    fs::create_directories((dxRoot / guide).parent_path());
    std::ofstream(dxRoot / guide) << "DX guide";
    result = locate(second->identity());
    check(result["available"] && !result.contains("platform") && fs::equivalent(u8path(result.at("skillPath")), dxRoot / guide),
          "untitled target uses its own directory and discovers a newly installed DX guide");
    check(locate()["project"] == "VK" && second->revision == revision && !second->canUndo() && !commands.hasEdits(),
          "lookup restores primary binding and preserves document and undo state");
    for (const auto* profile : {"broken", R"({"version":"3.0.0"})", R"({"version":"2.4.9","ui_solution":"other"})"}) {
        std::ofstream(vk / "project.json") << profile;
        result = locate();
        check(!result["available"].get<bool>() && !result.contains("skillPath"), "unrecognized project fails locally");
    }
    std::ofstream(vk / "project.json") << R"({"version":"2.4.9","ui_solution":"vk"})";
    check(locate()["available"].get<bool>(), "explicit VK profile is supported");
    fs::remove(dx / "project.json");
    check(!locate(second->identity())["available"].get<bool>(), "incomplete DX checkout cannot inherit an ancestor project");
    fs::remove(root / guide);
    result = locate();
    check(!result["available"].get<bool>() && result.contains("reason"), "missing guide is nonfatal");
    success(commands.call("prefab_get_tree", {{"turnId", "locate"}, {"documentId", first->identity()}}));
    fs::remove_all(root);
}
void multiDocumentChecks() {
    using namespace prefab_ai;
    auto first = std::make_shared<inspector::EditDocument>(); first->createEmpty();
    auto second = std::make_shared<inspector::EditDocument>(); second->createEmpty();
    EditorCommands commands; commands.bind(first, {1}, "project"); commands.configureTurn("multi", Permission::AutoEdit);
    commands.attachDocument(second, {1}, "project");
    const auto firstId = first->identity(), secondId = second->identity();
    auto context = commands.call("prefab_get_context", {{"turnId", "multi"}, {"documentId", secondId}});
    success(context); check(context["documentId"] == secondId, "cross document context routes to second document");
    auto args = ordered_json{{"turnId", "multi"}, {"documentId", secondId}, {"expectedRevision", second->revision},
        {"requestId", "second-change"}, {"operations", {set(ref(*second, 1), "/_name", "second")}}};
    success(commands.call("prefab_apply_operations", args));
    check(second->doc.arr[1]["_name"] == "second" && first->doc.arr[1].value("_name", "") != "second", "cross document edit is isolated");
    auto unknown = args; unknown["documentId"] = "missing"; unknown["requestId"] = "missing-doc";
    failure(commands.call("prefab_apply_operations", unknown), "unknown_document");
    check(first->identity() == firstId, "primary document remains bound after routed call");
}
void measurementSchemaChecks() {
    using namespace prefab_ai;
    auto d = std::make_shared<inspector::EditDocument>(); d->createEmpty();
    const int child = d->createNode(1).nodeId;
    EditorCommands commands; commands.bind(d, {}, "project"); commands.configureTurn("measure", Permission::ReadOnly);
    int calls = 0, sequence = 0;
    commands.executeCommandCallback = [&](const ordered_json&) { ++calls; return ordered_json{{"ok", true}}; };
    const auto caps = commands.call("prefab_get_capabilities", {{"turnId", "measure"}, {"command", "measure.get"}});
    success(caps);
    const auto& schema = caps["commands"][0]["inputSchema"];
    check(schema["properties"].contains("a") && schema["properties"].contains("b") && schema["oneOf"].size() == 3,
          "measurement discovery includes optional paired references");
    auto query = [&](const ordered_json& p) { return commands.call("prefab_execute_command", {
        {"turnId", "measure"}, {"documentId", d->identity()}, {"command", "measure.get"},
        {"requestId", "measure-" + std::to_string(++sequence)}, {"parameters", p}}); };
    const ordered_json pair{{"a", ref(*d, 1)}, {"b", ref(*d, child)}};
    success(query(ordered_json::object()));
    success(query(pair));
    auto temporary = pair; temporary["b"] = {{"id", -2}, {"token", (UINT64_C(1) << 52) + 2}};
    success(query(temporary));
    check(calls == 3, "read-only measurement permits implicit, explicit and reference-image schemas without expectedRevision");
    auto custom=pair;custom["aBounds"]={{"kind","textInk"},{"clip","clipped"}};
    success(query(custom));success(query({{"pairs",ordered_json::array({pair,custom})}}));
    auto mixed=custom;mixed["pairs"]=ordered_json::array({pair});check(!query(mixed).value("ok",true),"single and batch are exclusive");
    check(!query({{"pairs",ordered_json::array()}}).value("ok",true),"empty batch rejected");
    custom["aBounds"]["kind"]="invented";check(!query(custom).value("ok",true),"unknown boundary rejected");


    for (const auto& p : ordered_json::array({
        ordered_json{{"a", pair["a"]}}, ordered_json{{"b", pair["b"]}},
        ordered_json{{"a", nullptr}, {"b", pair["b"]}},
        ordered_json{{"a", {{"id", 1}}}, {"b", pair["b"]}},
        ordered_json{{"a", {{"id", "1"}, {"token", 1}}}, {"b", pair["b"]}},
        ordered_json{{"a", {{"id", 1}, {"token", 0}}}, {"b", pair["b"]}},
        ordered_json{{"a", {{"id", 1}, {"token", 1}, {"path", "Root"}}}, {"b", pair["b"]}},
        ordered_json{{"a", pair["a"]}, {"b", pair["b"]}, {"basis", "layout"}}
    })) failure(query(p), "invalid_arguments");
    check(calls == 5, "invalid measurement parameters never reach the host");
}
void documentTargetChecks() {
    using namespace prefab_ai;
    auto makeDocument = [] { auto d = std::make_shared<inspector::EditDocument>(); d->createEmpty(); return d; };
    auto first = makeDocument(), second = makeDocument();
    EditorCommands commands; commands.bind(first, {1}, "project"); commands.configureTurn("targets", Permission::AutoEdit);
    int calls = 0;
    commands.executeCommandCallback = [&](const ordered_json& args) {
        ++calls;
        check(args.contains("documentId") || args["command"] == "application.info", "document callback receives resolved outer target");
        return ordered_json{{"ok", true}};
    };
    auto query = [](const std::string& request) { return ordered_json{{"turnId", "targets"}, {"command", "measure.get"},
        {"requestId", request}, {"parameters", ordered_json::object()}}; };
    auto original = query("read");
    auto result = commands.call("prefab_execute_command", original); success(result);
    check(result["documentId"] == first->identity() && calls == 1 && !original.contains("documentId"), "single document is inferred without changing caller arguments");
    commands.attachDocument(second);
    result = commands.call("prefab_execute_command", original); success(result);
    check(result["replayed"] == true && result["documentId"] == first->identity() && calls == 1, "replay keeps initial target after another document opens");
    auto altered = original; altered["documentId"] = first->identity();
    failure(commands.call("prefab_execute_command", altered), "duplicate_request");
    auto missing = query("ambiguous");
    result = commands.call("prefab_execute_command", missing); failure(result, "invalid_arguments");
    check(result["error"]["details"]["field"] == "documentId" && result["error"]["details"]["command"] == "measure.get" &&
        result["error"]["details"]["documents"].size() == 2, "ambiguous target returns command and both repair candidates");
    for (const auto& document : result["error"]["details"]["documents"])
        check(document.contains("documentId") && document.contains("name") && document.contains("revision"), "candidate includes ID, display name and observed revision");
    for (const auto& invalid : ordered_json::array({nullptr, "", 42, false})) {
        auto args = query("bad-type"); args["documentId"] = invalid;
        failure(commands.call("prefab_execute_command", args), "invalid_arguments");
    }
    auto unknown = query("unknown"); unknown["documentId"] = "unknown";
    failure(commands.call("prefab_execute_command", unknown), "unknown_document");
    check(calls == 1, "target errors never reach the command callback");
    auto explicitRead = query("explicit"); explicitRead["documentId"] = second->identity();
    success(commands.call("prefab_execute_command", explicitRead));
    altered = explicitRead; altered.erase("documentId");
    failure(commands.call("prefab_execute_command", altered), "duplicate_request");
    commands.detachDocument(first->identity());
    result = commands.call("prefab_execute_command", original); success(result);
    check(result["documentId"] == first->identity() && calls == 2, "cached result survives original binding removal without executing on remaining document");
    auto workspace = query("workspace"); workspace["command"] = "application.info";
    success(commands.call("prefab_execute_command", workspace));
    commands.bind(nullptr, {}, "project"); commands.configureTurn("targets", Permission::AutoEdit);
    result = commands.call("prefab_execute_command", query("blank")); failure(result, "invalid_arguments");
    check(result["error"]["details"]["documents"].empty(), "blank workspace reports no candidate");
    auto blank = std::make_shared<inspector::EditDocument>();
    commands.bind(blank, {}, "project"); commands.configureTurn("targets", Permission::AutoEdit);
    commands.searchResources = [](const ordered_json& args) {
        return ordered_json{{"query", args.at("query")}, {"loading", false}};
    };
    ordered_json search = {{"turnId", "targets"}, {"type", "cc.Prefab"}, {"query", "Reward"}};
    result = commands.call("prefab_search_resources", search); success(result);
    check(!result["hasDocument"].get<bool>() && result["data"]["query"] == "Reward", "blank workspace searches project resources");
    auto wrong = search; wrong["documentId"] = "not-bound";
    failure(commands.call("prefab_search_resources", wrong), "unknown_document");
    search["turnId"] = "old";
    failure(commands.call("prefab_search_resources", search), "stale_turn");
    failure(commands.call("prefab_search_bound_script", {{"turnId", "targets"}}), "document_closed");
    commands.attachDocument(second, {}, "project");
    failure(commands.call("prefab_execute_command", query("implicit-reference")), "invalid_arguments");
    blank->createEmpty();
    commands.attachDocument(blank, {1}, "project");
    result = commands.call("prefab_get_context", {{"turnId", "targets"}}); success(result);
    check(result["documentId"] == blank->identity() && result["selectedNodes"].size() == 1 &&
          commands.documentBindings().count(second->identity()), "in-place creation promotes the new target and retains references");
    auto newTarget = query("new-target"); newTarget["documentId"] = blank->identity();
    success(commands.call("prefab_execute_command", newTarget));
    auto unloaded = makeDocument(); unloaded->doc.arr = ordered_json::array();
    commands.bind(unloaded, {}, "project"); commands.configureTurn("targets", Permission::AutoEdit);
    failure(commands.call("prefab_execute_command", query("unloaded")), "document_closed");
    commands.bind(first, {1}, "project"); commands.configureTurn("targets", Permission::AutoEdit);
    first->createEmpty();
    result = commands.call("prefab_execute_command", query("replaced")); failure(result, "document_closed");
    check(result["error"]["details"]["documents"].empty(), "identity replacement cannot be inferred as old target");

    first = makeDocument(); second = makeDocument();
    commands.bind(first, {1}, "project"); commands.configureTurn("targets", Permission::AutoEdit);
    auto edit = ordered_json{{"turnId", "targets"}, {"requestId", "edit"}, {"expectedRevision", first->revision},
        {"operations", {set(ref(*first, 1), "/_name", "Inferred edit")}}};
    const auto secondBefore = second->doc.arr;
    success(commands.call("prefab_apply_operations", edit)); const auto revision = first->revision;
    commands.attachDocument(second);
    result = commands.call("prefab_apply_operations", edit); success(result);
    check(result["replayed"] == true && result["currentRevision"] == revision && first->revision == revision && second->doc.arr == secondBefore, "batch replay preserves revision metadata and neither duplicates edits nor edits new target");
    altered = edit; altered["operations"][0]["value"] = "changed raw request";
    failure(commands.call("prefab_apply_operations", altered), "duplicate_request");
    altered = edit; altered["requestId"] = "ambiguous-edit";
    failure(commands.call("prefab_apply_operations", altered), "invalid_arguments");
    commands.detachDocument(second->identity());
    altered["requestId"] = "stale";
    failure(commands.call("prefab_apply_operations", altered), "stale_revision");
    altered["requestId"] = "missing-revision"; altered.erase("expectedRevision");
    failure(commands.call("prefab_apply_operations", altered), "invalid_arguments");
    check(first->revision == revision && second->doc.arr == secondBefore, "failed calls leave both documents unchanged");
    commands.configureTurn("targets", Permission::ReadOnly);
    edit["expectedRevision"] = first->revision;
    failure(commands.call("prefab_apply_operations", edit), "read_only");
    commands.bind(first, {1}, "project"); commands.configureTurn("targets", Permission::AutoEdit);
    auto finish = ordered_json{{"turnId", "targets"}, {"expectedRevision", first->revision}};
    success(commands.call("prefab_finish_editing", finish)); commands.attachDocument(second);
    auto reordered = ordered_json{{"expectedRevision", first->revision}, {"turnId", "targets"}};
    result = commands.call("prefab_finish_editing", reordered); success(result);
    check(result["documentId"] == first->identity(), "completion replay remains fixed and ignores JSON field order");
    first->createEmpty();
    success(commands.call("prefab_finish_editing", finish));
    check(second->doc.arr == secondBefore, "completed implicit request cannot finish remaining document after original replacement");
    commands.configureTurn("new-turn", Permission::AutoEdit);
    failure(commands.call("prefab_finish_editing", finish), "stale_turn");

    for (const auto& tool : {"prefab_apply_operations", "prefab_execute_command"}) {
        first = makeDocument(); second = makeDocument();
        const auto initialRevision = first->revision;
        commands.bind(first, {1}, "project"); commands.configureTurn("targets", Permission::Confirm);
        ordered_json args = {{"turnId", "targets"}, {"requestId", "approved"}, {"expectedRevision", first->revision}};
        if (std::string(tool) == "prefab_apply_operations") args["operations"] = {set(ref(*first, 1), "/_name", "Approved implicit target")};
        else { args["command"] = "node.create"; args["parameters"] = {{"parent", ref(*first, 1)}, {"name", "Approved implicit target"}}; }
        result = commands.call(tool, args); failure(result, "approval_required");
        check(result["arguments"] == args && !result["arguments"].contains("documentId"), "approval preserves exact original arguments");
        commands.attachDocument(second); const auto untouched = second->doc.arr;
        altered = args; altered["documentId"] = second->identity();
        failure(commands.approve(altered), "approval_mismatch");
        success(commands.approve(args));
        check(first->revision > initialRevision && second->doc.arr == untouched, "approval uses first resolved target after new document opens");
        failure(commands.approve(args), "approval_mismatch");
        result = commands.call(tool, args); success(result); check(result["replayed"] == true, "approved implicit request replays original receipt");
        commands.bind(first, {1}, "project"); commands.configureTurn("targets", Permission::Confirm);
        args["requestId"] = "replaced-pending"; args["expectedRevision"] = first->revision;
        failure(commands.call(tool, args), "approval_required");
        first->createEmpty(); commands.attachDocument(second);
        result = commands.approve(args); failure(result, "document_closed");
        check(second->doc.arr == untouched, "replaced pending target is rejected without switching documents");
    }
    first = makeDocument(); commands.bind(first, {1}, "project"); commands.configureTurn("targets", Permission::Confirm);
    edit["requestId"] = "stale-approval"; edit["expectedRevision"] = first->revision; edit["operations"][0]["object"] = ref(*first, 1);
    failure(commands.call("prefab_apply_operations", edit), "approval_required");
    check(first->set(1, "/_name", "Manual change").empty(), "manual change while implicit approval is pending");
    failure(commands.approve(edit), "stale_revision");
    first = makeDocument(); second = makeDocument();
    commands.bind(first, {1}, "project"); commands.configureTurn("targets", Permission::AutoEdit);
    int attempts = 0;
    const auto unchanged = second->doc.arr;
    commands.executeCommandCallback = [&](const ordered_json& args) {
        check(args["documentId"] == first->identity(), "file confirmation uses the first resolved target");
        if (++attempts == 1) return ordered_json{{"ok", false}, {"error", {{"code", "user_input_required"}, {"message", "Confirm save"}}}};
        return ordered_json{{"ok", true}};
    };
    auto save = query("confirmed-file"); save["command"] = "document.save"; save["expectedRevision"] = first->revision;
    failure(commands.call("prefab_execute_command", save), "user_input_required");
    commands.attachDocument(second);
    success(commands.call("prefab_execute_command", save));
    check(attempts == 2 && second->doc.arr == unchanged, "opening another document during a file question cannot redirect the retry");
    commands.bind(first, {1}, "project"); commands.configureTurn("targets", Permission::AutoEdit);
    auto selectedPage = query("page-only"); selectedPage["workspaceId"] = 2;
    failure(commands.call("prefab_execute_command", selectedPage), "invalid_arguments");
}

void referenceNodeChecks() {
    auto d = std::make_shared<inspector::EditDocument>(); d->createEmpty();
    const uint64_t token = (UINT64_C(1) << 52) | 2; // temporary token for id -2, exactly representable as double
    prefab_ai::EditorCommands commands;
    commands.referenceNodes = [token](const std::string&) {
        return ordered_json::array({ordered_json{
            {"id", -2}, {"token", token}, {"parent", 1}, {"parentToken", UINT64_C(1)},
            {"name", "参考图 · ref.png"}, {"path", "assets/ref.png"},
            {"imageWidth", 64}, {"imageHeight", 32},
            {"x", 10.0}, {"y", 20.0}, {"width", 64.0}, {"height", 32.0},
            {"opacity", 0.5}, {"visible", true}}});
    };
    commands.bind(d, {-2}, "project");

    auto context = commands.call("prefab_get_context", ordered_json::object()); success(context);
    check(context["selectedNodes"].size() == 1 && context["selectedNodes"][0]["id"] == -2 &&
          context["selectedNodes"][0]["kind"] == "referenceImage" && context["selectedNodes"][0]["readOnly"] == true,
          "reference node is selected context");

    auto tree = commands.call("prefab_get_tree", ordered_json::object()); success(tree);
    bool found = false, childListed = false;
    for (const auto& node : tree["nodes"]) {
        if (node.value("id", 0) == -2) {
            found = true;
            check(node["token"].get<uint64_t>() == token, "reference node token");
            check(node["path"] == "assets/ref.png" && node["imageWidth"] == 64, "reference node metadata");
            check(node["readOnly"] == true, "reference node is read-only");
        }
        if (node.value("id", 0) == 1) {
            for (const auto& child : node["children"]) if (child == -2) childListed = true;
        }
    }
    check(found && childListed, "reference node listed under its parent");

    auto subtree = commands.call("prefab_get_tree", {{"root", {{"id", -2}, {"token", token}}}}); success(subtree);
    check(subtree["nodes"].size() == 1 && subtree["nodes"][0]["id"] == -2, "reference node as tree root");

    auto properties = commands.call("prefab_get_properties", {{"object", {{"id", -2}, {"token", token}}}}); success(properties);
    check(properties["object"]["kind"] == "referenceImage" && properties["properties"].size() >= 8, "reference node properties");
    bool readOnly = true, hasPath = false;
    for (const auto& property : properties["properties"]) {
        if (!property.value("readOnly", false)) readOnly = false;
        if (property.value("name", "") == "path" && property["value"] == "assets/ref.png") hasPath = true;
    }
    check(readOnly && hasPath, "reference properties are read-only with source path");

    auto badToken = ordered_json{{"id", -2}, {"token", token + 1}};
    failure(commands.call("prefab_get_properties", {{"object", badToken}}), "invalid_reference");
    failure(commands.call("prefab_get_tree", {{"root", badToken}}), "invalid_reference");
    // 客户端可能把 token 序列化成字符串或浮点数，仍需精确接受。
    success(commands.call("prefab_get_properties", {{"object", {{"id", -2}, {"token", std::to_string(token)}}}}));
    success(commands.call("prefab_get_properties", {{"object", {{"id", -2}, {"token", static_cast<double>(token)}}}}));
    // 参考图节点只读，不能进入编辑操作。
    failure(commands.call("prefab_apply_operations", {{"documentId", d->identity()}, {"expectedRevision", d->revision},
        {"requestId", "reference-edit"}, {"operations", ordered_json::array({{
            {"op", "delete_node"}, {"node", {{"id", -2}, {"token", token}}}}})}}), "invalid_arguments");
}
}
int main() {
    try {
        operationNamingChecks();
        validationChecks();
        policyChecks();
        boundScriptChecks();
        uiQueryChecks();
        multiDocumentChecks();
        measurementSchemaChecks();
        documentTargetChecks();
        referenceNodeChecks();
        auto d = std::make_shared<inspector::EditDocument>(); d->createEmpty();
        prefab_ai::EditorCommands commands; commands.bind(d, {1}, "project");
        const auto schema = prefab_ai::editorToolSchemas();
        check(schema.is_array() && schema.size() == 21, "MCP tool schemas include capability discovery, commands and jobs");
        check(std::any_of(schema.begin(), schema.end(), [](const auto& item) {
            return item["name"] == "prefab_locate_ui_query" && item["inputSchema"]["properties"].contains("documentId");
        }), "product UI query locator is discoverable");
        for (const auto& tool : schema) check(tool["inputSchema"]["type"] == "object", "object input schema");
        const auto withoutSkills = prefab_ai::editorToolSchemas();
        for (const auto& tool : withoutSkills) check(tool["name"] != "prefab_read_skill_resource", "hidden tool is absent from tools/list");
        auto context = commands.call("prefab_get_context", ordered_json::object()); success(context);
        check(context["selectedNodes"][0]["id"] == 1 && context["untitled"] == true, "selection and untitled context");
        auto properties = commands.call("prefab_get_properties", {{"object", ref(*d, 1)}}); success(properties);
        check(properties["properties"].size() > 4, "property metadata");
        success(commands.call("prefab_get_tree", ordered_json::object()));
        success(commands.call("prefab_get_component_catalog", ordered_json::object()));
        failure(commands.call("unknown", ordered_json::object()), "unknown_tool");
        int sequence = 0;
        auto request = [&](ordered_json operations) { return ordered_json{{"documentId", d->identity()},
            {"expectedRevision", d->revision}, {"requestId", "test-" + std::to_string(++sequence)}, {"operations", std::move(operations)}}; };
        auto apply = [&](const ordered_json& args) { return commands.call("prefab_apply_operations", args); };
        const auto original = d->doc.arr;
        const auto baseline = d->saved;
        int notifications = 0; d->onEdited = [&](const inspector::EditDocument&) { ++notifications; };
        success(apply(request({set(ref(*d, 1), "/_name", "Manual baseline")})));
        const auto manual = d->doc.arr;
        const auto revision = d->revision;
        auto batch = request({{{"op", "create_node"}, {"parent", ref(*d, 1)}, {"name", "AI child"}, {"alias", "child"}},
            set({{"alias", "child"}}, "/_opacity", 128),
            {{"op", "add_component"}, {"node", {{"alias", "child"}}}, {"type", "cc.Label"}, {"alias", "label"}},
            set({{"alias", "label"}}, "/_string", "你好 AI")});
        auto result = apply(batch); success(result);
        const int child = result["aliases"]["child"]["id"];
        const auto childToken = d->objectToken(child);
        check(d->doc.arr[child]["_opacity"] == 128 && d->revision == revision + 1 && notifications == 2, "atomic commit once and notify once");
        check(d->saved == baseline && d->sourceBytes.empty(), "does not save document");
        const auto aiState = d->doc.arr;
        result = apply(batch); success(result);
        check(result["replayed"] == true && d->revision == revision + 1 && notifications == 2, "duplicate is idempotent");
        auto changedRequest = batch; changedRequest["operations"][0]["name"] = "different";
        failure(apply(changedRequest), "duplicate_request");
        check(d->undo() && d->doc.arr == manual, "whole AI batch is one undo step");
        check(d->undo() && d->doc.arr == original, "existing undo history preserved");
        check(d->redo() && d->redo() && d->doc.arr == aiState && d->objectToken(child) == childToken, "redo preserves object tokens");
        auto invalid = request({set(ref(*d, child), "/_name", "must roll back"), set(ref(*d, child), "/_opacity", 999)});
        auto beforeRevision = d->revision; const auto beforeToken = d->objectToken(child); const auto beforeNotifications = notifications;
        failure(apply(invalid), "operation_failed");
        check(d->doc.arr == aiState && d->revision == beforeRevision && d->objectToken(child) == beforeToken && notifications == beforeNotifications, "failed batch changes nothing");
        check(d->undo() && d->doc.arr == manual && d->canRedo(), "undo still valid after failed batch");
        auto failWithRedo = request({set(ref(*d, 1), "/_name", "rollback with redo"), {{"op", "delete_node"}, {"node", ref(*d, 1)}}});
        failure(apply(failWithRedo), "operation_failed");
        check(d->doc.arr == manual && d->canRedo() && d->redo() && d->doc.arr == aiState, "failure preserves redo stack");
        auto stale = request({set(ref(*d, child), "/_name", "stale")}); stale["expectedRevision"] = d->revision - 1;
        failure(apply(stale), "stale_revision");
        auto wrongDocument = request({set(ref(*d, child), "/_name", "wrong")}); wrongDocument["documentId"] = "other";
        failure(apply(wrongDocument), "wrong_document");
        auto staleRef = ref(*d, child); staleRef["token"] = childToken + 100000;
        failure(apply(request({set(staleRef, "/_name", "wrong token")})), "stale_object");
        failure(apply(request({set(ref(*d, child), "/_parent", nullptr)})), "invalid_property");
        failure(apply(request({set(ref(*d, child), "/inventedField", 1)})), "invalid_property");
        const auto beforeNoop = d->revision;
        success(apply(request({set(ref(*d, child), "/_name", d->doc.arr[child]["_name"])})));
        check(d->revision == beforeNoop, "noop doesn't create history");
        {
            inspector::EditDocument::HistoryTransaction busy(*d);
            failure(apply(request({set(ref(*d, child), "/_name", "busy")})), "editor_busy");
        }
        // Selection is contextual: operations outside selected subtree are permitted.
        commands.bind(d, {child}, "project");
        success(apply(request({set(ref(*d, 1), "/_name", "outside selection")})));
        auto structure = request({{{"op", "duplicate_node"}, {"node", ref(*d, child)}, {"alias", "copy"}},
            {{"op", "move_node"}, {"node", {{"alias", "copy"}}}, {"target", ref(*d, child)}, {"placement", "child"}}});
        result = apply(structure); success(result);
        const int copied = result["aliases"]["copy"]["id"];
        check(parentNodeId(d->doc.arr, copied) == child, "duplicate then move by alias");
        const auto copyRef = ref(*d, copied);
        success(apply(request({{{"op", "delete_node"}, {"node", copyRef}}})));
        failure(commands.call("prefab_get_properties", {{"object", copyRef}}), "stale_object");
        check(d->undo() && d->objectToken(copied) == copyRef["token"].get<uint64_t>(), "delete undo restores identity");
        const auto labelRef = result["aliases"].contains("label") ? result["aliases"]["label"] : ref(*d, compIds(d->doc.arr, copied).front());
        success(apply(request({{{"op", "remove_component"}, {"node", ref(*d, copied)}, {"component", labelRef}}})));
        check(compIds(d->doc.arr, copied).empty(), "component removal");
        auto addSprite = request({{{"op", "add_component"}, {"node", ref(*d, copied)}, {"type", "cc.Sprite"}, {"alias", "sprite"}},
            {{"op", "set_resource"}, {"object", {{"alias", "sprite"}}}, {"path", "/_spriteFrame"}, {"uuid", "test-resource-uuid"}}});
        result = apply(addSprite); success(result);
        check(d->doc.arr[result["aliases"]["sprite"]["id"].get<int>()]["_spriteFrame"]["__uuid__"] == "test-resource-uuid", "resource reference");
        failure(apply(request({set(ref(*d, copied), "/_contentSize/width", "bad number")})), "operation_failed");
        result = apply(request({{{"op", "add_component"}, {"node", ref(*d, copied)}, {"type", "cc.Button"}, {"alias", "button"}}})); success(result);
        const int button = result["aliases"]["button"]["id"];
        std::string arrayPath, elementType;
        for (const auto& property : inspector::properties(d->doc.arr[button])) if (property.array && property.name == "clickEvents") {
            arrayPath = "/" + inspector::storageKey(d->doc.arr[button], property); elementType = property.type;
        }
        check(!arrayPath.empty(), "button event array exists");
        const auto beforeArray = d->doc.arr;
        result = apply(request({{{"op", "array_add"}, {"object", ref(*d, button)}, {"path", arrayPath}, {"elementType", elementType}}})); success(result);
        check(d->value(button, arrayPath).size() == 1, "array append");
        failure(apply(request({{{"op", "array_remove"}, {"object", ref(*d, button)}, {"path", arrayPath}, {"index", 99}}})), "operation_failed");
        result = apply(request({{{"op", "array_remove"}, {"object", ref(*d, button)}, {"path", arrayPath}, {"index", 0}}})); success(result);
        check(d->value(button, arrayPath).empty(), "array remove");
        check(d->undo() && d->value(button, arrayPath).size() == 1 && d->undo() && d->doc.arr == beforeArray, "array undo restores exact states");
        commands.searchResources = [](const ordered_json&) { return ordered_json{{"loading", true}, {"items", ordered_json::array()}}; };
        result = commands.call("prefab_search_resources", {{"query", "button"}}); success(result);
        check(result["data"]["loading"] == true, "resource callback wrapper");
        commands.captureScreenshot = [](const ordered_json&) {
            return ordered_json{{"content", ordered_json::array({{{"type", "image"}, {"mimeType", "image/png"}, {"data", "aGVsbG8="}}})}, {"width", 10}, {"height", 20}};
        };
        result = commands.call("prefab_capture_screenshot", ordered_json::object()); success(result);
        check(result["data"]["width"] == 10, "screenshot callback wrapper");
        check(result["data"]["content"].size() == 1 && result["data"]["content"][0]["type"] == "image" &&
              result["data"]["content"][0]["mimeType"] == "image/png" && !result["data"]["content"][0]["data"].get<std::string>().empty(),
              "screenshot image content wrapper");
        commands.clear(); failure(commands.call("prefab_get_context", ordered_json::object()), "document_closed");
        // Unsaved tail records can reuse an index: replacement must invalidate old view state.
        inspector::EditDocument replacement; replacement.createEmpty();
        const int oldNode = replacement.createNode(1).nodeId;
        const auto oldToken = replacement.objectToken(oldNode);
        const auto oldState = replacement.doc.arr;
        int replacementNode = -1;
        check(replacement.applyAtomic([&](inspector::EditDocument& staged) {
            auto error = staged.removeNode(oldNode).error;
            if (!error.empty()) return error;
            const auto created = staged.createNode(1); replacementNode = created.nodeId;
            return created.error;
        }).empty(), "delete and create one atomic batch");
        check(replacementNode == oldNode && replacement.objectToken(oldNode) != oldToken, "tail index reused with new token");
        check(replacement.removedObjects.count(oldNode) != 0, "replacement notifies views that old identity was removed");
        check(replacement.undo() && replacement.doc.arr == oldState && replacement.objectToken(oldNode) == oldToken,
              "replacement undo restores previous identity");
        auto internal = std::make_shared<inspector::EditDocument>(); internal->createEmpty();
        int lua = -1;
        check(internal->addComponent(1, "cc.LuaBind", &lua).empty(), "create LuaBind owner");
        check(internal->resizeArray(lua, "/variables", -1, "cc.LuaVariable").empty(), "create internal Lua variable");
        prefab_ai::EditorCommands internalCommands; internalCommands.bind(internal, {1}, "project");
        auto luaProperties = internalCommands.call("prefab_get_properties", {{"object", ref(*internal, lua)}}); success(luaProperties);
        const int variable = refId(internal->value(lua, "/variables")[0]);
        ordered_json variableReference;
        for (const auto& item : luaProperties["references"]) if (item["id"] == variable) variableReference = {{"id", item["id"]}, {"token", item["token"]}};
        check(variableReference.is_object() && variableReference["token"] == internal->objectToken(variable), "internal reference exposes stable token");
        success(internalCommands.call("prefab_get_properties", {{"object", variableReference}}));
        success(internalCommands.call("prefab_apply_operations", {{"documentId", internal->identity()}, {"expectedRevision", internal->revision},
            {"requestId", "internal-variable-name"}, {"operations", {set(variableReference, "/name", "AI variable")}}}));
        check(internal->doc.arr[variable]["name"] == "AI variable", "referenced internal object can be edited through exposed properties");
        {
        // Explicit completion seals only successful turns and counts committed changes.
        auto completedDoc = std::make_shared<inspector::EditDocument>(); completedDoc->createEmpty();
        prefab_ai::EditorCommands completed; completed.bind(completedDoc, {1}, "project");
        int completionSerial = 0;
        auto batch = [&](ordered_json ops, bool last = false) { return ordered_json{{"documentId", completedDoc->identity()},
            {"expectedRevision", completedDoc->revision}, {"requestId", "completion-" + std::to_string(++completionSerial)},
            {"finishEditing", last}, {"operations", ops}}; };
        auto r = ref(*completedDoc, 1);
        auto noChange = batch({set(r, "/_name", completedDoc->doc.arr[1]["_name"])});
        success(completed.call("prefab_apply_operations", noChange));
        check(completed.summary()["propertiesChanged"] == 0 && !completed.editingFinished(), "no-op does not count or finish");
        check(!completed.hasEdits(), "no-op leaves generation open");
        check(completed.changes().empty(), "no-op has no detail records");
        auto failedLast = batch({set(r, "/_name", "must rollback"), set(r, "/_opacity", 999)}, true);
        failure(completed.call("prefab_apply_operations", failedLast), "operation_failed");
        check(!completed.editingFinished() && completed.summary()["propertiesChanged"] == 0, "failed last batch keeps editing open");
        check(completed.changes().empty(), "atomic failure does not leak staged details");
        auto changed = batch({set(r, "/_name", "changed"), set(r, "/_name", "changed")});
        success(completed.call("prefab_apply_operations", changed));
        success(completed.call("prefab_apply_operations", changed));
        check(completed.summary()["propertiesChanged"] == 1, "same value and replay do not count twice");
        check(completed.changes().size() == 1 && completed.changes()[0]["changes"].size() == 1, "replay and repeated same value have one committed diff");
        check(completed.changes()[0]["changes"][0]["after"] == "changed", "committed property after value");
        check(completed.hasEdits(), "actual edits allow host completion");
        auto last = batch({set(r, "/_name", "final"), {{"op", "create_node"}, {"parent", r}, {"name", "child"}}}, true);
        const auto finished = completed.call("prefab_apply_operations", last); success(finished);
        check(!completed.editingFinished() && finished["editingFinished"] == false, "last batch waits for verification");
        failure(completed.call("prefab_finish_editing", {{"documentId",completedDoc->identity()},{"expectedRevision",completedDoc->revision}}),"verification_required");
        success(completed.call("prefab_get_tree",ordered_json::object()));
        for(int id=0;id<int(completedDoc->doc.arr.size());++id)if(completedDoc->validObject(id))
            success(completed.call("prefab_get_properties",{{"object",ref(*completedDoc,id)}}));
        completed.inspectNodeVisual=[&](const ordered_json&) {
            auto geometry=ordered_json::array();
            for(int id=0;id<int(completedDoc->doc.arr.size());++id)if(completedDoc->validObject(id)&&isNode(completedDoc->doc.arr[id]))
                geometry.push_back({{"id",id},{"token",completedDoc->objectToken(id)},{"position",{{"x",0},{"y",0}}},{"size",{{"width",0},{"height",0}}},{"worldBounds",{{"left",0},{"bottom",0},{"width",0},{"height",0}}}});
            return ordered_json{{"evidence",{{"documentId",completedDoc->identity()},{"revision",completedDoc->revision},{"renderedRevision",completedDoc->revision},{"geometry",geometry}}}};
        };
        success(completed.call("prefab_inspect_node_visual",{{"object",r},{"includeImage",false}}));
        check(completed.summary()["propertiesChanged"] == 1 && completed.summary()["nodesAdded"] == 1, "local summary counts actual distinct properties and added nodes");
        check(completed.changes().size() == 2, "separate batches retain chronological details");
        bool foundCreated = false, foundLinked = false, foundBefore = false;
        for (const auto& row : completed.changes()[1]["changes"]) {
            foundCreated |= row["kind"] == "added" && row["nodePath"] == "final/child";
            foundLinked |= row.value("property", "") == "/_children";
            foundBefore |= row.value("property", "") == "/_name" && row["before"] == "changed" && row["after"] == "final";
        }
        check(foundCreated && foundLinked && foundBefore, "details include created node, implicit linkage and prior batch value");
        const auto retainedDetails = completed.changes();
        const auto finishRevision = completedDoc->revision;
        const ordered_json finishArgs{{"documentId", completedDoc->identity()}, {"expectedRevision", finishRevision}};
        success(completed.call("prefab_finish_editing", finishArgs));
        check(completedDoc->revision == finishRevision, "finish does not change revision");
        check(completedDoc->set(1, "/_name", "human").empty(), "human edits after completion");
        failure(completed.call("prefab_apply_operations", batch({set(r, "/_name", "late")})), "editing_finished");
        failure(completed.call("prefab_get_context", ordered_json::object()), "editing_finished");
        success(completed.call("prefab_apply_operations", last));
        success(completed.call("prefab_finish_editing", finishArgs));
        check(completedDoc->doc.arr[1]["_name"] == "human", "completion retries cannot overwrite manual edits");
        const auto savePath = fs::absolute(u8path("tests/out/ai_completion_save_as.prefab"));
        fs::create_directories(savePath.parent_path());
        check(completedDoc->saveAs(savePath, true).empty(), "save as during cleanup");
        ordered_json reorderedFinish{{"expectedRevision", finishRevision}, {"documentId", finishArgs["documentId"]}};
        success(completed.call("prefab_finish_editing", reorderedFinish));
        success(completed.call("prefab_apply_operations", last));
        check(completedDoc->doc.arr[1]["_name"] == "human" && !completedDoc->dirty(), "retries after Save As do not consult or mutate new identity");
        completed.bind(completedDoc, {1}, "project");
        check(!completed.editingFinished() && completed.summary()["propertiesChanged"] == 0, "next turn starts fresh");
        check(completed.changes().empty() && retainedDetails.size() == 2, "history snapshots survive command reset");
        failure(completed.call("prefab_finish_editing", {{"documentId", completedDoc->identity()}, {"expectedRevision", finishRevision}}), "stale_revision");
        check(!completed.editingFinished(), "stale finish cannot unlock");
        auto finishOnly = ordered_json{{"documentId", completedDoc->identity()}, {"expectedRevision", completedDoc->revision}};
        const auto beforeFinish = completedDoc->revision;
        success(completed.call("prefab_finish_editing", finishOnly));
        check(completed.editingFinished() && completedDoc->revision == beforeFinish, "finish without modifications is valid");
        check(!completed.hasEdits(), "previous turns and manual edits do not suppress this turn's answer");
        check(completed.completion().value("message", "").find("Answer the user's question fully") != std::string::npos,
            "no-edit finish asks for the missing answer");
        }
        {
            auto first = std::make_shared<inspector::EditDocument>(); first->createEmpty();
            auto second = std::make_shared<inspector::EditDocument>(); second->createEmpty();
            prefab_ai::EditorCommands multi; multi.bind(first, {1}, "project"); multi.attachDocument(second, {1}, "project");
            const ordered_json args{{"documentId", second->identity()}, {"expectedRevision", second->revision},
                {"requestId", "second-only"}, {"operations", {set(ref(*second, 1), "/_name", "second edited")}}};
            success(multi.call("prefab_apply_operations", args));
            check(multi.changes().size() == 1 && multi.changes()[0]["documentId"] == second->identity(), "details routed to secondary document");
            check(multi.changes()[0]["changes"][0]["token"] == second->objectToken(1), "detail identity uses target token, not overlapping primary id");
            success(multi.call("prefab_apply_operations", args));
            check(multi.changes().size() == 1, "secondary retry has no duplicate details");
            multi.clear(); check(multi.changes().empty(), "clear discards current turn details");
        }
        {
            auto source=std::make_shared<inspector::EditDocument>(); source->createEmpty();
            auto target=std::make_shared<inspector::EditDocument>(); target->createEmpty();
            const int parent=source->createNode(1).nodeId;
            const int child=source->createNode(parent).nodeId;
            source->doc.arr[parent]["futureField"]={{"nested",{{"__id__",child}}},{"uuid",{{"__uuid__","unchanged-resource"}}}};
            int widget=-1; check(source->addComponent(child,"cc.Widget",&widget).empty(),"source component");
            const auto original=target->doc.arr, sourceOriginal=source->doc.arr;
            prefab_ai::EditorCommands commands; commands.bind(target,{1},"project"); commands.attachDocument(source);
            commands.configureTurn("capabilities",prefab_ai::Permission::AutoEdit);
            auto caps=commands.call("prefab_get_capabilities",{{"turnId","capabilities"},{"command","node.copy_to"}});success(caps);
            check(caps["commands"].size()==1 && caps["commands"][0]["available"],"copy capability discoverable");
            ordered_json args={{"turnId","capabilities"},{"command","node.copy_to"},{"requestId","copy"},{"documentId",target->identity()},{"expectedRevision",target->revision},
                {"parameters",{{"sourceDocumentId",source->identity()},{"sourceRevision",source->revision},{"nodes",{ref(*source,parent),ref(*source,child)}},{"parent",ref(*target,1)}}}};
            auto copied=commands.call("prefab_execute_command",args);success(copied);
            check(copied["roots"].size()==1,"selected descendant copied only once");
            const int root=copied["roots"][0]["id"], remapped=target->doc.arr[root]["_children"][0]["__id__"];
            check(target->doc.arr[root]["futureField"]["nested"]["__id__"]==remapped,"unknown internal references remapped");
            check(target->doc.arr[root]["futureField"]["uuid"]["__uuid__"]=="unchanged-resource","resource reference retained");
            check(!compIds(target->doc.arr,remapped).empty()&&source->doc.arr==sourceOriginal,"components preserved; source unchanged");
            const auto edited=target->doc.arr; const auto rev=target->revision;
            auto replay=commands.call("prefab_execute_command",args);success(replay);
            check(replay["replayed"]&&target->revision==rev&&commands.changes().size()==1,"copy retry commits once");
            auto bad=args;bad["parameters"]["parent"]=ref(*target,root);failure(commands.call("prefab_execute_command",bad),"duplicate_request");
            bad=args;bad["requestId"]="stale";failure(commands.call("prefab_execute_command",bad),"stale_revision");
            bad["expectedRevision"]=rev;bad["parameters"]["sourceRevision"]=0;failure(commands.call("prefab_execute_command",bad),"stale_revision");
            bad["parameters"]["sourceRevision"]=source->revision;bad["parameters"]["nodes"][0]["token"]=0;failure(commands.call("prefab_execute_command",bad),"invalid_arguments");
            check(target->doc.arr==edited&&target->undo()&&target->doc.arr==original&&target->redo()&&target->doc.arr==edited,"failures atomic; full subtree one undo/redo");
            bad=args;bad["requestId"]="invalid-field";bad["parameters"]["unknown"]=true;failure(commands.call("prefab_execute_command",bad),"invalid_arguments");
            bad=args;bad["requestId"]="overflow-reference";bad["parameters"]["parent"]["id"]=4294967297LL;failure(commands.call("prefab_execute_command",bad),"invalid_arguments");
            bad=args;bad["turnId"]="old";failure(commands.call("prefab_execute_command",bad),"stale_turn");
            commands.configureTurn("readonly",prefab_ai::Permission::ReadOnly);args["turnId"]="readonly";args["expectedRevision"]=target->revision;
            failure(commands.call("prefab_execute_command",args),"read_only");
            commands.configureTurn("confirm-command",prefab_ai::Permission::Confirm);
            ordered_json create={{"turnId","confirm-command"},{"command","node.create"},{"requestId","approved-create"},{"documentId",target->identity()},{"expectedRevision",target->revision},{"parameters",{{"parent",ref(*target,1)},{"name","Approved"}}}};
            const auto beforeApproval=target->doc.arr;
            failure(commands.call("prefab_execute_command",create),"approval_required");
            check(target->doc.arr==beforeApproval,"new commands obey confirmation policy");
            success(commands.approve(create));check(target->doc.arr!=beforeApproval,"approval executes the exact command once");
            auto replayApproved=commands.call("prefab_execute_command",create);success(replayApproved);check(replayApproved["replayed"],"approved command replay is idempotent");
            commands.configureTurn("resource-poll",prefab_ai::Permission::AutoEdit);
            int polls=0;commands.executeCommandCallback=[&](const ordered_json& request){++polls;return ordered_json{{"ok",true},{"data",{{"loading",polls<2}}},{"requestId","internal-open-request"}};};
            ordered_json query={{"turnId","resource-poll"},{"command","asset.search"},{"requestId","resource"},{"parameters",{{"query","image"}}}};
            success(commands.call("prefab_execute_command",query));auto ready=commands.call("prefab_execute_command",query);success(ready);
            check(polls==2&&!ready["data"]["loading"].get<bool>(),"pending catalog results are not cached as successful receipts");
            check(ready["requestId"]=="internal-open-request"&&ready["commandRequestId"]=="resource","internal async request identity is preserved");
            success(commands.call("prefab_execute_command",query));check(polls==2,"ready read request is replayed");
            commands.detachDocument(target->identity());
            auto closed=commands.call("prefab_get_context",{{"turnId","resource-poll"}});success(closed);check(!closed["hasDocument"].get<bool>(),"closed primary document is detached from a workspace task");
            commands.bind(nullptr,{},"project");commands.configureTurn("blank",prefab_ai::Permission::AutoEdit);
            success(commands.call("prefab_get_context",{{"turnId","blank"}}));
            commands.executeCommandCallback=[](const ordered_json&){return ordered_json{{"ok",true},{"name","workspace"}};};
            success(commands.call("prefab_execute_command",{{"turnId","blank"},{"command","application.info"},{"parameters",ordered_json::object()},{"requestId","info"}}));
            commands.taskCallback=[](const ordered_json&){return ordered_json{{"ok",true}};};
            success(commands.call("prefab_finish_task",{{"turnId","blank"}}));check(commands.editingFinished(),"blank task finished");
            success(commands.call("prefab_finish_task",{{"turnId","blank"}}));
            failure(commands.call("prefab_execute_command",{{"turnId","blank"},{"command","application.info"},{"parameters",ordered_json::object()},{"requestId","late"}}),"editing_finished");
        }
        std::printf("AI editor commands: %d checks passed\n", checks); return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, e.what()); return 1; }
}
