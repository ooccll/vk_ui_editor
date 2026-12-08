#include "dx_text_catalog.h"
#include "prefab_cli.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <limits>
#include <locale>
#include <mutex>
#include <sstream>
#include <stdexcept>

namespace pr {
namespace {

using Fields = std::map<std::string, std::string>;
using IniSections = std::map<std::string, Fields>;

std::string trim(std::string_view value) {
    const auto begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) return {};
    return std::string(value.substr(begin, value.find_last_not_of(" \t\r\n") - begin + 1));
}

std::string asciiLower(std::string_view text) {
    std::string result(text);
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return result;
}

bool isDecimalInteger(std::string_view text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}

std::string stripComment(std::string_view value) {
    for (size_t i = 1; i < value.size(); ++i) {
        if ((value[i] == ';' || value[i] == '#') && (value[i - 1] == ' ' || value[i - 1] == '\t')) {
            return trim(value.substr(0, i));
        }
    }
    return trim(value);
}

std::string readTable(const fs::path& file) {
    std::string text, error;
    if (!readDxTableText(file, text, error)) throw std::runtime_error(error);
    return text;
}

std::runtime_error lineError(const fs::path& file, size_t line, const char* message) {
    return std::runtime_error(file.filename().u8string() + ":" + std::to_string(line) + " " + message);
}

IniSections readIni(const fs::path& file) {
    std::istringstream lines(readTable(file));
    IniSections result;
    Fields* section = nullptr;
    std::string line;
    size_t lineNumber = 0;
    while (std::getline(lines, line)) {
        ++lineNumber;
        line = trim(line);
        if (line.empty() || line.front() == ';' || line.front() == '#') continue;

        if (line.front() == '[') {
            const auto close = line.find(']');
            if (close == std::string::npos || close == 1) throw lineError(file, lineNumber, "无效分节");
            const auto suffix = trim(std::string_view(line).substr(close + 1));
            if (!suffix.empty() && suffix.front() != ';' && suffix.front() != '#')
                throw lineError(file, lineNumber, "无效分节");
            auto [it, inserted] = result.try_emplace(line.substr(1, close - 1));
            if (!inserted) throw lineError(file, lineNumber, "重复分节");
            section = &it->second;
            continue;
        }

        const auto equal = line.find('=');
        if (!section || equal == std::string::npos) throw lineError(file, lineNumber, "无效字段");
        const auto key = trim(std::string_view(line).substr(0, equal));
        if (key.empty() || key.find_first_of(" \t") != std::string::npos)
            throw lineError(file, lineNumber, "无效字段");
        const auto value = stripComment(std::string_view(line).substr(equal + 1));
        if (!section->emplace(key, value).second) throw lineError(file, lineNumber, "重复字段");
    }
    return result;
}

std::string field(const Fields& row, const char* key, std::string fallback = {}) {
    const auto it = row.find(key);
    return it == row.end() ? std::move(fallback) : it->second;
}

double numericField(const Fields& row, const char* key, double fallback, bool integer = false) {
    const auto it = row.find(key);
    if (it == row.end()) return fallback;
    std::istringstream input(it->second);
    input.imbue(std::locale::classic());
    double number = 0;
    if (!(input >> std::noskipws >> number) || !input.eof() || !std::isfinite(number) ||
        std::abs(number) > std::numeric_limits<float>::max() ||
        (integer && (std::trunc(number) != number || std::abs(number) > std::numeric_limits<int>::max()))) {
        throw std::runtime_error(std::string(key) + " 的数值无效 " + it->second);
    }
    return number;
}

int integerField(const Fields& row, const char* key, int fallback) {
    return static_cast<int>(numericField(row, key, fallback, true));
}

bool flag(const Fields& row, const char* key, bool fallback) {
    const auto value = field(row, key, fallback ? "1" : "0");
    if (value != "0" && value != "1") throw std::runtime_error(std::string(key) + " 只允许 0 或 1");
    return value == "1";
}

template<typename Visitor>
void readNumberedRows(const fs::path& file, Visitor visit) {
    const auto rows = readIni(file);
    std::set<int> ids;
    for (const auto& [section, row] : rows) {
        if (!isDecimalInteger(section)) continue;
        int id = -1;
        if (!parseIntStrict(section, id, 0) || !ids.insert(id).second)
            throw std::runtime_error(file.filename().u8string() + " 中的编号无效或重复 " + section);
        try {
            visit(id, row);
        } catch (const std::runtime_error& issue) {
            throw std::runtime_error(file.filename().u8string() + " [" + section + "] " + issue.what());
        }
    }
}

bool validAsset(const DxFontDefinition& font) {
    if (font.asset.empty() || font.asset.find_first_of(":\\") != std::string::npos) return false;
    if (font.source == "system") return font.asset.find('/') == std::string::npos;
    if (font.source != "asset" && font.source != "fontID") return false;
    if (font.asset.rfind("Fonts/", 0) != 0 || font.asset.size() <= 6) return false;
    for (const auto& part : u8path(font.asset)) {
        if (part == "..") return false;
    }
    return true;
}

DxFontDefinition fontDefinition(const Fields& row, DxFontDefinition base = {}) {
    const auto file = row.find("File");
    if (file != row.end()) {
        base.asset = file->second;
        std::replace(base.asset.begin(), base.asset.end(), '\\', '/');
        base.source = base.asset.find('/') == std::string::npos ? "system" : "asset";
        const auto lower = asciiLower(base.asset);
        if (lower.rfind("/ui/font/", 0) == 0) base.asset.replace(0, 9, "Fonts/");
        else if (lower.rfind("ui/font/", 0) == 0) base.asset.replace(0, 8, "Fonts/");
    }
    base.source = field(row, "Source", base.source);
    base.size = numericField(row, "Size", base.size);
    base.faceIndex = integerField(row, "FaceIndex", base.faceIndex);
    base.mipmap = flag(row, "IsMipmap", base.mipmap);
    if (!validAsset(base) || base.size <= 0 || base.faceIndex < 0)
        throw std::runtime_error("字体来源、文件、字号或字体索引无效");
    return base;
}

void readColors(const fs::path& file, DxTextCatalog& result) {
    std::istringstream lines(readTable(file));
    std::string line;
    size_t lineNumber = 0;
    while (std::getline(lines, line)) {
        ++lineNumber;
        line = trim(line);
        if (line.empty() || line.front() == ';' || line.front() == '#') continue;
        line = stripComment(line);
        std::vector<std::string> fields;
        std::istringstream columns(line);
        if (line.find('\t') != std::string::npos) {
            for (std::string part; std::getline(columns, part, '\t');) fields.push_back(trim(part));
        } else {
            for (std::string part; columns >> part;) fields.push_back(std::move(part));
        }
        if (fields.size() == 4 && asciiLower(fields[0]) == "name" && asciiLower(fields[1]) == "r" &&
            asciiLower(fields[2]) == "g" && asciiLower(fields[3]) == "b") continue;

        DxRgb rgb{};
        if (fields.size() != 4 || fields[0].empty())
            throw lineError(file, lineNumber, "需要颜色名称和 RGB 分量");
        for (size_t i = 0; i < rgb.size(); ++i) {
            if (!isDecimalInteger(fields[i + 1]) || !parseIntStrict(fields[i + 1], rgb[i], 0, 255))
                throw lineError(file, lineNumber, "RGB 分量必须在 0 到 255 之间");
        }
        const auto key = asciiLower(fields[0]);
        result.colors.try_emplace(key, DxNamedColor{std::move(fields[0]), rgb});
    }
}

std::string fontTableLocale(std::string_view filename) {
    constexpr std::string_view prefix = "fontlist.ini.";
    if (filename == "fontlist.ini.meta" || filename.rfind(prefix, 0) != 0) return {};
    const auto locale = filename.substr(prefix.size());
    return locale.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos
        ? std::string(locale) : std::string();
}

void normalizeFontFileNames(const fs::path& productUiRoot, DxTextCatalog& catalog) {
    std::map<std::string, std::string> filenames;
    std::error_code ec;
    for (fs::directory_iterator it(productUiRoot / "Fonts", ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().u8string();
        filenames.try_emplace(asciiLower(name), name);
    }
    const auto normalize = [&](DxFontDefinition& font) {
        const std::string_view path = font.asset;
        if (path.rfind("Fonts/", 0) != 0 || path.find('/', 6) != std::string_view::npos) return;
        const auto found = filenames.find(asciiLower(path.substr(6)));
        if (found != filenames.end()) font.asset = "Fonts/" + found->second;
    };
    for (auto& [id, font] : catalog.fonts) {
        normalize(font.base);
        for (auto& [locale, definition] : font.locales) normalize(definition);
    }
}

void readLocales(const fs::path& directory, DxTextCatalog& result) {
    for (const auto& entry : fs::directory_iterator(directory)) {
        const auto locale = fontTableLocale(entry.path().filename().u8string());
        if (locale.empty()) continue;
        readNumberedRows(entry.path(), [&](int id, const Fields& row) {
            const auto found = result.fonts.find(id);
            if (found == result.fonts.end()) throw std::runtime_error("未知字体资源 " + std::to_string(id));
            auto& font = found->second;
            font.locales.emplace(locale, fontDefinition(row, font.base));
        });
    }
}

} // namespace

const DxNamedColor* DxTextCatalog::findColor(std::string_view name) const {
    const auto found = colors.find(asciiLower(name));
    return found != colors.end() ? &found->second : nullptr;
}

std::optional<DxFontSchemeStyle> DxTextCatalog::resolveScheme(int id, const DxFontSchemeOptions& options,
                                                             std::string& error, const DxFontScheme* draft) const {
    error.clear();
    const auto found = schemes.find(id);
    if (!draft && found == schemes.end()) {
        error = "字体方案不存在 " + std::to_string(id);
        return std::nullopt;
    }
    const auto& scheme = draft ? *draft : found->second;
    if (!(scheme.scale > 0) || !std::isfinite(scheme.scale)) {
        error = "字体缩放必须为有限正数";
        return std::nullopt;
    }
    const auto resource = fonts.find(scheme.fontId);
    const auto* color = findColor(scheme.colorName);
    const auto* outline = findColor(scheme.outlineColorName);
    const auto* shadow = findColor(scheme.shadowColorName);
    if (resource == fonts.end() || !color || (scheme.outlineWidth > 0 && !outline) || (scheme.shadowSize > 0 && !shadow)) {
        error = "字体方案引用的资源或配色不存在 " + std::to_string(id);
        return std::nullopt;
    }

    const auto& font = resource->second;
    const auto locale = font.locales.find(options.locale);
    const auto& effective = locale == font.locales.end() ? font.base : locale->second;
    if (effective.faceIndex != 0 || effective.mipmap) {
        error = "字体方案使用了非零字体索引或 Mipmap " + std::to_string(id);
        return std::nullopt;
    }

    const double size = std::round((effective.size + options.fontOffset) * scheme.scale * options.globalScale);
    if (!(options.globalScale > 0) || !std::isfinite(size) || size <= 0 || size > std::numeric_limits<int>::max()) {
        error = "字体方案的有效字号超出范围 " + std::to_string(id);
        return std::nullopt;
    }

    DxFontSchemeStyle style;
    style.fontId = scheme.fontId;
    style.asset = font.base.source == "fontID" && !options.slotAsset.empty() ? options.slotAsset : effective.asset;
    style.source = effective.source;
    style.fontSize = static_cast<int>(size);
    style.color = color->rgb;
    if (scheme.outlineWidth > 0) style.outline = DxFontSchemeStyle::Outline{scheme.outlineWidth, outline->rgb};
    if (scheme.shadowSize > 0) style.shadow = DxFontSchemeStyle::Shadow{scheme.shadowSize, shadow->rgb};
    return style;
}

bool readDxTextCatalog(const fs::path& productUiRoot, DxTextCatalog& out, std::string& error) {
    error.clear();
    if (productUiRoot.empty()) {
        error = "未找到 DX 资源目录";
        return false;
    }
    const auto directory = productUiRoot / "Scheme" / "Elem";
    DxTextCatalog catalog;
    try {
        readNumberedRows(directory / "fontlist.ini", [&](int id, const Fields& row) {
            catalog.fonts[id].base = fontDefinition(row);
        });
        readLocales(directory, catalog);
        readColors(directory / "Color.txt", catalog);
        readNumberedRows(directory / "Font.ini", [&](int id, const Fields& row) {
            DxFontScheme scheme;
            scheme.name = field(row, "Name");
            scheme.fontId = integerField(row, "FontID", -1);
            scheme.scale = numericField(row, "FontScale", 1);
            scheme.colorName = field(row, "Color");
            scheme.outlineWidth = integerField(row, "BorderSize", 0);
            scheme.outlineColorName = field(row, "BorderColor");
            scheme.shadowSize = integerField(row, "ProjectionSize", 0);
            scheme.shadowColorName = field(row, "ProjectionColor");
            if (scheme.outlineWidth == 0 && scheme.outlineColorName.empty()) scheme.outlineColorName = "black";
            if (scheme.shadowSize == 0 && scheme.shadowColorName.empty()) scheme.shadowColorName = "black";

            if (!catalog.fonts.count(scheme.fontId)) throw std::runtime_error("未知字体资源 " + std::to_string(scheme.fontId));
            if (scheme.scale < 0 || scheme.outlineWidth < 0 || scheme.outlineWidth > 2 || scheme.shadowSize < 0)
                throw std::runtime_error("缩放、描边或投影数值超出范围");
            for (const auto& color : {scheme.colorName, scheme.outlineColorName, scheme.shadowColorName}) {
                if (!catalog.findColor(color)) throw std::runtime_error("配色不存在 " + color);
            }
            catalog.schemes.emplace(id, std::move(scheme));
        });
    } catch (const std::runtime_error& issue) {
        error = issue.what();
        return false;
    }
    normalizeFontFileNames(productUiRoot, catalog);
    out = std::move(catalog);
    return true;
}

std::shared_ptr<const DxTextCatalog> dxTextCatalogFor(const fs::path& productUiRoot, std::string& error, bool forceRefresh) {
    if (productUiRoot.empty()) {
        error = "未找到 DX 资源目录";
        return {};
    }

    using Clock = std::chrono::steady_clock;
    using Revision = std::pair<fs::file_time_type, std::uintmax_t>;
    struct Cached {
        Clock::time_point checkAfter;
        std::map<fs::path, Revision> revisions;
        std::shared_ptr<const DxTextCatalog> catalog;
        std::string error;
    };
    static std::mutex mutex;
    static std::map<fs::path, Cached> products;
    std::lock_guard<std::mutex> lock(mutex);
    auto& entry = products[productUiRoot.lexically_normal()];
    const auto now = Clock::now();
    if (forceRefresh || now >= entry.checkAfter) {
        entry.checkAfter = now + std::chrono::seconds(1);
        try {
            std::map<fs::path, Revision> revisions;
            const auto directory = productUiRoot / "Scheme" / "Elem";
            const auto record = [&](const fs::path& path) {
                revisions.emplace(path.filename(), Revision{fs::last_write_time(path), fs::file_size(path)});
            };
            for (const auto& name : {"Font.ini", "fontlist.ini", "Color.txt"}) record(directory / name);
            for (const auto& file : fs::directory_iterator(directory)) {
                if (!fontTableLocale(file.path().filename().u8string()).empty()) record(file.path());
            }
            std::error_code statusError;
            const auto fontStamp = fs::last_write_time(productUiRoot / "Fonts", statusError);
            if (!statusError) revisions.emplace("Fonts", Revision{fontStamp, 0});
            if (forceRefresh || entry.revisions != revisions) {
                auto catalog = std::make_shared<DxTextCatalog>();
                entry.catalog = readDxTextCatalog(productUiRoot, *catalog, entry.error) ? catalog : nullptr;
                entry.revisions = std::move(revisions);
            }
        } catch (const fs::filesystem_error& issue) {
            entry.revisions.clear();
            entry.catalog.reset();
            entry.error = issue.what();
        }
    }
    error = entry.error;
    return entry.catalog;
}

} // namespace pr
