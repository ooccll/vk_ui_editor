#include "directory_monitor.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
constexpr auto debounce = std::chrono::milliseconds(500);
constexpr auto maximumBatch = std::chrono::seconds(2);
constexpr auto retryInterval = std::chrono::seconds(5);

bool endsWith(const wchar_t* name, std::size_t length, const wchar_t* extension) {
    const std::size_t count = std::wcslen(extension);
    if (length < count) return false;
    for (std::size_t i = 0; i < count; ++i)
        if (std::towlower(name[length - count + i]) != extension[i]) return false;
    return true;
}
bool svnAdministrativePath(const wchar_t* name, std::size_t length) {
    for (std::size_t start = 0; start < length;) {
        auto end = start;
        while (end < length && name[end] != L'\\' && name[end] != L'/') ++end;
        if (end - start == 4 && endsWith(name + start, 4, L".svn")) return true;
        start = end + 1;
    }
    return false;
}
bool resourceName(const wchar_t* name, std::size_t length) {
    for (const auto* suffix : {L".png", L".plist", L".meta", L".ttf", L".ttc", L".otf", L".fnt"})
        if (endsWith(name, length, suffix)) return true;
    return false;
}
}

struct DirectoryMonitor::Impl {
    struct Root;
    struct Channel {
        OVERLAPPED io{};
        HANDLE handle = INVALID_HANDLE_VALUE;
        // A small buffer also works with remote shares (which reject >64 KiB).
        alignas(DWORD) std::array<unsigned char, 16 * 1024> buffer{};
        Root* root = nullptr;
        bool directories = false;
        bool pending = false;
    };
    struct Root {
        std::string key;
        std::wstring path;
        Channel files;
        Channel directories;
        bool active = true;
        bool watching = false;
        Changes changes;
        bool dirty = false;
        Time firstChange{};
        Time lastChange{};
        Time retryAt{};
        Time healthAt{};

        explicit Root(const std::string& value) : key(value), path(std::filesystem::u8path(value).wstring()) {
            files.root = this;
            directories.root = this;
            directories.directories = true;
        }
        bool pending() const { return files.pending || directories.pending; }
    };

    std::mutex mutex;
    std::condition_variable fallbackWake;
    // setRoots is called by the UI thread. Stable frame-to-frame input needs
    // neither path conversions nor allocation nor a worker wakeup.
    std::vector<std::string> previousInputs;
    std::set<std::string> desired;
    std::set<std::string> explicitRequests;
    std::map<std::string, Changes> ready;
    bool rootsChanged = false;
    bool stopping = false;
    // IOCP avoids the WaitForMultipleObjects limit when many roots are open.
    HANDLE port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    std::map<std::string, std::unique_ptr<Root>> roots;
    std::vector<std::unique_ptr<Root>> retired;
    const Mode mode;
    std::thread worker;

    explicit Impl(Mode value) : mode(value), worker([this] { run(); }) {}
    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        wake();
        worker.join();
        if (port) CloseHandle(port);
    }

    void wake() {
        if (port) PostQueuedCompletionStatus(port, 0, 0, nullptr);
        fallbackWake.notify_one();
    }

    void publish(const std::string& key, const Changes& changes = {true, {}}) {
        std::lock_guard<std::mutex> lock(mutex);
        if (desired.count(key)) ready[key].merge(changes);
    }

    static void close(Channel& channel) {
        if (channel.handle == INVALID_HANDLE_VALUE) return;
        if (channel.pending) CancelIoEx(channel.handle, &channel.io);
        CloseHandle(channel.handle);
        channel.handle = INVALID_HANDLE_VALUE;
        // Pending completion still owns io/buffer until dequeued from the port.
    }

    static void close(Root& root) {
        root.watching = false;
        close(root.files);
        close(root.directories);
    }

    bool arm(Channel& channel) {
        channel.io = {};
        const DWORD filter = channel.directories ? FILE_NOTIFY_CHANGE_DIR_NAME
            : FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
        const BOOL result = ReadDirectoryChangesW(channel.handle, channel.buffer.data(),
            static_cast<DWORD>(channel.buffer.size()), TRUE, filter, nullptr, &channel.io, nullptr);
        if (!result && GetLastError() != ERROR_IO_PENDING) return false;
        channel.pending = true;
        return true;
    }

    bool open(Channel& channel) {
        channel.handle = CreateFileW(channel.root->path.c_str(), FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (channel.handle == INVALID_HANDLE_VALUE) return false;
        if (!CreateIoCompletionPort(channel.handle, port, reinterpret_cast<ULONG_PTR>(&channel), 0)) {
            close(channel);
            return false;
        }
        if (arm(channel)) return true;
        close(channel);
        return false;
    }

    void fail(Root& root, Time now) {
        close(root);
        root.dirty = false;
        root.changes = {};
        root.retryAt = now + retryInterval;
        publish(root.key);
    }

    void start(Root& root, Time now) {
        if (!port || !open(root.directories) || !open(root.files)) {
            fail(root, now);
            return;
        }
        root.watching = true;
        root.healthAt = now + retryInterval;
        // Watch first, then scan: files arriving during the scan cannot be lost.
        publish(root.key);
    }

    static bool stillAttached(const Root& root) {
        // Renaming the watched root itself does not notify its own handle.
        // Compare identities with the configured path, including replacement
        // by a new directory with the same name, without enumerating contents.
        BY_HANDLE_FILE_INFORMATION watched{}, current{};
        if (!GetFileInformationByHandle(root.files.handle, &watched)) return false;
        const HANDLE handle = CreateFileW(root.path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        const BOOL valid = GetFileInformationByHandle(handle, &current);
        CloseHandle(handle);
        return valid && watched.dwVolumeSerialNumber == current.dwVolumeSerialNumber &&
            watched.nFileIndexHigh == current.nFileIndexHigh && watched.nFileIndexLow == current.nFileIndexLow;
    }

    void changed(Root& root, Time now) {
        if (!root.dirty) root.firstChange = now;
        root.dirty = true;
        root.lastChange = now;
    }

    // Malformed/overflowed buffers must request a full check, never silently
    // accept a partial set of events. The directory channel needs no stat calls.
    Changes readChanges(const Channel& channel, DWORD bytes) const {
        Changes changes;
        if (!bytes || bytes > channel.buffer.size()) return {true, {}};
        std::size_t offset = 0;
        while (offset < bytes) {
            constexpr auto header = offsetof(FILE_NOTIFY_INFORMATION, FileName);
            if (bytes - offset < header) return {true, {}};
            const auto* event = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(channel.buffer.data() + offset);
            if (!event->FileNameLength || event->FileNameLength % sizeof(wchar_t) ||
                event->FileNameLength > bytes - offset - header) return {true, {}};
            const auto length = event->FileNameLength / sizeof(wchar_t);
            const bool ignored = mode == Mode::Resources && svnAdministrativePath(event->FileName, length);
            if (!ignored && channel.directories) return {true, {}};
            if (mode == Mode::Prefabs && endsWith(event->FileName, length, L".prefab")) return {true, {}};
            if (!ignored && mode == Mode::Resources && ::resourceName(event->FileName, length)) {
                try {
                    const auto relative = std::filesystem::path(std::wstring(event->FileName, length));
                    changes.files.insert((std::filesystem::path(channel.root->path) / relative).generic_u8string());
                } catch (const std::exception&) { return {true, {}}; }
            }
            if (!event->NextEntryOffset) return changes;
            if (event->NextEntryOffset < header + event->FileNameLength || event->NextEntryOffset >= bytes - offset ||
                event->NextEntryOffset % alignof(DWORD) != 0) return {true, {}};
            offset += event->NextEntryOffset;
        }
        return {true, {}};
    }

    void complete(Channel& channel, BOOL success, DWORD bytes) {
        channel.pending = false;
        auto& root = *channel.root;
        if (!root.active || !root.watching) return;
        const auto now = Clock::now();
        if (!success) {
            // ERROR_NOTIFY_ENUM_DIR, inaccessible roots and cancelled external
            // handles all fall back to a full check and periodic reattachment.
            fail(root, now);
            return;
        }
        const auto changes = readChanges(channel, bytes);
        if (!arm(channel)) {
            fail(root, now);
            return;
        }
        if (changes.full || !changes.files.empty()) {
            root.changes.merge(changes);
            changed(root, now);
        }
    }

    bool commands() {
        std::set<std::string> next;
        std::set<std::string> requests;
        bool update = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping) return false;
            update = rootsChanged;
            rootsChanged = false;
            if (update) next = desired;
            requests.swap(explicitRequests);
        }
        if (update) {
            for (auto it = roots.begin(); it != roots.end();) {
                if (next.count(it->first)) { ++it; continue; }
                it->second->active = false;
                close(*it->second);
                retired.push_back(std::move(it->second));
                it = roots.erase(it);
            }
            for (const auto& key : next)
                if (!roots.count(key)) roots.emplace(key, std::make_unique<Root>(key));
        }
        for (const auto& key : requests)
            if (roots.count(key)) publish(key);
        return true;
    }

    void run() {
        while (commands()) {
            const auto now = Clock::now();
            auto deadline = now + debounce;
            for (auto& item : roots) {
                auto& root = *item.second;
                if (root.watching && now >= root.healthAt) {
                    if (!stillAttached(root)) fail(root, now);
                    else root.healthAt = now + retryInterval;
                }
                if (!root.watching && !root.pending() && now >= root.retryAt) start(root, now);
                if (!root.watching && !root.pending()) deadline = std::min(deadline, root.retryAt);
                if (root.dirty) {
                    const auto due = std::min(root.lastChange + debounce, root.firstChange + maximumBatch);
                    if (now >= due) { root.dirty = false; publish(root.key, root.changes); root.changes = {}; }
                    else deadline = std::min(deadline, due);
                }
            }
            retired.erase(std::remove_if(retired.begin(), retired.end(), [](const auto& root) {
                return !root->pending();
            }), retired.end());

            const auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            const auto timeout = static_cast<DWORD>(std::max<long long>(1, delay));
            if (port) {
                DWORD bytes = 0;
                ULONG_PTR key = 0;
                OVERLAPPED* io = nullptr;
                const BOOL success = GetQueuedCompletionStatus(port, &bytes, &key, &io, timeout);
                if (io && key) complete(*reinterpret_cast<Channel*>(key), success, bytes);
            } else {
                std::unique_lock<std::mutex> lock(mutex);
                fallbackWake.wait_for(lock, std::chrono::milliseconds(timeout), [this] {
                    return stopping || rootsChanged || !explicitRequests.empty();
                });
            }
        }
        for (auto& item : roots) {
            item.second->active = false;
            close(*item.second);
            retired.push_back(std::move(item.second));
        }
        roots.clear();
        // CancelIoEx/CloseHandle completes outstanding overlapped operations.
        // Drain them before destroying the buffers they still reference.
        while (port && std::any_of(retired.begin(), retired.end(), [](const auto& root) { return root->pending(); })) {
            DWORD bytes = 0;
            ULONG_PTR key = 0;
            OVERLAPPED* io = nullptr;
            GetQueuedCompletionStatus(port, &bytes, &key, &io, 500);
            if (io && key) reinterpret_cast<Channel*>(key)->pending = false;
        }
    }
};

DirectoryMonitor::DirectoryMonitor(Mode mode) : impl_(std::make_unique<Impl>(mode)) {}
DirectoryMonitor::~DirectoryMonitor() = default;

bool DirectoryMonitor::resourceName(const std::wstring& name) {
    return ::resourceName(name.data(), name.size());
}

std::string DirectoryMonitor::normalizeRoot(const std::string& root) {
    if (root.empty()) return {};
    try {
        std::error_code ec;
        auto path = std::filesystem::absolute(std::filesystem::u8path(root), ec).lexically_normal();
        if (ec) return {};
        while (path != path.root_path() && path.filename().empty()) path = path.parent_path();
        auto wide = path.wstring();
        if (!wide.empty()) CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
        return std::filesystem::path(wide).generic_u8string();
    } catch (const std::exception&) {
        return {};
    }
}

void DirectoryMonitor::setRoots(const std::vector<std::string>& roots) {
    if (roots == impl_->previousInputs) return;
    impl_->previousInputs = roots;
    std::set<std::string> next;
    for (const auto& root : roots) {
        auto key = normalizeRoot(root);
        if (!key.empty()) next.insert(std::move(key));
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (next == impl_->desired) return;
        impl_->desired.swap(next);
        impl_->rootsChanged = true;
    }
    impl_->wake();
}

void DirectoryMonitor::request(const std::string& root) {
    auto key = normalizeRoot(root);
    if (key.empty()) return;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->desired.count(key)) return;
        impl_->explicitRequests.insert(std::move(key));
    }
    impl_->wake();
}

void DirectoryMonitor::Changes::merge(const Changes& other) {
    full |= other.full;
    // A watch attachment requests a full inventory. Explicit writes in the same batch
    // still matter when a file has identical stats or there is no previous inventory.
    files.insert(other.files.begin(), other.files.end());
    if (files.size() > 16384) {
        full = true;
        files.clear();
    }
}

std::map<std::string, DirectoryMonitor::Changes> DirectoryMonitor::pollChanges() {
    std::map<std::string, Changes> result;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    result.swap(impl_->ready);
    for (auto it = result.begin(); it != result.end();)
        if (!impl_->desired.count(it->first)) it = result.erase(it); else ++it;
    return result;
}

std::vector<std::string> DirectoryMonitor::poll() {
    std::vector<std::string> result;
    for (const auto& item : pollChanges()) result.push_back(item.first);
    return result;
}
