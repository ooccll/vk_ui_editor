#pragma once
// result_envelope.h — AI 查询的统一结果外壳（F01）
//
// 外壳回答"返回的是什么对象、哪个坐标空间、计算到哪一步、哪些结论不能下"。
// 只报告事实与执行契约；ok 表示命令执行成功，不表示界面好坏。
#include "diagnostics.h"

#include <string>
#include <vector>

namespace pr {

// 输入文件身份：足以检查查询之后文件是否变化，且不依赖临时副本路径
struct InputIdentity {
    std::string prefab;     // 解析后的绝对路径（UTF-8）
    bool exists = false;
    long long bytes = -1;
    std::string mtimeUtc;   // ISO8601 UTC；取不到时为空
    std::string sha256;     // 取不到时为空
    std::string prefabUuid; // 同目录 <prefab>.meta 的 uuid；无则空
    std::string error;      // 非空表示身份不完整的原因（不参与数值比较）
};

InputIdentity makeInputIdentity(const std::string& prefabPath);

// 执行状态：哪些阶段已计算。未计算的阶段是事实，不当作"没有变化/没有内容"
struct ExecutionState {
    bool layoutCalculated = false;
    bool textMeasured = false;
    bool resourceResolved = false;
    bool pixelCollected = false;
    bool paintCalculated = false;
    int paintedNodeCount = 0;
    int textComponentCount = 0;    // 参与本次请求范围的 Label/RichText 组件数
    int spriteComponentCount = 0;  // 参与本次请求范围的 Sprite 组件数
};

struct Artifact {
    std::string kind;
    std::string path;
    std::string format;
    bool attempted = false;
    bool written = false;
    bool exists = false;
    int width = 0;
    int height = 0;
    std::string error;
};

struct EnvelopeError {
    bool present = false;
    std::string code;
    std::string message;
    ordered_json details;   // null 表示无
};

struct ResultEnvelope {
    std::string command;
    bool ok = true;
    int exitCode = 0;
    bool strict = false;

    InputIdentity input;
    double canvasW = 1600.0;
    double canvasH = 900.0;
    double scale = 1.0;
    ExecutionState execution;

    ordered_json data;                    // 对象；默认空对象 {}
    EnvelopeError error;
    std::vector<Diagnostic> diagnostics;
    std::vector<ordered_json> unknowns;   // 逐项，固定顺序
    std::vector<Artifact> artifacts;
};

// canvas / coordinateSpace 的公开描述（世界坐标不随 scale 改变）
ordered_json canvasJson(double width, double height, double scale);
ordered_json coordinateSpaceJson(double width, double height, double scale);

// 组装外壳（identities 用于把诊断里的 sourceObjectIndex 补成 id/path）
ordered_json buildResultEnvelope(const ResultEnvelope& r, const NodeIdentityMap* identities);

// 输出外壳到 stdout（pretty 时缩进）；返回外壳推导出的最终退出码
int emitResultEnvelope(const ResultEnvelope& r, const NodeIdentityMap* identities, bool pretty);

} // namespace pr