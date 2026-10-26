// Isolated importer tests; fault hooks exist only in this translation unit.
#define ATLAS_META_SYNC_TEST
#include "gui_imgui/atlas_jobs.cpp"
#include <iostream>
#include <thread>

namespace {
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Fixture {
    fs::path root, png, plist, pm, tm;
    atlas::MetaSyncState state;
    explicit Fixture(const fs::path& path) : root(path), png(path / "Sheet.png"), plist(path / "Sheet.plist"),
        pm(path / "Sheet.plist.meta"), tm(path / "Sheet.png.meta") {
        fs::create_directories(root);
        pixels(32, 16);
        layout();
        atlas::write(root / "Sheet.json", "game JSON must not change");
        atlas::write(root / "UISpriteNameToFileTab.lua", "game index must not change");
    }
    void pixels(int w, int h) {
        std::string data, error;
        check(pr::encodePngRgba(pr::Image(w, h, 255, 20, 60, 255), data, error), "encode PNG");
        atlas::write(png, data);
    }
    void layout(bool added = false, int width = 32) {
        ordered_json frame{{"frame", "{{0,0},{8,12}}"}, {"offset", "{-2,1}"},
            {"rotated", true}, {"sourceSize", "{16,16}"}};
        ordered_json frames{{"Existing.png", frame}};
        if (added) { frame["frame"] = "{{16,0},{8,12}}"; frames["New.png"] = frame; }
        ordered_json document{{"frames", frames}, {"metadata", {{"size", "{" + std::to_string(width) + ",16}"}}}};
        atlas::write(plist, "<plist version=\"1.0\">" + atlas::xmlValue(document) + "</plist>");
    }
    atlas::MetaSyncResult observe() { return atlas::syncCreatorMeta(png.u8string(), state); }
    atlas::MetaSyncResult settle() {
        auto result = observe();
        if (result.status != atlas::MetaSyncStatus::Deferred) return result;
        Sleep(510); return observe();
    }
    ordered_json meta() { return atlas::readJsonObject(pm); }
    void gameUnchanged() {
        check(atlas::read(root / "Sheet.json") == "game JSON must not change", "JSON changed");
        check(atlas::read(root / "UISpriteNameToFileTab.lua") == "game index must not change", "index changed");
    }
};
}
int main(int argc, char** argv) {
    try {
        // Explicit single-atlas maintenance/verification, never enumerates a live project.
        if (argc == 3 && std::string(argv[1]) == "--sync-one") {
            atlas::MetaSyncState state;
            atlas::syncCreatorMeta(argv[2], state); Sleep(510);
            const auto result = atlas::syncCreatorMeta(argv[2], state);
            std::cout << int(result.status) << " " << result.error << "\n";
            return result.status == atlas::MetaSyncStatus::Failed || result.status == atlas::MetaSyncStatus::Deferred;
        }
        const auto root = fs::absolute("tests/out/atlas_meta_sync") / std::to_string(GetCurrentProcessId());
        Fixture f(root / "import");
        check(f.observe().status == atlas::MetaSyncStatus::Deferred && !fs::exists(f.pm), "initial observation wrote");
        check(f.observe().status == atlas::MetaSyncStatus::Deferred, "did not wait for stability");
        Sleep(510);
        check(f.observe().status == atlas::MetaSyncStatus::Synced, "missing metas not created");
        auto meta = f.meta();
        const auto id = meta["subMetas"]["Existing.png"]["uuid"];
        const auto atlasId = meta["uuid"], textureId = meta["rawTextureUuid"];
        meta["subMetas"]["Existing.png"]["borderLeft"] = 3;
        meta["subMetas"]["Existing.png"]["customSetting"] = "preserve";
        atlas::write(f.pm, meta.dump(2));
        f.layout(true);
        check(f.settle().status == atlas::MetaSyncStatus::Synced, "added frame not imported");
        meta = f.meta();
        check(meta["subMetas"].size() == 2 && meta["subMetas"]["Existing.png"]["uuid"] == id, "frame identity");
        check(meta["uuid"] == atlasId && meta["rawTextureUuid"] == textureId, "atlas identity");
        check(meta["subMetas"]["Existing.png"]["borderLeft"] == 3 &&
              !meta["subMetas"]["Existing.png"].contains("customSetting"), "Creator field whitelist or borders differ");
        check(meta["subMetas"]["Existing.png"]["rotated"] == true &&
              meta["subMetas"]["Existing.png"]["width"] == 8 &&
              meta["subMetas"]["Existing.png"]["offsetX"] == -2, "rotated frame geometry");
        const auto newId = meta["subMetas"]["New.png"]["uuid"];
        const auto oldBytes = atlas::read(f.pm), oldTexture = atlas::read(f.tm);
        const auto oldTime = fs::last_write_time(f.pm);
        f.state.entries.clear();
        check(f.settle().status == atlas::MetaSyncStatus::Unchanged, "restart rewrote healthy meta");
        check(atlas::read(f.pm) == oldBytes && fs::last_write_time(f.pm) == oldTime, "no-op touched meta");
        atlas::write(f.pm, f.meta().dump());
        check(f.settle().status == atlas::MetaSyncStatus::Synced && atlas::read(f.pm) == oldBytes,
              "format-only change did not restore Creator serialization");
        check(f.settle().status == atlas::MetaSyncStatus::Unchanged, "canonical formatting caused a rewrite loop");
        f.layout(false);
        check(f.settle().status == atlas::MetaSyncStatus::Synced && f.meta()["subMetas"].size() == 1, "deleted frame retained");
        f.layout(true);
        check(f.settle().status == atlas::MetaSyncStatus::Synced && f.meta()["subMetas"]["New.png"]["uuid"] != newId, "removed frame reused a deleted identity");
        // A warm importer recovers the texture identity from its database.
        fs::remove(f.tm);
        check(f.settle().status == atlas::MetaSyncStatus::Synced && f.meta()["rawTextureUuid"] == textureId, "texture UUID regenerated");
        const auto good = atlas::read(f.pm);
        atlas::write(f.pm, "{broken");
        check(f.settle().status == atlas::MetaSyncStatus::Synced && f.meta()["uuid"] == atlasId, "invalid meta did not recover database identity");
        atlas::write(f.pm, good);
        f.pixels(48, 16);
        check(f.settle().status == atlas::MetaSyncStatus::Failed && atlas::read(f.pm) == good, "mixed pack accepted");
        f.layout(true, 48);
        check(f.settle().status == atlas::MetaSyncStatus::Synced && f.meta()["size"]["width"] == 48, "split arrival did not recover");
        const auto beforePlist = atlas::read(f.pm), beforeTexture = atlas::read(f.tm);
        f.pixels(64, 16); f.layout(true, 64);
        atlas::afterFirstMetaPublish = [] { throw std::runtime_error("injected second-file failure"); };
        check(f.settle().status == atlas::MetaSyncStatus::Failed, "publish fault not reported");
        check(atlas::read(f.pm) == beforePlist && atlas::read(f.tm) == beforeTexture, "pair rollback failed");
        atlas::afterFirstMetaPublish = {};
        // A real read handle denies replacement of the second target.
        atlas::Handle handle;
        handle.value = CreateFileW(f.pm.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        check(handle.value != INVALID_HANDLE_VALUE, "lock setup");
        check(f.settle().status == atlas::MetaSyncStatus::Failed, "locked meta was replaced");
        check(atlas::read(f.pm) == beforePlist && atlas::read(f.tm) == beforeTexture, "locked pair rollback failed");
        CloseHandle(handle.value); handle.value = nullptr;
        check(f.settle().status == atlas::MetaSyncStatus::Synced, "locked file did not recover");
        f.layout(false, 64);
        const auto beforeConflict = atlas::read(f.pm);
        atlas::beforeMetaPublish = [&] { f.layout(true, 64); };
        check(f.settle().status == atlas::MetaSyncStatus::Deferred, "concurrent source change accepted");
        check(atlas::read(f.pm) == beforeConflict, "source conflict wrote metadata");
        atlas::beforeMetaPublish = {};
        f.settle();
        atlas::beforeMetaPublish = [&] { auto current = f.meta(); current["custom"] = "external edit"; atlas::write(f.pm, current.dump(2)); };
        f.layout(false, 64);
        check(f.settle().status == atlas::MetaSyncStatus::Deferred && f.meta()["custom"] == "external edit", "concurrent meta edit lost");
        atlas::beforeMetaPublish = {};
        check(f.settle().status == atlas::MetaSyncStatus::Synced && !f.meta().contains("custom"), "conflict retry did not apply Creator fields");
        // Named mutex contention from another worker is nonblocking.
        std::atomic<bool> locked{false}, release{false};
        std::thread owner([&] { atlas::Lock lock(f.pm); locked = true; while (!release) Sleep(1); });
        while (!locked) Sleep(1);
        f.layout(true, 64);
        const auto contested = f.settle(); release = true; owner.join();
        check(contested.status == atlas::MetaSyncStatus::Failed, "packer mutex ignored");
        check(f.observe().status == atlas::MetaSyncStatus::Synced, "mutex retry failed");
        Fixture broken(root / "bad"), healthy(root / "good");
        atlas::write(broken.plist, "<broken");
        atlas::MetaSyncState batchState;
        const std::vector<std::string> roots{root.u8string(), healthy.root.u8string(), root.u8string()};
        atlas::syncCreatorMetas(roots, batchState); Sleep(510);
        const auto batch = atlas::syncCreatorMetas(roots, batchState);
        check(batch.synced == 1 && batch.errors.size() == 1, "batch deduplication/failure isolation");
        f.gameUnchanged(); broken.gameUnchanged(); healthy.gameUnchanged();
        // Persistent cache: fresh process state must skip parsing unchanged atlases.
        Fixture cached(root / "cached");
        const std::vector<std::string> cachedRoots{cached.root.u8string()};
        atlas::MetaSyncOptions options;
        options.projectRoot = cached.root.u8string(); options.cacheDirectory = (root / "cache").u8string();
        atlas::MetaSyncState first;
        auto settleBatch = [&](atlas::MetaSyncState& state, const atlas::MetaSyncOptions& opt) {
            auto result = atlas::syncCreatorMetas(cachedRoots, state, opt);
            if (result.retryMs) { Sleep(510); result = atlas::syncCreatorMetas(cachedRoots, state, opt); }
            return result;
        };
        auto cold = settleBatch(first, options);
        check(cold.synced == 1 && cold.stats.checked == 1 && cold.cacheError.empty(), "cold cache check");
        const auto cacheFile = u8path(first.cacheFile);
        check(fs::is_regular_file(cacheFile), "cache not persisted");
        atlas::MetaSyncState restarted;
        auto warm = atlas::syncCreatorMetas(cachedRoots, restarted, options);
        check(warm.stats.cacheHits == 1 && warm.stats.checked == 0 && !warm.retryMs, "restart did not use cache");
        const auto cacheTime = fs::last_write_time(cacheFile);
        atlas::syncCreatorMetas(cachedRoots, restarted, options);
        check(fs::last_write_time(cacheFile) == cacheTime, "cache hit rewrote cache");
        // Every member of the four-file signature must invalidate the record.
        for (const auto& changed : {cached.png, cached.plist, cached.pm, cached.tm}) {
            fs::last_write_time(changed, fs::last_write_time(changed) + std::chrono::seconds(2));
            atlas::MetaSyncState next;
            const auto observed = atlas::syncCreatorMetas(cachedRoots, next, options);
            check(observed.stats.cacheHits == 0 && observed.retryMs, "changed signature accepted cached success");
            Sleep(510);
            check(atlas::syncCreatorMetas(cachedRoots, next, options).stats.checked == 1, "changed file not checked");
        }
        fs::remove(cached.tm);
        atlas::MetaSyncState missing;
        check(settleBatch(missing, options).synced == 1 && fs::exists(cached.tm), "missing META hidden by cache");
        auto cacheDoc = atlas::readJsonObject(cacheFile);
        cacheDoc["rules"] = 999; atlas::write(cacheFile, cacheDoc.dump());
        atlas::MetaSyncState oldRules;
        check(settleBatch(oldRules, options).stats.checked == 1, "rule version failed to invalidate cache");
        atlas::write(cacheFile, "{broken");
        atlas::MetaSyncState corrupt;
        auto invalidCache = atlas::syncCreatorMetas(cachedRoots, corrupt, options);
        check(!invalidCache.cacheError.empty() && invalidCache.stats.cacheHits == 0, "corrupt cache accepted");
        Sleep(510); check(atlas::syncCreatorMetas(cachedRoots, corrupt, options).stats.checked == 1, "corrupt cache recovery");
        // Two independent instances can atomically publish complete cache documents.
        atlas::MetaSyncState writerA, writerB;
        atlas::syncCreatorMetas(cachedRoots, writerA, options); atlas::syncCreatorMetas(cachedRoots, writerB, options);
        writerA.cacheDirty = writerB.cacheDirty = true;
        std::string errorA, errorB;
        std::thread a([&] { atlas::saveMetaCache(writerA, options, errorA, true); });
        std::thread b([&] { atlas::saveMetaCache(writerB, options, errorB, true); });
        a.join(); b.join();
        if (!errorA.empty() || !errorB.empty()) std::cerr << errorA << "\n" << errorB << "\n";
        check(errorA.empty() && errorB.empty() && atlas::readJsonObject(cacheFile)["entries"].size() == 1, "concurrent cache publication");
        auto denied = options; denied.cacheDirectory = (root / "not-a-directory").u8string();
        atlas::write(u8path(denied.cacheDirectory), "block directory creation");
        atlas::MetaSyncState unwritable;
        auto deniedResult = settleBatch(unwritable, denied);
        check(!deniedResult.cacheError.empty() && deniedResult.errors.empty() && deniedResult.stats.checked == 1, "cache failure affected synchronization");
        std::atomic<bool> stop{true}; auto cancellable = options; cancellable.cancel = &stop;
        const auto retained = restarted.entries.size();
        auto stopped = atlas::syncCreatorMetas(cachedRoots, restarted, cancellable);
        check(stopped.cancelled && stopped.stats.visited == 0 && restarted.entries.size() == retained, "cancelled enumeration pruned cache");
        stop = false;
        cached.layout(true);
        const auto beforeCancel = atlas::read(cached.pm);
        atlas::syncCreatorMeta(cached.png.u8string(), cached.state); Sleep(510);
        atlas::beforeMetaPublish = [&] { stop = true; };
        check(atlas::syncCreatorMeta(cached.png.u8string(), cached.state, cancellable).status == atlas::MetaSyncStatus::Cancelled &&
            atlas::read(cached.pm) == beforeCancel, "pre-publication cancel wrote META");
        atlas::beforeMetaPublish = {}; stop = false;
        cached.pixels(48, 16); cached.layout(true, 48);
        atlas::syncCreatorMeta(cached.png.u8string(), cached.state); Sleep(510);
        atlas::afterFirstMetaPublish = [&] { stop = true; };
        check(atlas::syncCreatorMeta(cached.png.u8string(), cached.state, cancellable).status == atlas::MetaSyncStatus::Synced,
            "cancel interrupted pair publication");
        check(atlas::readJsonObject(cached.tm)["width"] == 48 && cached.meta()["size"]["width"] == 48, "cancel left inconsistent pair");
        atlas::afterFirstMetaPublish = {}; stop = false;
        // Cancellation after one successful pair retains only completed entries for restart.
        Fixture partialA(root / "partial" / "A"), partialB(root / "partial" / "B");
        const std::vector<std::string> partialRoots{(root / "partial").u8string()};
        auto partialOptions = cancellable; partialOptions.projectRoot = (root / "partial").u8string();
        atlas::MetaSyncState partial;
        atlas::syncCreatorMetas(partialRoots, partial, partialOptions); Sleep(510);
        atlas::afterFirstMetaPublish = [&] { stop = true; };
        auto interrupted = atlas::syncCreatorMetas(partialRoots, partial, partialOptions);
        check(interrupted.cancelled && interrupted.synced == 1 && interrupted.stats.visited == 1, "cancel processed subsequent atlas");
        check(atlas::readJsonObject(u8path(partial.cacheFile))["entries"].size() == 1, "partial progress not saved");
        atlas::afterFirstMetaPublish = {}; stop = false;
        atlas::MetaSyncState partialRestart;
        auto resumed = atlas::syncCreatorMetas(partialRoots, partialRestart, partialOptions);
        check(resumed.stats.cacheHits == 1 && resumed.retryMs, "restart did not resume partial work");
        // PNG metadata inspection validates IHDR, without depending on the pixel stream.
        int pngWidth = 0, pngHeight = 0; std::string pngError;
        check(pr::pngDimensions(cached.png.u8string(), pngWidth, pngHeight, pngError) && pngWidth == 48 && pngHeight == 16, "PNG dimensions");
        auto pngBytes = atlas::read(cached.png); pngBytes[20] ^= 1; atlas::write(cached.png, pngBytes);
        check(!pr::pngDimensions(cached.png.u8string(), pngWidth, pngHeight, pngError), "corrupt IHDR accepted");
        atlas::write(cached.png, pngBytes.substr(0, 20));
        check(!pr::pngDimensions(cached.png.u8string(), pngWidth, pngHeight, pngError), "truncated IHDR accepted");
        fs::remove(cached.png); fs::remove(cached.plist);
        atlas::MetaSyncState deleted;
        atlas::syncCreatorMetas(cachedRoots, deleted, options);
        check(deleted.entries.empty() && atlas::readJsonObject(cacheFile)["entries"].empty(), "deleted atlas cache retained");
        std::cout << "PASS atlas_meta_sync: stability, identities, rotation, deletion, no-op, conflict, lock, rollback, batch isolation\n";
        std::cout << "PASS persistent cache: restart, signatures, versions, corruption, atomic writers, cancellation, partial resume, PNG dimensions\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
