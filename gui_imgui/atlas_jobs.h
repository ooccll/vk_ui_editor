#pragma once
#include "prefab_cli.h"
#include <atomic>
#include <functional>

namespace atlas {
struct Request {
    bool pack = true, recursive = false, overwrite = false, rightClick = false;
    std::vector<std::string> inputs;
    std::string output, name;
};
using Progress = std::function<void(const std::string&, int, int)>;
// Inspection only enumerates inputs and destinations; it never creates output files.
ordered_json inspect(const Request& request);
ordered_json inventory(const Request& request);
ordered_json run(const Request& request, const std::atomic<bool>& cancel, Progress progress);
// Refresh exported frame JSON from existing Creator metadata; does not import/repack textures.
ordered_json refreshAll(const std::string& projectRoot, const std::atomic<bool>& cancel, Progress progress);
ordered_json configuration(bool pack = true, const std::string& preferred = {});
}
