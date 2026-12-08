// dynamic_widgets.cpp — 对应参考实现的 core._inject_dynamic_widgets / _recursive /
// _dynamic_child_exists / _ensure_dynamic_widget_ids / _collect_dynamic_widget_records /
// _iter_dynamic_widget_entries。
#include "dynamic_widgets.h"

#include "asset_index.h"
#include "json_util.h"
#include "layout_world.h"
#include "lua_analyzer.h"
#include "pipeline.h"
#include "prefab_id_resolver.h"
#include "progress_bar.h"
#include "runtime_visibility.h"
#include "text_prepare.h"

#include <deque>

namespace pr {
namespace {

// 对应 core._iter_dynamic_widget_entries 的遍历顺序：
// 先压入（逆序的）真实子节点，再追加动态子节点——动态子树因此在真实子节点之前被访问。
void iterateDynamicEntries(Node* root,
                           const std::function<void(Node*, DynamicChild&)>& fn) {
    std::vector<Node*> stack{root};
    while (!stack.empty()) {
        Node* node = stack.back();
        stack.pop_back();
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it) stack.push_back(*it);
        for (DynamicChild& dc : node->dynamicChildren) {
            fn(node, dc);
            if (dc.node != nullptr) stack.push_back(dc.node);
        }
    }
}

// 对应 core._dynamic_widget_id_part
std::string dynamicWidgetIdPart(const std::string& value) {
    std::string cleaned;
    for (unsigned char c : value) {
        const bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
                          || c == '.' || c == '_' || c == '-' || c >= 0x80;
        cleaned.push_back(keep ? static_cast<char>(c) : '_');
    }
    size_t b = 0, e = cleaned.size();
    while (b < e && cleaned[b] == '_') b++;
    while (e > b && cleaned[e - 1] == '_') e--;
    const std::string stripped = cleaned.substr(b, e - b);
    return stripped.empty() ? "widget" : stripped;
}

// 对应 core._ensure_dynamic_widget_ids
void ensureDynamicWidgetIds(Node* root) {
    std::map<std::string, int> seen;
    int ordinal = 0;
    iterateDynamicEntries(root, [&](Node* host, DynamicChild& dw) {
        ordinal++;
        const std::string name = dw.name;
        const int lineNumber = dw.lineNumber;
        const std::string baseId = "dynamic:" + dynamicWidgetIdPart(std::to_string(host->idx)) + ":"
                                   + dynamicWidgetIdPart(name) + ":"
                                   + std::to_string(lineNumber != 0 ? lineNumber : ordinal);
        const int duplicateCount = seen[baseId]++;
        dw.id = duplicateCount == 0 ? baseId : baseId + ":" + std::to_string(duplicateCount + 1);
        if (dw.hostNodeId.empty()) dw.hostNodeId = std::to_string(host->idx);
        if (dw.hostNodeName.empty()) dw.hostNodeName = host->name;
    });
}

// 对应 core._dynamic_child_exists
bool dynamicChildExists(Node* parentNode, const std::string& prefabName, bool isConditional,
                        const std::string& source, int lineNumber) {
    for (DynamicChild& dc : parentNode->dynamicChildren) {
        if (dc.name != prefabName) continue;
        if (dc.source != source) continue;
        if (dc.lineNumber != lineNumber) continue;
        if (dc.conditional && !isConditional) dc.conditional = false;
        return true;
    }
    return false;
}

// ScrollView 的 addChild 将节点挂到内容容器。
Node* scrollContentHost(Node* parentNode, const PrefabTree& tree) {
    const Comp* scrollView = parentNode->getEnabledComponent("cc.ScrollView");
    if (scrollView == nullptr) return parentNode;

    for (const char* key : {"content", "_N$content"}) {
        const auto found = tree.byIdx.find(refId(member(scrollView->json(), key)));
        if (found == tree.byIdx.end() || found->second == parentNode) continue;
        for (const Node* ancestor = found->second->parent; ancestor != nullptr; ancestor = ancestor->parent) {
            if (ancestor == parentNode) return found->second;
        }
    }
    return parentNode;
}

// 对应 core._analysis_context_key（仅用于 visited 去重身份，不参与输出）
std::string analysisContextKey(const std::vector<LuaScriptCall>* callContexts) {
    if (callContexts == nullptr || callContexts->empty()) return "";
    std::string key;
    for (const LuaScriptCall& ctx : *callContexts) {
        key += ctx.targetVar + "\x1f" + ctx.methodName + "\x1f";
        for (const auto& kv : ctx.prefabArgs) {
            key += std::to_string(kv.first) + "=";
            for (const std::string& n : kv.second) key += n + ",";
            key += ";";
        }
        key += "\x1e";
    }
    return key;
}

struct InjectContext {
    ProjectPaths paths;
    fs::path uiRoot;
    PipelineOptions componentOptions;
    PreviewFontOverride previewFont;
    bool showConditional = true;
    const std::function<void(const std::string&)>* log = nullptr;
    PrefabTree* holder = nullptr;
    std::optional<PrefabIdResolver> resolver;
    std::set<std::tuple<const Node*, std::string, std::string>> visited;
    std::set<Node*> scrollContents;

    void report(const std::string& message) const {
        if (log != nullptr && *log) (*log)(message);
    }
};

void injectOne(Node* scope, InjectContext& ctx, const std::vector<LuaScriptCall>* callContexts);

void injectRecursive(Node* root, InjectContext& ctx) {
    std::vector<Node*> stack{root};
    while (!stack.empty()) {
        Node* node = stack.back();
        stack.pop_back();
        injectOne(node, ctx, nullptr);
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it) stack.push_back(*it);
    }
}

void injectOne(Node* scope, InjectContext& ctx, const std::vector<LuaScriptCall>* callContexts) {
    Comp* lb = scope->getComponent("cc.LuaBind");
    if (lb == nullptr) return;
    const std::string scriptPath = strOr(member(lb->json(), "scriptPath"), "");
    if (scriptPath.empty()) return;

    const fs::path luaPath = resolveLuaPath(scriptPath, ctx.uiRoot);
    const LuaAnalysis* cached = cachedLuaFileAnalysis(luaPath, callContexts);
    if (!cached) {
        std::error_code ec;
        const char* message = fs::exists(luaPath, ec) ? "  [lua] Cannot read script: " : "  [lua] Script not found: ";
        ctx.report(message + luaPath.u8string());
        return;
    }
    if (!ctx.visited.emplace(scope, luaPath.u8string(), analysisContextKey(callContexts)).second) return;
    const LuaAnalysis& analysis = *cached;
    if (analysis.widgets.empty() && analysis.childCalls.empty()) return;

    if (!analysis.widgets.empty()) {
        const std::string suffix = (callContexts != nullptr) ? " with context" : "";
        ctx.report("  [lua] Found " + std::to_string(analysis.widgets.size()) + " dynamic widget(s) in "
                   + luaPath.filename().u8string() + suffix);
    }

    for (const DynamicWidget& dw : analysis.widgets) {
        const std::string tag = dw.isConditional ? " [conditional]" : "";
        if (dw.isConditional && !ctx.showConditional) {
            ctx.report("    - " + dw.prefabName + tag + " -> skipped");
            continue;
        }
        if (!ctx.resolver) ctx.resolver.emplace(ctx.uiRoot, ctx.paths.isHd);
        const auto prefabPath = ctx.resolver->resolvePrefabName(dw.prefabName, u8path(ctx.paths.prefabRoot));
        if (!prefabPath) {
            ctx.report("    - " + dw.prefabName + tag + " -> [prefab not found]");
            continue;
        }
        Node* bindingNode = findVariableNode(scope, dw.parentVar);
        if (bindingNode == nullptr) {
            ctx.report("    - " + dw.prefabName + tag + " -> parent '" + dw.parentVar + "' not found");
            continue;
        }
        const bool listPreview = dw.source == "UIScrollList";
        Node* parentNode = listPreview ? bindingNode : scrollContentHost(bindingNode, *ctx.holder);
        const bool inScrollContent = parentNode != bindingNode;
        if (inScrollContent) ctx.scrollContents.insert(parentNode);
        if (dynamicChildExists(parentNode, dw.prefabName, dw.isConditional, dw.source, dw.lineNumber)) continue;

        ctx.report("    - " + dw.prefabName + " -> " + dw.parentVar + tag);

        try {
            auto childTree = std::make_unique<PrefabTree>();
            std::string err;
            if (!loadPrefabTree(*prefabPath, *childTree, err)) throw std::runtime_error(err);
            const std::shared_ptr<const AssetIndex> indexRef =
                AssetIndex::forPrefab(prefabPath->u8string());
            const AssetIndex& index = *indexRef;
            TextRefresh refresh;
            applyPreviewFontOverride(childTree->root, index, ctx.previewFont);
            if (index.paths().isHd) {
                applyRuntimeVisibilityOverrides(*childTree, true);
                prepareDxComponents(*childTree, index, ctx.componentOptions, refresh);
            }
            prepareSpriteLayout(*childTree, index);
            prepareTextLayout(childTree->root, index, refresh);
            std::function<void(Node*)> textMeasure = [&](Node* node) {
                prepareTextLayout(node, index, refresh);
            };
            const DynamicRootOrigin origin = listPreview ? DynamicRootOrigin::ListPreview
                : inScrollContent ? DynamicRootOrigin::ScrollContent : DynamicRootOrigin::ParentAnchor;
            layoutDynamicRoot(childTree->root, parentNode, textMeasure, index.paths().isHd, origin, [&] {
                applyProgressBarLayout(childTree->root);
                refreshWorldBounds(childTree->root);
            });
            refreshDxLabelEllipsis(childTree->root, index, refresh);

            DynamicChild dc;
            dc.name = dw.prefabName;
            dc.conditional = dw.isConditional;
            dc.prefabPath = prefabPath->u8string();
            dc.parentVar = dw.parentVar;
            dc.hostNodeId = std::to_string(parentNode->idx);
            dc.hostNodeName = parentNode->name;
            dc.source = dw.source;
            dc.luaPath = luaPath.u8string();
            dc.lineNumber = dw.lineNumber;
            dc.node = childTree->root;
            ctx.holder->injectedTrees.push_back(std::move(childTree));
            parentNode->dynamicChildren.push_back(std::move(dc));
        } catch (const std::exception& e) {
            ctx.report("    - " + dw.prefabName + tag + " -> parse error: " + e.what());
        } catch (...) {
            ctx.report("    - " + dw.prefabName + tag + " -> parse error");
        }
    }

    for (const LuaScriptCall& call : analysis.childCalls) {
        Node* targetNode = findVariableNode(scope, call.targetVar);
        if (targetNode == nullptr) {
            ctx.report("    - " + call.targetVar + ":" + call.methodName + " -> script target not found");
            continue;
        }
        if (targetNode->getComponent("cc.LuaBind") == nullptr) {
            ctx.report("    - " + call.targetVar + ":" + call.methodName + " -> LuaBind not found");
            continue;
        }
        std::string argDesc;
        for (const auto& kv : call.prefabArgs) {
            if (!argDesc.empty()) argDesc += ", ";
            std::string names;
            for (size_t i = 0; i < kv.second.size(); i++) {
                if (i) names += "/";
                names += kv.second[i];
            }
            argDesc += names;
        }
        if (!argDesc.empty()) {
            ctx.report("    - " + call.targetVar + ":" + call.methodName + " -> " + argDesc);
        }
        const std::vector<LuaScriptCall> childContexts{call};
        injectOne(targetNode, ctx, &childContexts);
    }
}

} // namespace

void injectDynamicWidgetsRecursive(Node* root, PrefabTree& holder, const std::string& prefabPath,
                                   const InjectOptions& opt) {
    if (root == nullptr) return;
    InjectContext ctx;
    ctx.paths = detectProjectPaths(prefabPath);
    ctx.uiRoot = u8path(opt.uiRoot.empty() ? (ctx.paths.isHd ? ctx.paths.productUiRoot : ctx.paths.clientMui) : opt.uiRoot);
    if (ctx.uiRoot.empty()) return;
    ctx.componentOptions.previewFont = opt.previewFont;
    ctx.componentOptions.dxLocale = opt.dxLocale;
    ctx.componentOptions.dxFontSizeOffset = opt.dxFontSizeOffset;
    ctx.componentOptions.dxLocalizationDependencies = opt.dxLocalizationDependencies;
    ctx.previewFont = opt.previewFont;
    ctx.showConditional = opt.showConditional;
    ctx.log = &opt.log;
    ctx.holder = &holder;
    injectRecursive(root, ctx);
    const ScopedPreviewLayoutVisibility visibility(holder, opt.hiddenPreviewNodes, opt.forcedVisiblePreviewNodes);
    refreshDynamicHostLayouts(root, ctx.scrollContents, ctx.paths.isHd);
}

ordered_json collectDynamicWidgetRecords(Node* root) {
    ensureDynamicWidgetIds(root);
    ordered_json records = ordered_json::array();
    iterateDynamicEntries(root, [&](Node* host, DynamicChild& dw) {
        std::string name = dw.name;
        // Python: str(dw.get("name") or "").strip()
        size_t b = 0, e = name.size();
        while (b < e && (name[b] == ' ' || name[b] == '\t' || name[b] == '\r' || name[b] == '\n')) b++;
        while (e > b && (name[e - 1] == ' ' || name[e - 1] == '\t' || name[e - 1] == '\r' || name[e - 1] == '\n')) e--;
        name = name.substr(b, e - b);
        if (name.empty()) return;

        const std::string prefabPath = dw.prefabPath;
        const std::string hostNodeId = dw.hostNodeId.empty() ? std::to_string(host->idx) : dw.hostNodeId;
        const std::string hostNodeName = dw.hostNodeName.empty() ? host->name : dw.hostNodeName;

        ordered_json o = ordered_json::object();
        o["id"] = dw.id;
        o["name"] = name;
        o["path"] = prefabPath;
        o["prefab_path"] = prefabPath;
        o["parent_var"] = dw.parentVar;
        o["host_node_id"] = hostNodeId;
        o["host_node_name"] = hostNodeName;
        o["conditional"] = dw.conditional;
        o["source"] = dw.source;
        o["lua_path"] = dw.luaPath;
        o["line_number"] = dw.lineNumber;
        records.push_back(std::move(o));
    });
    return records;
}

std::vector<std::string> collectDynamicWidgetNames(Node* root) {
    std::vector<std::string> names;
    std::set<std::string> seen;
    for (const ordered_json& rec : collectDynamicWidgetRecords(root)) {
        std::string name = strOr(member(rec, "name"), "");
        // strip
        size_t b = 0, e = name.size();
        while (b < e && (name[b] == ' ' || name[b] == '\t' || name[b] == '\r' || name[b] == '\n')) b++;
        while (e > b && (name[e - 1] == ' ' || name[e - 1] == '\t' || name[e - 1] == '\r' || name[e - 1] == '\n')) e--;
        name = name.substr(b, e - b);
        if (!name.empty() && seen.insert(name).second) names.push_back(name);
    }
    return names;
}

namespace {

// renderer._node_is_visible：hidden 一票否决；forcedVisible 可覆盖 active=false
bool nodeIsVisibleIdx(const Node& node, const std::set<int>& hiddenNodes,
                      const std::set<int>& forcedVisibleNodes) {
    if (!hiddenNodes.empty() && hiddenNodes.count(node.idx) > 0) return false;
    if (!node.active && forcedVisibleNodes.count(node.idx) == 0) return false;
    return true;
}

} // namespace

ordered_json collectDynamicWidgetGeometry(Node* root, const std::set<int>& hiddenNodes,
                                          const std::set<int>& forcedVisibleNodes) {
    ensureDynamicWidgetIds(root);
    ordered_json out = ordered_json::array();
    if (root == nullptr) return out;
    // 对应 renderer.collect_dynamic_widget_screen_rects 的 walk(node, use_host_visibility)：
    // 预览树节点（useHostVisibility=true）按 hidden/forced 判定，不可见则整棵子树直接跳过（祖先链
    // 因此在递归中自然生效）；注入子树内部的节点不再套 hidden/forced，只看自身 active。
    // 遍历顺序与旧版 iterateDynamicEntries 一致（先动态子树、后真实子节点），命中优先级不变。
    struct Frame {
        Node* node;
        bool useHostVisibility;
    };
    std::vector<Frame> stack{{root, true}};
    while (!stack.empty()) {
        const Frame frame = stack.back();
        stack.pop_back();
        Node* node = frame.node;
        if (frame.useHostVisibility) {
            if (!nodeIsVisibleIdx(*node, hiddenNodes, forcedVisibleNodes)) continue;
        } else if (!node->active) {
            continue;
        }
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it) {
            stack.push_back({*it, frame.useHostVisibility});
        }
        for (DynamicChild& dw : node->dynamicChildren) {
            // 对应 walk 里 _node_is_visible(dw_node, set(), set())：注入子树根自身 active=false 不产出
            if (dw.node != nullptr && dw.node->active) {
                ordered_json o = ordered_json::object();
                o["id"] = dw.id;
                o["host_node_id"] = std::to_string(node->idx);
                o["conditional"] = dw.conditional;
                o["left"] = dw.node->absLeft;
                o["bottom"] = dw.node->absBottom;
                o["width"] = dw.node->absWidth;
                o["height"] = dw.node->absHeight;
                out.push_back(std::move(o));
            }
            if (dw.node != nullptr) stack.push_back({dw.node, false});
        }
    }
    return out;
}

} // namespace pr
