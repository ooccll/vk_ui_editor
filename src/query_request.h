#pragma once
// query_request.h — query 的请求协议：select / include / context（F02）
//
// 只做解析与严格校验，以及"条件是否命中"的判定和按组投影；选择口径全部由调用方
// 在请求里显式给出。工具不推断重要性、不排序推荐、不做相关性评分。
#include "prefab_tree.h"

#include <string>
#include <vector>

namespace pr {

struct SelectCondition {
    std::string field;        // name/path/componentType/text/spriteFrameUuid/parentName/
                             // parentPath/property/effectiveProperty/sourceObjectIndex/
                             // activeInHierarchy
    std::string op;           // exact | contains | prefix | suffix | exists
    ordered_json value;       // exists 时不用
    bool hasValue = false;
    std::string component;    // property 用：组件类型
    std::string key;          // property / effectiveProperty 用
};

// 测量端点（F04）：选择器三选一 + 口径。第一步只支持 basis=layout。
struct MeasureEndpoint {
    std::string basis = "layout";
    bool hasSourceObjectIndex = false;
    int sourceObjectIndex = -1;
    bool hasId = false;
    std::string id;
    bool hasPath = false;
    std::string path;
    bool hasPathOccurrence = false;
    int pathOccurrence = 0;
};

struct MeasureRequest {
    std::string id;
    MeasureEndpoint a;
    MeasureEndpoint b;
};

struct QueryRequest {
    bool selectApplied = false;
    std::vector<SelectCondition> all;
    std::vector<SelectCondition> any;
    std::vector<std::string> include = {"layout"};   // 组名（identity 恒含，不出现在这里）
    std::string context = "none";                    // none | ancestors | related
    std::vector<MeasureRequest> measures;             // 显式端点测量（与 select 相互独立）
};

// 节点视图：源节点树 + state 里对应的节点项（顺序、身份、路径都取自 state，保证与
// state 口径逐值一致）。declared/writes/textFacts 供对应 include 组使用，可为空。
struct QueryNodeView {
    Node* node = nullptr;
    const ordered_json* state = nullptr;
    int sourceObjectIndex = -1;
    const ordered_json* declared = nullptr;    // 布局前的声明快照
    const ordered_json* writes = nullptr;      // 该节点的布局写入链
    const ordered_json* textFacts = nullptr;   // 文本排版与溢出事实（F05）
    const ordered_json* resourceFacts = nullptr;   // 资源解析与尺寸来源（F06）
    // 编辑器内存查询可提供完整声明；不受渲染树的组件覆盖范围限制。
    const ordered_json* document = nullptr;
    const ordered_json* declaredNode = nullptr;
};

// 支持的 include 组（identity 恒含，不在此列）
const std::vector<std::string>& supportedIncludeGroups();
// 支持的 effectiveProperty 键
const std::vector<std::string>& supportedEffectiveKeys();

// 严格校验请求体；失败时写 errorCode/errorMessage 并返回 false
bool parseQueryRequest(const ordered_json& body, QueryRequest& out,
                       std::string& errorCode, std::string& errorMessage);

// 条件命中判定。未筛选（selectApplied=false）时恒返回未命中。
// reasons 追加命中的条件描述（供 matchReasons 输出）。
bool matchNode(const QueryNodeView& view, const QueryRequest& req,
               std::vector<std::string>& reasons);

// 条件回执（规范形式，只含实际出现的键）
ordered_json conditionJson(const SelectCondition& cond);

// 按 include 组投影；roles/matchReasons 由调用方给出
ordered_json projectNode(const QueryNodeView& view, const QueryRequest& req,
                         const std::vector<std::string>& roles, bool matched,
                         const std::vector<std::string>& reasons,
                         const std::vector<std::string>& childIds);

} // namespace pr
