#pragma once
// Compiled only into the standalone native test driver, never the shipped GUI.
#include "third_party/nlohmann/json.hpp"
#include <atomic>
#include <mutex>
#include <vector>
#include <string>
namespace svn_test {
inline std::atomic<int> active{0}, peak{0};
inline std::mutex mutex;
inline std::vector<std::vector<std::string>> commands;
struct ProcessProbe {
    explicit ProcessProbe(const std::vector<std::string>& args) {
        int n = ++active, old = peak.load();
        while (n > old && !peak.compare_exchange_weak(old, n)) {}
        std::lock_guard<std::mutex> lock(mutex); commands.push_back(args);
    }
    ~ProcessProbe() { --active; }
};
inline nlohmann::ordered_json report() {
    std::lock_guard<std::mutex> lock(mutex);
    return {{"calls", commands.size()}, {"peak", peak.load()}, {"active", active.load()}, {"commands", commands}};
}
}
