#pragma once
#include "prefab_cli.h"

namespace ccreator {
// The worker and component defaults are compiled into the GUI; only Node and the project's exporter are external.
ordered_json generate(const std::string& prefab, const std::string& sourceHash, int timeoutMs = 60000);
ordered_json updateDxFontCatalog(ordered_json request);
}
