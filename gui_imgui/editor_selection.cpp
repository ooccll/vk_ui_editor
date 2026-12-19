#include "editor_context.h"
#include "editor_reference.h"
#include "editor_selection.h"
#include "editor_tree_panel.h"

namespace editor {

pr::Node* selectedPreviewNode(const WorkspaceState& st) {
    if (!st.preview.previewTree) return nullptr;
    const auto& nodes = st.preview.previewTree->byIdx;
    const auto found = nodes.find(st.selection.selectedNodeId);
    return found == nodes.end() ? nullptr : found->second;
}

static int hitPriority(const ordered_json& entry);
static bool hitPreferredGreater(const SelectionState::HitNode& a, const SelectionState::HitNode& b,
                         bool preferVisibleRenderable);
static std::vector<std::pair<int, bool>> ancestorChain(const WorkspaceState& st, const std::vector<int>& path);
static void collectTreeSelectionPaths(WorkspaceState& st, const ordered_json& entry, std::vector<int>& path);
static int preferredHitIndex(const WorkspaceState& st, const std::vector<int>& cands);
static void sortCandidatesByDocOrder(const std::vector<SelectionState::HitNode>& hits,
                              std::vector<int>& cands);

// 相邻刻度数字的目标屏幕间距（量化到 1/2/5×10ⁿ）
// renderer._node_is_visible：hidden 一票否决；forcedVisible 可覆盖 active=false
bool nodeVisibleWith(const std::set<int>& hidden, const std::set<int>& forced, int idx, bool active) {
    if (!hidden.empty() && hidden.count(idx) > 0) return false;
    if (!active && forced.count(idx) == 0) return false;
    return true;
}

// 递归收集节点包围盒（文档坐标，右/下为含边界）；不可见节点（含其后代）不参与命中
void collectHits(const ordered_json& entry, std::vector<int>& path, int& order,
                 std::vector<SelectionState::HitNode>& out, const WorkspaceState& st, bool parentVisible) {
    const int idx = pr::intOr(pr::member(entry, "itemIndex"), -1);
    const bool active = pr::truthy(pr::member(entry, "active"));
    const bool visible = parentVisible && nodeVisibleWith(st.selection.hiddenNodes, st.selection.forcedVisibleNodes, idx, active);
    if (!visible) return;
    SelectionState::HitNode h;
    h.path = path;
    h.name = pr::strOr(pr::member(entry, "name"), "");
    h.kind = pr::strOr(pr::member(entry, "kind"), "");
    h.type = pr::strOr(pr::member(entry, "type"), "");
    const ordered_json& b = pr::member(entry, "bounds");
    h.l = static_cast<float>(pr::numOr(pr::member(b, "left"), 0.0));
    h.t = static_cast<float>(pr::numOr(pr::member(b, "top"), 0.0));
    h.r = h.l + static_cast<float>(pr::numOr(pr::member(b, "width"), 0.0));
    h.b = h.t + static_cast<float>(pr::numOr(pr::member(b, "height"), 0.0));
    h.order = order++;
    h.depth = static_cast<int>(path.size()) - 1;
    h.itemIndex = idx;
    h.area = (h.r - h.l) * (h.b - h.t);
    h.priority = hitPriority(entry);
    out.push_back(std::move(h));
    const ordered_json& children = pr::member(entry, "children");
    if (children.is_array()) {
        for (int i = 0; i < static_cast<int>(children.size()); i++) {
            path.push_back(i);
            collectHits(children[i], path, order, out, st, visible);
            path.pop_back();
        }
    }
}

// 对应 gui.py._preview_node_hit_priority：粗略优先「有启用的可渲染组件」（3）/「可交互组件」（2）
// 1=其他。注：骨架的 components 含未启用组件，故 Mask/Graphics/Button 等无法判别启用与否——
// 精灵/文本以骨架的 sprite/text 字段为准（这两个字段只在**启用**时才出现）。

static int hitPriority(const ordered_json& entry) {
    static const std::set<std::string> kRender = {
        "cc.Sprite", "cc.Label", "cc.RichText", "cc.Mask", "cc.Graphics",
        "cc.ParticleSystem", "cc.ParticleSystem3D", "cc.TiledMap", "cc.VideoPlayer",
        "cc.WebView", "sp.Skeleton", "dragonBones.ArmatureDisplay"};
    static const std::set<std::string> kInteract = {
        "cc.Button", "cc.Toggle", "cc.EditBox", "cc.ScrollView", "cc.Slider",
        "cc.PageView", "cc.Scrollbar", "cc.ProgressBar"};
    bool render = pr::member(entry, "sprite").is_object() || pr::member(entry, "text").is_object();
    bool interact = false;
    for (const ordered_json& c : pr::member(entry, "components")) {
        if (!c.is_string()) continue;
        const std::string t = c.get<std::string>();
        if (kRender.count(t) > 0) render = true;
        if (kInteract.count(t) > 0) interact = true;
    }
    if (render) return 3;
    if (interact) return 2;
    return 1;
}

// 勾选时保留旧的组件优先规则；默认优先小包围盒，再选更深的节点。

static bool hitPreferredGreater(const SelectionState::HitNode& a, const SelectionState::HitNode& b,
                         bool preferVisibleRenderable) {
    if (preferVisibleRenderable) {
        if (a.priority != b.priority) return a.priority > b.priority;
        if (a.order != b.order) return a.order > b.order;
    }
    if (a.area != b.area) return a.area < b.area;
    if (a.depth != b.depth) return a.depth > b.depth;
    if (a.order != b.order) return a.order > b.order;
    return std::to_string(a.itemIndex) > std::to_string(b.itemIndex);
}

void singleNodeSelection(WorkspaceState& st, int id) {
    st.selection.selectedNodeId = id;
    st.selection.selectedNodes.clear();
    const auto token = nodeSelectionToken(st, id);
    if (token) st.selection.selectedNodes[id] = token;
    st.selection.selectionAnchor = id; st.selection.selectionAnchorToken = token;
    st.selection.pendingSelectionClick = -1;
}

void repairNodeSelection(WorkspaceState& st) {
    for (auto it = st.selection.selectedNodes.begin(); it != st.selection.selectedNodes.end();) {
        const bool valid = isTempReference(st, it->first)
            ? nodeSelectionToken(st, it->first) == it->second
            : (it->second && st.editDocument->validObject(it->first) &&
               st.editDocument->objectToken(it->first) == it->second &&
               isNode(st.editDocument->doc.arr[it->first]));
        if (!valid) it = st.selection.selectedNodes.erase(it);
        else ++it;
    }
    if (!st.selection.selectedNodes.empty() && !st.selection.selectedNodes.count(st.selection.selectedNodeId))
        st.selection.selectedNodeId = st.selection.selectedNodes.begin()->first;
    if (st.selection.selectedNodes.empty()) {
        if (isTempReference(st, st.selection.selectedNodeId) ||
            (st.editDocument->validObject(st.selection.selectedNodeId) && isNode(st.editDocument->doc.arr[st.selection.selectedNodeId])))
            st.selection.selectedNodes[st.selection.selectedNodeId] = nodeSelectionToken(st, st.selection.selectedNodeId);
        else st.selection.selectedNodeId = -1;
    }
    if (!st.selection.selectionAnchorToken || nodeSelectionToken(st, st.selection.selectionAnchor) != st.selection.selectionAnchorToken) {
        st.selection.selectionAnchor = st.selection.selectedNodeId;
        st.selection.selectionAnchorToken = nodeSelectionToken(st, st.selection.selectionAnchor);
    }
}

std::vector<int> selectedNodeIds(const WorkspaceState& st, int fallback) {
    std::vector<int> ids;
    if (st.selection.selectedNodes.count(fallback)) {
        for (const auto& entry : st.selection.selectedNodes)
            ids.push_back(nodeSelectionToken(st, entry.first) == entry.second ? entry.first : -1);
    } else if (fallback >= 0 || isTempReference(st, fallback)) ids.push_back(fallback);
    return ids;
}

void selectHit(WorkspaceState& st, int index, bool revealTree , bool commitEdits ) {
    if (index < 0 || index >= static_cast<int>(st.selection.hits.size())) return;
    if (commitEdits && st.selection.selectedNodeId != st.selection.hits[index].itemIndex) st.panels.inspectorUi.commitAll(*st.editDocument);
    st.panels.ensureTreeSelectionVisibleFrames = 0;
    st.selection.selHit = index;
    st.selection.selPath = st.selection.hits[index].path;
    singleNodeSelection(st, st.selection.hits[index].itemIndex);
    if (revealTree) {
        st.panels.expandTreePath = st.selection.selPath;
        st.panels.expandTreePending = true;
    }
    char buf[256];
    std::snprintf(buf, sizeof(buf), "选中 %s (%s/%s)", st.selection.hits[index].name.c_str(),
                  st.selection.hits[index].kind.c_str(), st.selection.hits[index].type.c_str());
    st.logging.status = buf;
}

void selectByPath(WorkspaceState& st, const std::vector<int>& path, bool revealTree , bool commitEdits ) {
    for (int i = 0; i < static_cast<int>(st.selection.hits.size()); i++) {
        if (st.selection.hits[i].path == path) { selectHit(st, i, revealTree, commitEdits); return; }
    }
    const auto chain = [&]() {
        const ordered_json* item = &st.preview.skeleton;
        for (size_t i = 1; i < path.size(); ++i) {
            if (!item->contains("children") || !(*item)["children"].is_array() || path[i] < 0 || path[i] >= int((*item)["children"].size()))
                return static_cast<const ordered_json*>(nullptr);
            item = &(*item)["children"][path[i]];
        }
        return item;
    }();
    if (chain && chain->is_object()) {
        const int nextNode = chain->value("itemIndex", -1);
        if (commitEdits && st.selection.selectedNodeId != nextNode) st.panels.inspectorUi.commitAll(*st.editDocument);
        st.panels.ensureTreeSelectionVisibleFrames = 0;
        st.selection.selPath = path; st.selection.selHit = -1;
        singleNodeSelection(st, nextNode);
        if (revealTree) {
            st.panels.expandTreePath = path;
            st.panels.expandTreePending = true;
        }
    }
}

void selectPrimaryNode(WorkspaceState& st, int id, bool reveal ) {
    const auto selection = st.selection.selectedNodes;
    const int anchor = st.selection.selectionAnchor;
    const auto anchorToken = st.selection.selectionAnchorToken;
    std::vector<int> path{0};
    if (findPathByItemIndex(st.preview.skeleton, path, id)) selectByPath(st, path, reveal);
    else {
        if (st.selection.selectedNodeId != id) st.panels.inspectorUi.commitAll(*st.editDocument);
        st.selection.selectedNodeId = id; st.selection.selPath.clear(); st.selection.selHit = -1;
    }
    st.selection.selectedNodes = selection;
    st.selection.selectionAnchor = anchor; st.selection.selectionAnchorToken = anchorToken;
}

void treeSelectNode(WorkspaceState& st, int id, bool ctrl, bool shift) {
    // 独立遍历完整展开树，不能使用绘制到当前行时尚未收集完的列表。
    auto drawn = std::move(st.panels.treeVisiblePaths);
    st.panels.treeVisiblePaths.clear();
    std::vector<int> path{0};
    collectTreeSelectionPaths(st, st.preview.skeleton, path);
    const auto rows = std::move(st.panels.treeVisiblePaths);
    st.panels.treeVisiblePaths = std::move(drawn);
    std::vector<int> visible;
    for (const auto& row : rows) {
        const ordered_json* item = &st.preview.skeleton;
        for (size_t i = 1; i < row.size(); ++i) item = &(*item)["children"][row[i]];
        visible.push_back(item->value("itemIndex", -1));
    }
    auto anchor = std::find(visible.begin(), visible.end(), st.selection.selectionAnchor);
    auto target = std::find(visible.begin(), visible.end(), id);
    if (shift && anchor != visible.end() && target != visible.end() &&
        nodeSelectionToken(st, st.selection.selectionAnchor) == st.selection.selectionAnchorToken) {
        if (!ctrl) st.selection.selectedNodes.clear();
        for (auto it = std::min(anchor, target); it <= std::max(anchor, target); ++it)
            st.selection.selectedNodes[*it] = nodeSelectionToken(st, *it);
    } else {
        if (!ctrl) st.selection.selectedNodes.clear();
        if (ctrl && !shift && st.selection.selectedNodes.count(id)) st.selection.selectedNodes.erase(id);
        else st.selection.selectedNodes[id] = nodeSelectionToken(st, id);
        st.selection.selectionAnchor = id; st.selection.selectionAnchorToken = nodeSelectionToken(st, id);
    }
    const int primary = st.selection.selectedNodes.count(id) ? id :
        (st.selection.selectedNodes.count(st.selection.selectedNodeId) ? st.selection.selectedNodeId :
            (st.selection.selectedNodes.empty() ? -1 : st.selection.selectedNodes.begin()->first));
    selectPrimaryNode(st, primary);
    st.selection.pendingSelectionClick = -1;
}

// 画布左键点空白：取消选中（节点 + 动态控件，否则会留下「节点已取消、控件还亮着」的半截状态）
void clearSelection(WorkspaceState& st) {
    st.panels.ensureTreeSelectionVisibleFrames = 0;
    if (st.selection.selHit < 0 && st.selection.selPath.empty() && st.search.selDyn < 0) return;   // 本来就没选中
    st.panels.inspectorUi.commitAll(*st.editDocument);
    st.selection.selHit = -1;
    st.selection.selPath.clear();
    singleNodeSelection(st, -1);
    st.search.selDyn = -1;
    st.logging.status = "已取消选中";
}

// 画布「空白」判定（只给画布交互用，不动 collectHitsAt 的命中规则）：
//   无候选，或候选只有根节点、且根节点自身没有可渲染内容（priority < 3）。
// 根节点的包围盒≈整张设计图，点它肉眼上就是「没点到东西」，所以按空白处理——
// 悬停不画「点击后将被选中」的虚线框，左键改为取消选中。根节点仍可在节点树里点选。
bool isBlankCanvasHit(const WorkspaceState& st) {
    if (st.selection.hoverCands.empty()) return true;
    if (st.selection.hoverCands.size() != 1) return false;
    const SelectionState::HitNode& n = st.selection.hits[st.selection.hoverCands[0]];
    return n.path.size() == 1 && n.path[0] == 0 && n.priority < 3;
}

// 取某路径的祖先链（根→自身）上的 (idx, active)

static std::vector<std::pair<int, bool>> ancestorChain(const WorkspaceState& st, const std::vector<int>& path) {
    std::vector<std::pair<int, bool>> chain;
    const ordered_json* cur = &st.preview.skeleton;
    for (size_t i = 0; i < path.size(); i++) {
        if (i > 0) {
            const ordered_json& kids = pr::member(*cur, "children");
            if (!kids.is_array() || path[i] >= static_cast<int>(kids.size())) break;
            cur = &kids[path[i]];
        }
        chain.emplace_back(pr::intOr(pr::member(*cur, "itemIndex"), -1),
                           pr::truthy(pr::member(*cur, "active")));
    }
    return chain;
}

// 对应 gui.py 的 _toggle_preview_node_visibility：
//   可见 → 隐藏它；不可见 → 沿祖先链清除 hidden，并对 active=false 的祖先登记 forcedVisible
void toggleNodeVisibility(WorkspaceState& st, const std::vector<int>& path) {
    const std::vector<std::pair<int, bool>> chain = ancestorChain(st, path);
    if (chain.empty()) return;
    bool visible = true;
    for (const auto& kv : chain) {
        if (!nodeVisibleWith(st.selection.hiddenNodes, st.selection.forcedVisibleNodes, kv.first, kv.second)) {
            visible = false;
            break;
        }
    }
    if (visible) {
        st.selection.hiddenNodes.insert(chain.back().first);
        st.selection.forcedVisibleNodes.erase(chain.back().first);
        char buf[256];
        std::snprintf(buf, sizeof(buf), "已隐藏节点 idx=%d", chain.back().first);
        st.logging.status = buf;
    } else {
        for (const auto& kv : chain) {
            st.selection.hiddenNodes.erase(kv.first);
            if (!kv.second) st.selection.forcedVisibleNodes.insert(kv.first);
        }
        char buf[256];
        std::snprintf(buf, sizeof(buf), "已显示节点 idx=%d", chain.back().first);
        st.logging.status = buf;
    }
    for (const auto& entry : chain) if (auto* n = tempReference(st, entry.first)) {
        n->visible = !st.selection.hiddenNodes.count(n->id) && (entry.second || st.selection.forcedVisibleNodes.count(n->id));
        st.selection.hiddenNodes.erase(n->id); st.selection.forcedVisibleNodes.erase(n->id);
    }

}

bool isPrefixPath(const std::vector<int>& prefix, const std::vector<int>& full) {
    if (prefix.size() > full.size()) return false;
    for (size_t i = 0; i < prefix.size(); i++) {
        if (prefix[i] != full[i]) return false;
    }
    return true;
}

// 按路径从骨架取回该节点条目
const ordered_json* nodeEntryByPath(const WorkspaceState& st, const std::vector<int>& path) {
    const ordered_json* cur = &st.preview.skeleton;
    for (size_t i = 1; i < path.size(); i++) {
        const ordered_json& kids = pr::member(*cur, "children");
        if (!kids.is_array() || path[i] >= static_cast<int>(kids.size())) return cur;
        cur = &kids[path[i]];
    }
    return cur;
}

// 节点 id 即为 prefab data 数组下标（Node::idx == 骨架 itemIndex），
// 与 export_prefab_node_slices / cocos_clipboard 的 nodeId 口径一致
int nodeItemIndexOf(const WorkspaceState& st, const std::vector<int>& path) {
    return pr::intOr(pr::member(*nodeEntryByPath(st, path), "itemIndex"), -1);
}

std::string nodeNameOf(const WorkspaceState& st, const std::vector<int>& path) {
    return pr::strOr(pr::member(*nodeEntryByPath(st, path), "name"), "");
}

// 调试用：按 itemIndex 在骨架中定位节点路径（与右键菜单同一语义，供脚本化验证）
bool findPathByItemIndex(const ordered_json& entry, std::vector<int>& path, int want) {
    if (pr::intOr(pr::member(entry, "itemIndex"), -1) == want) return true;
    const ordered_json& kids = pr::member(entry, "children");
    if (!kids.is_array()) return false;
    for (int i = 0; i < static_cast<int>(kids.size()); i++) {
        path.push_back(i);
        if (findPathByItemIndex(kids[i], path, want)) return true;
        path.pop_back();
    }
    return false;
}

static void collectTreeSelectionPaths(WorkspaceState& st, const ordered_json& entry, std::vector<int>& path) {
    if (path.size() == 1) refreshNodeSearch(st);
    if (!entry.is_object()) return;
    if (nodePassesSearch(st, entry)) st.panels.treeVisiblePaths.push_back(path);
    const auto& children = pr::member(entry, "children");
    if (!children.is_array() || children.empty()) return;
    const bool forceOpen = st.panels.expandTreePending && path.size() < st.panels.expandTreePath.size() &&
        isPrefixPath(path, st.panels.expandTreePath);
    const auto token = nodeSelectionToken(st, pr::intOr(pr::member(entry, "itemIndex"), -1));
    const auto saved = st.panels.treeNodeOpen.find(token);
    const bool open = st.panels.treeStateDocument.lock() == st.editDocument &&
        saved != st.panels.treeNodeOpen.end() && saved->second;
    if (!st.panels.nodeSearchBuf[0] && !forceOpen && !open) return;
    for (int i = 0; i < int(children.size()); ++i) {
        path.push_back(i);
        collectTreeSelectionPaths(st, children[i], path);
        path.pop_back();
    }
}

void stepTreeSelection(WorkspaceState& st, int step, bool shift , bool ctrl ) {
    // 属性页或收起面板时没有绘制树行，仍按保留的展开状态导航。
    if (st.panels.treeVisiblePaths.empty()) {
        std::vector<int> path{0};
        collectTreeSelectionPaths(st, st.preview.skeleton, path);
    }
    const auto& rows = st.panels.treeVisiblePaths;
    if (rows.empty()) return;
    int position = step > 0 ? -1 : int(rows.size());
    size_t ancestorDepth = 0;
    for (int i = 0; i < int(rows.size()); ++i) {
        if (isPrefixPath(rows[i], st.selection.selPath) && rows[i].size() > ancestorDepth) {
            position = i;
            ancestorDepth = rows[i].size();
        }
    }
    const int next = position + step;
    if (next < 0 || next >= int(rows.size())) return;
    if (shift) treeSelectNode(st, nodeItemIndexOf(st, rows[next]), ctrl, true);
    else selectByPath(st, rows[next], false);
    st.panels.ensureTreeSelectionVisibleFrames = 1;
}

// 按当前模式从「光标处的候选」里选出默认悬停项：
//   候选列表按文档序排列（_order_preview_hit_candidates）；默认项取元组最大者
//   （_preferred_preview_hit_candidate）；列表变化时把索引重置到默认项，
//   未变化时沿用索引并按长度取模（_update_preview_hover_candidates）。

static int preferredHitIndex(const WorkspaceState& st, const std::vector<int>& cands) {
    const auto& hits = st.selection.hits;
    int best = 0;
    for (int k = 1; k < static_cast<int>(cands.size()); k++) {
        if (hitPreferredGreater(hits[cands[k]], hits[cands[best]], st.selection.preferVisibleRenderable)) best = k;
    }
    return best;
}

int pickHoverIndex(WorkspaceState& st, const std::vector<int>& cands, bool listChanged) {
    if (cands.empty()) return -1;
    const int best = preferredHitIndex(st, cands);
    if (listChanged) return best;
    return st.selection.hoverIdx % static_cast<int>(cands.size());
}

// 候选按文档序（= 前序 order）排序

static void sortCandidatesByDocOrder(const std::vector<SelectionState::HitNode>& hits,
                              std::vector<int>& cands) {
    std::sort(cands.begin(), cands.end(),
              [&](int a, int b) { return hits[a].order < hits[b].order; });
}

// 文档坐标处的候选（按文档序）与默认项下标；无命中时 preferred = -1
void collectHitsAt(const WorkspaceState& st, float dx, float dy, std::vector<int>& cands,
                   int& preferred) {
    cands.clear();
    preferred = -1;
    for (int i = 0; i < static_cast<int>(st.selection.hits.size()); i++) {
        const SelectionState::HitNode& n = st.selection.hits[i];
        // Keep reference geometry for tree selection and gizmos, but let canvas input pass through it.
        if (isTempReference(st, n.itemIndex)) continue;
        if (n.r > n.l && n.b > n.t && std::isfinite(n.area) &&
            dx >= n.l && dx <= n.r && dy >= n.t && dy <= n.b) cands.push_back(i);
    }
    if (cands.empty()) return;
    sortCandidatesByDocOrder(st.selection.hits, cands);
    preferred = cands[preferredHitIndex(st, cands)];
}
}
