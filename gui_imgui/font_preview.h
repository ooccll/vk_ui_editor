#pragma once
#include "raster_image.h"

namespace pr { class GlyphEngine; }

namespace inspector {

struct FontPreviewSettings {
    std::string text, currentText;
    bool automatic = true;
    bool light = false;
    float size = 32, scale = 1;
    int width = 512, height = 220;
};

struct FontPreviewMetadata {
    std::string type, family, text, missing;
    int preset = -1, nativeSize = 0;
    size_t glyphCount = 0;
    bool hasGlyphs = false;
};

bool renderFontPreview(const std::string& prefab, const std::string& uuid,
                       const FontPreviewSettings& settings, pr::GlyphEngine& engine,
                       pr::Image& image, FontPreviewMetadata& metadata, std::string& error);

} // namespace inspector
