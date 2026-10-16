#include "reference_scene.h"
#include <cstdio>
using namespace inspector;
int main() {
    int checks = 0;
    auto check = [&](bool ok, const char* message) { ++checks; if (!ok) throw std::runtime_error(message); };
    try {
        const auto file = u8path("tests/out/reference_scene/unit.prefab");
        fs::create_directories(file.parent_path());
        auto root = nodeTemplate("Root", -1, 2); root["_parent"] = nullptr;
        root["_children"] = ordered_json::array({mkRef(3), mkRef(5), mkRef(7)});
        auto data = ordered_json::array({ordered_json{{"__type__","cc.Prefab"},{"data",mkRef(1)}}, root,
            prefabInfoTemplate(1,"root"), nodeTemplate("A",1,4), prefabInfoTemplate(1,"a"),
            nodeTemplate("B",1,6), prefabInfoTemplate(1,"b"), nodeTemplate("C",1,8), prefabInfoTemplate(1,"c")});
        std::string error;
        check(writeFileBin(file, dumpPrefab(data), error), "write fixture");
        EditDocument doc; check(doc.load(file).empty(), "load fixture");
        reference::Scene scene;
        auto add = [&](int id, int parent) {
            reference::Node node;
            node.id = id; node.parentId = parent; node.parentToken = scene.token(doc,parent);
            node.image = std::make_shared<pr::Image>();
            scene.nodes.emplace(id,std::move(node)); scene.reconcile(doc);
        };
        auto order = [&](std::vector<int> expected) { check(scene.children(doc,1)==expected,"mixed order"); };
        add(-2,1); add(-3,1); order({3,5,7,-2,-3});
        check(scene.step(doc,-2,-1),"step across ordinary"); order({3,5,-2,7,-3});
        scene.reconcile(doc); order({3,5,-2,7,-3});
        scene.step(doc,-2,1); order({3,5,7,-2,-3});
        scene.step(doc,-3,-1); order({3,5,7,-3,-2});
        scene.move(doc,-2,3,NodeMovePlacement::Before); order({-2,3,5,7,-3});
        check(!scene.step(doc,-2,-1),"first boundary");
        check(!scene.step(doc,-3,1),"last boundary");
        check(!scene.canMove(doc,-2,1,NodeMovePlacement::Before).empty(),"reject before root");
        add(-4,-2);
        check(!scene.canMove(doc,-2,-4,NodeMovePlacement::AsChild).empty(),"reject cycle");
        check(!scene.canMove(doc,-2,-2,NodeMovePlacement::After).empty(),"reject itself");
        check(scene.move(doc,-4,5,NodeMovePlacement::AsChild),"reparent");
        check(scene.nodes.at(-4).parentToken==doc.objectToken(5),"parent token");
        check(doc.doc.arr==data && !doc.dirty() && !doc.canUndo(),"temporary actions do not edit document");
        check(doc.moveNode(7,3,NodeMovePlacement::Before).error.empty(),"ordinary reorder");
        scene.reconcile(doc); order({-2,7,3,5,-3});
        std::weak_ptr<const pr::Image> retired = scene.nodes.at(-4).image;
        check(doc.removeNode(5).error.empty(),"delete parent");
        scene.reconcile(doc); check(!scene.nodes.count(-4),"remove orphan"); check(retired.expired(),"release image");
        check(doc.undo(),"undo ordinary deletion");
        scene.reconcile(doc); check(!scene.nodes.count(-4),"do not resurrect deleted temporary state");
        auto oldToken = doc.objectToken(1);
        check(doc.load(file).empty(),"reload");
        check(doc.objectToken(1)!=oldToken,"new object identity");
        scene.reconcile(doc); check(scene.nodes.empty() && scene.orders.empty(),"remove stale references on reload");
        std::printf("PASS %d reference scene checks\n",checks);
    } catch (const std::exception& e) { std::fprintf(stderr,"FAIL: %s\n",e.what()); return 1; }
}
