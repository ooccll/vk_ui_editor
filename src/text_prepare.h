#pragma once
// text_prepare.h — 文本自有尺寸刷新（对应 renderer.prepare_text_layout / refresh_auto_label_sizes）
#include "asset_index.h"
#include "diagnostics.h"
#include "prefab_tree.h"

namespace pr {

struct TextRefresh {
    // 结构化诊断（无法度量、字体缺失等），由调用方输出，不进入对拍状态 JSON
    std::vector<Diagnostic>* diagnostics = nullptr;
    std::set<std::string> reported;   // 同一事实只报一次（布局期间文本刷新会被反复调用）

    void report(const Diagnostic& d) {
        if (diagnostics == nullptr) return;
        const std::string key = d.code + "|" + std::to_string(d.sourceObjectIndex) + "|"
            + d.componentType + "|" + std::to_string(d.componentIndex) + "|" + d.message;
        if (reported.insert(key).second) diagnostics->push_back(d);
    }
};

// 组件在节点 components 列表中的位置；找不到返回 -1（与 sourceObjectIndex 不混用）
int componentListIndex(const Node* node, const Comp* comp);

// 递归刷新文本组件自有尺寸（子节点先于自身，与参考实现一致）
void prepareTextLayout(Node* root, const AssetIndex& index, TextRefresh& refresh);

// 对应 renderer.refresh_auto_label_sizes：Widget 之后对自动尺寸 Label 再刷一次
bool refreshAutoLabelSizes(Node* root, const AssetIndex& index, TextRefresh& refresh);

// 对应 renderer._label_layout_for_node：算完整 LabelLayout 并给出实际落到的字体文件
// （绘制路径在"存储的 layout 与当前节点尺寸不一致"时要按同一口径重算）
bool labelLayoutForNode(Node* node, const AssetIndex& index, TextRefresh& refresh,
                        LabelLayout& layout, std::string& fontFile);

} // namespace pr