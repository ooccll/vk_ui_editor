#pragma once
#include "editor_common.h"

namespace editor {

struct AutomationState {
    std::deque<std::string> referenceFileChoices; // Scripted file dialog results for GUI tests.
    std::deque<std::vector<std::string>> aiFileChoices;
    std::map<std::string, ImVec4> testControls;
    std::vector<ordered_json> testEvents;
    float inspectorScrollRequest = -1;
    std::string spawnProbe;       // 测试用：新开子实例时让它把解析结果写入该文件（子侧 --probe-dump）
    bool treeSelectedRowSeen = false;     // 树里出现过并选中了当前选中行（测试用）
    float treeScrollX = 0.0f;             // 节点树横向滚动位置/上限（测试用，配合 --shift-wheel）
    float treeScrollMaxX = 0.0f;
    std::string labelFullTextTip;
    std::string buttonHoverTip;
    std::string lastHoverName;            // 最后一帧的悬停节点/动态控件名（测试用）
    float lastHoverDocX = 0.0f;           // 最后一帧悬停点的文档坐标（测试用）
    float lastHoverDocY = 0.0f;
    std::string hoverBatch;               // --hover-batch：批量核对默认悬停项
    bool hoverBatchDone = false;
};
}
