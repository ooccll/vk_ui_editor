#pragma once

#include <memory>
#include <map>
#include <set>
#include <string>
#include <vector>

// Owns one worker for a set of roots. Notifications request an inventory check;
// this class never reads file contents or touches UI state.
class DirectoryMonitor {
public:
    enum class Mode { Prefabs, Resources };
    explicit DirectoryMonitor(Mode mode = Mode::Prefabs);
    ~DirectoryMonitor();
    DirectoryMonitor(const DirectoryMonitor&) = delete;
    DirectoryMonitor& operator=(const DirectoryMonitor&) = delete;

    // UTF-8 absolute, lexically normalized, case-folded Windows root key.
    static std::string normalizeRoot(const std::string& root);
    static bool resourceName(const std::wstring& name);
    // Called on the main thread; identical frame inputs are a cheap no-op.
    void setRoots(const std::vector<std::string>& roots);
    void request(const std::string& root);
    // Drains deduplicated requests for roots still present in setRoots().
    struct Changes {
        bool full = false;
        std::set<std::string> files;
        void merge(const Changes& other);
    };
    std::map<std::string, Changes> pollChanges();
    std::vector<std::string> poll();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
