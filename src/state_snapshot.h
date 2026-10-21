#pragma once
// state_snapshot.h — 静态节点状态导出（对应参考实现的 state_snapshot.py）
#include "prefab_tree.h"

namespace pr {

// 与静态快照同口径的单节点有效几何，不读取文件、不遍历子树。
ordered_json buildNodeGeometryState(Node* node, double canvasW, double canvasH);

// 产出 schema = prefab-preview-static-node-state 的状态对象
ordered_json buildPreviewState(Node* root, double canvasW, double canvasH,
                               const std::string& prefabPath);

// UTC 时间戳，毫秒精度、以 Z 结尾
std::string isoNowUtc();

// 同目录 <prefab>.meta 的 uuid；无 meta 或读不出时返回空串
std::string prefabUuidOf(const std::string& prefabPath);

// 组件静态字段表（对应 state_snapshot.COMPONENT_V2_FIELD_SOURCES）：
// 比较器按字段名遍历，字段名已按字典序排序
std::vector<std::string> sortedComponentStaticFields(const std::string& type);
// 该组件类型是否有静态字段覆盖（coverage 为 static-fields / identity-only 的判据）
bool isStaticFieldComponent(const std::string& type);

} // namespace pr
