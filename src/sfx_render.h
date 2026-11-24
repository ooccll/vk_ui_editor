#pragma once
#include <string>
#include <utility>
#include <vector>
namespace pr {
struct Node;
// CCSFX emits from the top-left of the node's bounding box in its parent's space.
std::pair<double, double> sfxWorldOrigin(const Node& node);
// These helpers never render or simulate particles. Native rendering lives in the worker.
std::string detectSfxRootFromPrefab(const std::string& prefabPath);
// Estimated timeline upper bound only; a metadata parsing failure does not disable native rendering.
double estimateSfxDuration(const std::string& root, const std::string& pssPath);
// Authored local XY AABB, {minX,minY,maxX,maxY}; empty if unavailable/degenerate.
std::vector<double> sfxReferenceBounds(const std::string& root, const std::string& pssPath);
void clearSfxCache();
} // namespace pr
