#pragma once
// slice_manifest.h — 切片 manifest 的骨架字段（对应 slice_exporter 的
// _bounds/_placement/_transform_to_manifest、_detect_node_kind、_alignment_to_text
// 以及 _collect_node_info 中不依赖文本/精灵导出的那部分）
#include "prefab_tree.h"

namespace pr {

// 各字段按 Python round(x, n)（正确舍入到 n 位小数）计算
ordered_json boundsToManifest(Node* node, double canvasH);
ordered_json placementToManifest(Node* node, double canvasH);
ordered_json transformToManifest(Node* node, double canvasH);
std::string detectNodeKind(Node* node);
std::string alignmentToText(int value);
bool hasMaskAncestor(Node* node);

// 组装整棵骨架：id/name/type/kind/visible/active/effectiveVisible/opacity/
// effectiveOpacity/blendMode/bounds/boundsNoEffects/pathIndices/stackIndexTopFirst/
// itemIndex/allLocked/exportFile/transform/placement/components/children。
// 文本与精灵相关字段（text/sprite/slice9/tint/exportFile 等）不在此范围内。
ordered_json collectSliceSkeleton(Node* root, double canvasH);

} // namespace pr