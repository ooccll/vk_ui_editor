#include "dx_localization.h"
#include "prefab_cli.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <sstream>

namespace pr {
namespace {

fs::path productDirectory(const fs::path& path) {
    auto normalized = path.lexically_normal();
    if (!normalized.has_filename() && normalized.has_relative_path()) normalized = normalized.parent_path();
    return normalized;
}

bool validLocale(std::string_view locale) {
    return locale.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") ==
           std::string_view::npos;
}

bool missing(const std::error_code& error) {
    return error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory;
}

std::string fileError(const fs::path& file, const std::error_code& error) {
    return file.u8string() + "：" + error.message();
}

std::string asciiLower(std::string name) {
    for (char& c : name) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return name;
}

std::vector<std::string> listTables(const fs::path& directory, std::string& error) {
    // The picker stores a .txt reference for both source TXT files and compiled KBT files.
    std::map<std::string, std::string> tables;
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto& entry = *it;
        if (!entry.is_regular_file(ec)) {
            if (missing(ec)) ec.clear();
            continue;
        }
        auto name = entry.path().filename().u8string();
        const bool binary = asciiLower(entry.path().extension().u8string()) == ".kbt";
        if (binary) name.replace(name.size() - 4, 4, ".txt");
        std::string table(kDxStringTablePrefix);
        table += name;
        if (!isDxStringTable(table)) continue;
        auto key = asciiLower(table);
        if (binary) tables.try_emplace(std::move(key), std::move(table));
        else tables.insert_or_assign(std::move(key), std::move(table));
    }
    if (ec && !missing(ec)) {
        error = fileError(directory, ec);
        return {};
    }
    std::vector<std::string> result;
    result.reserve(tables.size());
    for (auto& entry : tables) result.push_back(std::move(entry.second));
    return result;
}

std::string unescapeText(std::string_view raw) {
    std::string text;
    text.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '\\' && i + 1 < raw.size()) {
            switch (raw[i + 1]) {
            case 'n': text += '\n'; ++i; continue;
            case 't': text += '\t'; ++i; continue;
            case 'r': text += '\r'; ++i; continue;
            case '"': text += '"'; ++i; continue;
            case '\\': text += '\\'; ++i; continue;
            }
        }
        text += c;
    }
    return text;
}

bool parseText(const fs::path& file, DxStringTable& table, std::string& error) {
    std::string text;
    if (!readDxTableText(file, text, error)) return false;
    std::istringstream lines(std::move(text));
    std::string line;
    const auto trimCr = [&line] {
        if (!line.empty() && line.back() == '\r') line.pop_back();
    };
    std::getline(lines, line);
    trimCr();
    if (line != "ID\tLength\tString") {
        error = file.u8string() + "：缺少 ID / Length / String 表头";
        return false;
    }

    size_t lineNumber = 1;
    while (std::getline(lines, line)) {
        ++lineNumber;
        trimCr();
        if (line.find_first_not_of(" \t\r\v\f") == std::string::npos) continue;
        const auto tab = line.find('\t');
        const auto value = tab == std::string::npos ? tab : line.find('\t', tab + 1);
        if (tab == 0 || value == std::string::npos) {
            error = file.u8string() + ":" + std::to_string(lineNumber) + "：字符串表存在无效行";
            return false;
        }
        table.entries.try_emplace(line.substr(0, tab), unescapeText(std::string_view(line).substr(value + 1)));
    }
    return true;
}

bool parseKbt(const fs::path& file, DxStringTable& table, std::string& error) {
    std::string bytes;
    if (!readFileBin(file, bytes, error)) return false;
    const auto word = [&](size_t offset) {
        const auto* b = reinterpret_cast<const unsigned char*>(bytes.data() + offset);
        return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
    };
    constexpr size_t headerSize = 32;
    constexpr size_t rowSize = 12;
    if (bytes.size() < headerSize || bytes.compare(0, 4, "KBT ") != 0 || word(8) != 3 ||
        word(12) != bytes.size() || word(20) != 115 || word(24) != 105 ||
        (word(28) != 83 && word(28) != 115) || word(4) > (bytes.size() - headerSize) / rowSize) {
        error = file.u8string() + "：无效的 DX 字符串 KBT 表";
        return false;
    }

    const size_t count = word(4), pool = headerSize + count * rowSize;
    const auto stringAt = [&](uint32_t offset, std::string& text) {
        if (offset >= bytes.size() - pool) return false;
        const size_t begin = pool + offset, end = bytes.find('\0', begin);
        if (end == std::string::npos) return false;
        text = bytes.substr(begin, end - begin);
        return decodeDxTableText(text, error);
    };
    for (size_t i = 0; i < count; ++i) {
        const size_t row = headerSize + i * rowSize;
        std::string key, value;
        if (!stringAt(word(row), key) || !stringAt(word(row + 8), value)) {
            error = file.u8string() + "：无效的 KBT 字符串";
            return false;
        }
        table.entries.try_emplace(std::move(key), std::move(value));
    }
    return true;
}

struct Revision {
    fs::path source;
    fs::file_time_type stamp{};
    std::uintmax_t size = 0;

    bool operator==(const Revision& other) const {
        return source == other.source && stamp == other.stamp && size == other.size;
    }
};

Revision tableRevision(const fs::path& txt, std::string& error) {
    const std::array<fs::path, 2> candidates{txt, fs::path(txt).replace_extension(".kbt")};
    for (const auto& file : candidates) {
        std::error_code ec;
        const auto status = fs::status(file, ec);
        if (missing(ec) || (!ec && !fs::exists(status))) continue;
        if (ec) {
            error = fileError(file, ec);
            return {};
        }
        if (!fs::is_regular_file(status)) {
            error = file.u8string() + "：DX 字符串表不是常规文件";
            return {};
        }
        Revision revision;
        revision.source = file;
        revision.stamp = fs::last_write_time(file, ec);
        if (!ec) revision.size = fs::file_size(file, ec);
        if (!ec) return revision;
        error = fileError(file, ec);
        return {};
    }
    return {};
}

} // namespace

std::vector<std::string> dxStringTables(const fs::path& productUiRoot, std::string& error) {
    error.clear();
    if (productUiRoot.empty()) {
        error = "未找到 DX 资源目录";
        return {};
    }
    return listTables(productUiRoot / "Scheme" / "Case", error);
}

std::vector<std::string> dxStringLocales(const fs::path& productUiRoot, std::string& error) {
    error.clear();
    if (productUiRoot.empty()) {
        error = "未找到 DX 资源目录";
        return {};
    }
    const auto i18n = productDirectory(productUiRoot).parent_path() / "i18n";
    std::vector<std::string> result;
    std::error_code ec;
    for (fs::directory_iterator it(i18n, ec), end; !ec && it != end; it.increment(ec)) {
        const auto locale = it->path().filename().u8string();
        if (!validLocale(locale)) continue;
        if (!it->is_directory(ec)) {
            if (missing(ec)) ec.clear();
            continue;
        }
        if (!listTables(it->path() / "ui" / "Scheme" / "Case", error).empty()) result.push_back(locale);
        if (!error.empty()) return {};
    }
    if (ec && !missing(ec)) {
        error = fileError(i18n, ec);
        return {};
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::shared_ptr<const DxStringTable> dxStringTableFor(const fs::path& productUiRoot, std::string_view tablePath,
                                                     std::string_view locale, std::string& error) {
    error.clear();
    if (productUiRoot.empty()) {
        error = "未找到 DX 资源目录";
        return {};
    }
    if (!isDxStringTable(tablePath)) {
        error = "无效的 DX 字符串表：" + std::string(tablePath);
        return {};
    }
    if (!validLocale(locale)) {
        error = "无效的 DX 语言：" + std::string(locale);
        return {};
    }

    const auto root = productDirectory(productUiRoot);
    const auto localeRoot = locale.empty() ? root : root.parent_path() / "i18n" / u8path(std::string(locale)) / "ui";
    const auto txt = localeRoot / u8path(std::string(tablePath));
    using Clock = std::chrono::steady_clock;
    struct Cached {
        Clock::time_point checkAfter;
        Revision revision;
        std::shared_ptr<const DxStringTable> table;
        std::string error;
    };
    static std::mutex mutex;
    static std::map<fs::path, Cached> tables;
    std::lock_guard<std::mutex> lock(mutex);
    auto& cached = tables[txt];
    const auto now = Clock::now();
    if (now >= cached.checkAfter) {
        cached.checkAfter = now + std::chrono::seconds(1);
        std::string statusError;
        const auto revision = tableRevision(txt, statusError);
        if (!(revision == cached.revision) || !statusError.empty()) {
            cached.revision = revision;
            cached.error = std::move(statusError);
            cached.table.reset();
            if (!revision.source.empty()) {
                auto table = std::make_shared<DxStringTable>();
                const bool valid = revision.source == txt ? parseText(txt, *table, cached.error) :
                                                            parseKbt(revision.source, *table, cached.error);
                if (valid) cached.table = std::move(table);
            }
        } else if (revision.source.empty()) {
            cached.error.clear();
        }
    }
    error = cached.error;
    return cached.table;
}

std::optional<std::string> resolveDxString(const fs::path& productUiRoot, std::string_view tablePath,
                                           std::string_view key, std::string_view locale, std::string& error) {
    error.clear();
    std::shared_ptr<const DxStringTable> selected;
    if (!locale.empty()) {
        selected = dxStringTableFor(productUiRoot, tablePath, locale, error);
        if (!error.empty()) return std::nullopt;
    }
    const auto base = dxStringTableFor(productUiRoot, tablePath, {}, error);
    if (!error.empty()) return std::nullopt;
    for (const auto& table : {selected, base}) {
        if (!table) continue;
        const auto value = table->entries.find(key);
        if (value != table->entries.end()) return value->second;
    }
    return std::nullopt;
}

} // namespace pr
