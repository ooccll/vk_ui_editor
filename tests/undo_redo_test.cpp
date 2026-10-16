#include "prefab_edit.h"
#include "prefab_tree.h"
#include "cocos_clipboard.h"
#include <cstdio>
#include <functional>
#include <stdexcept>

using namespace inspector;
namespace {
int checks = 0;
const fs::path output = u8path("tests/out/undo_redo");
void check(bool ok, const std::string& message) {
    ++checks;
    if (!ok) throw std::runtime_error(message);
}
ordered_json fixture() {
    auto root = nodeTemplate("Root", -1, 5); root["_parent"] = nullptr;
    root["_children"] = ordered_json::array({mkRef(6), mkRef(8)});
    root["_components"] = ordered_json::array({mkRef(2), mkRef(3), mkRef(4)});
    std::string error;
    auto label = componentTemplate("cc.Label", 1, error);
    label["_string"] = "Original"; label["_N$string"] = "Original";
    label["unknownData"] = {{"self", mkRef(2)}, {"owner", mkRef(1)}, {"external", mkRef(6)}};
    return ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(1)}}, root, label,
        componentTemplate("cc.Widget", 1, error),
        ordered_json{{"__type__", "cc.LuaBind"}, {"node", mkRef(1)}, {"_enabled", true},
            {"variables", ordered_json::array({mkRef(10)})}, {"variablesTable", ordered_json::array()}},
        prefabInfoTemplate(1, "root"), nodeTemplate("Child", 1, 7), prefabInfoTemplate(1, "child"),
        nodeTemplate("Other", 1, 9), prefabInfoTemplate(1, "other"),
        ordered_json{{"__type__", "cc.LuaVariable"}, {"_node", mkRef(6)}, {"name", "Existing"}, {"type", 0}}});
}
EditDocument document(const char* name) {
    const auto path = output / u8path(name);
    std::string error;
    check(writeFileBin(path, dumpPrefab(fixture()), error), error);
    EditDocument d;
    check(d.load(path).empty(), "load isolated document");
    return d;
}
std::vector<uint64_t> tokens(const EditDocument& d) {
    std::vector<uint64_t> result;
    for (int id = 0; id < int(d.doc.arr.size()); ++id) result.push_back(d.objectToken(id));
    return result;
}
void graph(const EditDocument& d) {
    std::string error; pr::PrefabTree tree;
    check(validateNodeGraph(d.doc.arr, error), error);
    check(pr::parsePrefabTreeData(d.doc.arr, tree, error), error);
}
void roundTrip(EditDocument& d, const std::function<void()>& edit) {
    const auto before = d.doc.arr, beforeSaved = d.saved;
    const auto beforeTokens = tokens(d);
    const auto bytes = d.sourceBytes;
    edit();
    const auto after = d.doc.arr;
    const auto afterTokens = tokens(d);
    check(before != after && d.canUndo() && !d.canRedo(), "edit records one undo step");
    graph(d); d.clearDirty();
    const auto revision = d.revision;
    check(d.undo() && d.doc.arr == before && tokens(d) == beforeTokens, "undo restores complete state and identities");
    check(!d.canUndo() && d.canRedo() && d.revision > revision && d.dirtyAll, "atomic undo and preview invalidation");
    graph(d);
    check(d.saved == beforeSaved && d.sourceBytes == bytes, "undo preserves disk baseline");
    check(d.redo() && d.doc.arr == after && tokens(d) == afterTokens, "redo restores complete state and identities");
    check(d.canUndo() && !d.canRedo() && d.revision > revision + 1, "atomic redo and monotonic revision");
    graph(d);
}
}

int main() {
    try {
        fs::create_directories(output);
        auto d = document("continuous.prefab");
        const auto original = d.doc.arr;
        const auto revision = d.revision;
        check(!d.canUndo() && !d.canRedo() && !d.undo() && !d.redo() && d.revision == revision, "empty history does nothing");
        check(d.set(2, "/_string", "First").empty() && d.set(1, "/_opacity", 128).empty(), "two successful edits");
        check(d.undo() && d.doc.arr[1]["_opacity"] == 255 && d.doc.arr[2]["_string"] == "First", "undo latest edit first");
        check(d.undo() && d.doc.arr == original && !d.dirty() && !d.canUndo(), "undo to clean baseline");
        check(d.redo() && d.doc.arr[2]["_N$string"] == "First" && d.doc.arr[1]["_opacity"] == 255, "redo synchronized aliases");
        check(d.redo() && d.doc.arr[1]["_opacity"] == 128 && !d.canRedo(), "redo latest state");
        check(d.undo(), "prepare redo branch");
        check(!d.set(1, "/_opacity", 999).empty() && d.set(2, "/_string", "First").empty() && d.canRedo(), "invalid and no-op edits preserve redo");
        check(d.set(2, "/_string", "Branch").empty() && !d.canRedo(), "new edit clears redo branch");

        auto live = document("live_text.prefab");
        uint64_t session = 0;
        int liveNotifications = 0;
        live.onEdited = [&](const EditDocument&) { ++liveNotifications; };
        const auto liveBefore = live.doc.arr;
        auto liveRevision = live.revision;
        for (const auto* text : {"A", "AB", "ABC"}) {
            check(live.setTextDuringEdit(2, "/_string", text, session).empty(), "live text accepts input");
            check(live.doc.arr[2]["_N$string"] == text && live.revision > liveRevision && live.dirty(),
                  "each input updates aliases, dirty state and revision");
            check(live.canUndo() && !live.historyBusy(), "live text does not hold the document busy across frames");
            liveRevision = live.revision;
        }
        check(liveNotifications == 3, "every live update notifies preview observers");
        check(live.undo() && live.doc.arr == liveBefore && !live.canUndo(), "continuous input is one undo");
        check(live.redo() && live.doc.arr[2]["_string"] == "ABC", "redo restores final input");
        session = 0;
        check(live.setTextDuringEdit(2, "/_N$string", "New session", session).empty(), "alias input in a new session");
        check(live.undo() && live.doc.arr[2]["_string"] == "ABC", "new session has its own undo step");
        check(live.setTextDuringEdit(2, "/_string", "After undo", session).empty(), "typing after undo starts a new branch");
        check(live.undo() && live.doc.arr[2]["_string"] == "ABC", "undo cannot merge across history restore");
        live.discard(); session = 0;
        check(live.setTextDuringEdit(2, "/_string", "Temporary", session).empty() &&
              live.setTextDuringEdit(2, "/_string", "Original", session).empty(), "restore original within live session");
        check(!live.canUndo() && !live.dirty(), "net-zero live session leaves no undo entry");
        check(live.setTextDuringEdit(2, "/_string", "Before other edit", session).empty(), "resume after net-zero input");
        check(live.set(1, "/_opacity", 128).empty(), "unrelated edit between input frames");
        check(live.setTextDuringEdit(2, "/_string", "After other edit", session).empty(), "resume after unrelated edit");
        check(live.undo() && live.doc.arr[2]["_string"] == "Before other edit" && live.doc.arr[1]["_opacity"] == 128,
              "live group never absorbs unrelated changes");
        check(live.undo() && live.doc.arr[1]["_opacity"] == 255, "unrelated change has its own history");
        live.discard(); session = 0;
        check(live.setTextDuringEdit(2, "/_string", "Saved", session).empty() && live.save().empty(), "save live text");
        check(live.setTextDuringEdit(2, "/_string", "After save", session).empty() && live.undo() && !live.dirty(),
              "save splits the live session even while input stays active");
        check(!live.setTextDuringEdit(1, "/_name", "Rejected", session).empty(), "live API only edits visible text components");

        auto property = document("property.prefab");
        roundTrip(property, [&] { check(property.set(1, "/@rotation/z", 90).empty(), "edit rotation and quaternion"); });
        auto offset = document("offset.prefab");
        roundTrip(offset, [&] { check(offset.setWidgetOffset(3, "left", "25%").empty(), "edit margin value and unit"); });
        auto active = document("active.prefab");
        check(active.set(6, "/_active", false).empty(), "edit persisted active flag");
        active.activeChanges.clear();
        check(active.undo() && active.activeChanges.count(6), "undo active flag broadcasts visibility change");
        active.activeChanges.clear();
        check(active.redo() && active.activeChanges.count(6), "redo active flag broadcasts visibility change");
        auto array = document("array.prefab");
        roundTrip(array, [&] { check(array.resizeArray(4, "/variables", -1, "cc.LuaVariable").empty(), "append Lua value object"); });
        auto removeArray = document("remove_array.prefab");
        roundTrip(removeArray, [&] { check(removeArray.resizeArray(4, "/variables", 0, "cc.LuaVariable").empty(), "remove array item"); });
        auto component = document("component.prefab");
        roundTrip(component, [&] { check(component.addComponent(6, "cc.LabelOutline").empty(), "add component with dependency"); });
        auto removedComponent = document("remove_component.prefab");
        roundTrip(removedComponent, [&] { check(removedComponent.removeComponent(1, 2).error.empty(), "remove component"); });
        check(removedComponent.undo() && removedComponent.removedObjects.count(2) == 0, "restored component has no stale removal notification");
        auto pastedComponents = document("paste_components.prefab");
        ComponentSnapshot label, widget;
        check(pastedComponents.copyComponent(1, 2, label).empty() && pastedComponents.copyComponent(1, 3, widget).empty(), "copy two component snapshots");
        label.entryId = 1; widget.entryId = 2;
        roundTrip(pastedComponents, [&] { check(pastedComponents.pasteComponents(6, {label, widget}).error.empty(), "paste component batch"); });
        auto overwritten = document("overwrite_component.prefab");
        check(overwritten.set(2, "/_string", "Copied").empty() && overwritten.copyComponent(1, 2, label).empty(), "copy newer component");
        overwritten.discard();
        roundTrip(overwritten, [&] { check(overwritten.pasteComponents(1, {label}).error.empty(), "overwrite existing component"); });
        auto pastedNodes = document("paste_nodes.prefab");
        NodeSnapshot child, root;
        check(pastedNodes.copyNode(6, child).empty() && pastedNodes.copyNode(1, root).empty(), "copy node snapshots");
        roundTrip(pastedNodes, [&] { check(pastedNodes.pasteNodes(6, {child, root}).error.empty(), "paste node batch"); });
        check(pastedNodes.undo(), "prepare failed batch with redo");
        auto broken = child; broken.objects[0]["_children"] = ordered_json::array({mkRef(9999)});
        check(!pastedNodes.pasteNodes(1, {child, broken}).error.empty() && pastedNodes.canRedo() && !pastedNodes.canUndo(), "failed batch does not record or clear redo");
        auto removedNode = document("remove_node.prefab");
        roundTrip(removedNode, [&] { check(removedNode.removeNode(6).error.empty(), "remove node and clear external references"); });

        auto grouped = document("grouped.prefab");
        int notifications = 0;
        grouped.onEdited = [&](const EditDocument&) { ++notifications; };
        roundTrip(grouped, [&] {
            EditDocument::HistoryTransaction transaction(grouped);
            check(grouped.set(2, "/_string", "Grouped").empty(), "first grouped edit");
            {
                EditDocument::HistoryTransaction nested(grouped);
                check(grouped.resizeArray(4, "/variablesTable", -1, "cc.LuaVariableTable").empty(), "nested grouped array edit");
                const int table = refId(grouped.doc.arr[4]["variablesTable"][0]);
                check(grouped.resizeArray(table, "/luaVariableTable", -1, "cc.LuaVariable").empty(), "nested value object edit");
            }
            check(!grouped.canUndo() && notifications == 0, "transaction does not expose intermediate history or notify");
        });
        check(notifications == 3, "one notification each for grouped edit, undo and redo");
        check(grouped.undo(), "prepare no-op transaction");
        {
            EditDocument::HistoryTransaction transaction(grouped);
            check(grouped.set(1, "/_opacity", 100).empty() && grouped.set(1, "/_opacity", 255).empty(), "change and restore within transaction");
        }
        check(!grouped.canUndo() && grouped.canRedo() && notifications == 4, "net-zero transaction preserves redo and sends no notification");

        auto moved = document("position_move.prefab");
        const auto moveBefore = moved.doc.arr;
        auto moveTrs = moved.doc.arr[1]["_trs"];
        moveTrs["array"][0] = 25.5;
        {
            EditDocument::HistoryTransaction drag(moved);
            check(moved.setPositionMove(1, moveTrs, 3, {{"_left", 25.5}}).empty(), "position and widget move atomically");
            moveTrs["array"][1] = -12.25;
            check(moved.setPositionMove(1, moveTrs, 3, {{"_left", 25.5}, {"_top", 12.25}}).empty(), "subsequent drag frame");
        }
        const auto moveAfter = moved.doc.arr;
        check(moved.undo() && moved.doc.arr == moveBefore && !moved.canUndo(), "whole drag is one undo");
        check(moved.redo() && moved.doc.arr == moveAfter, "whole drag is one redo");
        auto badTrs = moveTrs; badTrs["array"][0] = std::numeric_limits<double>::infinity();
        check(!moved.setPositionMove(1, badTrs, 3, {{"_left", 999}}).empty() && moved.doc.arr == moveAfter,
              "nonfinite position leaves both objects intact");
        check(!moved.setPositionMove(1, moveTrs, 3, {{"_top", std::numeric_limits<double>::quiet_NaN()}}).empty()
              && moved.doc.arr == moveAfter, "nonfinite widget margin leaves both objects intact");
        check(!moved.setPositionMove(1, moveTrs, 3, {{"_enabled", 0}}).empty() && moved.doc.arr == moveAfter,
              "move cannot alter unrelated widget fields");
        check(moved.setPositionMove(1, moveTrs, 3, {{"_top", nullptr}}).empty() && !moved.doc.arr[3].contains("_top"),
              "restore an originally missing margin exactly");

        auto saved = document("saved.prefab");
        const auto baseline = saved.doc.arr;
        check(saved.resizeArray(4, "/variables", -1, "cc.LuaVariable").empty() && saved.save().empty(), "save appended value object");
        const auto diskState = saved.doc.arr, diskBaseline = saved.saved;
        const auto diskBytes = saved.sourceBytes;
        check(saved.canUndo() && saved.undo() && saved.dirty() && saved.doc.arr == baseline, "save retains undo including shorter states");
        check(saved.redo() && saved.doc.arr == diskState && !saved.dirty(), "redo to saved state restores exact trailing records");
        check(saved.undo() && saved.save().empty() && saved.redo() && saved.doc.arr == diskState && saved.dirty(), "saving earlier state preserves redo and trailing records");
        check(saved.saved == baseline && saved.sourceBytes != diskBytes && diskBaseline == diskState, "history never overwrites the latest save baseline");
        saved.discard();
        check(!saved.canUndo() && !saved.canRedo() && !saved.dirty() && saved.doc.arr == baseline, "discard clears history");
        check(saved.set(2, "/_string", "Reload").empty() && saved.load(saved.doc.path).empty() && !saved.canUndo(), "reload clears history");
        auto limited = document("limit.prefab");
        for (int i = 1; i <= 105; ++i) check(limited.set(2, "/_string", std::to_string(i)).empty(), "append history entry");
        for (int i = 0; i < 100; ++i) check(limited.undo(), "undo retained history");
        check(!limited.undo() && limited.doc.arr[2]["_string"] == "5", "retain exactly the last 100 steps");
        for (int i = 0; i < 100; ++i) check(limited.redo(), "redo retained history");
        check(!limited.redo() && limited.doc.arr[2]["_string"] == "105", "redo remains bounded and complete");
        std::printf("undo/redo model: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, e.what()); return 1; }
}
