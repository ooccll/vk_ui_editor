#include "prefab_edit.h"
#include "prefab_tree.h"
#include <cstdio>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
int checks = 0;
void check(bool ok, const std::string& message) {
    ++checks;
    if (!ok) throw std::runtime_error(message);
}

std::string readBytes(const fs::path& path) {
    std::string bytes, error;
    check(readFileBin(path, bytes, error), "read test file: " + error);
    return bytes;
}

ordered_json readObjects(const fs::path& path) {
    return ordered_json::parse(readBytes(path));
}

void checkSourceUnchanged(const inspector::EditDocument& before, const inspector::EditDocument& after) {
    check(after.doc.arr == before.doc.arr && after.saved == before.saved &&
        after.sourceBytes == before.sourceBytes && after.doc.path == before.doc.path &&
        after.identity() == before.identity() && after.isUntitled() == before.isUntitled(),
        "export preserves source data, save baseline, path and identity");
    check(after.dirty() == before.dirty() && after.modified == before.modified &&
        after.revision == before.revision && after.activeChanges == before.activeChanges &&
        after.removedObjects == before.removedObjects && after.dirtyNodeIds == before.dirtyNodeIds &&
        after.dirtyAll == before.dirtyAll && after.historyBusy() == before.historyBusy(),
        "export preserves revision, dirty state and change tracking");
    for (int id = 0; id < int(before.doc.arr.size()); ++id)
        check(after.objectToken(id) == before.objectToken(id), "export preserves object tokens");

    // Compare actual history contents on copies, including an existing redo branch.
    auto expected = before;
    auto actual = after;
    for (;;) {
        check(actual.canUndo() == expected.canUndo() && actual.canRedo() == expected.canRedo(),
            "export preserves undo and redo availability");
        if (!expected.canUndo()) break;
        check(expected.undo() && actual.undo() && actual.doc.arr == expected.doc.arr,
            "export preserves every undo entry");
    }
    for (;;) {
        check(actual.canRedo() == expected.canRedo(), "export preserves redo depth");
        if (!expected.canRedo()) break;
        check(expected.redo() && actual.redo() && actual.doc.arr == expected.doc.arr,
            "export preserves every redo entry");
    }
}

ordered_json rootFixture() {
    // Components and PrefabInfo deliberately precede root index 3. Full exports must
    // preserve this legal ordering, including objects outside the reachable subtree.
    auto root = nodeTemplate("Root", -1, 2);
    root["_parent"] = nullptr;
    root["_children"] = ordered_json::array({mkRef(4), mkRef(6)});
    root["_components"] = ordered_json::array({mkRef(1), mkRef(8)});
    return ordered_json::array({
        ordered_json{{"__type__", "cc.Prefab"}, {"_name", "Custom Asset"}, {"_objFlags", 7},
            {"_native", "custom.native"}, {"data", mkRef(3)}, {"optimizationPolicy", 2},
            {"asyncLoadAssets", true}, {"readonly", true},
            {"futureSetting", {{"enabled", true}, {"payload", ordered_json::array({"opaque", 42})}}}},
        ordered_json{{"__type__", "cc.Label"}, {"node", mkRef(3)}, {"_enabled", true},
            {"_string", "Root text"}, {"_N$string", "Root text"}},
        prefabInfoTemplate(3, "stable-root"), root,
        nodeTemplate("Removed", 3, 5), prefabInfoTemplate(3, "stable-removed"),
        nodeTemplate("Survivor", 3, 7), prefabInfoTemplate(3, "stable-survivor"),
        ordered_json{{"__type__", "cc.LuaBind"}, {"node", mkRef(3)},
            {"variables", ordered_json::array({mkRef(9)})}},
        ordered_json{{"__type__", "cc.LuaVariable"}, {"name", "Survivor"},
            {"_node", mkRef(6)}, {"payload", mkRef(10)}},
        ordered_json{{"__type__", "custom.Internal"}, {"self", mkRef(10)},
            {"label", mkRef(1)}, {"asset", {{"__uuid__", "external-asset-uuid"}}}},
        ordered_json{{"__type__", "custom.Unreferenced"}, {"futureValue", 17}}});
}

inspector::EditDocument loadFixture(const fs::path& path, const ordered_json& objects) {
    std::string error;
    check(writeFileBin(path, dumpPrefab(objects), error), "write fixture: " + error);
    inspector::EditDocument document;
    check(document.load(path).empty(), "load root fixture");
    return document;
}

void testFullRoot(const fs::path& output) {
    auto document = loadFixture(output / "root-source.prefab", rootFixture());
    const fs::path target = output / "root-export.prefab";
    const auto clean = document;
    check(document.saveNodeAsPrefab(3, target, true).empty(), "export unmodified full root");
    check(readObjects(target) == clean.doc.arr,
        "full root preserves all objects, order, references, fileIds and non-default/unknown header fields");
    checkSourceUnchanged(clean, document);

    check(document.set(3, "/_name", "First edit").empty(), "first root edit");
    check(document.set(3, "/_name", "Second edit").empty(), "second root edit");
    check(document.undo() && document.canUndo() && document.canRedo(), "create undo and redo branches");
    const auto before = document;
    check(document.saveNodeAsPrefab(3, target, true).empty(), "export unsaved full root");
    const auto firstBytes = readBytes(target);
    check(ordered_json::parse(firstBytes) == before.doc.arr, "export current in-memory root edits");
    check(document.saveNodeAsPrefab(3, target, true).empty() && readBytes(target) == firstBytes,
        "repeated root overwrite is byte-stable");
    check(!document.saveNodeAsPrefab(3, target, false).empty() && readBytes(target) == firstBytes,
        "root overwrite requires opt-in and preserves existing target on rejection");
    checkSourceUnchanged(before, document);
    check(readBytes(document.doc.path) == before.sourceBytes, "root export leaves source file unchanged");

    auto legacy = rootFixture();
    legacy[1].erase("_N$string");
    auto labelDocument = loadFixture(output / "legacy-source.prefab", legacy);
    const auto labelBefore = labelDocument;
    check(labelDocument.saveNodeAsPrefab(3, target, true).empty(), "root export accepts legacy Label");
    legacy[1]["_N$string"] = legacy[1]["_string"];
    check(readObjects(target) == legacy, "root export only adds required legacy Label string alias");
    checkSourceUnchanged(labelBefore, labelDocument);
}

void testRootCompaction(const fs::path& output) {
    auto document = loadFixture(output / "delete-source.prefab", rootFixture());
    check(document.removeNode(4).error.empty(), "delete branch before root export");
    check(document.doc.arr[4].is_null() && document.doc.arr[5].is_null(), "deletion leaves object holes");
    const auto before = document;
    const fs::path target = output / "compacted-root.prefab";
    check(document.saveNodeAsPrefab(3, target, true).empty(), "export root with deleted objects");
    const auto compacted = readObjects(target);
    // Explicit expected remapping, independent of the production compact helper.
    auto expected = ordered_json::array();
    for (int id : {0, 1, 2, 3, 6, 7, 8, 9, 10, 11}) expected.push_back(before.doc.arr[id]);
    expected[3]["_children"] = ordered_json::array({mkRef(4)});
    expected[3]["_components"] = ordered_json::array({mkRef(1), mkRef(6)});
    expected[4]["_prefab"] = mkRef(5);
    expected[6]["variables"] = ordered_json::array({mkRef(7)});
    expected[7]["_node"] = mkRef(4);
    expected[7]["payload"] = mkRef(8);
    expected[8]["self"] = mkRef(8);
    check(compacted == expected,
        "compact only deleted slots while preserving ordering, metadata and remapping all internal/Lua references");
    check(compacted[8]["asset"] == before.doc.arr[10]["asset"], "compaction preserves external asset UUID");
    std::string error;
    pr::PrefabTree tree;
    check(validateNodeGraph(compacted, error), "compacted graph: " + error);
    check(pr::parsePrefabTreeData(compacted, tree, error), "parse compacted prefab: " + error);
    checkSourceUnchanged(before, document);

    const auto targetBytes = readBytes(target);
    for (int invalidId : {4, int(document.doc.arr.size()) + 100}) {
        auto invalid = document;
        invalid.doc.arr[10]["nestedDangling"] = ordered_json::array({ordered_json{{"target", mkRef(invalidId)}}});
        const auto invalidBefore = invalid;
        check(!invalid.saveNodeAsPrefab(3, target, true).empty(), "reject deleted or out-of-range internal reference");
        check(readBytes(target) == targetBytes, "dangling reference rejection leaves target bytes intact");
        checkSourceUnchanged(invalidBefore, invalid);
    }
}

void testPanelBag(const fs::path& source, const fs::path& output) {
    inspector::EditDocument document;
    check(document.load(source).empty(), "load original PanelBag sample");
    const auto before = document;
    auto expected = document.doc.arr;
    int nodeCount = 0, infoCount = 0;
    for (auto& object : expected) {
        if (isNode(object)) ++nodeCount;
        if (object.is_object() && object.value("__type__", "") == "cc.PrefabInfo") ++infoCount;
        if (object.is_object() && object.value("__type__", "") == "cc.Label" &&
            !object.contains("_N$string") && object.contains("_string") && object["_string"].is_string())
            object["_N$string"] = object["_string"];
    }
    check(expected.size() == 639 && nodeCount == 176 && infoCount == 176, "original PanelBag sample counts");
    const fs::path target = output / "PanelBag-root.prefab";
    check(document.saveNodeAsPrefab(rootId(document.doc.arr), target, true).empty(), "export original PanelBag root");
    const auto exported = readObjects(target);
    check(exported == expected, "PanelBag preserves all 639 objects, header, order, references and 176 fileIds");
    const auto targetBytes = readBytes(target);
    check(document.saveNodeAsPrefab(rootId(document.doc.arr), target, true).empty() && readBytes(target) == targetBytes,
        "PanelBag repeated export is byte-stable");
    checkSourceUnchanged(before, document);
    check(readBytes(source) == before.sourceBytes, "PanelBag original file remains unchanged");
    std::printf("PanelBag sample: 639 objects, 176 nodes and 176 fileIds preserved\n");
}
}

int main(int argc, char** argv) {
    try {
        const fs::path output = u8path("tests/out/node_save_prefab");
        fs::create_directories(output);
        const fs::path path = output / u8path("子树.prefab");
        std::error_code cleanup; fs::remove(path, cleanup);

        inspector::EditDocument document;
        document.createEmpty();
        const auto child = document.createNode(1);
        check(child.error.empty(), "create child");
        const auto grandchild = document.createNode(child.nodeId);
        check(grandchild.error.empty(), "create grandchild");
        int label = -1;
        check(document.addComponent(child.nodeId, "cc.Label", &label).empty(), "add label");
        const auto before = document.doc.arr;
        const bool dirty = document.dirty();
        check(document.saveNodeAsPrefab(child.nodeId, path, true).empty(), "save node prefab");
        check(document.doc.arr == before && document.dirty() == dirty, "source document unchanged");

        inspector::EditDocument exported;
        check(exported.load(path).empty(), "load exported prefab");
        std::string error;
        check(validateNodeGraph(exported.doc.arr, error), error);
        pr::PrefabTree tree;
        check(pr::parsePrefabTreeData(exported.doc.arr, tree, error), error);
        check(rootId(exported.doc.arr) == 1 && exported.doc.arr[1]["_name"] == "New Node" &&
            exported.doc.arr[1]["_parent"].is_null(), "detached exported root");
        const auto children = childIds(exported.doc.arr, 1);
        check(children.size() == 1 && exported.doc.arr[children[0]]["_name"] == "New Node" &&
            parentNodeId(exported.doc.arr, children[0]) == 1, "exported child hierarchy");
        const auto components = compIds(exported.doc.arr, 1);
        check(components.size() == 1 && exported.doc.arr[components[0]]["__type__"] == "cc.Label" &&
            nodeOfComponent(exported.doc.arr, components[0]) == 1, "exported component reference");
        int prefabInfos = 0;
        for (const auto& object : exported.doc.arr) if (object.value("__type__", "") == "cc.PrefabInfo") {
            ++prefabInfos;
            check(object["root"] == mkRef(1) && object["asset"] == mkRef(0) && object["fileId"].is_string(),
                "fresh prefab info");
        }
        check(prefabInfos == 2, "prefab info per exported node");

#ifdef _WIN32
        const fs::path lockedPath = output / u8path("被占用.prefab");
        std::string writeError;
        check(writeFileBin(lockedPath, "original target", writeError), writeError);
        const HANDLE lock = CreateFileW(lockedPath.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(lock != INVALID_HANDLE_VALUE, "open locked target");
        const auto lockedError = document.saveNodeAsPrefab(child.nodeId, lockedPath, true);
        check(lockedError.find("目标文件正被其他程序占用") != std::string::npos,
              "locked target reports the sharing cause");
        std::string lockedBytes;
        check(readFileBin(lockedPath, lockedBytes, writeError) && lockedBytes == "original target",
              "locked target remains unchanged");
        CloseHandle(lock);
#endif
        check(!document.saveNodeAsPrefab(-1, path, true).empty(), "reject invalid node");
        testFullRoot(output);
        testRootCompaction(output);
        if (argc > 1) testPanelBag(u8path(argv[1]), output);
        std::printf("node save prefab: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, error.what());
        return 1;
    }
}
