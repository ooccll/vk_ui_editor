#pragma once
#include "third_party/nlohmann/json.hpp"
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace pr {
// Process lifetime lease. A published version is immutable while any worker uses it.
class SfxDllCache {
public:
    SfxDllCache();
    ~SfxDllCache();
    SfxDllCache(const SfxDllCache&) = delete;
    SfxDllCache& operator=(const SfxDllCache&) = delete;
    void prepare(const std::filesystem::path& client, const std::function<bool()>& cancelled = {},
                 const std::filesystem::path& cacheRoot = {});
    const std::filesystem::path& bin() const;
    const nlohmann::json& sources() const;
    // Engine globals/DLLs are deliberately never unloaded; their lease must also survive to process exit.
    void pinUntilProcessExit();
    // Reject modules loaded from the original client, including explicit absolute loads.
    nlohmann::json auditModules(const std::filesystem::path& client) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// Bounded PE parser shared by dependency discovery and synthetic fixture tests.
std::vector<std::string> sfxDllImports(const std::string& bytes);
} // namespace pr
