#pragma once
#include <string>
namespace pr {
// These helpers never render or simulate particles. Native rendering lives in the worker.
std::string detectSfxRootFromPrefab(const std::string& prefabPath);
// Estimated timeline upper bound only; a metadata parsing failure does not disable native rendering.
double estimateSfxDuration(const std::string& root, const std::string& pssPath);
void clearSfxCache();
} // namespace pr
