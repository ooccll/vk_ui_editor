#pragma once
// slice_manifest.h — 切片 manifest 的骨架字段（对应 slice_exporter 的
// _bounds/_placement/_transform_to_manifest、_detect_node_kind、_alignment_to_text
// 以及 _collect_node_info 中不依赖文本/精灵导出的那部分）
//
// collectSliceSkeleton 传入非空 AssetIndex 时，会追加文本字段（_collect_label_text_info /
// _collect_rich_text_info，含 outline/shadow）与精灵字段（_collect_sprite_info 与 tint，
// 不含任何需要落盘的导出字段）。
#include "prefab_tree.h"

namespace pr {

class AssetIndex;

// 各字段按 Python round(x, n)（正确舍入到 n 位小数）计算
double roundDigits(double value, int digits);
ordered_json boundsToManifest(Node* node, double canvasH);
ordered_json placementToManifest(Node* node, double canvasH);
ordered_json transformToManifest(Node* node, double canvasH);
std::string detectNodeKind(Node* node);
std::string alignmentToText(int value);
bool hasMaskAncestor(Node* node);

// 组装单个节点的骨架字段（不含 children）；index 非空时追加 text / sprite / tint。
// nodeId 对应 Python 的 "node_{state.node_counter}"；localOpacity/effectiveOpacity 为
// 未取整的原始值（内部按 round(x,3) 落盘），visibleInOutput 对应 effectiveVisible。
ordered_json sliceNodeEntry(Node* node, const std::vector<int>& pathIndices, int siblingIndex,
                            double canvasH, const AssetIndex* index, const std::string& nodeId,
                            bool visibleInOutput, double localOpacity, double effectiveOpacity);

// 组装整棵骨架：id/name/type/kind/visible/active/effectiveVisible/opacity/
// effectiveOpacity/blendMode/bounds/boundsNoEffects/pathIndices/stackIndexTopFirst/
// itemIndex/allLocked/exportFile/transform/placement/components/children。
// index 非空时追加 text / sprite / tint（不含 exportFile 之外的导出字段与 slice9——
// 那些需要落盘，属于后续导出子系统）。
ordered_json collectSliceSkeleton(Node* root, double canvasH, const AssetIndex* index = nullptr);

} // namespace pr