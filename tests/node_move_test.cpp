#include "prefab_edit.h"
#include "prefab_tree.h"
#include <cstdio>
#include <tuple>

using namespace inspector;
namespace {
int checks = 0;
const fs::path output = u8path("tests/out/node_move");
void check(bool condition, const std::string& message) {
    ++checks; if (!condition) throw std::runtime_error(message);
}
ordered_json fixture() {
    auto root = nodeTemplate("Root", -1, 2); root["_parent"] = nullptr;
    root["_children"] = ordered_json::array({mkRef(3), mkRef(7), mkRef(9)});
    root["_components"] = ordered_json::array({mkRef(12)});
    auto branch = nodeTemplate("Branch", 1, 4);
    branch["_children"] = ordered_json::array({mkRef(5)}); branch["_components"] = ordered_json::array({mkRef(11)});
    branch["_trs"]["array"][0] = 23; branch["_trs"]["array"][7] = -2; branch["_skewX"] = 11;
    return ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(1)}}, root,
        prefabInfoTemplate(1, "root"), branch, prefabInfoTemplate(1, "branch"),
        nodeTemplate("Leaf", 3, 6), prefabInfoTemplate(1, "leaf"),
        nodeTemplate("B", 1, 8), prefabInfoTemplate(1, "b"),
        nodeTemplate("C", 1, 10), prefabInfoTemplate(1, "c"),
        ordered_json{{"__type__", "custom.Component"}, {"node", mkRef(3)}, {"child", mkRef(5)}, {"target", mkRef(9)}},
        ordered_json{{"__type__", "cc.LuaBind"}, {"node", mkRef(1)}, {"target", mkRef(3)}}});
}
EditDocument document(const char* name) {
    const auto path = output / name; std::string error;
    check(writeFileBin(path, dumpPrefab(fixture()), error), error);
    EditDocument result; check(result.load(path).empty(), "load fixture"); return result;
}
void graph(const EditDocument& document) {
    std::string error; pr::PrefabTree tree;
    check(validateNodeGraph(document.doc.arr, error), error);
    check(pr::parsePrefabTreeData(document.doc.arr, tree, error), error);
    check(tree.byIdx.at(5)->parent == tree.byIdx.at(3), "subtree stays attached");
}
void children(const EditDocument& d, int parent, std::vector<int> expected) {
    check(childIds(d.doc.arr, parent) == expected, "expected children of " + std::to_string(parent));
    graph(d);
}
}
int main() {
    using P = NodeMovePlacement;
    try {
        fs::create_directories(output);
        auto d = document("moves.prefab"); const auto original = d.doc.arr;
        const auto bytes = d.sourceBytes; const auto revision = d.revision;
        std::vector<uint64_t> tokens;
        for (int id = 0; id < int(original.size()); ++id) tokens.push_back(d.objectToken(id));
        int notifications = 0; d.onEdited = [&](const EditDocument&) { ++notifications; };
        auto move = [&](int node, int target, P placement) {
            const auto result = d.moveNode(node, target, placement);
            check(result.error.empty() && result.changed, "move succeeds: " + result.error);
        };
        move(7, 3, P::Before); children(d, 1, {7, 3, 9});
        move(7, 3, P::After); children(d, 1, {3, 7, 9});
        check(!d.dirty() && d.revision == revision + 2 && notifications == 2, "moving back restores saved data");
        move(3, 7, P::AsChild); children(d, 1, {7, 9}); children(d, 7, {3});
        auto branch = original[3]; branch["_parent"] = mkRef(7);
        check(d.doc.arr[3] == branch, "local properties, components and subtree unchanged");
        for (int id : {0, 2, 4, 5, 6, 8, 9, 10, 11, 12}) check(d.doc.arr[id] == original[id], "unrelated objects unchanged");
        for (int id = 0; id < int(original.size()); ++id) check(tokens[id] == d.objectToken(id), "object identities unchanged");
        check(d.doc.arr.size() == original.size() && notifications == 3 && d.dirty() && d.dirtyAll, "one edit notification");
        std::string disk, error; check(readFileBin(d.doc.path, disk, error) && disk == bytes, "movement stays in memory");
        check(d.undo(), "undo reparent"); children(d, 1, {3, 7, 9}); check(d.doc.arr == original, "undo restores complete document");
        check(d.redo(), "redo reparent"); children(d, 7, {3});
        check(d.save().empty(), "save"); EditDocument reloaded; check(reloaded.load(d.doc.path).empty(), "reload");
        check(reloaded.doc.arr == d.doc.arr && !reloaded.dirty(), "saved tree round trip");
        move(3, 9, P::Before); children(d, 1, {7, 3, 9}); children(d, 7, {});
        check(!d.moveNode(3, 7, P::After).changed, "adjacent destination is unchanged"); children(d, 1, {7, 3, 9});
        d.discard(); check(d.doc.arr == reloaded.doc.arr && !d.dirty() && !d.canUndo(), "discard restores saved topology");

        auto noop = document("noop.prefab"); const auto initial = noop.doc.arr; const auto initialRevision = noop.revision;
        for (const auto& request : std::vector<std::tuple<int, int, P>>{{3, 7, P::Before}, {7, 3, P::After}, {9, 1, P::AsChild}}) {
            auto result = noop.moveNode(std::get<0>(request), std::get<1>(request), std::get<2>(request));
            check(result.error.empty() && !result.changed, "same position is a no-op");
            check(noop.doc.arr == initial && noop.revision == initialRevision && !noop.canUndo() && !noop.dirty(), "no-op has no side effects");
        }
        check(noop.moveNode(7, 3, P::Before).changed && noop.undo() && noop.canRedo(), "prepare redo history");
        const auto beforeNoop = noop.revision;
        check(!noop.moveNode(3, 7, P::Before).changed && noop.revision == beforeNoop && noop.canRedo(), "no-op preserves redo history");
        for (const auto& request : std::vector<std::tuple<int, int, P>>{{1, 7, P::AsChild}, {3, 3, P::Before}, {3, 3, P::AsChild},
            {3, 5, P::AsChild}, {3, 5, P::Before}, {3, 5, P::After}, {3, 1, P::Before}, {3, 1, P::After},
            {-1, 1, P::AsChild}, {11, 1, P::AsChild}, {3, 9999, P::Before}, {3, 11, P::AsChild}, {3, 7, P(99)}}) {
            const auto before = noop.doc.arr; const auto rev = noop.revision;
            auto result = noop.moveNode(std::get<0>(request), std::get<1>(request), std::get<2>(request));
            check(!result.error.empty() && !result.changed && noop.doc.arr == before && noop.revision == rev && noop.canRedo(), "invalid move rejected atomically");
        }
        auto invalid = document("invalid.prefab"); invalid.doc.arr[1]["_children"].push_back(mkRef(3));
        const auto malformed = invalid.doc.arr;
        check(!invalid.moveNode(7, 9, P::After).error.empty() && invalid.doc.arr == malformed, "reject invalid source graph");
        auto orphan = document("orphan.prefab"); orphan.doc.arr.push_back(nodeTemplate("Orphan", 1, 2));
        check(!orphan.moveNode(13, 7, P::Before).error.empty() && !orphan.moveNode(3, 13, P::AsChild).error.empty(), "reject disconnected nodes");
        orphan.doc.arr[1]["_prefab"] = mkRef(13);
        check(!orphan.moveNode(13, 7, P::Before).error.empty() && !orphan.moveNode(3, 13, P::AsChild).error.empty(), "metadata reference does not make an orphan reachable");
        auto missing = document("missing_children.prefab"); missing.doc.arr[9].erase("_children");
        check(missing.moveNode(7, 9, P::AsChild).changed, "create missing child array"); children(missing, 9, {7});
        auto cross = document("cross.prefab");
        check(cross.moveNode(9, 3, P::AsChild).changed, "append to nonempty parent"); children(cross, 3, {5, 9});
        check(cross.moveNode(7, 5, P::Before).changed, "cross-parent before"); children(cross, 3, {7, 5, 9});
        check(cross.moveNode(7, 9, P::After).changed, "same-parent after removal adjusts insertion"); children(cross, 3, {5, 9, 7});
        check(cross.moveNode(7, 1, P::AsChild).changed, "root accepts child"); children(cross, 1, {3, 7});
        check(cross.moveNode(7, 5, P::After).changed, "cross-parent after"); children(cross, 3, {5, 7, 9});
        std::printf("node movement: %d checks passed\n", checks);
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}
