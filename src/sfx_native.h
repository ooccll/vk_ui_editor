#pragma once
#include "sfx_preview.h"

namespace pr {
// Process-owned renderer. Construct only inside --sfx-worker, never in the GUI.
class NativeSfxRenderer {
public:
    NativeSfxRenderer();
    ~NativeSfxRenderer();
    bool render(const SfxFrameRequest&, Image&, std::vector<std::string>&, std::string&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
