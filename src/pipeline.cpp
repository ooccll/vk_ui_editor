// pipeline.cpp — 布局准备管线（对应 core.prepare_prefab_layout）
#include "pipeline.h"
#include "asset_index.h"
#include "dx_localization.h"
#include "dx_text_catalog.h"
#include "json_util.h"
#include "layout_trace.h"
#include "layout_world.h"
#include "prof.h"
#include "progress_bar.h"
#include "runtime_visibility.h"
#include "text_prepare.h"

#include <limits>

namespace pr {

ScopedPreviewLayoutVisibility::ScopedPreviewLayoutVisibility(PrefabTree& tree, const std::set<int>& hiddenNodes,
                                                             const std::set<int>& forcedVisibleNodes) {
    if (hiddenNodes.empty() && forcedVisibleNodes.empty()) return;
    // 在修改前完成分配，确保构造失败也不会留下部分覆盖。
    original_.reserve(tree.byIdx.size());
    for (const auto& entry : tree.byIdx) {
        Node* node = entry.second;
        if (!node) continue;
        const bool hidden = hiddenNodes.count(entry.first) != 0;
        const bool forced = forcedVisibleNodes.count(entry.first) != 0;
        if (!hidden && !forced) continue;
        original_.emplace_back(node, node->active);
        node->active = !hidden;
    }
}

ScopedPreviewLayoutVisibility::~ScopedPreviewLayoutVisibility() {
    for (const auto& entry : original_) entry.first->active = entry.second;
}

namespace {

bool activeInPreviewTree(const Node* root, const Node* node) {
    while (node && node != root && node->active) node = node->parent;
    return node == root && node->active;
}

Node* referencedNode(PrefabTree& tree, const ordered_json& reference) {
    const auto found = tree.byIdx.find(refId(reference));
    return found == tree.byIdx.end() ? nullptr : found->second;
}

bool isChildOf(const Node* node, const Node* owner) {
    for (auto* parent = node->parent; parent; parent = parent->parent) {
        if (parent == owner) return true;
    }
    return false;
}

struct DxToggleVisual {
    Node* owner;
    const Comp* toggle;
    DxTogglePreview state;
};

std::vector<DxToggleVisual> dxToggleStates(PrefabTree& tree, const DxTogglePreview* preview) {
    std::vector<DxToggleVisual> states;
    for (const auto& node : tree.storage) {
        const auto* toggle = node->getEnabledComponent("cc.Toggle");
        if (toggle && activeInPreviewTree(tree.root, node.get()))
            states.push_back({node.get(), toggle, effectiveDxToggleState(toggle->json(), node->idx, preview)});
    }
    return states;
}

// Use the serialized alias first, including explicit null for a cleared slot.
const ordered_json& toggleProperty(const ordered_json& object, const char* field) {
    const auto key = std::string("_N$") + field;
    const auto found = object.find(key);
    return found == object.end() ? member(object, field) : *found;
}

void applyDxToggleVisibility(PrefabTree& tree, const DxToggleVisual& visual) {
    const auto& data = visual.toggle->json();
    const auto mark = tree.componentObjects.find(refId(firstNonNull(data, "checkMark", "_N$checkMark")));
    if (mark != tree.componentObjects.end() && typeOf(mark->second) == "cc.Sprite") {
        auto* node = referencedNode(tree, member(mark->second, "node"));
        if (node && node != visual.owner) node->active = visual.state.checked;
    }

    const auto* extension = visual.owner->getComponent("cc.ButtonExt");
    const auto& effectData = extension && truthy(member(extension->json(), "stateSFXEnabled")) ? extension->json() : data;
    if (!truthy(member(effectData, "stateSFXEnabled"))) return;
    const char* const fields[2][5] = {
        {"uncheckedNormalSFX", "uncheckedHoverSFX", "uncheckedPressedSFX", "uncheckedDisabledSFX", "uncheckedDisabledHoverSFX"},
        {"checkedNormalSFX", "checkedHoverSFX", "checkedPressedSFX", "checkedDisabledSFX", "checkedDisabledHoverSFX"},
    };
    const auto findEffect = [&](const char* field) -> Node* {
        auto* target = referencedNode(tree, member(effectData, field));
        return target && isChildOf(target, visual.owner) && target->getEnabledComponent("cc.SFX") ? target : nullptr;
    };
    auto* selected = findEffect(fields[visual.state.checked][static_cast<size_t>(visual.state.interaction)]);
    for (const auto& group : fields) {
        for (const auto* field : group) {
            if (auto* target = findEffect(field)) target->active = target == selected;
        }
    }
}

void applyDxToggleTransition(PrefabTree& tree, const DxToggleVisual& visual) {
    const auto& data = visual.toggle->json();
    const auto& targetRef = firstNonNull(data, "_N$target", "target");
    auto* target = targetRef.is_null() ? visual.owner : referencedNode(tree, targetRef);
    if (!target) return;
    const auto phase = static_cast<size_t>(visual.state.interaction);
    const auto& transition = firstNonNull(data, "_N$transition", "transition");
    if (transition == 2) {
        auto* sprite = target->sprite();
        if (!sprite) return;
        const char* const fields[2][4] = {
            {"normalSprite", "hoverSprite", "pressedSprite", "disabledSprite"},
            {"checkedNormalSprite", "checkedHoverSprite", "checkedPressedSprite", "checkedDisabledSprite"},
        };
        const bool checked = visual.state.checked && truthy(toggleProperty(data, "enableCheckedSprites"));
        const auto& frame = toggleProperty(data, fields[checked][phase]);
        if (!strOr(member(frame, "__uuid__"), "").empty()) (*sprite->data)["_spriteFrame"] = frame;
    } else if (transition == 1) {
        const char* const fields[] = {"normalColor", "hoverColor", "pressedColor", "disabledColor"};
        const auto& color = toggleProperty(data, fields[phase]);
        if (color.is_object()) {
            target->colorR = intOr(member(color, "r"), target->colorR);
            target->colorG = intOr(member(color, "g"), target->colorG);
            target->colorB = intOr(member(color, "b"), target->colorB);
            target->colorA = 255;
            target->opacity = numOr(member(color, "a"), target->opacity);
        }
    } else if (transition == 3 && visual.state.interaction == DxToggleInteraction::Pressed) {
        const double zoom = numOr(member(data, "zoomScale"), 0.9);
        target->scaleX *= zoom;
        target->scaleY *= zoom;
    }
}

struct DxTextPreview {
    const AssetIndex& index;
    const PipelineOptions& options;
    TextRefresh& refresh;
    fs::path resources;
    std::optional<std::shared_ptr<const DxTextCatalog>> catalog;
    std::string catalogError;
    std::map<std::pair<std::string, std::string>, DxLocalizationDependency> tables;

    const DxLocalizationDependency& getTable(const std::string& tablePath, const std::string& locale) {
        auto [item, inserted] = tables.try_emplace(std::make_pair(tablePath, locale));
        auto& dependency = item->second;
        if (inserted) {
            dependency.tablePath = tablePath;
            dependency.locale = locale;
            dependency.table = dxStringTableFor(resources, tablePath, locale, dependency.error);
            if (options.dxLocalizationDependencies) options.dxLocalizationDependencies->push_back(dependency);
        }
        return dependency;
    }

    const DxTextCatalog* getCatalog() {
        if (!catalog) catalog = dxTextCatalogFor(resources, catalogError);
        return catalog->get();
    }

    void report(const Node& node, const Comp& component, const char* code, const std::string& error) {
        Diagnostic diagnostic("warning", code, "text-measure", error);
        diagnostic.sourceObjectIndex = node.idx;
        diagnostic.componentType = component.type;
        diagnostic.componentIndex = componentListIndex(&node, &component);
        diagnostic.sourceComponentIndex = component.sourceIndex;
        refresh.report(diagnostic);
    }

    void apply(Node* node);
    void applyLabelScheme(Node& node);
    bool applyFontScheme(Node& node, const Comp& owner, int schemeId, const DxTextCatalog& catalog);
    void applyInteractionScheme(PrefabTree& tree, const Comp& owner, const char* field);
    void applyButtonSchemes(PrefabTree& tree);
    void applyToggleScheme(PrefabTree& tree, const DxToggleVisual& visual);
    void applyLocalization(Node& node);
};

void DxTextPreview::apply(Node* node) {
    for (auto* child : node->children) apply(child);
    applyLabelScheme(*node);
    applyLocalization(*node);
}

void DxTextPreview::applyLabelScheme(Node& node) {
    if (node.labelFontScheme) {
        node.labelFontScheme.reset();
        node.labelLayout.reset();
        node.labelFontFile.clear();
        node.hasLabelLayout = false;
    }
    node.labelSchemeColor.reset();

    auto* ext = node.getEnabledComponent("cc.LabelExt");
    if (!ext || !node.label()) return;
    const auto& data = ext->json();
    const auto& schemeBinding = member(data, "fontSchemeId");
    const int schemeId = schemeBinding.is_number_integer() && schemeBinding >= 0 && schemeBinding <= std::numeric_limits<int>::max()
        ? schemeBinding.get<int>() : -1;
    const auto colorName = strOr(member(data, "fontSchemeColorName"), "");
    if (schemeId < 0 && colorName.empty()) return;

    const auto* colors = getCatalog();
    const auto reportSchemeError = [&](const std::string& error) { report(node, *ext, "label-font-scheme", error); };
    if (!colors) {
        reportSchemeError(catalogError);
        return;
    }
    const auto* namedColor = colors->findColor(colorName);
    if (namedColor) node.labelSchemeColor = namedColor->rgb;
    else if (!colorName.empty()) reportSchemeError("颜色方案不存在：" + colorName);
    if (schemeId < 0) return;

    if (applyFontScheme(node, *ext, schemeId, *colors) && !namedColor && !truthy(member(data, "fontSchemeUseNodeColor")))
        node.labelSchemeColor = node.labelFontScheme->color;
}

bool DxTextPreview::applyFontScheme(Node& node, const Comp& owner, int schemeId, const DxTextCatalog& catalog) {
    std::string error;
    DxFontSchemeOptions fontOptions;
    fontOptions.locale = options.dxLocale;
    fontOptions.fontOffset = options.dxFontSizeOffset;
    auto style = catalog.resolveScheme(schemeId, fontOptions, error);
    if (!style) {
        report(node, owner, "label-font-scheme", error);
        return false;
    }

    double offsetY = 0;
    std::string fontFile;
    if (style->source == "fontID" && !options.previewFont.file.empty()) {
        fontFile = options.previewFont.file;
        offsetY = options.previewFont.offsetY;
    } else if (style->source == "system") {
        fontFile = resolveSystemFamilyFile(ordered_json{{"_fontFamily", style->asset}});
    } else {
        fontFile = (u8path(index.paths().assetsRoot) / u8path(style->asset)).u8string();
    }
    if (fontFile.empty() || !loadFontTables(fontFile)) {
        report(node, owner, "label-font-scheme", "字体方案资源无法读取：" + style->asset);
        return false;
    }

    node.previewFontFile = std::move(fontFile);
    node.previewFontOffsetY = offsetY;
    node.labelFontScheme = std::make_shared<DxFontSchemeStyle>(std::move(*style));
    return true;
}

void DxTextPreview::applyInteractionScheme(PrefabTree& tree, const Comp& owner, const char* field) {
    const auto& data = owner.json();
    auto* label = referencedNode(tree, member(data, "labelTransTarget"));
    if (!label || !label->label()) return;
    const auto readScheme = [&](const char* name) {
        const auto& id = member(data, name);
        return id.is_number_integer() && id >= 0 && id <= std::numeric_limits<int>::max() ? id.get<int>() : -1;
    };
    int schemeId = readScheme(field);
    if (schemeId < 0) schemeId = readScheme("normalFontSchemeId");
    if (schemeId < 0) return;
    const auto* catalog = getCatalog();
    if (!catalog) {
        report(*label, owner, "label-font-scheme", catalogError);
    } else if (applyFontScheme(*label, owner, schemeId, *catalog)) {
        label->labelSchemeColor = label->labelFontScheme->color;
    }
}

void DxTextPreview::applyButtonSchemes(PrefabTree& tree) {
    for (const auto& node : tree.storage) {
        const auto* button = node->getEnabledComponent("cc.Button");
        if (!button || node->getEnabledComponent("cc.Toggle")) continue;
        const auto& interactable = firstNonNull(button->json(), "_N$interactable", "interactable");
        const bool disabled = !interactable.is_null() && !truthy(interactable);
        applyInteractionScheme(tree, *button, disabled ? "disabledFontSchemeId" : "normalFontSchemeId");
    }
}

void DxTextPreview::applyToggleScheme(PrefabTree& tree, const DxToggleVisual& visual) {
    const auto* owner = visual.toggle;
    if (member(owner->json(), "labelTransTarget").is_null()) {
        if (const auto* legacy = visual.owner->getComponent("cc.ButtonExt")) owner = legacy;
    }
    const char* const fields[] = {"normalFontSchemeId", "hoverFontSchemeId", "pressedFontSchemeId", "disabledFontSchemeId"};
    const auto phase = static_cast<size_t>(visual.state.interaction);
    const auto* field = visual.state.checked && visual.state.interaction != DxToggleInteraction::Disabled
        ? "checkedNormalFontSchemeId" : fields[phase];
    applyInteractionScheme(tree, *owner, field);
}

void DxTextPreview::applyLocalization(Node& node) {
    if (node.localizedText) {
        node.localizedText.reset();
        node.localizedTextComponent = -1;
        node.labelLayout.reset();
        node.labelFontFile.clear();
        node.hasLabelLayout = false;
        node.richLayout.reset();
    }
    auto* binding = node.getEnabledComponent("cc.Localization");
    if (!binding || node.getComponent("cc.ClearFlag")) return;

    const auto& data = binding->json();
    const auto tablePath = strOr(member(data, "tablePath"), "");
    const auto key = strOr(member(data, "key"), "");
    if (tablePath.empty() || key.empty()) return;

    const auto* target = node.getComponent("cc.Label");
    if (!target) target = node.getComponent("cc.RichText");
    if (!target || !target->enabled()) return;

    const auto* selected = options.dxLocale.empty() ? nullptr : &getTable(tablePath, options.dxLocale);
    const auto& base = getTable(tablePath, "");
    const auto& tableError = selected && !selected->error.empty() ? selected->error : base.error;
    const auto lookup = [&](const DxLocalizationDependency* dependency) -> const std::string* {
        if (!dependency || !dependency->table) return nullptr;
        const auto& entries = dependency->table->entries;
        const auto found = entries.find(key);
        return found != entries.end() ? &found->second : nullptr;
    };

    std::string value;
    if (!tableError.empty()) {
        report(node, *binding, "label-localization", tableError);
        value = "[" + tableError + "]";
    } else if (const auto* translated = lookup(selected)) {
        value = *translated;
    } else if (const auto* source = lookup(&base)) {
        value = *source;
    } else {
        value = "[" + key + "]";
    }
    if (target->type == "cc.RichText") {
        std::string conversionError;
        value = localizedRichText(value, [&](int id) -> std::optional<LocalizedRichTextStyle> {
            const auto* fonts = getCatalog();
            if (!fonts) {
                conversionError = catalogError;
                return std::nullopt;
            }
            if (!fonts->schemes.count(id)) return std::nullopt;
            DxFontSchemeOptions fontOptions;
            fontOptions.locale = options.dxLocale;
            std::string error;
            auto style = fonts->resolveScheme(id, fontOptions, error);
            if (!style) {
                conversionError = error;
                return std::nullopt;
            }
            return LocalizedRichTextStyle{style->fontSize, style->color};
        });
        if (!conversionError.empty()) {
            report(node, *binding, "label-localization", conversionError);
            value = "[" + conversionError + "]";
        }
    }
    node.localizedTextComponent = target->sourceIndex;
    node.localizedText = std::move(value);
}

} // namespace

// core.prepare_sprite_sizes：TRIMMED/RAW 模式下用 SpriteFrame 尺寸覆盖节点尺寸
static void prepareSpriteSizesForTree(Node* root, const AssetIndex& index) {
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

void prepareSpriteLayout(PrefabTree& tree, const AssetIndex& index) {
    if (!tree.root) return;
    if (index.paths().isHd) {
        for (const auto& node : tree.storage) {
            const auto* button = node->getComponent("cc.Button");
            if (!button) continue;
            const auto& data = button->json();
            if (firstNonNull(data, "_N$transition", "transition") != 2 ||
                firstNonNull(data, "_N$interactable", "interactable") == false) continue;
            if (!activeInPreviewTree(tree.root, node.get())) continue;
            const auto target = tree.byIdx.find(refId(firstNonNull(data, "_N$target", "target")));
            if (target == tree.byIdx.end()) continue;
            auto* sprite = target->second->sprite();
            if (!sprite || !strOr(member(member(sprite->json(), "_spriteFrame"), "__uuid__"), "").empty()) continue;
            const auto& normal = firstNonNull(data, "_N$normalSprite", "normalSprite");
            if (!strOr(member(normal, "__uuid__"), "").empty()) {
                // 只改预览树，保留预制中未指定贴图的 Target。
                (*sprite->data)["_spriteFrame"] = normal;
            }
        }
    }
    prepareSpriteSizesForTree(tree.root, index);
}

void preparePrefabLayout(PrefabTree& tree, const std::string& prefabPath,
                         const PipelineOptions& opt) {
    if (opt.dxLocalizationDependencies) opt.dxLocalizationDependencies->clear();
    Node* root = tree.root;
    if (root == nullptr) return;

    const std::shared_ptr<const AssetIndex> indexRef = AssetIndex::forPrefab(prefabPath);
    const AssetIndex& index = *indexRef;
    const bool dxProject = index.paths().isHd;
    const auto* togglePreview = opt.dxTogglePreview ? &*opt.dxTogglePreview : nullptr;

    // 复现 cc.ToggleObject 的显隐语义（脚本运行时行为），必须在任何尺寸/布局计算
    // 之前，覆盖后的 active 才能参与 SpriteFrame 尺寸、Layout 子项过滤与渲染可见性。
    if (opt.runtimeVisibility) applyRuntimeVisibilityOverrides(tree, dxProject, togglePreview);
    const auto toggles = dxProject ? dxToggleStates(tree, togglePreview) : std::vector<DxToggleVisual>{};
    for (const auto& toggle : toggles) {
        applyDxToggleVisibility(tree, toggle);
        applyDxToggleTransition(tree, toggle);
    }
    const ScopedPreviewLayoutVisibility previewVisibility(tree, opt.hiddenPreviewNodes, opt.forcedVisiblePreviewNodes);

    applyPreviewFontOverride(root, index, opt.previewFont);
    TextRefresh refresh;
    refresh.diagnostics = opt.diagnostics;
    refresh.atlas = opt.textureDependencies;
    if (dxProject) {
        DxTextPreview preview{index, opt, refresh, u8path(index.paths().productUiRoot)};
        preview.apply(root);
        preview.applyButtonSchemes(tree);
        for (const auto& toggle : toggles) preview.applyToggleScheme(tree, toggle);
    }

    {
        ProfScope _p("layout.spriteSizes");
        prepareSpriteLayout(tree, index);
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
    const auto finishGeometry = [&] {
        if (opt.cocosCanvas) {
            ProfScope _p("layout.post(cocosCanvas)");
            // 参考导出器在 Widget/Layout 之后重新应用 SpriteFrame 与自动尺寸。
            prepareSpriteSizesForTree(root, index);
            refreshAutoLabelSizes(root, index, refresh);
            refreshWorldBounds(root);
        }

        // cc.ProgressBar 在反序列化与进度变化时就地修改 barSprite 的尺寸和位置。
        applyProgressBarLayout(root);
        refreshWorldBounds(root);
    };
    {
        ProfScope _p("layout.computeLayout");
        const auto canvas = computeLayout(root, opt.canvasW, opt.canvasH, opt.cocosCanvas, textMeasure,
                                          centerByBounds, opt.previewPlacement, index.paths().isHd,
                                          opt.diagnostics, finishGeometry);
        Bounds displayedCanvas = canvas;
        if (dxProject && opt.dxDesignViewport && usesDxFullscreen(root)) {
            const double dx = (dxDesignWidth - opt.canvasW) * 0.5, dy = (dxDesignHeight - opt.canvasH) * 0.5;
            root->worldAnchorX += dx;
            root->worldAnchorY += dy;
            refreshWorldBounds(root);
            displayedCanvas.left += dx;
            displayedCanvas.bottom += dy;
        }
        if (opt.widgetCanvas) *opt.widgetCanvas = displayedCanvas;
    }

    refreshDxLabelEllipsis(root, index, refresh);
}

} // namespace pr
