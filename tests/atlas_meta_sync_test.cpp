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
              meta["subMetas"]["Existing.png"]["customSetting"] == "preserve", "custom metadata lost");
        check(meta["subMetas"]["Existing.png"]["rotated"] == true &&
              meta["subMetas"]["Existing.png"]["width"] == 8 &&
              meta["subMetas"]["Existing.png"]["offsetX"] == -2, "rotated frame geometry");
        const auto newId = meta["subMetas"]["New.png"]["uuid"];
        const auto oldBytes = atlas::read(f.pm), oldTexture = atlas::read(f.tm);
        const auto oldTime = fs::last_write_time(f.pm);
        f.state.entries.clear();
        check(f.settle().status == atlas::MetaSyncStatus::Unchanged, "restart rewrote healthy meta");
        check(atlas::read(f.pm) == oldBytes && fs::last_write_time(f.pm) == oldTime, "no-op touched meta");
        f.layout(false);
        check(f.settle().status == atlas::MetaSyncStatus::Synced && f.meta()["subMetas"].size() == 1, "deleted frame retained");
        f.layout(true);
        check(f.settle().status == atlas::MetaSyncStatus::Synced && f.meta()["subMetas"]["New.png"]["uuid"] == newId, "new UUID unstable");
        // Missing texture meta reuses the atlas texture UUID.
        fs::remove(f.tm);
        check(f.settle().status == atlas::MetaSyncStatus::Synced && f.meta()["rawTextureUuid"] == textureId, "texture UUID regenerated");
        const auto good = atlas::read(f.pm);
        atlas::write(f.pm, "{broken");
        check(f.settle().status == atlas::MetaSyncStatus::Failed && atlas::read(f.pm) == "{broken", "corrupt meta overwritten");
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
        check(f.settle().status == atlas::MetaSyncStatus::Synced && f.meta()["custom"] == "external edit", "conflict retry failed");
        // Named mutex contention from another worker is nonblocking.
        std::atomic<bool> locked{false}, release{false};
        std::thread owner([&] { atlas::Lock lock(f.pm); locked = true; while (!release) Sleep(1); });
        while (!locked) Sleep(1);
        f.layout(true, 64);
        const auto contested = f.settle(); release = true; owner.join();
        check(contested.status == atlas::MetaSyncStatus::Failed, "packer mutex ignored");
        check(f.observe().status == atlas::MetaSyncStatus::Synced, "mutex retry failed");
        Fixture broken(root / "bad"), healthy(root / "good");
        atlas::write(broken.pm, "null");
        atlas::MetaSyncState batchState;
        const std::vector<std::string> roots{root.u8string(), healthy.root.u8string(), root.u8string()};
        atlas::syncCreatorMetas(roots, batchState); Sleep(510);
        const auto batch = atlas::syncCreatorMetas(roots, batchState);
        check(batch.synced == 1 && batch.errors.size() == 1, "batch deduplication/failure isolation");
        f.gameUnchanged(); broken.gameUnchanged(); healthy.gameUnchanged();
        std::cout << "PASS atlas_meta_sync: stability, identities, rotation, deletion, no-op, conflict, lock, rollback, batch isolation\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
