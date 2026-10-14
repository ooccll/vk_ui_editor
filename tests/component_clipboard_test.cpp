#include "prefab_edit.h"
#include "prefab_tree.h"
#include <cstdio>

using inspector::EditDocument;
using inspector::ComponentSnapshot;
namespace {
int checks = 0;
void check(bool ok, const char* message) {
    ++checks;
    if (!ok) throw std::runtime_error(message);
}
ordered_json fixture() {
    auto root = nodeTemplate("Root", -1, 5);
    root["_parent"] = nullptr; root["_children"] = ordered_json::array({mkRef(6)});
    root["_components"] = ordered_json::array({mkRef(2), mkRef(3), mkRef(4)});
    std::string error;
    auto label = componentTemplate("cc.Label", 1, error);
    label["_string"] = "Snapshot"; label["_N$string"] = "Snapshot"; label["_id"] = "source-label";
    label["_enabled"] = false;
    label["unknownData"] = {{"self", mkRef(2)}, {"owner", mkRef(1)}, {"external", mkRef(6)},
        {"peer", mkRef(4)}, {"asset", {{"__uuid__", "asset-uuid"}}}};
    auto widget = componentTemplate("cc.Widget", 1, error); widget["_alignFlags"] = 9;
    ordered_json lua = {{"__type__", "cc.LuaBind"}, {"node", mkRef(1)}, {"_enabled", true},
        {"scriptPath", "original.lua"}, {"constVariables", ordered_json::array()}};
    lua["variables"] = ordered_json::array({mkRef(8)});
    lua["variablesTable"] = ordered_json::array({mkRef(9)});
    return ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(1)}}, root, label, widget, lua,
        prefabInfoTemplate(1, "root"), nodeTemplate("Child", 1, 7), prefabInfoTemplate(1, "child"),
        ordered_json{{"__type__", "cc.LuaVariable"}, {"_node", mkRef(6)}, {"name", "External"}, {"type", 0}},
        ordered_json{{"__type__", "cc.LuaVariableTable"}, {"tableName", "Nested"}, {"luaVariableTable", ordered_json::array({mkRef(10)})}},
        ordered_json{{"__type__", "cc.LuaVariable"}, {"_node", mkRef(1)}, {"name", "Owner"}, {"type", 0}}});
}
EditDocument document(const char* name, const ordered_json& data = fixture()) {
    const auto path = u8path("tests/out/component_clipboard") / name;
    std::string error;
    check(writeFileBin(path, dumpPrefab(data), error), "write isolated prefab");
    EditDocument out; check(out.load(path).empty(), "load isolated prefab"); return out;
}
ComponentSnapshot copy(const EditDocument& d, int node, int id) {
    ComponentSnapshot out;
    const auto error = d.copyComponent(node, id, out);
    check(error.empty(), ("copy component: " + error).c_str()); return out;
}
void graph(const EditDocument& d) {
    std::string error; pr::PrefabTree tree;
    check(validateNodeGraph(d.doc.arr, error), "valid graph after edit");
    check(pr::parsePrefabTreeData(d.doc.arr, tree, error), "parse edited document");
}
ordered_json compact(const ordered_json& source) {
    std::vector<int> keep;
    for (int id = 0; id < int(source.size()); ++id) if (!source[id].is_null()) keep.push_back(id);
    return compactAndRemap(source, keep);
}
}
int main() {
    try {
        fs::create_directories(u8path("tests/out/component_clipboard"));
        auto source = document("source.prefab");
        inspector::ComponentClipboard clipboard;
        auto label = copy(source, 1, 2), lua = copy(source, 1, 4);
        const auto entryId = clipboard.store(label);
        clipboard.store(lua);
        check(clipboard.entries().size() == 2 && !source.dirty(), "copy accumulates without editing prefab");
        check(source.set(2, "/_string", "Updated").empty(), "update source text");
        check(label.objects.at(2)["_string"] == "Snapshot", "snapshot independent of later edits");
        check(clipboard.store(copy(source, 1, 2)) == entryId && clipboard.entries().size() == 2 &&
            clipboard.entries()[0].objects.at(2)["_string"] == "Updated", "recopy updates same entry in place");
        clipboard.erase(entryId);
        check(clipboard.entries().size() == 1 && clipboard.entries()[0].type == "cc.LuaBind", "erase only clipboard entry");
        clipboard.clear(); check(clipboard.entries().empty(), "clear clipboard");

        const auto sameRevision = source.revision;
        const auto preview = source.inspectPasteComponents(6, {label, lua});
        check(source.revision == sameRevision && preview.items.size() == 2, "preflight leaves document unchanged");
        const auto pasted = source.pasteComponents(6, {label, lua});
        check(pasted.error.empty() && source.revision == sameRevision + 1, "batch changes revision once");
        const int newLabel = pasted.items[0].targetId, newLua = pasted.items[1].targetId;
        const auto& unknown = source.doc.arr[newLabel]["unknownData"];
        check(unknown["owner"] == mkRef(6) && unknown["self"] == mkRef(newLabel) && unknown["peer"] == mkRef(newLua),
            "map owner, self and pasted peer");
        check(unknown["external"] == mkRef(6) && unknown["asset"]["__uuid__"] == "asset-uuid", "preserve same-file external and asset references");
        check(source.doc.arr[newLabel]["_enabled"] == false && source.doc.arr[newLabel]["_id"] == "", "copy enabled state with fresh identity");
        const int variable = refId(source.doc.arr[newLua]["variables"][0]);
        const int table = refId(source.doc.arr[newLua]["variablesTable"][0]);
        const int nestedVariable = refId(source.doc.arr[table]["luaVariableTable"][0]);
        check(variable != 8 && table != 9 && nestedVariable != 10 && source.doc.arr[nestedVariable]["_node"] == mkRef(6), "deep clone nested value records");
        check(source.set(variable, "/name", "Independent").empty() && source.doc.arr[8]["name"] == "External", "cloned values are independent");
        graph(source);

        auto targetData = fixture();
        targetData[2]["_id"] = "target-label"; targetData[2]["_objFlags"] = 123;
        targetData[2]["_prefab"] = mkRef(5);
        auto target = document("target.prefab", targetData);
        const auto targetToken = target.objectToken(2), revision = target.revision;
        const auto cross = target.pasteComponents(1, {label, lua});
        check(cross.error.empty() && cross.items[0].overwritten && cross.items[0].targetId == 2 && target.revision == revision + 1,
            "overwrite same type in place");
        check(target.objectToken(2) == targetToken && target.doc.arr[2]["_id"] == "target-label" &&
            target.doc.arr[2]["_objFlags"] == 123 && target.doc.arr[2]["_prefab"] == mkRef(5), "preserve destination identity");
        check(target.doc.arr[2]["unknownData"]["external"].is_null() && target.doc.arr[2]["unknownData"]["peer"] == mkRef(4) &&
            cross.items[0].clearedReferences == 1, "cross-file clears only unmapped references");
        check(target.doc.arr[8].is_null() && target.doc.arr[9].is_null() && target.doc.arr[10].is_null(), "retire overwritten private data");
        check(target.save().empty(), "save batch");
        const auto saved = compact(target.doc.arr);
        std::string targetBytes, targetError;
        check(readFileBin(target.doc.path, targetBytes, targetError) && targetBytes == dumpPrefab(saved), "save compacts null records like Cocos");
        check(target.load(target.doc.path).empty() && target.doc.arr == saved && !target.dirty(), "reload compact records with remapped IDs");
        graph(target);
        auto dangling = document("dangling.prefab");
        dangling.doc.arr[8] = nullptr;
        dangling.doc.arr[1]["dangling"] = mkRef(8);
        dangling.modified = true;
        check(dangling.save().find("已删除对象") != std::string::npos, "reject dangling reference during compact save");
        const auto noOp = target.revision;
        check(target.pasteComponents(1, {}).error.empty() && target.revision == noOp, "empty batch is no-op");
        check(!target.pasteComponents(-1, {label}).error.empty() && target.revision == noOp, "invalid target is atomic");
        auto wrong = label; wrong.objects.clear();
        check(!target.pasteComponents(1, {wrong}).items[0].error.empty() && target.revision == noOp, "invalid snapshot rejected");

        source.discard();
        const auto stale = source.pasteComponents(6, {label});
        check(stale.items[0].clearedReferences == 2 && source.doc.arr[stale.items[0].targetId]["unknownData"]["external"].is_null(),
            "stale external identities cannot point to reused IDs");
        source.discard();
        int spriteId = -1;
        check(source.addComponent(6, "cc.Sprite", &spriteId).empty(), "create source sprite");
        auto sprite = copy(source, 6, spriteId), widget = copy(source, 1, 3);
        auto conflictTarget = document("conflict.prefab");
        check(conflictTarget.set(3, "/_alignFlags", 0).empty(), "change target widget");
        const auto size = conflictTarget.doc.arr.size();
        const auto mixed = conflictTarget.pasteComponents(1, {sprite, widget});
        check(mixed.items[0].targetId < 0 && !mixed.items[0].error.empty() && mixed.items[1].targetId == 3 &&
            conflictTarget.doc.arr[3]["_alignFlags"] == 9 && conflictTarget.doc.arr.size() == size, "skip renderer conflict without leaking dependencies");

        source.discard();
        int outlineId = -1;
        check(source.addComponent(6, "cc.LabelOutline", &outlineId).empty(), "create outline dependency");
        const int dependencyId = compIds(source.doc.arr, 6)[0];
        check(source.set(dependencyId, "/_string", "Dependency snapshot").empty(), "customize dependency");
        auto outline = copy(source, 6, outlineId), dependency = copy(source, 6, dependencyId);
        auto dependencies = document("dependencies.prefab");
        const auto ordered = dependencies.pasteComponents(6, {outline, dependency});
        check(ordered.error.empty() && compIds(dependencies.doc.arr, 6).size() == 2 &&
            dependencies.doc.arr[ordered.items[1].targetId]["_string"] == "Dependency snapshot", "selected dependency replaces generated defaults");
        check(!ordered.items[0].overwritten && !ordered.items[1].overwritten, "generated dependencies count as additions");
        const auto removal = dependencies.inspectRemoveComponent(6, ordered.items[1].targetId);
        check(removal.components.size() == 2 && dependencies.doc.arr[ordered.items[1].targetId].is_object(), "cascade preflight does not delete");
        const auto removalRevision = dependencies.revision;
        check(dependencies.removeComponent(6, ordered.items[1].targetId).error.empty() &&
            compIds(dependencies.doc.arr, 6).empty() && dependencies.revision == removalRevision + 1, "delete dependency and dependents once");
        dependencies.discard(); check(!dependencies.dirty() && dependencies.doc.arr == fixture(), "discard restores structural edits");
        graph(dependencies);
        auto physics = document("physics.prefab");
        int joint = -1, collider = -1;
        check(physics.addComponent(6, "cc.DistanceJoint", &joint).empty() &&
            physics.addComponent(6, "cc.PhysicsBoxCollider", &collider).empty(), "create inherited dependency graph");
        const int body = compIds(physics.doc.arr, 6).front();
        check(physics.inspectRemoveComponent(6, body).components.size() == 3 && physics.removeComponent(6, body).error.empty(),
            "inherited requirements participate in cascade");
        graph(physics);

        auto sharedData = fixture(); sharedData[2]["sharedValue"] = mkRef(8);
        auto shared = document("shared.prefab", sharedData);
        const auto deleted = shared.removeComponent(1, 4);
        check(deleted.error.empty() && shared.doc.arr[4].is_null() && shared.doc.arr[8].is_object() &&
            shared.doc.arr[9].is_null() && shared.doc.arr[10].is_null(), "retain externally shared values, retire private values");
        check(shared.doc.arr[2]["unknownData"]["peer"].is_null() && shared.doc.arr[6] == sharedData[6], "clear incoming refs while preserving node indices");
        graph(shared);
        check(shared.save().empty(), "save deletion");
        const auto deletionSaved = compact(shared.doc.arr);
        check(shared.load(shared.doc.path).empty() && shared.doc.arr == deletionSaved, "reload deletion");

        auto multiple = document("multiple.prefab");
        int audioA = -1, audioB = -1;
        check(multiple.addComponent(6, "cc.AudioSource", &audioA).empty() && multiple.addComponent(6, "cc.AudioSource", &audioB).empty(), "multiple audio instances");
        const auto audio = copy(multiple, 6, audioB);
        const auto audioPaste = multiple.pasteComponents(6, {audio, audio});
        check(audioPaste.items[0].targetId == audioA && !audioPaste.items[1].error.empty(), "overwrite first instance and reject duplicate selected type");
        auto customData = fixture();
        customData[3]["__type__"] = "custom.UnknownComponent"; customData[3]["unknown"] = {{"nested", ordered_json::array({1, 2, 3})}};
        auto custom = document("custom.prefab", customData);
        const auto customPaste = custom.pasteComponents(6, {copy(custom, 1, 3)});
        check(customPaste.error.empty() && customPaste.items[0].targetId >= 0 &&
            custom.doc.arr[customPaste.items[0].targetId]["unknown"] == customData[3]["unknown"], "copy unknown attached components losslessly");
        graph(custom);
        std::printf("component clipboard: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, e.what()); return 1; }
}
