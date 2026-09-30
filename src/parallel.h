// parallel.h — 极小的「按行并行」助手
//
// 渲染链路的逐像素循环（合成、着色、重采样、翻转、遮罩）里，每一行只读写自己那一行，
// 行与行之间没有共享可写状态。把这个前提下的循环按行切给多个线程，算术表达式一字不动，
// 因此结果是逐位一致的——并行只改变「谁算哪几行」，不改变任何像素值。
#pragma once

#include <algorithm>
#include <thread>
#include <vector>

namespace pr {

// 线程数上限：并发度再高对此处的内存带宽型负载也无收益，封顶 8 避免小机器外的情况失控
inline int parallelThreads() {
    static const int count = [] {
        const unsigned hw = std::thread::hardware_concurrency();
        const int capped = hw == 0 ? 1 : static_cast<int>(std::min<unsigned>(hw, 8u));
        return capped < 1 ? 1 : capped;
    }();
    return count;
}

// 把 [0, totalRows) 切成若干段，每段交给一个线程执行 fn(beginRow, endRow)。
// 行数不足（或只有单核）时直接串行调用 fn(0, totalRows)，不为小图付线程调度开销。
// 要求：fn 只写 [beginRow, endRow) 覆盖的行，且不与其他段共享可写状态。
// minRowsPerThread 供「条目少但每条很重」的场景调低（例如逐个解码图片）。
template <typename Fn>
void parallelRows(int totalRows, Fn&& fn, int minRowsPerThread = 32) {
    if (totalRows <= 0) return;
    const int threads = parallelThreads();
    if (threads <= 1 || totalRows < minRowsPerThread * 2) {
        fn(0, totalRows);
        return;
    }
    const int parts = std::min(threads, (totalRows + minRowsPerThread - 1) / minRowsPerThread);
    if (parts <= 1) {
        fn(0, totalRows);
        return;
    }
    const int chunk = (totalRows + parts - 1) / parts;
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(parts) - 1);
    for (int i = 1; i < parts; i++) {
        const int begin = i * chunk;
        if (begin >= totalRows) break;
        const int end = std::min(totalRows, begin + chunk);
        workers.emplace_back([&fn, begin, end] { fn(begin, end); });
    }
    fn(0, std::min(totalRows, chunk));   // 主线程也承担一段
    for (std::thread& worker : workers) worker.join();
}

} // namespace pr
