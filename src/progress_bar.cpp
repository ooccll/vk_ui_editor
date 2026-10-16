// progress_bar.cpp — 复刻引擎 CCProgressBar._updateBarStatus 的进度几何
//
// 引擎源码：engine/cocos2d/core/components/CCProgressBar.js 的 _updateBarStatus（126-192 行）。
// Creator 里改 progress 能看到进度条变化，就是因为它就地把 barSprite 所在节点（或 barSprite 的
// _fillRange）改掉；本工具原先只画 Sprite 自身的 _fillRange，从不读组件的 progress，故毫无反应。
//
// 只复刻 _updateBarStatus，不复刻 _initBarSprite：后者只在 Creator 里给 barSprite 赋值时执行一次，
// 效果已烘焙进序列化值（该 prefab 的 _N$totalLength=244 而 bar 节点宽 294 即可佐证它没被重跑），
// 复刻反而会二次改写节点尺寸。
#include "progress_bar.h"
#include "json_util.h"
#include "layout_trace.h"

#include <vector>

namespace pr {

namespace {

// 引擎 Mode 与 cc.Sprite.Type 的取值
constexpr int kModeHorizontal = 0;
constexpr int kModeVertical = 1;
constexpr int kModeFilled = 2;
constexpr int kSpriteTypeFilled = 3;

double clamp01(double value) {
    if (value < 0.0) return 0.0;
    if (value > 1.0) return 1.0;
    return value;
}

void collectNodes(Node* node, std::vector<Node*>& out) {
    out.push_back(node);
    for (Node* child : node->children) collectNodes(child, out);
}

// 组件对象索引 → 该组件及其所属节点。引擎取 barSprite.node，这里同口径优先用组件序列化的
// node 字段（Comp::owner 只在跨节点引用时才非空）。
struct ComponentSite {
    Node* node = nullptr;
    Comp* comp = nullptr;
};

} // namespace

void applyProgressBarLayout(Node* root) {
    if (root == nullptr) return;

    std::vector<Node*> nodes;
    collectNodes(root, nodes);

    std::map<int, ComponentSite> componentByIndex;
    for (Node* node : nodes) {
        for (Comp& comp : node->comps) {
            if (comp.sourceIndex < 0) continue;
            componentByIndex[comp.sourceIndex] = ComponentSite{comp.owner != nullptr ? comp.owner : node, &comp};
        }
    }

    for (Node* node : nodes) {
        Comp* bar = node->progressBar();
        if (bar == nullptr) continue;
        const auto barRef = componentByIndex.find(refId(member(bar->json(), "_N$barSprite")));
        if (barRef == componentByIndex.end()) continue;
        ComponentSite site = barRef->second;
        if (site.comp == nullptr || site.comp->type != "cc.Sprite") continue;
        Node* entity = site.node;
        if (entity == nullptr) continue;

        const ordered_json& data = bar->json();
        ordered_json& spriteData = *(site.comp->data);
        const int mode = intOr(member(data, "_N$mode"), kModeHorizontal);
        const double totalLength = numOr(member(data, "_N$totalLength"), 1.0);
        const double progress = clamp01(numOr(member(data, "_N$progress"), 1.0));
        const bool reverse = truthy(member(data, "_N$reverse"));
        const int spriteType = intOr(member(spriteData, "_type"), 0);
        const double actualLength = totalLength * progress;

        if (mode == kModeFilled) {
            if (spriteType != kSpriteTypeFilled) continue;   // 引擎在此只告警，不改动
            // 填充模式只把总值写进 barSprite.fillRange；componentObjects 是文档副本，渲染与状态
            // 导出都读它，改这里与引擎写 barSprite.fillRange 等价，且不会落回 Prefab。
            spriteData["_fillRange"] = reverse ? -actualLength : actualLength;
            continue;
        }
        if (spriteType == kSpriteTypeFilled) continue;       // 非填充模式要求 barSprite 非 FILLED

        // 引擎就地修改：锚点按模式取定，位置按新锚点相对旧锚点的偏移补偿，尺寸取进度长度。
        double anchorX = 0.0;
        double anchorY = 0.5;
        double width = actualLength;
        double height = entity->height;
        double totalWidth = totalLength;
        double totalHeight = entity->height;
        if (mode == kModeVertical) {
            anchorX = 0.5;
            anchorY = reverse ? 1.0 : 0.0;
            width = entity->width;
            height = actualLength;
            totalWidth = entity->width;
            totalHeight = totalLength;
        } else if (reverse) {
            anchorX = 1.0;
        }

        const double beforeX = entity->posX;
        const double beforeY = entity->posY;
        const double beforeWidth = entity->width;
        const double beforeHeight = entity->height;
        const double beforeAnchorX = entity->anchorX;
        const double beforeAnchorY = entity->anchorY;
        // 幂等：改完后锚点已等于目标锚点，二次调用偏移为 0，尺寸也重算为同一值。
        entity->posX += totalWidth * (anchorX - entity->anchorX);
        entity->posY += totalHeight * (anchorY - entity->anchorY);
        entity->anchorX = anchorX;
        entity->anchorY = anchorY;
        entity->width = width;
        entity->height = height;

        traceLayoutWrite(entity->idx, "x", "progress-bar", "cc.ProgressBar", bar->sourceIndex,
                         "_N$progress", beforeX, entity->posX);
        traceLayoutWrite(entity->idx, "y", "progress-bar", "cc.ProgressBar", bar->sourceIndex,
                         "_N$progress", beforeY, entity->posY);
        traceLayoutWrite(entity->idx, "width", "progress-bar", "cc.ProgressBar", bar->sourceIndex,
                         "_N$progress", beforeWidth, entity->width);
        traceLayoutWrite(entity->idx, "height", "progress-bar", "cc.ProgressBar", bar->sourceIndex,
                         "_N$progress", beforeHeight, entity->height);
        traceLayoutWrite(entity->idx, "anchorX", "progress-bar", "cc.ProgressBar", bar->sourceIndex,
                         "_N$progress", beforeAnchorX, entity->anchorX);
        traceLayoutWrite(entity->idx, "anchorY", "progress-bar", "cc.ProgressBar", bar->sourceIndex,
                         "_N$progress", beforeAnchorY, entity->anchorY);
    }
}

} // namespace pr