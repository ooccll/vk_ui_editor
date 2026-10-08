#include "prefab_edit.h"
#include "prefab_tree.h"
#include <cstdio>

using namespace inspector;
namespace {
int checks = 0;
void check(bool condition, const std::string& message) {
    ++checks; if (!condition) throw std::runtime_error(message);
}
void graph(const EditDocument& d) {
    std::string error; pr::PrefabTree tree;
    check(validateNodeGraph(d.doc.arr, error), error);
    check(pr::parsePrefabTreeData(d.doc.arr, tree, error), error);
}
}
int main() {
    try {
        const fs::path output = u8path("tests/out/node_create");
        fs::create_directories(output);
        EditDocument d; d.createEmpty();
        check(d.saveAs(output / "working.prefab", true).empty(), "save isolated fixture");
        const auto before = d.doc.arr, saved = d.saved;
        const auto source = d.sourceBytes;
        const auto rootToken = d.objectToken(1);
        int notifications = 0; d.onEdited = [&](const EditDocument&) { ++notifications; };
        const auto created = d.createNode(1);
        check(created.error.empty() && created.nodeId >= 0, "create under root");
        const int id = created.nodeId;
        const auto& node = d.doc.arr[id];
        check(childIds(d.doc.arr, 1) == std::vector<int>{id} && parentNodeId(d.doc.arr, id) == 1, "parent-child references");
        check(node["_name"] == "New Node" && node["_active"] == true && compIds(d.doc.arr, id).empty() && childIds(d.doc.arr, id).empty(), "active empty node");
        check(node["_trs"]["array"] == ordered_json::array({0, 0, 0, 0, 0, 0, 1, 1, 1, 1}) &&
            node["_contentSize"]["width"] == 0 && node["_contentSize"]["height"] == 0 &&
            node["_anchorPoint"]["x"] == 0.5 && node["_anchorPoint"]["y"] == 0.5, "default local transform, size and anchor");
        const int infoId = refId(node["_prefab"]);
        const auto info = d.doc.arr[infoId];
        check(info["__type__"] == "cc.PrefabInfo" && info["root"] == mkRef(1) && info["asset"] == mkRef(0) &&
            info["fileId"].is_string() && !info["fileId"].get<std::string>().empty() && infoId != 2, "independent prefab metadata");
        check(d.objectToken(1) == rootToken && d.objectToken(id) && d.dirtyAll && d.dirty() && notifications == 1, "identities and edit notification");
        check(d.saved == saved && d.sourceBytes == source, "baseline unchanged before save"); graph(d);
        const auto after = d.doc.arr; const auto newToken = d.objectToken(id);
        check(d.undo() && d.doc.arr == before && !d.dirty() && !d.canUndo() && d.canRedo(), "one undo removes node and metadata");
        const auto revision = d.revision;
        for (int parent : {-1, 0, 2, 9999}) {
            const auto failed = d.createNode(parent);
            check(!failed.error.empty() && failed.nodeId == -1, "invalid parent rejected");
        }
        check(d.doc.arr == before && d.revision == revision && d.canRedo() && !d.canUndo(), "failure preserves redo and document");
        check(d.redo() && d.doc.arr == after && d.objectToken(id) == newToken && notifications == 3, "redo restores identity"); graph(d);
        const auto second = d.createNode(1), nested = d.createNode(id);
        check(second.error.empty() && nested.error.empty(), "repeat and nested creation");
        check(childIds(d.doc.arr, 1) == std::vector<int>({id, second.nodeId}) && childIds(d.doc.arr, id) == std::vector<int>{nested.nodeId}, "append at end");
        check(d.doc.arr[second.nodeId]["_name"] == "New Node" &&
            d.doc.arr[refId(d.doc.arr[second.nodeId]["_prefab"])]["fileId"] != info["fileId"], "same name with fresh identity");
        check(d.undo() && childIds(d.doc.arr, id).empty() && d.undo() && d.doc.arr == after, "each creation is one undo step");
        check(d.redo() && d.redo() && d.save().empty(), "save created tree");
        EditDocument loaded;
        check(loaded.load(d.doc.path).empty() && loaded.doc.arr == d.doc.arr && !loaded.dirty(), "save and reload"); graph(loaded);
        check(loaded.createNode(1).error.empty(), "create after reload"); loaded.discard();
        check(loaded.doc.arr == d.doc.arr && !loaded.dirty(), "discard restores saved tree");
        EditDocument untitled; untitled.createEmpty();
        check(untitled.createNode(1).error.empty() && untitled.isUntitled() && untitled.undo() && childIds(untitled.doc.arr, 1).empty(), "untitled supports creation and undo");
        auto broken = loaded.doc.arr;
        broken[id]["_parent"] = mkRef(second.nodeId); loaded.doc.arr = broken;
        const auto failedRevision = loaded.revision;
        check(!loaded.createNode(1).error.empty() && loaded.doc.arr == broken && loaded.revision == failedRevision && !loaded.canUndo(), "invalid graph fails atomically");
        std::printf("node create: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, e.what()); return 1; }
}
