#pragma once
// pipeline.h — 布局准备管线（对应参考实现的 core.prepare_prefab_layout）
#include "asset_index.h"
#include "diagnostics.h"
#include "dx_localization.h"
#include "dx_toggle.h"
#include "prefab_tree.h"
#include "font_resolve.h"
#include <set>

namespace pr {

class AtlasCache;
struct PreviewPlacement;
struct Bounds;
struct TextRefresh;

// 暂时应用预览显隐，让布局使用当前的可见节点，离开作用域后还原。
class ScopedPreviewLayoutVisibility {
public:
    ScopedPreviewLayoutVisibility(PrefabTree& tree, const std::set<int>& hiddenNodes,
                                  const std::set<int>& forcedVisibleNodes);
    ~ScopedPreviewLayoutVisibility();

    ScopedPreviewLayoutVisibility(const ScopedPreviewLayoutVisibility&) = delete;
    ScopedPreviewLayoutVisibility& operator=(const ScopedPreviewLayoutVisibility&) = delete;

private:
    std::vector<std::pair<Node*, bool>> original_;
};

struct PipelineOptions {
    double canvasW = 1600.0;
    double canvasH = 900.0;
    // 与参考实现 state_diff._prepare_state 一致：始终按 cocos_canvas=True 计算
    bool cocosCanvas = true;
    bool dxDesignViewport = false;
    // 仅预览用：按整棵树的内容包围盒居中（见 computeLayout 的说明）。默认 false，
    // CLI / 状态 / 对拍路径保持参考实现的「锚点居中」口径。
    bool centerContentByBounds = false;
    // Static-builtins exports isolate custom script components, including
    // ToggleObject. Interactive/game previews keep their existing behavior.
    bool runtimeVisibility = true;
    // Preview one Toggle state without modifying its serialized configuration.
    std::optional<DxTogglePreview> dxTogglePreview;
    // 仅布局期间覆盖预览显隐；不修改文档或布局结束后的 Node::active。
    std::set<int> hiddenPreviewNodes;
    std::set<int> forcedVisiblePreviewNodes;
    const PreviewPlacement* previewPlacement = nullptr;
    // 预览摆放后的画布，供动画叠加后的 Widget 尺寸刷新使用。
    Bounds* widgetCanvas = nullptr;
    // 结构化诊断（字体无法解析/无法度量等），不进入对拍状态 JSON
    std::vector<Diagnostic>* diagnostics = nullptr;
    PreviewFontOverride previewFont;
    std::string dxLocale;  // Empty selects the DX source language.
    int dxFontSizeOffset = 0;
    // Optional snapshots for detecting external edits after this layout pass.
    std::vector<DxLocalizationDependency>* dxLocalizationDependencies = nullptr;
    AtlasCache* textureDependencies = nullptr;
};

// 等价于 core.prepare_prefab_layout(root, canvas_w, canvas_h, cocos_canvas=True)
void preparePrefabLayout(PrefabTree& tree, const std::string& prefabPath,
                         const PipelineOptions& opt);

// 等价于 core.prepare_sprite_sizes（动态子控件注入时单独调用）
void prepareSpriteLayout(PrefabTree& tree, const AssetIndex& index);

void prepareDxComponents(PrefabTree& tree, const AssetIndex& index, const PipelineOptions& opt, TextRefresh& refresh);

} // namespace pr
