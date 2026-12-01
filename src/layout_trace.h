#pragma once
// layout_trace.h — 布局写入轨迹采集（F03）
//
// 采集器只在计算过程里记录"谁改了什么"（轴、阶段、来源组件、输入字段、前值/后值），
// 不参与任何计算。未开启时所有记录点只是一次空指针判断，计算与像素完全不变
// （对应清单 4.6：开关采集不得改变静态状态与 PNG）。
#include <string>
#include <vector>

namespace pr {

struct LayoutWrite {
    int nodeIndex = -1;          // 源数组节点索引（本次输入快照内有效）
    std::string axis;            // width | height | x | y | anchorX | anchorY | widgetMargin
    std::string stage;           // sprite-size | text-measure | auto-label | widget | widget-size-anchor |
                                 // layout | widget-writeback
    std::string componentType;   // 来源组件类型；无则空
    int sourceComponentIndex = -1;
    std::string field;           // 触发写入的输入字段（或写回的边距键）
    double before = 0.0;
    double after = 0.0;
    bool changed = false;
};

struct LayoutTrace {
    std::vector<LayoutWrite> writes;
};

// 当前激活的采集器；nullptr 表示不采集
LayoutTrace* activeLayoutTrace();
void setActiveLayoutTrace(LayoutTrace* trace);

// 可嵌套，异常离开时恢复同一线程先前的采集器。
class ScopedLayoutTrace {
    LayoutTrace* previous_;
public:
    explicit ScopedLayoutTrace(LayoutTrace* trace) : previous_(activeLayoutTrace()) { setActiveLayoutTrace(trace); }
    ~ScopedLayoutTrace() { setActiveLayoutTrace(previous_); }
    ScopedLayoutTrace(const ScopedLayoutTrace&) = delete;
    ScopedLayoutTrace& operator=(const ScopedLayoutTrace&) = delete;
};

// 记录点：仅当采集开启时写入
void traceLayoutWrite(int nodeIndex, const char* axis, const char* stage,
                      const char* componentType, int sourceComponentIndex,
                      const char* field, double before, double after);

} // namespace pr
