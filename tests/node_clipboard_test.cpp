#include "node_clipboard.h"
#include "cocos_clipboard.h"
#include "prefab_tree.h"
#include <cstdio>
#include <windows.h>

using namespace inspector;
namespace {
int checks = 0;
const fs::path output = u8path("tests/out/node_clipboard");
void check(bool condition, const std::string& message) {
    ++checks; if (!condition) throw std::runtime_error(message);
}
ordered_json fixture() {
    auto root = nodeTemplate("Root", -1, 5);
    root["_parent"] = nullptr; root["_children"] = ordered_json::array({mkRef(6), mkRef(8)});
    auto child = nodeTemplate("Child", 1, 7);
    child["_components"] = ordered_json::array({mkRef(2), mkRef(3), mkRef(4), mkRef(10)});
    child["_trs"]["array"][0] = 17; child["_id"] = "old-node";
    std::string error;
    auto label = componentTemplate("cc.Label", 6, error);
    label["_string"] = "Snapshot"; label["_id"] = "old-label";
    label["custom"] = {{"self", mkRef(2)}, {"owner", mkRef(6)}, {"external", mkRef(8)},
        {"peer", mkRef(4)}, {"asset", {{"__uuid__", "asset-uuid"}}}};
    auto widget = componentTemplate("cc.Widget", 6, error);
    ordered_json lua = {{"__type__", "custom.LuaBind"}, {"node", mkRef(6)}, {"variables", ordered_json::array({mkRef(10)})}};
    return ordered_json::array({ordered_json{{"__type__", "cc.Prefab"}, {"data", mkRef(1)}}, root, label, widget, lua,
        prefabInfoTemplate(1, "root"), child, prefabInfoTemplate(1, "child"),
        nodeTemplate("External", 1, 9), prefabInfoTemplate(1, "external"),
        ordered_json{{"__type__", "cc.LuaVariable"}, {"_node", mkRef(6)}, {"external", mkRef(8)}, {"name", "Owner"}}});
}
EditDocument document(const std::string& name) {
    std::string error; const auto path = output / u8path(name);
    check(writeFileBin(path, dumpPrefab(fixture()), error), error);
    EditDocument d; check(d.load(path).empty(), "load fixture"); return d;
}
NodeSnapshot copy(const EditDocument& document, int node) {
    NodeSnapshot out; check(document.copyNode(node, out).empty(), "copy snapshot"); return out;
}
void graph(const EditDocument& d) {
    std::string error; pr::PrefabTree tree;
    check(validateNodeGraph(d.doc.arr, error), error);
    check(pr::parsePrefabTreeData(d.doc.arr, tree, error), error);
}
std::string read(const fs::path& path) {
    std::string data, error; check(readFileBin(path, data, error), error); return data;
}
int checkLuaOwners(const ordered_json& objects, int root) {
    int count = 0;
    for (int node : collectSubtree(objects, root)) if (isNode(objects[node])) {
        for (int component : compIds(objects, node)) if (objects[component].value("__type__", "") == "cc.LuaVariable") {
            check(objects[component].at("_node") == mkRef(node), "attached LuaVariable points to its node");
            check(!objects[component].contains("node"), "LuaVariable serialization preserved");
            ++count;
        }
    }
    return count;
}
void checkPrefabCopy(const fs::path& path, const std::string& name) {
    // Exercise a real prefab through a disposable copy; never save over the source asset.
    const auto original = read(path);
    const auto copyPath = output / "real-prefab.prefab";
    std::string error;
    check(writeFileBin(copyPath, original, error), error);
    EditDocument source; check(source.load(copyPath).empty(), "load real prefab copy");
    int selected = -1;
    for (int id = 0; id < int(source.doc.arr.size()); ++id)
        if (isNode(source.doc.arr[id]) && source.doc.arr[id].value("_name", "") == name) {
            check(selected < 0, "real prefab node name is unique"); selected = id;
        }
    check(selected >= 0, "find real prefab node");
    const int expected = checkLuaOwners(source.doc.arr, selected);
    check(expected > 0, "real prefab contains attached LuaVariables");
    const auto snapshot = copy(source, selected);
    check(checkLuaOwners(snapshot.objects, 0) == expected && !source.dirty(), "real prefab copied without changes");
    auto destination = document("real-destination.prefab");
    const auto pasted = destination.pasteNodes(1, {snapshot});
    check(pasted.error.empty() && pasted.roots.size() == 1, "paste real prefab subtree");
    graph(destination);
    check(checkLuaOwners(destination.doc.arr, pasted.roots[0]) == expected, "real prefab pasted Lua owners");
    check(destination.save().empty(), "save real prefab paste");
    EditDocument loaded; check(loaded.load(destination.doc.path).empty(), "reload real prefab paste");
    check(loaded.doc.arr == destination.doc.arr && checkLuaOwners(loaded.doc.arr, pasted.roots[0]) == expected,
        "real prefab Lua owners survive reload");
    check(read(path) == original && read(copyPath) == original, "source prefab files unchanged");
    std::printf("real prefab copy: %d LuaVariables, %d checks passed\n", expected, checks);
}
}
int main(int argc, char** argv) {
    try {
        fs::create_directories(output);
        SetEnvironmentVariableW(L"PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR", fs::absolute(output / "bridge").c_str());
        if (argc == 4 && std::string(argv[1]) == "--prefab") {
            checkPrefabCopy(u8path(argv[2]), argv[3]); return 0;
        }
        if (argc == 4 && std::string(argv[1]) == "--worker") {
            NodeClipboard clipboard; clipboard.setPath(argv[2]);
            auto d = document(std::string("worker-") + argv[3] + ".prefab");
            for (int i = 0; i < 5; ++i) check(clipboard.store(copy(d, 6)).empty(), "worker store");
            return 0;
        }
        fs::remove(u8path(pr::bridgePayloadPath()));
        auto source = document("source.prefab"), destination = document("destination.prefab");
        auto child = copy(source, 6), root = copy(source, 1);
        check(checkLuaOwners(child.objects, 0) == 1, "copy attached LuaVariable");
        const int copiedVariable = refId(child.objects[0]["_components"][3]);
        auto bothFields = child;
        bothFields.objects[copiedVariable]["node"] = mkRef(0);
        bothFields.objects[copiedVariable]["_node"] = mkRef(copiedVariable);
        check(validateNodeSnapshot(bothFields).empty(), "node field takes precedence over _node");
        bothFields.objects[copiedVariable]["node"] = mkRef(copiedVariable);
        bothFields.objects[copiedVariable]["_node"] = mkRef(0);
        check(!validateNodeSnapshot(bothFields).empty(), "_node cannot hide incorrect node field");
        bothFields.objects[copiedVariable]["node"] = nullptr;
        check(!validateNodeSnapshot(bothFields).empty(), "_node cannot hide null node field");
        const int rootChild = refId(root.objects[0]["_children"][0]);
        const int rootVariable = refId(root.objects[rootChild]["_components"][3]);
        auto wrongOwner = root;
        wrongOwner.objects[rootVariable]["_node"] = mkRef(0);
        check(!validateNodeSnapshot(wrongOwner).empty(), "LuaVariable referencing another node rejected");
        auto missingOwner = child;
        missingOwner.objects[copiedVariable].erase("_node");
        check(!validateNodeSnapshot(missingOwner).empty(), "missing LuaVariable owner rejected");
        const int copiedLabel = refId(child.objects[0]["_components"][0]);
        check(!source.dirty() && child.objects[0]["_name"] == "Child", "copy does not change source");
        check(source.set(2, "/_string", "Edited").empty(), "edit source");
        check(child.objects[copiedLabel]["_string"] == "Snapshot", "independent snapshot");
        const auto original = destination.doc.arr;
        auto pasted = destination.pasteNodes(1, {child, root});
        check(pasted.error.empty() && pasted.roots.size() == 2, "batch paste"); graph(destination);
        check(childIds(destination.doc.arr, 1).size() == 4 && destination.dirty() && destination.dirtyAll, "append children and dirty flags");
        const int first = pasted.roots[0]; const auto components = compIds(destination.doc.arr, first);
        const auto& label = destination.doc.arr[components[0]];
        check(label["_string"] == "Snapshot" && destination.doc.arr[first]["_trs"]["array"][0] == 17, "values and transform preserved");
        check(label["custom"]["self"] == mkRef(components[0]) && label["custom"]["peer"] == mkRef(components[2]) &&
            label["custom"]["owner"] == mkRef(first), "internal references remapped");
        check(label["custom"]["external"].is_null() && label["custom"]["asset"]["__uuid__"] == "asset-uuid", "external nodes cleared and UUID retained");
        check(label["_id"] == "" && destination.doc.arr[first]["_id"] == "", "identities reset");
        const auto info = destination.doc.arr[refId(destination.doc.arr[first]["_prefab"])];
        check(info["root"] == mkRef(1) && info["asset"] == mkRef(0) && info["fileId"] != "child", "new target prefab metadata");
        const int variable = refId(destination.doc.arr[components[2]]["variables"][0]);
        check(variable != 10 && destination.doc.arr[variable]["_node"] == mkRef(first) && destination.doc.arr[variable]["external"].is_null(), "Lua data cloned");
        check(components[3] == variable && checkLuaOwners(destination.doc.arr, first) == 1,
            "attached and LuaBind references share the same cloned LuaVariable");
        const auto beforeInvalidOwner = destination.doc.arr;
        check(!destination.pasteNodes(1, {child, wrongOwner}).error.empty() && destination.doc.arr == beforeInvalidOwner,
            "invalid LuaVariable owner rejects entire paste batch");
        auto again = destination.pasteNodes(1, {child});
        check(again.error.empty() && again.roots[0] != first, "repeat paste independent"); graph(destination);
        check(destination.doc.arr[refId(destination.doc.arr[again.roots[0]]["_prefab"])]["fileId"] != info["fileId"], "unique file IDs");
        const auto beforeFailure = destination.doc.arr; const auto revision = destination.revision;
        auto broken = child; broken.objects[0]["_children"] = ordered_json::array({mkRef(9999)});
        check(!destination.pasteNodes(1, {child, broken}).error.empty() && destination.doc.arr == beforeFailure && destination.revision == revision, "invalid batch atomic");
        check(!destination.pasteNodes(9999, {child}).error.empty(), "invalid target rejected");
        auto cycle = child; cycle.objects[0]["_children"] = ordered_json::array({mkRef(0)});
        check(!validateNodeSnapshot(cycle).empty(), "cycle rejected");
        check(destination.save().empty(), "save pasted prefab");
        EditDocument loaded; check(loaded.load(destination.doc.path).empty() && loaded.doc.arr == destination.doc.arr, "reload saved paste");
        check(checkLuaOwners(loaded.doc.arr, first) == 1, "attached LuaVariable survives save and reload");
        check(destination.pasteNodes(1, {root}).error.empty(), "root repeat paste"); destination.discard();
        check(destination.doc.arr == loaded.doc.arr && !destination.dirty(), "discard paste");
        auto self = source.pasteNodes(6, {root}); check(self.error.empty(), "copy ancestor into descendant remains acyclic"); graph(source);

        const auto history = output / "history.json";
        fs::remove(history);
        NodeClipboard a, b; a.setPath(history.u8string()); b.setPath(history.u8string());
        check(a.refresh().empty() && a.entries().empty() && !a.latest(), "empty history");
        check(a.store(child).empty() && b.refresh().empty() && b.entries().size() == 1, "shared history");
        const auto stable = b.entries()[0].entryId;
        auto updated = child; updated.objects[copiedLabel]["_string"] = "Newest";
        check(b.store(root).empty() && a.store(updated).empty() && a.entries().size() == 2 && a.entries()[0].entryId == stable, "deduplicate and move first");
        check(a.entries()[0].objects[copiedLabel]["_string"] == "Newest", "replace snapshot");
        auto bridge = ordered_json::parse(read(u8path(pr::bridgePayloadPath())));
        check(bridge["version"] == 1 && bridge["source"] == "prefab_preview" && bridge["objects"] == updated.objects, "bridge envelope unchanged");
        fs::remove(u8path(pr::bridgePayloadPath()));
        NodeClipboard restarted; restarted.setPath(history.u8string());
        check(restarted.refresh().empty() && restarted.latest()->objects == updated.objects, "restart survives consumed bridge");
        check(b.clear().empty() && a.refresh().empty() && a.entries().empty() && a.latest()->objects == updated.objects, "clear shared history keeps latest");
        check(a.store(child).empty() && a.entries().size() == 1, "copy after clear");
        const auto bridgeBeforeClear = read(u8path(pr::bridgePayloadPath()));
        check(a.clear().empty() && read(u8path(pr::bridgePayloadPath())) == bridgeBeforeClear, "clear keeps editor payload");
        check(b.refresh().empty() && b.entries().empty(), "migration marker prevents reimport");
        const auto migratedFile = output / "migrated.json"; fs::remove(migratedFile);
        NodeClipboard migrated; migrated.setPath(migratedFile.u8string());
        check(migrated.refresh().empty() && migrated.entries().size() == 1 && migrated.latest()->objects == child.objects, "legacy latest migration");
        check(migrated.clear().empty() && migrated.refresh().empty() && migrated.entries().empty(), "legacy import only once");
        std::string error; check(writeFileBin(history, "{broken", error), "write corrupt history");
        check(!a.store(child).empty() && read(history) == "{broken", "corrupt history not overwritten");
        fs::remove(history);
        // Multiple actual processes race their read-modify-write transactions.
        check(a.refresh().empty(), "initialize concurrency store");
        wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::vector<PROCESS_INFORMATION> processes;
        for (int i = 0; i < 6; ++i) {
            std::wstring command = L"\"" + std::wstring(exe) + L"\" --worker \"" + history.wstring() + L"\" " + std::to_wstring(i);
            STARTUPINFOW startup{}; startup.cb = sizeof(startup); PROCESS_INFORMATION process{};
            check(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process), "start history worker");
            processes.push_back(process);
        }
        for (auto& process : processes) {
            check(WaitForSingleObject(process.hProcess, 30000) == WAIT_OBJECT_0, "worker finishes");
            DWORD code = 1; GetExitCodeProcess(process.hProcess, &code); check(code == 0, "worker succeeds");
            CloseHandle(process.hThread); CloseHandle(process.hProcess);
        }
        check(a.refresh().empty() && a.entries().size() == 7, "concurrent writers lose no entries including migrated latest");
        bridge = ordered_json::parse(read(u8path(pr::bridgePayloadPath())));
        check(bridge["prefabPath"] == a.latest()->sourcePath && bridge["objects"] == a.latest()->objects, "concurrent latest agrees with bridge");
        std::printf("node clipboard: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}
