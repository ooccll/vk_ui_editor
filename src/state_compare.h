#pragma once
// state_compare.h — 引擎参考态 vs 本工具预览态的逐字段比较（对应 state_compare_v2.py + state_diff.py）
//
// 工具只输出事实：差异与覆盖率分档计数、示例、量级统计。不读取白名单、不做
// 通过/失败判定——哪些差异可接受由调用方判断。
#include "diagnostics.h"
#include "prefab_tree.h"

namespace pr {

struct BatchOptions {
    double canvasW = 1600.0;
    double canvasH = 900.0;
    int limit = 0;
    std::vector<std::string> only;              // prefab 相对路径（可省 .prefab）
    std::vector<Diagnostic>* diagnostics = nullptr;
    std::function<void(const std::string&)> progress;   // 进度回调（可为空）
};

// 单文件比较（cocos_state 为引擎参考态，preview_state 为本工具预览态）
ordered_json compareStatesV2(const ordered_json& cocosState, const ordered_json& previewState);

// 批量：遍历 cocosStateRoot 下的 *.state.json，对每个算出预览态并比较，写预览态与报告
ordered_json runBatch(const std::string& cocosStateRoot, const std::string& prefabRoot,
                      const std::string& outputRoot, const std::string& reportPath,
                      const BatchOptions& options);

} // namespace pr