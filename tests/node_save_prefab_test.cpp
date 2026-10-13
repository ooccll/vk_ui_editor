#include "prefab_edit.h"
#include "prefab_tree.h"
#include <cstdio>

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
        check(!document.saveNodeAsPrefab(-1, path, true).empty(), "reject invalid node");
        std::printf("node save prefab: %d checks passed\n", checks);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, error.what());
        return 1;
    }
}
