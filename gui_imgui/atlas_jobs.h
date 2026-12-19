#pragma once
#include "prefab_cli.h"
#include <atomic>
#include <functional>
#include <memory>

namespace atlas {
inline constexpr const char* kHdAtlasUnsupported = "HD 工程暂不支持此图集操作";
inline bool isHdAtlasDestination(const fs::path& path) {
    return !path.empty() && !pr::hdProjectRoot(path.u8string()).empty();
}

struct Request {
    bool pack = true, recursive = false, overwrite = false, rightClick = false;
    std::vector<std::string> inputs;
    std::string output, name;
    // Current Creator project, supplied by the UI/command host for installer discovery.
    std::string projectRoot;
    // Nonempty only for Texture conversion/import jobs. Derive the allowed root from
    // this project, and publish the original PNG beside its KTX.
    std::string textureProject;
};
std::string textureRoot(const std::string& projectRoot);
bool isTextureDirectory(const std::string& projectRoot, const std::string& path);
// Create or repair Creator folder .meta files for folder and its missing ancestors
// below assetRoot (Texture or client/mui/UIAtlas2). assetRoot itself is never touched.
bool ensureCreatorFolderMetas(const std::string& folder, const std::string& assetRoot, std::string& error);
// Keep the importer identity database in step with successful browser moves/deletes.
void relocateCreatorIdentities(const std::vector<std::pair<std::string, std::string>>& moves);
void renameCreatorTextureFrame(const std::string& png);
Request textureImportRequest(const std::string& projectRoot, const std::string& output,
                             const std::vector<std::string>& inputs, bool overwrite = false);
// Packing reports completed workflow stages; conversion/refresh report item counts.
inline constexpr int kPackProgressStages = 6;
using Progress = std::function<void(const std::string&, int, int)>;
// Inspection only enumerates inputs and destinations; it never creates output files.
ordered_json inspect(const Request& request);
ordered_json inventory(const Request& request);
// Read-only, nonrecursive Texture preflight; SVN is authoritative when available.
ordered_json textureChanges(const std::string& projectRoot, const std::string& directory,
                            const std::shared_ptr<std::atomic<bool>>& cancel);
bool textureConversionMatches(const std::string& projectRoot, const std::string& pngPath,
                              const std::atomic<bool>& cancel);
ordered_json run(const Request& request, const std::atomic<bool>& cancel, Progress progress);
enum class MetaSyncStatus { Unchanged, Synced, Deferred, Failed, Cancelled };
struct MetaSyncStats { uint64_t visited = 0, cacheHits = 0, checked = 0; };
struct MetaSyncOptions {
    const std::atomic<bool>* cancel = nullptr;
    MetaSyncStats* stats = nullptr;
    // Empty disables disk caching (standalone maintenance/tests).
    std::string cacheDirectory, projectRoot;
};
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
    std::string cacheFile;
    bool cacheLoaded = false, cacheDirty = false;
    uint64_t lastSavedAt = 0, completedSinceSave = 0;
};
MetaSyncResult syncCreatorMeta(const std::string& pngPath, MetaSyncState& state, const MetaSyncOptions& options = {});
struct MetaSyncBatch {
    int synced = 0;
    uint64_t retryMs = 0;
    std::map<std::string, std::string> errors;
    MetaSyncStats stats;
    bool cancelled = false;
    double elapsedMs = 0;
    std::string cacheError;
};
MetaSyncBatch syncCreatorMetas(const std::vector<std::string>& atlasRoots, MetaSyncState& state, const MetaSyncOptions& options = {});
// Synchronize Creator META, publish JSON + META, then run the project's original
// sprite-name indexer. index_status is succeeded/failed/skipped; counts are atlases only.
// Partial atlas failures preserve old JSON and still regenerate the game index.
ordered_json refreshAll(const std::string& projectRoot, const std::atomic<bool>& cancel, Progress progress, bool indexOnly = false);
ordered_json configuration(bool pack = true, const std::string& preferred = {}, const std::string& projectRoot = {});
}
