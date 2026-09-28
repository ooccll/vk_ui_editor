#pragma once
// diagnostics.h — 结构化诊断（事实输出，不进入对拍状态 JSON）
//
// 诊断回答"执行时发生了什么、发生在哪个对象上、属于哪个阶段"，供 AI 查询读取；
// 人类可读句子只是它的一个投影（stderr）。不生成结论、不生成修改建议。
#include "render_cli.h"

#include <map>
#include <string>
#include <vector>

namespace pr {

// 阶段取值（公开确定，不随调用方改变）：
//   input        读取/解析输入
//   layout       尺寸刷新、Widget/Layout、世界变换
//   text-measure 文本度量与字体解析
//   resource     资源（字体/图集/贴图）解析
//   raster       像素采集与落位
//   output       产物写出
struct Diagnostic {
    std::string level;      // "info" | "warning" | "error"
    std::string code;       // 稳定代码，例如 "font-unresolved"
    std::string phase;      // 见上
    std::string message;    // 人类可读（UTF-8）

    // 位置（可选；-1 表示未指定，不表示 0）
    int sourceObjectIndex = -1;    // 源数组节点索引（仅本次输入快照内有效）
    int componentIndex = -1;       // 组件在所属节点 components 列表中的位置
    int sourceComponentIndex = -1; // 组件序列化对象索引
    std::string componentType;
    std::string property;
    ordered_json details;          // 附加事实（uuid、计数等）；无则 null

    Diagnostic() = default;
    Diagnostic(std::string lvl, std::string c, std::string ph, std::string msg)
        : level(std::move(lvl)), code(std::move(c)), phase(std::move(ph)), message(std::move(msg)) {}
};

// 节点身份（由遍历编号与路径导出，仅本次查询结果内有效；与 state 的 id/uuid 口径一致）
struct NodeIdentity {
    std::string id;            // "node:N"
    std::string uuid;          // "preview-node:<sourceObjectIndex>"
    std::string path;          // 完整路径（可能重复）
    int pathOccurrence = 0;    // 同一路径的第几次出现（从 0 起）
    std::string parentId;      // 父节点 id；根为空
    int siblingIndex = 0;
};

using NodeIdentityMap = std::map<int, NodeIdentity>;   // key = sourceObjectIndex

// identities 非空时输出 node 子对象（id/path/pathOccurrence/sourceObjectIndex）；
// 为空时只输出 sourceObjectIndex。
ordered_json diagnosticToJson(const Diagnostic& d, const NodeIdentityMap* identities);

// stderr 人类可读行（UTF-8，末尾无换行）
std::string diagnosticLine(const Diagnostic& d);

} // namespace pr