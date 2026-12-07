#pragma once

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace pr {

using DxRgb = std::array<int, 3>;

struct DxNamedColor {
    std::string name;
    DxRgb rgb{};
};

struct DxFontDefinition {
    std::string asset;
    std::string source = "asset";
    double size = 0;
    int faceIndex = 0;
    bool mipmap = false;
};

struct DxFontResource {
    DxFontDefinition base;
    std::map<std::string, DxFontDefinition> locales;
};

struct DxFontScheme {
    std::string name;
    int fontId = -1;
    double scale = 1;
    std::string colorName;
    int outlineWidth = 0;
    std::string outlineColorName;
    int shadowSize = 0;
    std::string shadowColorName;
};

struct DxFontSchemeOptions {
    std::string locale;
    std::string slotAsset;
    double fontOffset = 0;
    double globalScale = 1;
};

struct DxFontSchemeStyle {
    struct Outline {
        int width = 0;
        DxRgb color{};
    };
    struct Shadow {
        int size = 0;
        DxRgb color{};
    };

    int fontId = -1;
    std::string asset;
    std::string source;
    int fontSize = 0;
    double scale = 1;
    DxRgb color{};
    std::optional<Outline> outline;
    std::optional<Shadow> shadow;
};

struct DxTextCatalog {
    std::map<int, DxFontResource> fonts;
    std::map<int, DxFontScheme> schemes;
    std::map<std::string, DxNamedColor> colors;

    const DxNamedColor* findColor(std::string_view name) const;
    std::optional<DxFontSchemeStyle> resolveScheme(int id, const DxFontSchemeOptions& options,
                                                   std::string& error, const DxFontScheme* draft = nullptr) const;
};

// Reads a snapshot of the DX product's font and color configuration.
bool readDxTextCatalog(const std::filesystem::path& productUiRoot, DxTextCatalog& out,
                       std::string& error);

// Shares an immutable snapshot across the inspector and preview workers.
std::shared_ptr<const DxTextCatalog> dxTextCatalogFor(const std::filesystem::path& productUiRoot,
                                                     std::string& error, bool forceRefresh = false);

} // namespace pr
