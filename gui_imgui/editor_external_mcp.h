#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace editor {
uint32_t parseMcpPid(const std::string& text);
int runExternalMcp(const std::vector<std::string>& args);
}
