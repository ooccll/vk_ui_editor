#pragma once
#include "editor_common.h"

namespace editor {
struct PrefabSaveChoice {
    std::string path, error;
    bool overwrite = false;
};

}
