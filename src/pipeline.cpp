// pipeline.cpp — 布局准备管线（对应 core.prepare_prefab_layout）
#include "pipeline.h"
#include "asset_index.h"
#include "json_util.h"
#include "layout_trace.h"
#include "layout_world.h"
#include "prof.h"
#include "progress_bar.h"
#include "runtime_visibility.h"
#include "text_prepare.h"

namespace pr {

namespace {

class ScopedPreviewLayoutVisibility {
public:
    ScopedPreviewLayoutVisibility(PrefabTree& tree, const PipelineOptions& options) {
        if (options.hiddenPreviewNodes.empty() && options.forcedVisiblePreviewNodes.empty()) return;
        // 在修改前完成分配，确保构造失败也不会留下部分覆盖。
        original_.reserve(tree.byIdx.size());
        for (const auto& entry : tree.byIdx) {
            Node* node = entry.second;
            if (!node) continue;
            const bool hidden = options.hiddenPreviewNodes.count(entry.first) != 0;
            const bool forced = options.forcedVisiblePreviewNodes.count(entry.first) != 0;
            if (!hidden && !forced) continue;
            original_.emplace_back(node, node->active);
            node->active = !hidden;
        }
    }

    ~ScopedPreviewLayoutVisibility() {
        for (const auto& entry : original_) entry.first->active = entry.second;
    }

    ScopedPreviewLayoutVisibility(const ScopedPreviewLayoutVisibility&) = delete;
    ScopedPreviewLayoutVisibility& operator=(const ScopedPreviewLayoutVisibility&) = delete;

private:
    std::vector<std::pair<Node*, bool>> original_;
};

} // namespace

// core.prepare_sprite_sizes：TRIMMED/RAW 模式下用 SpriteFrame 尺寸覆盖节点尺寸
void prepareSpriteSizesForTree(Node* root, const AssetIndex& index) {
    for (Node* child : root->children) prepareSpriteSizesForTree(child, index);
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

void preparePrefabLayout(PrefabTree& tree, const std::string& prefabPath,
                         const PipelineOptions& opt) {
    Node* root = tree.root;
    if (root == nullptr) return;

    // 复现 cc.ToggleObject 的显隐语义（脚本运行时行为），必须在任何尺寸/布局计算
    // 之前，覆盖后的 active 才能参与 SpriteFrame 尺寸、Layout 子项过滤与渲染可见性。
    if (opt.runtimeVisibility) applyRuntimeVisibilityOverrides(tree);
    const ScopedPreviewLayoutVisibility previewVisibility(tree, opt);

    const std::shared_ptr<const AssetIndex> indexRef = AssetIndex::forPrefab(prefabPath);
    const AssetIndex& index = *indexRef;
    applyPreviewFontOverride(root, index, opt.previewFont);
    TextRefresh refresh;
    refresh.diagnostics = opt.diagnostics;
    refresh.atlas = opt.textureDependencies;

    {
        ProfScope _p("layout.spriteSizes");
        prepareSpriteSizesForTree(root, index);
    }
    {
        ProfScope _p("layout.textLayout(pre)");
        prepareTextLayout(root, index, refresh);
    }
    std::function<void(Node*)> textMeasure = [&](Node* node) {
        prepareTextLayout(node, index, refresh);
    };

    // 诊断开关（不改默认行为）：置 PIPELINE_CENTER_BOUNDS=1 可用 CLI 复现 GUI 预览的
    // 「内容包围盒居中」口径，便于对照两种摆放的差异。
    bool centerByBounds = opt.centerContentByBounds;
    if (const char* env = std::getenv("PIPELINE_CENTER_BOUNDS")) {
        if (env[0] == '1') centerByBounds = true;
    }
    {
        ProfScope _p("layout.computeLayout");
        computeLayout(root, opt.canvasW, opt.canvasH, opt.cocosCanvas, textMeasure, centerByBounds,
                      opt.previewPlacement);
    }

    if (opt.cocosCanvas) {
        ProfScope _p("layout.post(cocosCanvas)");
        // 参考导出器在 Widget/Layout 之后重新应用 SpriteFrame 与自动尺寸
        prepareSpriteSizesForTree(root, index);
        refreshAutoLabelSizes(root, index, refresh);
        refreshWorldBounds(root);
    }

    // cc.ProgressBar 的进度几何：Creator 在反序列化与改 progress 时就地把 barSprite 的
    // 尺寸/锚点/位置改掉，因此必须晚于 SpriteFrame 尺寸与 Layout/Widget 才和 Creator 观感一致。
    applyProgressBarLayout(root);
    refreshWorldBounds(root);
}

} // namespace pr
