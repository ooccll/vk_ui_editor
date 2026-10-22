#pragma once
#include "prefab_cli.h"
#include <atomic>
#include <functional>

namespace atlas {
struct Request {
    bool pack = true, recursive = false, overwrite = false, rightClick = false;
    std::vector<std::string> inputs;
    std::string output, name;
};
using Progress = std::function<void(const std::string&, int, int)>;
// Inspection only enumerates inputs and destinations; it never creates output files.
ordered_json inspect(const Request& request);
ordered_json inventory(const Request& request);
ordered_json run(const Request& request, const std::atomic<bool>& cancel, Progress progress);
enum class MetaSyncStatus { Unchanged, Synced, Deferred, Failed };
struct MetaSyncResult {
    MetaSyncStatus status = MetaSyncStatus::Unchanged;
    std::string error;
    uint64_t retryMs = 0;
};
// Owned by one background scan at a time. First observation never writes: the
// same file set must remain stable for at least 500ms before it is imported.
struct MetaSyncState {
    struct Entry { std::string signature; uint64_t observedAt = 0; bool complete = false; };
    std::map<std::wstring, Entry> entries;
};
MetaSyncResult syncCreatorMeta(const std::string& pngPath, MetaSyncState& state);
struct MetaSyncBatch {
    int synced = 0;
    uint64_t retryMs = 0;
    std::map<std::string, std::string> errors;
};
MetaSyncBatch syncCreatorMetas(const std::vector<std::string>& atlasRoots, MetaSyncState& state);
// Synchronize packed atlas metadata first, then export frame JSON. Never repacks textures.
ordered_json refreshAll(const std::string& projectRoot, const std::atomic<bool>& cancel, Progress progress);
ordered_json configuration(bool pack = true, const std::string& preferred = {});
}
