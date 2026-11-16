#pragma once
#include <windows.h>
#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <json.hpp>

namespace editor::update {
namespace fs = std::filesystem;
using Json = nlohmann::json;
inline constexpr char repository[] = "https://github.com/ooccll/vk-ui-editor-releases";
inline constexpr char manifestUrl[] = "https://github.com/ooccll/vk-ui-editor-releases/releases/latest/download/update.json";
inline constexpr unsigned long long intervalMs = 10 * 60 * 1000;
inline constexpr size_t maxNotesBytes = 128 * 1024;
struct Version {
    std::array<unsigned, 3> parts{};
    static Version parse(const std::string& text);
    bool operator<(const Version& rhs) const { return parts < rhs.parts; }
};
struct ReleaseNotes {
    std::string version, notes;
};
struct Release {
    std::string version, sourceCommit, sha256, notes, downloadUrl;
    // Missing or invalid optional history never prevents installing a release.
    std::optional<std::vector<ReleaseNotes>> history;
    uint64_t size = 0;
    Json json() const;
    static Release parse(const Json& value);
    std::string notesSince(const std::string& currentVersion) const;
    std::string allNotes() const;
};
std::string fileHash(const fs::path& path);
std::string fileVersion(const fs::path& path);
void validateFile(const fs::path& path, const Release& release);
fs::path executablePath();
fs::path resultPath(const fs::path& target);
std::wstring quoteArg(const std::wstring& arg);
// HTTPS only, bounded response size/deadline, normal certificate validation.
void fetch(const std::string& url, uint64_t limit, std::atomic<bool>& cancel,
           const std::function<void(const char*, size_t)>& consume,
           std::atomic<uint64_t>* received = nullptr);
std::string fetchText(const std::string& url, std::atomic<bool>& cancel);
// Job must be in our per-installation update directory. The helper waits on
// an inherited process handle, never on a PID which could have been reused.
bool launchHelper(const fs::path& staged, const Release& release, std::string& error);
int applyJob(const fs::path& jobPath, HANDLE parent);
#ifdef EDITOR_UPDATE_TESTS
extern std::function<void(const char*, const fs::path&, const fs::path&)> installTestHook;
#endif

struct Service {
    bool enabled = false, busy = false, downloading = false, installPending = false;
    bool errorVisible = false;
    bool lastCheckSucceeded = false;
    std::string status, logMessage;
    std::optional<Release> available;
    // Keep release history even when there is no newer version to install.
    std::optional<Release> latest;
    fs::path staged;
    uint64_t nextCheck = 0;
    std::atomic<uint64_t> received{0};
    std::atomic<bool> cancel{false}, done{false};
    std::thread worker;
    struct Outcome { std::optional<Release> release; fs::path file; std::string error; bool cancelled = false; } outcome;
    ~Service();
    void tick(uint64_t now);
    void check(bool manual = false);
    void download();
    void stop();
    void abandonInstall();
    void readResult();
    // Call only after an interactive frame has been successfully presented.
    void finishStartup();
    bool startupCleanupDone = false;
    std::string startupResultMessage;
    uint64_t nextStartupCleanup = 0;
    unsigned startupCleanupAttempts = 0;
    bool shouldCheck(uint64_t now) const { return enabled && !busy && !installPending && now >= nextCheck; }
#ifdef EDITOR_ENABLE_GUI_TESTS
    bool simulated = false;
    unsigned downloadStarts = 0;
#endif
};
}
