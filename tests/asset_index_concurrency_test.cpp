// zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O0 -w
//   -DPREFAB_ASSET_INDEX_TESTING -I. -Isrc -Ithird_party/nlohmann
//   tests/asset_index_concurrency_test.cpp src/asset_index.cpp src/util.cpp
//   -o gui_imgui/build/asset_index_concurrency_test.exe
#include "asset_index.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <windows.h>

namespace {
std::mutex hookMutex;
std::function<void(const char*, const std::string&)> hook;

void require(bool value, const char* message) {
    if (!value) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::abort(); // A broken lock test must not block in a future destructor.
    }
}

template<class T> void waitReady(const std::future<T>& value, const char* message) {
    require(value.wait_for(std::chrono::seconds(10)) == std::future_status::ready, message);
}

void setHook(std::function<void(const char*, const std::string&)> next = {}) {
    std::lock_guard<std::mutex> lock(hookMutex);
    hook = std::move(next);
}

void write(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::string error;
    require(writeFileBin(path, bytes, error), "write isolated fixture");
}

std::string fixture(const fs::path& root, const std::string& name) {
    const fs::path project = root / name / "tools" / "CocosCreator" / "project";
    write(project / "assets" / "Prefab" / "sample.prefab", "[]");
    write(project / "assets" / "font.ttf", "isolated font bytes");
    write(project / "assets" / "font.ttf.meta", "{\"uuid\":\"old-font\"}");
    return (project / "assets" / "Prefab" / "sample.prefab").u8string();
}

bool keyHas(const std::string& key, const char* name) {
    return key.find(std::string("/") + name + "/") != std::string::npos;
}

size_t diskCacheCount() {
    size_t count = 0;
    for (const auto& entry : fs::directory_iterator(u8path(userDataDir()))) {
        if (entry.path().filename().u8string().find("asset_index_") == 0) ++count;
    }
    return count;
}

void invalidateWithoutWaiting() {
    auto done = std::async(std::launch::async, [] { pr::AssetIndex::invalidateAll(); });
    waitReady(done, "invalidate must not wait for a blocked build or cache write");
    done.get();
}

void testStartupPreview(const fs::path& root) {
    const auto path = fixture(root, "project-preview");
    const auto meta = u8path(path).parent_path().parent_path() / "font.ttf.meta";
    using Index = pr::AssetIndex;
    bool needsValidation = true;
    require(!Index::validateStartupPreview(path, true) && !Index::peekReadyForPrefab(path),
            "initial inventory does not build an unopened project");
    const auto seeded = Index::forStartupPreview(path, needsValidation);
    require(!needsValidation && seeded == Index::peekReadyForPrefab(path), "missing preview uses strict load");
    Index::invalidateAll();
    int strictLoads = 0;
    setHook([&](const char* stage, const std::string& key) {
        if (keyHas(key, "project-preview") && std::string(stage) == "build-start") ++strictLoads;
    });
    const auto preview = Index::forStartupPreview(path, needsValidation);
    require(needsValidation && strictLoads == 0 && preview != seeded, "disk preview bypasses signature scan");
    require(!Index::peekReadyForPrefab(path), "unchecked disk preview is private");
    {
        Index::PreviewScope scope(preview);
        require(Index::forPrefab(path) == preview && strictLoads == 0, "nested preview uses given snapshot");
        const auto checked = std::async(std::launch::async, [&] { return Index::validateStartupPreview(path); }).get();
        require(checked == preview && strictLoads == 1, "other thread validates and reuses unchanged snapshot");
    }
    require(Index::forStartupPreview(path, needsValidation) == preview && !needsValidation,
            "already verified project needs no second validation");
    setHook();

    // A change while the app was closed must be corrected without mutating a preview still in use.
    Index::invalidateAll();
    write(meta, R"({"uuid":"offline-preview-font"})");
    const auto stale = Index::forStartupPreview(path, needsValidation);
    require(needsValidation && !stale->resolvePath("old-font").empty(), "old cache available before checking sources");
    const auto otherPrefab = (u8path(path).parent_path() / "other.prefab").u8string();
    const auto checked = Index::forPrefab(otherPrefab);
    require(checked != stale && !checked->resolvePath("offline-preview-font").empty() &&
            checked->resolvePath("old-font").empty(), "strict load replaces stale snapshot");
    require(stale->resolvePath("offline-preview-font").empty(), "existing preview stays immutable");
    // Initial meta synchronization can run after an unrelated consumer has validated this project.
    write(meta, R"({"uuid":"after-initial-meta-sync"})");
    const auto corrected = Index::validateStartupPreview(path, true);
    require(corrected != checked && !corrected->resolvePath("after-initial-meta-sync").empty(),
            "post-sync validation corrects earlier strict load");
    require(Index::peekReadyForPrefab(otherPrefab) == corrected && Index::forPrefab(otherPrefab) == corrected,
            "all known prefab paths follow the corrected project request");
    require(Index::validateStartupPreview(path) == corrected, "already checked current sources reuse their snapshot");
    {
        Index::PreviewScope scope(stale);
        const auto other = fixture(root, "project-outside-preview");
        const auto context = (u8path(other).parent_path() / "__resource_context.prefab").u8string();
        require(!Index::validateStartupPreview(context, true), "leave unopened secondary project's index lazy");
        const auto original = Index::forPrefab(other);
        require(original != stale, "preview scope applies only to its project");
        auto lowerContext = context;
        for (char& c : lowerContext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        require(Index::validateStartupPreview(lowerContext, true) == original,
                "monitor path casing must not invalidate an unchanged project");
        write(u8path(other).parent_path().parent_path() / "font.ttf.meta", R"({"uuid":"secondary-project-font"})");
        const auto updated = Index::validateStartupPreview(context, true);
        require(updated && updated != original && !updated->resolvePath("secondary-project-font").empty() &&
                Index::peekReadyForPrefab(other) == updated && Index::peekReadyForPrefab(path) == corrected,
                "meta sync in a prewarmed secondary project corrects only that project's published index");
        Index::invalidateAll();
        require(!Index::forPrefab(path)->resolvePath("after-initial-meta-sync").empty(),
                "manual invalidation wins over an obsolete preview scope");
    }

    fs::path cache;
    std::string bytes, error;
    for (const auto& entry : fs::directory_iterator(u8path(userDataDir()))) {
        if (entry.path().extension() != ".bin") continue;
        if (readFileBin(entry.path(), bytes, error) && bytes.find("after-initial-meta-sync") != std::string::npos) {
            cache = entry.path();
            break;
        }
    }
    require(!cache.empty(), "locate rebuilt preview cache");
    for (const auto corrupt : {bytes.substr(0, bytes.size() - 1), std::string("AIXC unsupported format")}) {
        write(cache, corrupt);
        Index::invalidateAll();
        const auto recovered = Index::forStartupPreview(path, needsValidation);
        require(!needsValidation && !recovered->resolvePath("after-initial-meta-sync").empty(),
                "damaged or unsupported preview cache falls back to strict build");
    }
}
}

namespace pr {
void assetIndexTestHook(const char* stage, const std::string& key) {
    std::function<void(const char*, const std::string&)> current;
    {
        std::lock_guard<std::mutex> lock(hookMutex);
        current = hook;
    }
    if (current) current(stage, key);
}
}

int main() {
    const fs::path root = fs::absolute(fs::path("tests/out/asset_index_concurrency") /
        (std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64())));
    fs::create_directories(root / "userdata");
    SetEnvironmentVariableW(L"LOCALAPPDATA", (root / "userdata").wstring().c_str());
    const auto a = fixture(root, "project-a");
    const auto b = fixture(root, "project-b");

    // Hold one project inside its real build, join it, then finish another key.
    std::promise<void> entered, joined, release;
    auto enteredFuture = entered.get_future();
    auto joinedFuture = joined.get_future();
    auto releaseFuture = release.get_future().share();
    std::atomic<int> starts{0};
    setHook([&](const char* stage, const std::string& key) {
        if (!keyHas(key, "project-a")) return;
        if (std::string(stage) == "build-start") {
            ++starts;
            entered.set_value();
            releaseFuture.wait();
        } else if (std::string(stage) == "joined") joined.set_value();
    });
    auto first = std::async(std::launch::async, [&] { return pr::AssetIndex::forPrefab(a); });
    waitReady(enteredFuture, "first project entered build");
    require(!pr::AssetIndex::peekReadyForPrefab(a), "poll pending project does not block");
    auto second = std::async(std::launch::async, [&] { return pr::AssetIndex::forPrefab(a); });
    waitReady(joinedFuture, "same key joins in-flight build");
    auto independent = std::async(std::launch::async, [&] { return pr::AssetIndex::forPrefab(b); });
    waitReady(independent, "other key must complete while first key is blocked");
    require(!independent.get()->resolvePath("old-font").empty(), "real independent meta indexed");
    release.set_value();
    waitReady(first, "first build completes");
    waitReady(second, "same-key waiter completes");
    const auto original = first.get();
    require(original == second.get() && starts == 1, "same-key build occurs exactly once");
    require(original == pr::AssetIndex::peekReadyForPrefab(a), "ready poll returns shared index");
    setHook();

    // Retire a built snapshot before its disk publish; a new generation can finish first.
    const auto c = fixture(root, "project-c");
    std::promise<void> oldBuilt, releaseOld;
    auto oldBuiltFuture = oldBuilt.get_future();
    auto releaseOldFuture = releaseOld.get_future().share();
    std::atomic<int> saves{0};
    setHook([&](const char* stage, const std::string& key) {
        if (keyHas(key, "project-c") && std::string(stage) == "before-save" && saves++ == 0) {
            oldBuilt.set_value();
            releaseOldFuture.wait();
        }
    });
    auto oldLoad = std::async(std::launch::async, [&] { return pr::AssetIndex::forPrefab(c); });
    waitReady(oldBuiltFuture, "old generation built actual data");
    const auto previousGeneration = pr::AssetIndex::cacheGeneration();
    invalidateWithoutWaiting();
    require(pr::AssetIndex::cacheGeneration() == previousGeneration + 1, "generation increments");
    require(!pr::AssetIndex::peekReadyForPrefab(a), "invalidation clears ready polls");
    const auto cAssets = u8path(c).parent_path().parent_path();
    write(cAssets / "font.ttf.meta", "{\"uuid\":\"new-font-with-changed-size\"}");
    auto freshLoad = std::async(std::launch::async, [&] { return pr::AssetIndex::forPrefab(c); });
    waitReady(freshLoad, "new generation does not wait for obsolete build");
    const auto fresh = freshLoad.get();
    require(!fresh->resolvePath("new-font-with-changed-size").empty(), "fresh generation indexes new source");
    releaseOld.set_value();
    waitReady(oldLoad, "retired caller finishes safely");
    require(!oldLoad.get()->resolvePath("old-font").empty(), "old caller retains its snapshot");
    require(pr::AssetIndex::peekReadyForPrefab(c) == fresh, "old result never replaces new ready result");
    setHook();
    pr::AssetIndex::invalidateAll();
    require(!pr::AssetIndex::forPrefab(c)->resolvePath("new-font-with-changed-size").empty(),
            "obsolete save cannot replace fresh disk cache");

    // Invalidate after disk bytes are written but before the writer releases its gate.
    const auto d = fixture(root, "project-d");
    const size_t cachesBeforeWrite = diskCacheCount();
    std::promise<void> written, releaseWriter;
    auto writtenFuture = written.get_future();
    auto releaseWriterFuture = releaseWriter.get_future().share();
    setHook([&](const char* stage, const std::string& key) {
        if (keyHas(key, "project-d") && std::string(stage) == "after-save") {
            written.set_value();
            releaseWriterFuture.wait();
        }
    });
    auto interrupted = std::async(std::launch::async, [&] { return pr::AssetIndex::forPrefab(d); });
    waitReady(writtenFuture, "disk write reached publication boundary");
    require(diskCacheCount() == cachesBeforeWrite + 1, "test actually reached a disk write");
    invalidateWithoutWaiting();
    require(!pr::AssetIndex::peekReadyForPrefab(d), "cancelled write cannot block ready poll");
    releaseWriter.set_value();
    waitReady(interrupted, "invalidated writer releases resources");
    interrupted.get();
    require(diskCacheCount() == cachesBeforeWrite, "cancelled writer removes its obsolete disk cache");
    setHook();
    const auto dAssets = u8path(d).parent_path().parent_path();
    write(dAssets / "font.ttf.meta", "{\"uuid\":\"after-cancel\"}");
    require(!pr::AssetIndex::forPrefab(d)->resolvePath("after-cancel").empty(), "next request survives write cancellation");

    // Failed owners propagate errors to joiners and allow the same key to retry.
    const auto e = fixture(root, "project-e");
    std::promise<void> failingEntered, failingJoined, releaseFailure;
    auto failingEnteredFuture = failingEntered.get_future();
    auto failingJoinedFuture = failingJoined.get_future();
    auto releaseFailureFuture = releaseFailure.get_future().share();
    setHook([&](const char* stage, const std::string& key) {
        if (!keyHas(key, "project-e")) return;
        if (std::string(stage) == "build-start") {
            failingEntered.set_value();
            releaseFailureFuture.wait();
            throw std::runtime_error("injected read failure");
        }
        if (std::string(stage) == "joined") failingJoined.set_value();
    });
    auto failOwner = std::async(std::launch::async, [&] { return pr::AssetIndex::forPrefab(e); });
    waitReady(failingEnteredFuture, "failing owner entered");
    auto failJoiner = std::async(std::launch::async, [&] { return pr::AssetIndex::forPrefab(e); });
    waitReady(failingJoinedFuture, "failing joiner registered");
    releaseFailure.set_value();
    waitReady(failOwner, "owner failure returns");
    waitReady(failJoiner, "joiner failure returns");
    int exceptions = 0;
    try { failOwner.get(); } catch (const std::runtime_error&) { ++exceptions; }
    try { failJoiner.get(); } catch (const std::runtime_error&) { ++exceptions; }
    require(exceptions == 2 && !pr::AssetIndex::peekReadyForPrefab(e), "error reaches both callers without ready publication");
    setHook();
    require(!pr::AssetIndex::forPrefab(e)->resolvePath("old-font").empty(), "failed request can retry");
    require(!original->resolvePath("old-font").empty(), "held snapshots survive all invalidations");
    testStartupPreview(root);
    std::puts("asset_index_concurrency: concurrency and startup preview scenarios passed");
    return 0;
}
