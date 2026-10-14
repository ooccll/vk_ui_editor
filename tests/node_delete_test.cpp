#include "prefab_edit.h"
#include "prefab_tree.h"
#include <cstdio>

using namespace inspector;
namespace {
int checks = 0;
const fs::path output = u8path("tests/out/node_delete");
void check(bool condition, const std::string& message) {
    ++checks; if (!condition) throw std::runtime_error(message);
}
ordered_json fixture() {
    auto root = nodeTemplate("Root", -1, 2); root["_parent"] = nullptr;
    root["_children"] = ordered_json::array({mkRef(3), mkRef(8)});
    root["_components"] = ordered_json::array({mkRef(10)});
    auto branch = nodeTemplate("Branch", 1, 4);
    branch["_children"] = ordered_json::array({mkRef(6)}); branch["_components"] = ordered_json::array({mkRef(5)});
    auto leaf = nodeTemplate("Leaf", 3, 7); leaf["_components"] = ordered_json::array({mkRef(13)});
    ordered_json own = {{"__type__", "custom.Owner"}, {"node", mkRef(3)}, {"payload", mkRef(11)}, {"shared", mkRef(12)}};
    ordered_json external = {{"__type__", "cc.LuaBind"}, {"node", mkRef(1)}, {"target", mkRef(6)},
        {"component", mkRef(5)}, {"shared", mkRef(12)}, {"asset", {{"__uuid__", "asset-uuid"}}}};
    return ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(1)}}, root,
        prefabInfoTemplate(1, "root"), branch, prefabInfoTemplate(1, "branch"), own,
        leaf, prefabInfoTemplate(1, "leaf"), nodeTemplate("Sibling", 1, 9), prefabInfoTemplate(1, "sibling"), external,
        ordered_json{{"__type__", "cc.LuaVariableTable"}, {"nested", mkRef(14)}, {"self", mkRef(11)}},
        ordered_json{{"__type__", "cc.LuaVariable"}, {"_node", mkRef(6)}, {"name", "Shared"}},
        ordered_json{{"__type__", "custom.LeafComponent"}, {"node", mkRef(6)}},
        ordered_json{{"__type__", "cc.LuaVariable"}, {"_node", mkRef(3)}, {"name", "Private"}},
        ordered_json{{"__type__", "custom.UnlistedComponent"}, {"node", mkRef(6)}, {"nested", mkRef(16)}},
        ordered_json{{"__type__", "cc.LuaVariable"}, {"name", "UnlistedPrivate"}}});
}
EditDocument document(const char* name, const ordered_json& data = fixture()) {
    std::string error; const auto path = output / name;
    check(writeFileBin(path, dumpPrefab(data), error), error);
    EditDocument result; check(result.load(path).empty(), "load fixture"); return result;
}
void graph(const EditDocument& document) {
    std::string error; pr::PrefabTree tree;
    check(validateNodeGraph(document.doc.arr, error), error);
    check(pr::parsePrefabTreeData(document.doc.arr, tree, error), error);
}
ordered_json compact(const ordered_json& source) {
    std::vector<int> keep;
    for (int id = 0; id < int(source.size()); ++id) if (!source[id].is_null()) keep.push_back(id);
    return compactAndRemap(source, keep);
}
}
int main() {
    try {
        fs::create_directories(output);
        auto d = document("subtree.prefab");
        const auto original = d.doc.arr;
        const auto bytes = d.sourceBytes;
        const auto initialRevision = d.revision;
        check(!d.canRemoveNode(1).empty() && !d.removeNode(1).error.empty(), "root protected");
        for (int invalid : {-1, 9999, 5}) check(!d.removeNode(invalid).error.empty(), "invalid target rejected");
        check(d.doc.arr == original && d.revision == initialRevision, "rejections do not modify document");
        NodeSnapshot snapshot;
        const auto copyError = d.copyNode(3, snapshot); check(copyError.empty(), "copy before delete: " + copyError);
        const auto removed = d.removeNode(3);
        check(removed.error.empty() && removed.parent == 1 && removed.nodes == std::set<int>({3, 6}), "delete subtree");
        graph(d);
        check(childIds(d.doc.arr, 1) == std::vector<int>({8}), "detach from parent");
        for (int id : {3, 4, 5, 6, 7, 11, 13, 14, 15, 16})
            check(d.doc.arr[id].is_null() && removed.removedObjects.count(id), "retire node/component/private metadata and data");
        check(d.doc.arr[8] == original[8] && d.doc.arr[9] == original[9], "sibling identity and indices stable");
        check(d.doc.arr[10]["target"].is_null() && d.doc.arr[10]["component"].is_null(), "clear external references");
        check(d.doc.arr[12].is_object() && d.doc.arr[12]["_node"].is_null() && !removed.removedObjects.count(12), "keep shared internal object and clear deleted node");
        check(d.doc.arr[10]["asset"] == original[10]["asset"], "asset UUID remains");
        check(d.dirty() && d.dirtyAll && d.revision == initialRevision + 1, "one revision and full refresh");
        std::string disk, error; check(readFileBin(d.doc.path, disk, error) && disk == bytes, "delete only changes memory");
        check(d.save().empty(), "save deletion");
        EditDocument saved; check(saved.load(d.doc.path).empty() && saved.doc.arr == compact(d.doc.arr) && !d.dirty(), "reload deletion with compact IDs");
        const auto paste = d.pasteNodes(1, {snapshot}); check(paste.error.empty(), "snapshot survives source deletion"); graph(d);
        const int pasted = paste.roots[0]; const auto pastedToken = d.objectToken(pasted);
        check(d.removeNode(pasted).error.empty() && compact(d.doc.arr) == saved.doc.arr && d.objectToken(pasted) != pastedToken, "delete new paste trims appended unreachable data");
        check(!d.dirty(), "paste then delete restores saved content");

        auto discard = document("discard.prefab");
        check(discard.removeNode(6).error.empty(), "delete leaf"); graph(discard);
        check(childIds(discard.doc.arr, 3).empty() && discard.doc.arr[3].is_object(), "leaf deletion preserves parent");
        discard.discard(); check(discard.doc.arr == original && !discard.dirty(), "discard restores full subtree"); graph(discard);
        auto shared = fixture(); shared[8]["_prefab"] = mkRef(4);
        auto sharedDocument = document("shared.prefab", shared);
        check(sharedDocument.removeNode(3).error.empty() && sharedDocument.doc.arr[4].is_object() &&
            sharedDocument.doc.arr[8]["_prefab"] == mkRef(4), "keep PrefabInfo referenced by surviving node");
        auto malformed = fixture(); malformed[1]["_children"].push_back(mkRef(3));
        auto invalid = document("invalid.prefab", malformed);
        check(!invalid.removeNode(3).error.empty() && invalid.doc.arr == malformed && !invalid.dirty(), "invalid graph deletion atomic");
        std::printf("node deletion: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}
