#pragma once

#include <memory>
#include <string>
#include <vector>

// Owns one worker for all open prefab roots. Notifications request a full
// inventory check; this class never reads prefab contents or touches UI state.
class DirectoryMonitor {
public:
    DirectoryMonitor();
    ~DirectoryMonitor();
    DirectoryMonitor(const DirectoryMonitor&) = delete;
    DirectoryMonitor& operator=(const DirectoryMonitor&) = delete;

    // UTF-8 absolute, lexically normalized, case-folded Windows root key.
    static std::string normalizeRoot(const std::string& root);
    // Called on the main thread; identical frame inputs are a cheap no-op.
    void setRoots(const std::vector<std::string>& roots);
    void request(const std::string& root);
    // Drains deduplicated requests for roots still present in setRoots().
    std::vector<std::string> poll();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
