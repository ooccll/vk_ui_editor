#pragma once
#include "json.hpp"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <string>

namespace prefab_ai {
// Unknown is distinct from zero. All counts originate from CLI reports.
struct ContextUsage {
    std::optional<int64_t> used, capacity;
    std::string model;
    int64_t reportedAtMs = 0;

    static int64_t nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }
    static const nlohmann::ordered_json& field(const nlohmann::ordered_json& j, const char* key) {
        static const nlohmann::ordered_json empty;
        auto i = j.is_object() ? j.find(key) : j.end();
        return i == j.end() ? empty : *i;
    }
    static std::string text(const nlohmann::ordered_json& j, const char* key) {
        const auto& v = field(j, key); return v.is_string() ? v.get<std::string>() : "";
    }
    static std::optional<int64_t> count(const nlohmann::ordered_json& j, const char* key) {
        const auto& v = field(j, key);
        if (!v.is_number_integer()) return {};
        if (v.is_number_unsigned() && v.get<uint64_t>() > uint64_t(std::numeric_limits<int64_t>::max())) return {};
        auto n = v.get<int64_t>(); return n >= 0 ? std::optional<int64_t>(n) : std::nullopt;
    }
    nlohmann::ordered_json json() const {
        using J = nlohmann::ordered_json;
        return {{"used", used ? J(*used) : J()}, {"capacity", capacity ? J(*capacity) : J()},
            {"model", model}, {"reportedAtMs", reportedAtMs}};
    }
    static ContextUsage fromJson(const nlohmann::ordered_json& j) {
        ContextUsage r; r.used = count(j, "used"); r.capacity = count(j, "capacity");
        if (r.capacity && !*r.capacity) r.capacity.reset();
        r.model = text(j, "model"); r.reportedAtMs = count(j, "reportedAtMs").value_or(0); return r;
    }
    static std::string tokens(int64_t n) {
        auto s = std::to_string(n);
        for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
        return s;
    }
    std::string tooltip(const std::string& provider) const {
        std::ostringstream out;
        out << "上下文占用\n" << provider << " · " << (model.empty() ? "CLI 默认（型号暂未提供）" : model) << "\n";
        if (used && capacity) {
            const double percent = double(*used) / double(*capacity) * 100;
            out << "已用 " << std::fixed << std::setprecision(1) << percent << "% · 剩余 " << std::max(0.0, 100 - percent) << "%\n";
            out << tokens(*used) << " / " << tokens(*capacity) << " tokens\n剩余 " << tokens(*used < *capacity ? *capacity - *used : 0) << " tokens\n";
        } else {
            out << (used ? "已用 " + tokens(*used) + " tokens" : "已用量暂未提供") << "\n";
            out << (capacity ? "总容量 " + tokens(*capacity) + " tokens" : "总容量暂未提供") << "\n";
        }
        if (!reportedAtMs) out << "暂未提供上下文用量";
        else out << "数据来源：最近一次 CLI 上报（" << std::max<int64_t>(0, (nowMs() - reportedAtMs) / 1000) << " 秒前）";
        return out.str();
    }
};

// One tracker per CLI conversation; snapshots replace counts rather than adding
// repeated stream/assistant/result reports or unrelated model totals.
struct ContextUsageTracker {
    ContextUsage snapshot;
    nlohmann::ordered_json ksccUsage;
    std::string ksccMessage, ksccModel;

    void beginTurn() { ksccUsage = {}; ksccMessage.clear(); ksccModel.clear(); }
    bool report(const std::string& model, std::optional<int64_t> used, std::optional<int64_t> capacity) {
        if (capacity && !*capacity) capacity.reset();
        if (!used && !capacity) return false;
        if (model != snapshot.model) { snapshot.used.reset(); snapshot.capacity.reset(); }
        snapshot.model = model;
        if (used) snapshot.used = used;
        if (capacity) snapshot.capacity = capacity;
        snapshot.reportedAtMs = ContextUsage::nowMs(); return true;
    }
    bool codex(const nlohmann::ordered_json& data, const std::string& model) {
        const auto& usage = ContextUsage::field(data, "tokenUsage");
        // inputTokens already includes cached input; totalTokens includes output.
        return report(model, ContextUsage::count(ContextUsage::field(usage, "last"), "totalTokens"),
            ContextUsage::count(usage, "modelContextWindow"));
    }
    bool grok(const nlohmann::ordered_json& update, const std::string& model) {
        return report(model, ContextUsage::count(update, "used"), ContextUsage::count(update, "size"));
    }
    bool kscc(const nlohmann::ordered_json& frame, const std::string& fallbackModel) {
        using C = ContextUsage;
        const auto& parent = C::field(frame, "parent_tool_use_id");
        if (!parent.is_null()) return false; // Subagent calls are not the main window.
        const auto type = C::text(frame, "type");
        if (type == "result") {
            const auto& models = C::field(frame, "modelUsage");
            auto model = ksccModel.empty() ? fallbackModel : ksccModel;
            if (model.empty() && models.is_object() && models.size() == 1) model = models.begin().key();
            return report(model, {}, C::count(C::field(models, model.c_str()), "contextWindow"));
        }
        const auto& event = C::field(frame, "event");
        const auto eventType = C::text(event, "type");
        const auto& message = type == "assistant" ? C::field(frame, "message") : C::field(event, "message");
        const auto& usage = type == "assistant" || eventType == "message_start" ? C::field(message, "usage") : C::field(event, "usage");
        if ((type != "assistant" && (type != "stream_event" || (eventType != "message_start" && eventType != "message_delta"))) || !usage.is_object()) return false;
        const auto id = C::text(message, "id"), model = C::text(message, "model");
        if (eventType == "message_start" || (!id.empty() && id != ksccMessage) || (!model.empty() && model != ksccModel)) ksccUsage = nlohmann::ordered_json::object();
        if (!id.empty()) ksccMessage = id;
        if (!model.empty()) ksccModel = model;
        for (auto i = usage.begin(); i != usage.end(); ++i) ksccUsage[i.key()] = i.value();
        auto input = C::count(ksccUsage, "input_tokens");
        if (!input) return false;
        int64_t used = *input;
        for (const auto* key : {"cache_read_input_tokens", "cache_creation_input_tokens", "output_tokens"}) {
            auto n = C::count(ksccUsage, key);
            if (!n && ksccUsage.contains(key)) return false;
            if (n && *n > std::numeric_limits<int64_t>::max() - used) return false;
            used += n.value_or(0);
        }
        return report(ksccModel.empty() ? fallbackModel : ksccModel, used, {});
    }
};
}
