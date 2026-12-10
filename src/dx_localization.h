#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pr {

struct DxStringTable {
    std::map<std::string, std::string, std::less<>> entries;
    // The Length field as stored in the table, including empty TXT fields.
    std::map<std::string, std::string, std::less<>> lengths;
    std::vector<std::string> orderedIds;
};

enum class DxStringEdit { Add, Update, Delete };

struct DxStringTableSource {
    DxStringTable table;
    bool editable = false;
    std::string readOnlyReason;

private:
    struct Snapshot;
    std::shared_ptr<const Snapshot> snapshot;
    friend std::shared_ptr<const DxStringTableSource> readDxStringTableSource(
        const std::filesystem::path&, std::string_view, std::string_view, std::string&);
    friend std::shared_ptr<const DxStringTableSource> editDxStringTableSource(
        const DxStringTableSource&, DxStringEdit, std::string_view, std::string_view,
        std::string_view, std::string&);
};

struct DxLocalizationDependency {
    std::string tablePath;
    std::string locale;
    std::shared_ptr<const DxStringTable> table;
    std::string error;
};

inline constexpr std::string_view kDxStringTablePrefix = "Scheme/Case/";

inline bool isDxStringTable(std::string_view tablePath) {
    if (tablePath.rfind(kDxStringTablePrefix, 0) != 0) return false;
    const auto filename = tablePath.substr(kDxStringTablePrefix.size());
    const auto equalAscii = [](std::string_view lhs, std::string_view lower) {
        if (lhs.size() != lower.size()) return false;
        for (std::size_t i = 0; i < lhs.size(); ++i) {
            const char letter = lhs[i];
            const char normalized = letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter + ('a' - 'A')) : letter;
            if (normalized != lower[i]) return false;
        }
        return true;
    };
    if (filename.size() < 10 || !equalAscii(filename.substr(0, 6), "string") ||
        !equalAscii(filename.substr(filename.size() - 4), ".txt")) return false;
    if (filename.size() == 10) return true;
    if (filename.size() < 12 || filename[6] != '_') return false;
    for (unsigned char c : filename.substr(7, filename.size() - 11)) {
        if (c < 32 || std::string_view(R"(/\\:*?"<>|.)").find(static_cast<char>(c)) != std::string_view::npos)
            return false;
    }
    return true;
}

std::vector<std::string> dxStringTables(const std::filesystem::path& productUiRoot, std::string& error);
std::vector<std::string> dxStringLocales(const std::filesystem::path& productUiRoot, std::string& error);

// Reads the exact language's editable source and its revision. KBT tables are
// browsable but read-only. A missing table returns nullptr without an error.
std::shared_ptr<const DxStringTableSource> readDxStringTableSource(const std::filesystem::path& productUiRoot,
    std::string_view tablePath, std::string_view locale, std::string& error);

// Writes a decoded UTF-8 value (including actual newlines and tabs). Uses the
// source snapshot to reject stale edits and returns the new snapshot on success.
std::shared_ptr<const DxStringTableSource> editDxStringTableSource(const DxStringTableSource& source,
    DxStringEdit action, std::string_view oldKey, std::string_view key, std::string_view value, std::string& error);

// Reads the requested language's table. An empty locale means the source table.
// An absent file returns nullptr with no error, and malformed files return an error.
std::shared_ptr<const DxStringTable> dxStringTableFor(const std::filesystem::path& productUiRoot,
                                                     std::string_view tablePath, std::string_view locale,
                                                     std::string& error);

// Looks for the exact key in the selected language, then in the source table.
// A present empty string is a valid translation.
std::optional<std::string> resolveDxString(const std::filesystem::path& productUiRoot,
                                           std::string_view tablePath, std::string_view key,
                                           std::string_view locale, std::string& error);

} // namespace pr
