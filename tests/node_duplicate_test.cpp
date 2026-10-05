#include "prefab_edit.h"
#include "prefab_tree.h"
#include <cstdio>

using namespace inspector;
namespace {
int checks = 0;
const fs::path output = u8path("tests/out/node_duplicate");
void check(bool condition, const std::string& message) {
    ++checks; if (!condition) throw std::runtime_error(message);
}
ordered_json fixture() {
    auto root = nodeTemplate("Root", -1, 5);
    root["_parent"] = nullptr; root["_children"] = ordered_json::array({mkRef(6), mkRef(8)});
    auto child = nodeTemplate("Child", 1, 7);
    child["_children"] = ordered_json::array({mkRef(10)});
    child["_components"] = ordered_json::array({mkRef(2), mkRef(3), mkRef(4)});
    child["_trs"]["array"][0] = 17; child["_id"] = "old-node";
    std::string error;
    auto label = componentTemplate("cc.Label", 6, error);
    label["_string"] = "Snapshot"; label["_N$string"] = "Snapshot"; label["_id"] = "old-label";
    label["custom"] = {{"self", mkRef(2)}, {"owner", mkRef(6)}, {"external", mkRef(8)},
        {"peer", mkRef(4)}, {"child", mkRef(10)}, {"asset", {{"__uuid__", "asset-uuid"}}}};
    auto nested = nodeTemplate("Nested", 6, 11); nested["_active"] = false;
    return ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(1)}}, root,
        label, componentTemplate("cc.Widget", 6, error),
        ordered_json{{"__type__", "custom.LuaBind"}, {"node", mkRef(6)}, {"variables", ordered_json::array({mkRef(12)})}},
        prefabInfoTemplate(1, "root"), child, prefabInfoTemplate(1, "child"),
        nodeTemplate("External", 1, 9), prefabInfoTemplate(1, "external"), nested, prefabInfoTemplate(1, "nested"),
        ordered_json{{"__type__", "cc.LuaVariable"}, {"_node", mkRef(10)}, {"external", mkRef(8)}, {"name", "Owner"}}});
}
EditDocument document(const char* name) {
    const auto path = output / u8path(name); std::string error;
    check(writeFileBin(path, dumpPrefab(fixture()), error), error);
    EditDocument d; check(d.load(path).empty(), "load isolated fixture"); return d;
}
void graph(const EditDocument& d) {
    std::string error; pr::PrefabTree tree;
    check(validateNodeGraph(d.doc.arr, error), error);
    check(pr::parsePrefabTreeData(d.doc.arr, tree, error), error);
}
std::vector<uint64_t> tokens(const EditDocument& d) {
    std::vector<uint64_t> result;
    for (int id = 0; id < int(d.doc.arr.size()); ++id) result.push_back(d.objectToken(id));
    return result;
}
}
int main() {
    try {
        fs::create_directories(output);
        auto d = document("subtree.prefab");
        const auto before = d.doc.arr, saved = d.saved;
        const auto beforeTokens = tokens(d); const auto sourceBytes = d.sourceBytes;
        int notifications = 0; d.onEdited = [&](const EditDocument&) { ++notifications; };
        check(d.canDuplicateNode(6).empty(), "connected child can be duplicated");
        const auto result = d.duplicateNode(6);
        check(result.error.empty() && result.roots.size() == 1, "create one subtree duplicate");
        const int clone = result.roots[0], nested = childIds(d.doc.arr, clone).at(0);
        check(childIds(d.doc.arr, 1) == std::vector<int>({6, clone, 8}), "insert immediately after original");
        check(parentNodeId(d.doc.arr, clone) == 1 && parentNodeId(d.doc.arr, nested) == clone, "sibling root and remapped subtree parents");
        check(d.doc.arr[clone]["_name"] == "Child" && d.doc.arr[nested]["_name"] == "Nested" &&
            d.doc.arr[clone]["_trs"] == before[6]["_trs"] && !d.doc.arr[nested]["_active"].get<bool>(), "names, transforms and persisted visibility preserved");
        const auto components = compIds(d.doc.arr, clone); const auto& label = d.doc.arr[components.at(0)];
        check(components.size() == 3 && label["_string"] == "Snapshot", "all components and values copied");
        check(label["custom"]["self"] == mkRef(components[0]) && label["custom"]["peer"] == mkRef(components[2]) &&
            label["custom"]["owner"] == mkRef(clone) && label["custom"]["child"] == mkRef(nested), "internal references point into duplicate");
        check(label["custom"]["external"].is_null() && label["custom"]["asset"]["__uuid__"] == "asset-uuid", "existing paste policy for external references and resources");
        const int variable = refId(d.doc.arr[components[2]]["variables"][0]);
        check(variable != 12 && d.doc.arr[variable]["_node"] == mkRef(nested) && d.doc.arr[variable]["external"].is_null(), "Lua data cloned and remapped");
        const auto info = d.doc.arr[refId(d.doc.arr[clone]["_prefab"])];
        check(info["root"] == mkRef(1) && info["fileId"] != "child" && label["_id"] == "" && d.doc.arr[clone]["_id"] == "", "independent prefab identity");
        for (int id = 0; id < int(before.size()); ++id) {
            if (id != 1) check(d.doc.arr[id] == before[id], "original objects unchanged");
            check(d.objectToken(id) == beforeTokens[id], "existing object identities preserved");
        }
        const auto after = d.doc.arr; const auto afterTokens = tokens(d);
        check(d.dirty() && d.dirtyAll && notifications == 1 && d.canUndo(), "single edit notification and dirty state"); graph(d);
        check(d.undo() && d.doc.arr == before && tokens(d) == beforeTokens && !d.canUndo() && !d.dirty(), "one undo removes entire duplicate"); graph(d);
        const auto failedRevision = d.revision;
        for (int id : {-1, 1, 2, 9999}) check(!d.duplicateNode(id).error.empty(), "invalid or root target rejected");
        check(d.doc.arr == before && d.revision == failedRevision && d.canRedo() && !d.canUndo(), "failed operation preserves document and redo branch");
        check(d.redo() && d.doc.arr == after && tokens(d) == afterTokens && notifications == 3, "redo restores identical subtree and identities"); graph(d);
        const auto repeated = d.duplicateNode(6); const int second = repeated.roots.at(0);
        check(repeated.error.empty() && childIds(d.doc.arr, 1) == std::vector<int>({6, second, clone, 8}), "repeat inserts closest to unchanged source");
        check(d.doc.arr[refId(d.doc.arr[second]["_prefab"])]["fileId"] != info["fileId"], "repeat creates a fresh identity");
        check(d.undo() && d.doc.arr == after && d.undo() && d.doc.arr == before, "each duplicate has exactly one undo step");
        check(d.saved == saved && d.sourceBytes == sourceBytes, "memory edits preserve disk baseline");

        auto edited = document("edited.prefab");
        check(edited.set(2, "/_string", "Unsaved").empty(), "edit source without saving");
        const auto editedState = edited.doc.arr; const auto updated = edited.duplicateNode(6);
        check(updated.error.empty() && edited.doc.arr[compIds(edited.doc.arr, updated.roots.at(0))[0]]["_string"] == "Unsaved", "duplicate current memory state");
        check(edited.undo() && edited.doc.arr == editedState && edited.dirty(), "undo duplicate preserves previous edit");
        check(edited.redo() && edited.save().empty(), "save duplicate");
        EditDocument loaded; check(loaded.load(edited.doc.path).empty() && loaded.doc.arr == edited.doc.arr, "saved duplicate reloads exactly"); graph(loaded);
        auto broken = document("invalid.prefab"); broken.doc.arr[6]["_parent"] = mkRef(8);
        const auto invalidState = broken.doc.arr; const auto invalidRevision = broken.revision;
        check(!broken.duplicateNode(6).error.empty() && broken.doc.arr == invalidState && broken.revision == invalidRevision && !broken.canUndo(), "malformed graph fails atomically");
        auto orphan = document("orphan.prefab"); const int orphanId = int(orphan.doc.arr.size());
        orphan.doc.arr.push_back(nodeTemplate("Orphan", 1, -1));
        check(!orphan.canDuplicateNode(orphanId).empty() && !orphan.duplicateNode(orphanId).error.empty() && !orphan.canUndo(), "disconnected node rejected");
        std::printf("node duplicate: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, e.what()); return 1; }
}
