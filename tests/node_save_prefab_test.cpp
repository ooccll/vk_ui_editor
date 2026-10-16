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
}

int main() {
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
        std::printf("node save prefab: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, error.what());
        return 1;
    }
}
