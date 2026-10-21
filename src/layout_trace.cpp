// layout_trace.cpp — 每线程布局写入轨迹采集；未设置时不产生任何记录
#include "layout_trace.h"

namespace pr {

namespace {
thread_local LayoutTrace* gTrace = nullptr;
}

LayoutTrace* activeLayoutTrace() { return gTrace; }

void setActiveLayoutTrace(LayoutTrace* trace) { gTrace = trace; }

void traceLayoutWrite(int nodeIndex, const char* axis, const char* stage,
                      const char* componentType, int sourceComponentIndex,
                      const char* field, double before, double after) {
    if (gTrace == nullptr) return;
    LayoutWrite w;
    w.nodeIndex = nodeIndex;
    w.axis = axis != nullptr ? axis : "";
    w.stage = stage != nullptr ? stage : "";
    w.componentType = componentType != nullptr ? componentType : "";
    w.sourceComponentIndex = sourceComponentIndex;
    w.field = field != nullptr ? field : "";
    w.before = before;
    w.after = after;
    w.changed = before != after;
    gTrace->writes.push_back(std::move(w));
}

} // namespace pr
