#pragma once

#include "asset_index.h"

namespace pr {

struct DxResourceScanStatus {
    bool configured = false;
    bool optedIn = false;
    bool active = false;
    fs::path ruleFile;
    fs::path settingsFile;
    std::string error;
};

DxResourceScanStatus dxResourceScanStatus(const ProjectPaths& paths);
// Persists the next launch's preference. The current process keeps one policy per project.
bool setDxResourceScanPreference(const ProjectPaths& paths, bool enabled, std::string& error);

// Returns an empty function for an unfiltered project. Inputs are physical file paths.
std::function<bool(const fs::path&)> dxResourceFileFilter(const ProjectPaths& paths);

} // namespace pr
