#pragma once
#include <string>
#include <vector>

namespace editor {
int runExternalMcp(const std::vector<std::string>& args);
std::string mcpPrefabRoot(const std::string& prefab);
}
