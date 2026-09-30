// prof.h — 性能打点（设 PREFAB_PROFILE=1 时向 stderr 输出各阶段耗时）
//
// 未开启时 ProfScope 构造/析构都只做一次静态布尔判断，不取时钟。
#pragma once

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace pr {

inline bool profEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("PREFAB_PROFILE");
        return env != nullptr && env[0] == '1';
    }();
    return on;
}

class ProfScope {
public:
    explicit ProfScope(const char* name) : label_(name) {
        if (profEnabled()) started_ = std::chrono::steady_clock::now();
    }
    ~ProfScope() {
        if (!profEnabled()) return;
        const double ms =
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started_)
                .count() /
            1000.0;
        std::fprintf(stderr, "[prof] %-32s %8.1f ms\n", label_.c_str(), ms);
    }
    // 分段标记：输出上一段（label_）的耗时并切换到下一段。用于在不重排缩进的前提下
    // 把一段长流程拆开计时。
    void mark(const char* finishedLabel, const char* nextLabel) {
        if (!profEnabled()) return;
        const auto now = std::chrono::steady_clock::now();
        const double ms =
            std::chrono::duration_cast<std::chrono::microseconds>(now - started_).count() / 1000.0;
        std::fprintf(stderr, "[prof] %-32s %8.1f ms\n", finishedLabel, ms);
        label_ = nextLabel;
        started_ = now;
    }
    ProfScope(const ProfScope&) = delete;
    ProfScope& operator=(const ProfScope&) = delete;

private:
    std::string label_;
    std::chrono::steady_clock::time_point started_{};
};

inline uint64_t profNowNs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// 累计打点：把同一段代码的多次耗时（例如每个精灵的解析/着色/合成）累加到同一个计数器，
// 由调用方在合适时机用 profReportAccum 汇总输出。未开启打点时零开销。
class ProfAccum {
public:
    explicit ProfAccum(std::atomic<uint64_t>& counter) : counter_(&counter) {
        if (profEnabled()) started_ = profNowNs();
    }
    ~ProfAccum() {
        if (started_ != 0) counter_->fetch_add(profNowNs() - started_, std::memory_order_relaxed);
    }
    ProfAccum(const ProfAccum&) = delete;
    ProfAccum& operator=(const ProfAccum&) = delete;

private:
    std::atomic<uint64_t>* counter_ = nullptr;
    uint64_t started_ = 0;
};

// 输出累计耗时并清零
inline void profReportAccum(const char* label, std::atomic<uint64_t>& counter) {
    if (!profEnabled()) return;
    const double ms = static_cast<double>(counter.exchange(0)) / 1e6;
    std::fprintf(stderr, "[prof] %-32s %8.1f ms\n", label, ms);
}

} // namespace pr