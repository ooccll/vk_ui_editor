#pragma once
#include "prefab_edit.h"
#include "prefab_tree.h"
#include "layout_trace.h"
#include "reference_scene.h"

namespace prefab_ai {
struct StaticLayoutSources {
    bool captured=false;
    std::string documentId;
    uint64_t revision=0,frameSerial=0,resourceGeneration=0;
    pr::LayoutTrace trace;
    std::map<int,std::vector<size_t>> writesByNode;
    std::map<int,ordered_json> declared,effective;
    ordered_json animation=ordered_json::array();
};
void captureLayoutDeclarations(StaticLayoutSources& out,const pr::PrefabTree& tree,const inspector::EditDocument& doc);
void captureStaticLayoutResult(StaticLayoutSources& out,const pr::PrefabTree& tree);
ordered_json describeLayoutSources(const StaticLayoutSources& capture,const inspector::EditDocument& doc,
    const reference::Scene& references,const pr::PrefabTree& preview,int id,double canvasHeight);
}
