// commands_fontinfo.cpp — fontinfo 子命令：文本组件的字体信息
// （对应 slice_exporter._collect_font_info；用于 manifest 文本字段的前置对拍）
#include "asset_index.h"
#include "json_util.h"
#include "render_cli.h"
#include "slice_text_info.h"

#include <functional>

int cmdFontInfo(const Args& a) {
    if (a.pos.empty()) {
        printErr("用法: prefab_render fontinfo <prefab> [--out 结果.json] [--pretty]");
        return 2;
    }
    const std::string prefabPath = a.pos[0];
    pr::PrefabTree tree;
    std::string err;
    if (!pr::loadPrefabTree(u8path(prefabPath), tree, err)) {
        printErr(err);
        return 1;
    }
    const std::shared_ptr<const pr::AssetIndex> indexRef =
        pr::AssetIndex::forPrefab(prefabPath);
    const pr::AssetIndex& index = *indexRef;

    ordered_json fonts = ordered_json::array();
    std::function<void(pr::Node*)> walk = [&](pr::Node* node) {
        if (node == nullptr) return;
        pr::Comp* label = node->getEnabledComponent("cc.Label");
        if (label != nullptr) {
            ordered_json e = ordered_json::object();
            e["node_index"] = node->idx;
            e["node_name"] = node->name;
            e["component"] = "cc.Label";
            e["font"] = pr::collectFontInfo(label->json(), index);
            fonts.push_back(std::move(e));
        }
        pr::Comp* rich = node->getComponent("cc.RichText");
        if (rich != nullptr) {
            ordered_json e = ordered_json::object();
            e["node_index"] = node->idx;
            e["node_name"] = node->name;
            e["component"] = "cc.RichText";
            e["font"] = pr::collectFontInfo(rich->json(), index);
            fonts.push_back(std::move(e));
        }
        for (pr::Node* child : node->children) walk(child);
    };
    walk(tree.root);

    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["prefab"] = prefabPath;
    out["count"] = fonts.size();
    out["fonts"] = std::move(fonts);

    const std::string outPath = a.optPresent("out") ? a.get("out") : "";
    if (outPath.empty()) {
        printJson(out, a.has("pretty"));
    } else {
        std::string werr;
        if (!writeFileBin(u8path(outPath), out.dump(a.has("pretty") ? 2 : -1), werr)) {
            printErr(werr);
            return 1;
        }
        ordered_json ack = ordered_json::object();
        ack["ok"] = true;
        ack["output"] = outPath;
        ack["count"] = out["count"];
        printJson(ack, a.has("pretty"));
    }
    return 0;
}