#include "prefab_edit.h"
#include "node_clipboard.h"
#include "cocos_clipboard.h"
#include <cstdio>
#include <windows.h>

using namespace inspector;
namespace {
int checks = 0;
void check(bool ok, const char* message) { ++checks; if (!ok) throw std::runtime_error(message); }
ordered_json fixture() {
    auto root = nodeTemplate("Root", -1, -1); root["_parent"] = nullptr;
    root["_children"] = {mkRef(2), mkRef(4), mkRef(5), mkRef(6), mkRef(7)};
    auto branch = nodeTemplate("A", 1, -1); branch["_children"] = {mkRef(3)};
    return ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(1)}}, root,
        branch, nodeTemplate("Leaf", 2, -1), nodeTemplate("B", 1, -1), nodeTemplate("C", 1, -1),
        nodeTemplate("D", 1, -1), nodeTemplate("E", 1, -1)});
}
std::string bytes(const fs::path& path) {
    std::string result, error; check(readFileBin(path, result, error), "read file"); return result;
}
ordered_json compact(const ordered_json& source) {
    std::vector<int> keep;
    for (int id = 0; id < int(source.size()); ++id) if (!source[id].is_null()) keep.push_back(id);
    return compactAndRemap(source, keep);
}
}
int main() {
    try {
        const auto out = u8path("tests/out/node_multiselect"); fs::create_directories(out);
        const auto file = out / "source.prefab";
        std::string error; check(writeFileBin(file, dumpPrefab(fixture()), error), "fixture");
        EditDocument d; check(d.load(file).empty(), "load");
        const auto original = d.doc.arr; const auto source = d.sourceBytes;
        int notifications = 0; d.onEdited = [&](const EditDocument&) { ++notifications; };
        std::vector<int> roots;
        check(d.nodeRoots({7, 3, 2, 4, 4}, roots).empty() && roots == std::vector<int>({2, 4, 7}), "tree order and ancestor dedup");
        check(!d.nodeRoots({2, 99}, roots).empty() && roots.empty(), "invalid member rejects batch");
        std::vector<NodeSnapshot> snapshots;
        check(d.copyNodes({7, 2, 3}, snapshots).empty() && snapshots.size() == 2 && snapshots[0].nodeName == "A", "batch snapshots");
        for (const auto& snapshot : snapshots) check(validateNodeSnapshot(snapshot).empty(), "valid snapshots");
        const auto rev = d.revision;
        auto moved = d.moveNodes({7, 2, 3}, 5, NodeMovePlacement::Before);
        check(moved.error.empty() && moved.changed && childIds(d.doc.arr, 1) == std::vector<int>({4, 2, 7, 5, 6}), "batch before order");
        check(d.revision == rev + 1 && notifications == 1, "one commit and notification");
        check(d.undo() && d.doc.arr == original && !d.canUndo(), "one undo restores entire batch");
        check(d.redo() && childIds(d.doc.arr, 1) == std::vector<int>({4, 2, 7, 5, 6}), "redo batch");
        check(d.undo(), "reset");
        const auto beforeNoop = d.revision;
        check(!d.moveNodes({2, 4}, 5, NodeMovePlacement::Before).changed && d.revision == beforeNoop && d.canRedo(), "no-op keeps redo");
        for (const auto& ids : std::vector<std::vector<int>>{{1, 4}, {2, 999}}) {
            check(!d.removeNodes(ids).error.empty() && !d.duplicateNodes(ids).error.empty(), "invalid deletion and duplication rejected");
            check(!d.moveNodes(ids, 5, NodeMovePlacement::AsChild).error.empty() && d.doc.arr == original, "invalid movement atomic");
        }
        for (auto placement : {NodeMovePlacement::Before, NodeMovePlacement::After, NodeMovePlacement::AsChild})
            check(!d.moveNodes({2, 4}, 3, placement).error.empty() && d.doc.arr == original, "descendant target rejected");
        check(d.moveNodes({7, 4}, 2, NodeMovePlacement::AsChild).changed &&
            childIds(d.doc.arr, 2) == std::vector<int>({3, 4, 7}), "append cross-parent batch");
        check(d.doc.arr[4]["_trs"] == original[4]["_trs"] && d.undo(), "local transform preserved");
        check(d.stepNodes({4, 5, 7}, -1).changed && childIds(d.doc.arr, 1) == std::vector<int>({4, 5, 2, 7, 6}), "up moves blocks one unselected sibling");
        check(d.undo(), "reset up");
        check(d.stepNodes({2, 4, 6}, 1).changed && childIds(d.doc.arr, 1) == std::vector<int>({5, 2, 4, 7, 6}), "down moves blocks");
        check(d.undo(), "reset down");
        check(!d.canStepNodes({2, 4, 5, 6, 7}, 1) && !d.stepNodes({2, 4, 5, 6, 7}, 1).changed, "all selected boundary no-op");
        check(d.stepNodes({3, 4}, -1).changed && childIds(d.doc.arr, 1) == std::vector<int>({4, 2, 5, 6, 7}) &&
            childIds(d.doc.arr, 2) == std::vector<int>({3}), "different parents step independently");
        check(d.undo(), "reset cross parent step");
        const auto duplicated = d.duplicateNodes({4, 3, 2});
        check(duplicated.error.empty() && duplicated.roots.size() == 2, "duplicate normalized roots");
        check(childIds(d.doc.arr, 1) == std::vector<int>({2, duplicated.roots[0], 4, duplicated.roots[1], 5, 6, 7}), "duplicates follow each source");
        check(d.undo() && d.doc.arr == original, "duplicate atomic undo");
        const auto removed = d.removeNodes({4, 2, 3});
        check(removed.error.empty() && removed.nodes == std::set<int>({2, 3, 4}), "delete each subtree once");
        check(childIds(d.doc.arr, 1) == std::vector<int>({5, 6, 7}) && bytes(file) == source, "delete stays in memory");
        check(d.undo() && d.doc.arr == original && d.redo(), "delete undo redo");
        check(d.save().empty(), "save batch");
        EditDocument reloaded; check(reloaded.load(file).empty() && reloaded.doc.arr == compact(d.doc.arr), "reload batch with compact IDs");
        check(d.undo(), "restore nodes");
        check(d.copyNodes({1, 3}, snapshots).empty() && snapshots.size() == 1, "root copy allowed");
        check(d.copyNodes({7, 2}, snapshots).empty(), "capture clipboard batch");

        const auto history = out / "history.json", bridge = out / "bridge";
        fs::remove(history); fs::create_directories(bridge);
        SetEnvironmentVariableW(L"PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR", fs::absolute(bridge).c_str());
        fs::remove(u8path(pr::bridgePayloadPath()));
        NodeClipboard a; a.setPath(history.u8string());
        check(a.store(snapshots.front()).empty(), "single clipboard remains supported");
        check(fs::exists(u8path(pr::bridgePayloadPath())), "single bridge exists");
        check(a.storeBatch(snapshots).empty() && !a.latest() && a.latestBatch().size() == 2, "batch persisted");
        check(!fs::exists(u8path(pr::bridgePayloadPath())), "multi copy removes stale single bridge");
        NodeClipboard b; b.setPath(history.u8string());
        check(b.refresh().empty() && b.latestBatch()[0].nodeName == "A" && b.latestBatch()[1].nodeName == "E", "second reader sees ordered batch");
        auto pasted = d.pasteNodes(1, b.latestBatch());
        check(pasted.error.empty() && pasted.roots.size() == 2 && d.undo(), "paste batch one undo");
        check(b.clear().empty() && a.refresh().empty() && a.entries().empty() && a.latestBatch().size() == 2, "clear preserves latest batch");
        auto bad = snapshots; bad[1].objects = nullptr;
        const auto historyBefore = bytes(history);
        check(!a.storeBatch(bad).empty() && bytes(history) == historyBefore, "invalid batch keeps history");
        check(a.store(snapshots.front()).empty(), "replace batch with single");
        auto legacy = ordered_json::parse(bytes(history)); legacy.erase("latestBatch");
        check(writeFileBin(history, legacy.dump(), error) && b.refresh().empty() && b.latestBatch().size() == 1, "read legacy single history");
        std::printf("node multiselect: %d checks passed\n", checks);
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}
