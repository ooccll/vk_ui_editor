#include "ai_context_usage.h"
#include <iostream>
#include <stdexcept>
using namespace prefab_ai;
using J = nlohmann::ordered_json;
static void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
int main() {
    try {
        ContextUsageTracker t;
        check(!t.snapshot.used && !t.snapshot.capacity && !t.snapshot.reportedAtMs, "unknown is not zero");
        check(t.snapshot.tooltip("Codex").find("0.0%") == std::string::npos, "unknown tooltip has no percentage");
        check(t.codex({{"tokenUsage", {{"last", {{"totalTokens", 32000}, {"cachedInputTokens", 20000}}}, {"total", {{"totalTokens", 999999}}}, {"modelContextWindow", 128000}}}}, "a"), "Codex usage");
        check(t.snapshot.used == 32000 && t.snapshot.capacity == 128000, "Codex last total, no double cache or cumulative total");
        auto tip = t.snapshot.tooltip("Codex");
        check(tip.find("25.0%") != std::string::npos && tip.find("32,000 / 128,000") != std::string::npos, "tooltip example");
        check(tip.find("\n剩余 ") == std::string::npos && tip.find("数据来源") == std::string::npos && tip.find("上报") == std::string::npos, "tooltip omits remaining token count and source");
        check(t.grok({{"used", 8000}, {"size", 128000}}, "a") && t.snapshot.used == 8000, "compaction can decrease");
        check(t.grok({{"used", 0}, {"size", 128000}}, "a") && t.snapshot.used == 0, "real zero");
        check(t.grok({{"used", 32000}}, "b") && !t.snapshot.capacity && t.snapshot.model == "b", "model switch drops old capacity");
        check(t.snapshot.tooltip("Grok").find("总容量暂未提供") != std::string::npos, "partial tooltip");
        check(!t.grok({{"used", -2}, {"size", 0}}, "b"), "negative count and zero capacity rejected");
        check(!t.grok({{"used", "32000"}, {"size", 1.5}}, "b"), "wrong field types rejected");
        check(!t.grok({{"used", UINT64_MAX}}, "b"), "unsigned overflow rejected");
        t = {};
        J input = {{"input_tokens", 25000}, {"cache_read_input_tokens", 5000}, {"cache_creation_input_tokens", 1000}, {"output_tokens", 0}};
        auto start = J{{"type", "stream_event"}, {"event", {{"type", "message_start"}, {"message", {{"id", "m1"}, {"model", "actual"}, {"usage", input}}}}}};
        check(t.kscc(start, "alias") && t.snapshot.used == 31000 && t.snapshot.model == "actual", "kscc actual model and disjoint cache buckets");
        auto delta = J{{"type", "stream_event"}, {"event", {{"type", "message_delta"}, {"usage", {{"output_tokens", 1000}}}}}};
        check(t.kscc(delta, "alias") && t.snapshot.used == 32000, "partial stream delta retains input");
        input["output_tokens"] = 1000;
        auto assistant = J{{"type", "assistant"}, {"message", {{"id", "m1"}, {"model", "actual"}, {"usage", input}}}};
        check(t.kscc(assistant, "alias") && t.snapshot.used == 32000, "assistant duplicate is not added");
        auto result = J{{"type", "result"}, {"usage", {{"input_tokens", 999999}}}, {"modelUsage", {{"actual", {{"contextWindow", 128000}}}, {"other", {{"contextWindow", 999999}}}}}};
        check(t.kscc(result, "alias") && t.snapshot.used == 32000 && t.snapshot.capacity == 128000, "result capacity belongs to main model; aggregate ignored");
        assistant["parent_tool_use_id"] = "subagent";
        assistant["message"]["usage"]["input_tokens"] = 999999;
        check(!t.kscc(assistant, "alias") && t.snapshot.used == 32000, "subagent excluded");
        t.beginTurn();
        check(!t.kscc(delta, "alias") && t.snapshot.used == 32000, "output-only delta cannot reuse previous turn input");
        auto changed = start; changed["event"]["message"]["model"] = "new-model";
        check(t.kscc(changed, "alias") && !t.snapshot.capacity, "kscc new model drops old capacity");
        auto invalid = changed; invalid["event"]["message"]["usage"]["cache_read_input_tokens"] = -1;
        check(!t.kscc(invalid, "alias"), "invalid cache count rejected");
        auto restored = ContextUsage::fromJson(t.snapshot.json());
        check(restored.used == t.snapshot.used && restored.model == t.snapshot.model && restored.reportedAtMs > 0, "snapshot roundtrip");
        ContextUsage over; over.used = 200000; over.capacity = 128000;
        check(over.tooltip("Grok").find("剩余 0.0%") != std::string::npos, "overflow usage has no negative remainder");
        std::cout << "PASS context usage parsing and presentation" << std::endl;
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL " << e.what() << std::endl; return 1; }
}
