// g++ -std=c++17 -Wall -Wextra -Werror -Igui_imgui
//   tests/directory_monitor_test.cpp gui_imgui/directory_monitor.cpp
//   -o gui_imgui/build/directory_monitor_test.exe
#include "directory_monitor.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <thread>

namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
    std::cout << "PASS " << message << std::endl;
}

struct Fixture {
    const fs::path base = fs::temp_directory_path() /
        ("prefab-directory-monitor-test-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    Fixture() { require(fs::create_directory(base), "create unique isolated fixture"); }
    ~Fixture() { std::error_code ec; fs::remove_all(base, ec); }
};

void write(const fs::path& path, const std::string& text = "[]") {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) throw std::runtime_error("cannot write fixture " + path.u8string());
}

bool waitRoots(DirectoryMonitor& monitor, std::set<std::string> remaining, std::chrono::milliseconds timeout = 3500ms) {
    const auto end = Clock::now() + timeout;
    do {
        for (const auto& root : monitor.poll()) remaining.erase(root);
        if (remaining.empty()) return true;
        std::this_thread::sleep_for(10ms);
    } while (Clock::now() < end);
    return false;
}

bool waitRoot(DirectoryMonitor& monitor, const fs::path& root, std::chrono::milliseconds timeout = 3500ms) {
    return waitRoots(monitor, {DirectoryMonitor::normalizeRoot(root.u8string())}, timeout);
}

std::size_t countFor(DirectoryMonitor& monitor, std::chrono::milliseconds duration) {
    std::size_t count = 0;
    const auto end = Clock::now() + duration;
    do {
        count += monitor.poll().size();
        std::this_thread::sleep_for(10ms);
    } while (Clock::now() < end);
    return count;
}

void basicChanges(const fs::path& base) {
    const auto root = base / "basic";
    fs::create_directories(root);
    DirectoryMonitor monitor;
    monitor.setRoots({root.u8string(), (root / ".").u8string()});
    require(waitRoot(monitor, root), "initial watch starts before inventory request");
    require(countFor(monitor, 650ms) == 0, "equivalent roots share one initial request");

    write(root / "ignored.txt");
    require(countFor(monitor, 800ms) == 0, "nonprefab file changes are ignored");
    write(root / "new.prefab");
    require(waitRoot(monitor, root), "new prefab appears");
    write(root / "new.prefab", "[1]");
    require(waitRoot(monitor, root), "prefab content changes trigger search refresh");
    fs::rename(root / "new.prefab", root / "renamed.prefab");
    require(waitRoot(monitor, root), "prefab rename detected");
    fs::remove(root / "renamed.prefab");
    require(waitRoot(monitor, root), "prefab removal detected");

    fs::create_directories(root / "nested");
    write(root / "nested" / "deep.PREFAB");
    require(waitRoot(monitor, root), "recursive new directory and uppercase prefab detected");
    fs::rename(root / "nested", root / "renamed-directory");
    require(waitRoot(monitor, root), "directory rename detected");
    fs::remove_all(root / "renamed-directory");
    require(waitRoot(monitor, root), "directory removal detected");

    monitor.request(root.u8string());
    require(waitRoot(monitor, root, 1000ms), "explicit save or activation request is immediate");
    const std::vector<std::string> sameRoots{root.u8string(), (root / ".").u8string()};
    for (int i = 0; i < 10000; ++i) monitor.setRoots(sameRoots);
    require(countFor(monitor, 650ms) == 0, "unchanged frame inputs do not request refresh");

    monitor.setRoots({});
    write(root / "detached.prefab");
    monitor.request(root.u8string());
    require(countFor(monitor, 800ms) == 0, "removed roots drop pending and explicit notifications");
    monitor.setRoots({root.u8string()});
    require(waitRoot(monitor, root), "removed root can reattach");
}

void batching(const fs::path& base, DirectoryMonitor::Mode mode = DirectoryMonitor::Mode::Prefabs) {
    const auto root = base / "batch";
    fs::create_directories(root);
    DirectoryMonitor monitor(mode);
    monitor.setRoots({root.u8string()});
    require(waitRoot(monitor, root), "batch watcher ready");
    const std::string suffix = mode == DirectoryMonitor::Mode::Resources ? ".png.meta" : ".prefab";
    for (int i = 0; i < 200; ++i) write(root / (std::to_string(i) + suffix));
    require(waitRoot(monitor, root), "batch files trigger refresh");
    require(countFor(monitor, 1000ms) <= 1, "batch notifications merge into at most two checks");

    // Keep changing a prefab for longer than the maximum batch duration.
    // Observe the monitor while the writer runs; success requires a request
    // before the stream ends, rather than assuming a sleep caused completion.
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        int i = 0;
        while (!stop) {
            write(root / ("continuous" + suffix), std::to_string(++i));
            std::this_thread::sleep_for(50ms);
        }
    });
    const bool notified = waitRoot(monitor, root, 2800ms);
    stop = true;
    writer.join();
    require(notified, "continuous writes cannot starve the two-second batch deadline");
}

void recovery(const fs::path& base, DirectoryMonitor::Mode mode = DirectoryMonitor::Mode::Prefabs) {
    const auto root = base / "recover";
    {
        DirectoryMonitor monitor(mode);
        monitor.setRoots({root.u8string()});
        require(waitRoot(monitor, root), "missing directory requests fallback inventory");
        fs::create_directories(root);
        require(waitRoot(monitor, root, 6500ms), "missing directory watcher recovers on retry");
        write(root / (mode == DirectoryMonitor::Mode::Resources ? "found.png" : "found.prefab"));
        require(waitRoot(monitor, root), "recovered watcher receives prefab changes");
    }
    {
        DirectoryMonitor monitor(mode);
        monitor.setRoots({root.u8string()});
        require(waitRoot(monitor, root), "replacement watcher ready");
        fs::rename(root, base / "moved-root");
        fs::create_directories(root);
        require(waitRoot(monitor, root, 6500ms), "renamed root identity change is detected");
        require(waitRoot(monitor, root, 6500ms), "replacement directory watcher reattaches");
        write(root / (mode == DirectoryMonitor::Mode::Resources ? "replacement.png.meta" : "replacement.prefab"));
        require(waitRoot(monitor, root), "replacement root events are monitored");
    }
}

void resourceChanges(const fs::path& base) {
    const auto root = base / "resources";
    fs::create_directories(root / "nested");
    DirectoryMonitor monitor(DirectoryMonitor::Mode::Resources);
    monitor.setRoots({root.u8string()});
    require(waitRoot(monitor, root), "resource watcher ready");
    for (const auto* name : {"ignored.txt", "ignored.prefab", "export.json", "temporary.tmp", "unsupported.jpg"})
        write(root / name);
    require(countFor(monitor, 800ms) == 0, "unrelated writes do not invalidate resources");
    fs::create_directories(root / ".svn" / "tmp");
    write(root / ".svn" / "tmp" / "Ignored.png.meta");
    require(countFor(monitor, 800ms) == 0, "SVN administrative traffic does not request a resource inventory");
    for (const auto* name : {"new.PNG", "new.png.meta", "new.plist.meta", "new.plist", "new.ttf", "new.otf", "new.ttc", "new.fnt"}) {
        const auto file = root / "nested" / name;
        write(file);
        require(waitRoot(monitor, root), "resource added recursively");
        write(file, "changed");
        require(waitRoot(monitor, root), "resource modified");
        const auto renamed = root / (std::string("renamed-") + name);
        fs::rename(file, renamed);
        require(waitRoot(monitor, root), "resource moved or renamed");
        fs::remove(renamed);
        require(waitRoot(monitor, root), "resource removed");
    }
}

void manyRootsAndShutdown(const fs::path& base) {
    std::vector<std::string> paths;
    std::set<std::string> keys;
    for (int i = 0; i < 70; ++i) {
        const auto path = base / ("many-" + std::to_string(i));
        fs::create_directories(path);
        paths.push_back(path.u8string());
        keys.insert(DirectoryMonitor::normalizeRoot(path.u8string()));
    }
    {
        DirectoryMonitor monitor;
        monitor.setRoots(paths);
        require(waitRoots(monitor, keys, 5000ms), "more than 64 handles can attach");
        for (const auto& path : paths) write(fs::u8path(path) / "test.prefab");
        require(waitRoots(monitor, keys, 5000ms), "all roots receive notifications beyond wait-handle limit");
    }
    const auto started = Clock::now();
    for (int i = 0; i < 20; ++i) {
        DirectoryMonitor monitor;
        monitor.setRoots(paths);
        if (i % 2 == 0 && !waitRoots(monitor, keys, 5000ms))
            throw std::runtime_error("shutdown fixture failed to attach");
        if (i % 3 == 0) monitor.setRoots({});
    }
    require(Clock::now() - started < 5s, "shutdown cancels and drains outstanding IO promptly");
}
}

int main() {
    DirectoryMonitor::Changes startup{true, {}};
    startup.merge({false, {"atlas.png"}});
    startup.merge({true, {}});
    require(startup.full && startup.files.count("atlas.png"), "a full inventory preserves explicit writes");
    try {
        Fixture fixture;
        basicChanges(fixture.base);
        batching(fixture.base);
        recovery(fixture.base);
        resourceChanges(fixture.base);
        fs::create_directories(fixture.base / "resource-mode");
        batching(fixture.base / "resource-mode", DirectoryMonitor::Mode::Resources);
        recovery(fixture.base / "resource-mode", DirectoryMonitor::Mode::Resources);
        manyRootsAndShutdown(fixture.base);
        std::cout << "All directory monitor tests passed." << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << std::endl;
        return 1;
    }
}
