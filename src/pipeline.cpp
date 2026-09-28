// pipeline.cpp — 布局准备管线（对应 core.prepare_prefab_layout）
#include "pipeline.h"
#include "asset_index.h"
#include "json_util.h"
#include "layout_trace.h"
#include "layout_world.h"
#include "text_prepare.h"

namespace pr {

namespace {

// core.prepare_sprite_sizes：TRIMMED/RAW 模式下用 SpriteFrame 尺寸覆盖节点尺寸
void prepareSpriteSizes(Node* root, const AssetIndex& index) {
    for (Node* child : root->children) prepareSpriteSizes(child, index);
    Comp* sprite = root->sprite();
    if (sprite == nullptr) return;
    const ordered_json& data = sprite->json();
    const int mode = intOr(member(data, "_sizeMode"), 0);
    if (mode != 1 && mode != 2) return;
    const ordered_json& ref = member(data, "_spriteFrame");
    const std::string uuid = ref.is_object() ? strOr(member(ref, "__uuid__"), "") : "";
    if (uuid.empty()) return;
    const SpriteMeta* info = index.resolveSpriteFrame(uuid);
    if (info == nullptr) return;
    if (mode == 1) {
        traceLayoutWrite(root->idx, "width", "sprite-size", "cc.Sprite", sprite->sourceIndex,
                         "_sizeMode", root->width, info->width);
        traceLayoutWrite(root->idx, "height", "sprite-size", "cc.Sprite", sprite->sourceIndex,
                         "_sizeMode", root->height, info->height);
        root->width = info->width;
        root->height = info->height;
    } else {
        traceLayoutWrite(root->idx, "width", "sprite-size", "cc.Sprite", sprite->sourceIndex,
                         "_sizeMode", root->width, info->rawWidth);
        traceLayoutWrite(root->idx, "height", "sprite-size", "cc.Sprite", sprite->sourceIndex,
                         "_sizeMode", root->height, info->rawHeight);
        root->width = info->rawWidth;
        root->height = info->rawHeight;
    }
}

} // namespace

void preparePrefabLayout(PrefabTree& tree, const std::string& prefabPath,
                         const PipelineOptions& opt) {
    Node* root = tree.root;
    if (root == nullptr) return;

    const AssetIndex& index = AssetIndex::forPrefab(prefabPath);
    TextRefresh refresh;
    refresh.diagnostics = opt.diagnostics;

    prepareSpriteSizes(root, index);
    prepareTextLayout(root, index, refresh);
    std::function<void(Node*)> textMeasure = [&](Node* node) {
        prepareTextLayout(node, index, refresh);
    };

    computeLayout(root, opt.canvasW, opt.canvasH, opt.cocosCanvas, textMeasure);

    if (opt.cocosCanvas) {
        // 参考导出器在 Widget/Layout 之后重新应用 SpriteFrame 与自动尺寸
        prepareSpriteSizes(root, index);
        refreshAutoLabelSizes(root, index, refresh);
        refreshWorldBounds(root);
    }
}

} // namespace pr