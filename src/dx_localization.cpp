#include "dx_localization.h"
#include "prefab_cli.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#endif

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

std::optional<fs::path> tablePathFor(const fs::path& productUiRoot, std::string_view tablePath,
                                     std::string_view locale, std::string& error) {
    if (productUiRoot.empty()) {
        error = "未找到 DX 资源目录";
        return std::nullopt;
    }
    if (!isDxStringTable(tablePath)) {
        error = "无效的 DX 字符串表：" + std::string(tablePath);
        return std::nullopt;
    }
    if (!validLocale(locale)) {
        error = "无效的 DX 语言：" + std::string(locale);
        return std::nullopt;
    }
    const auto root = productDirectory(productUiRoot);
    const auto localeRoot = locale.empty() ? root : root.parent_path() / "i18n" / u8path(std::string(locale)) / "ui";
    return localeRoot / u8path(std::string(tablePath));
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

using StringRows = std::map<std::string, size_t, std::less<>>;

bool parseTextRows(const fs::path& file, std::string text, DxStringTable& table, std::string& error,
                   StringRows* rows = nullptr) {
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
        const auto [entry, inserted] = table.entries.try_emplace(
            line.substr(0, tab), unescapeText(std::string_view(line).substr(value + 1)));
        if (inserted) {
            table.lengths.emplace(entry->first, line.substr(tab + 1, value - tab - 1));
            table.orderedIds.push_back(entry->first);
            if (rows) rows->emplace(entry->first, lineNumber - 1);
        }
    }
    return true;
}

bool parseText(const fs::path& file, DxStringTable& table, std::string& error) {
    std::string text;
    return readDxTableText(file, text, error) && parseTextRows(file, std::move(text), table, error);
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
    table.orderedIds.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const size_t row = headerSize + i * rowSize;
        std::string key, value;
        if (!stringAt(word(row), key) || !stringAt(word(row + 8), value)) {
            error = file.u8string() + "：无效的 KBT 字符串";
            return false;
        }
        const auto [entry, inserted] = table.entries.try_emplace(std::move(key), std::move(value));
        if (inserted) {
            table.lengths.emplace(entry->first, std::to_string(word(row + 4)));
            table.orderedIds.push_back(entry->first);
        }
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

using TableClock = std::chrono::steady_clock;
struct CachedTable {
    TableClock::time_point checkAfter;
    Revision revision;
    std::shared_ptr<const DxStringTable> table;
    std::string error;
};

std::mutex tableCacheMutex;
std::map<fs::path, CachedTable> tableCache;

std::string escapeText(std::string_view value) {
    std::string raw;
    raw.reserve(value.size());
    for (const char c : value) {
        switch (c) {
        case '\\': raw += "\\\\"; break;
        case '\n': raw += "\\n"; break;
        case '\r': raw += "\\r"; break;
        case '\t': raw += "\\t"; break;
        case '"': raw += "\\\""; break;
        default: raw += c; break;
        }
    }
    return raw;
}

bool encodeSourceText(std::string_view text, bool gb18030, std::string& encoded, std::string& error) {
    encoded.clear();
    if (text.empty()) return true;
#ifdef _WIN32
    if (text.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
        error = "词条过长";
        return false;
    }
    const int size = static_cast<int>(text.size());
    const int wideSize = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (!wideSize) {
        error = "词条包含无效的 UTF-8 字符";
        return false;
    }
    if (gb18030) {
        constexpr UINT codePage = 54936;
        std::wstring wide(static_cast<size_t>(wideSize), L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, wide.data(), wideSize);
        const int byteSize = WideCharToMultiByte(codePage, WC_ERR_INVALID_CHARS, wide.data(), wideSize,
                                                nullptr, 0, nullptr, nullptr);
        if (byteSize) {
            encoded.resize(static_cast<size_t>(byteSize));
            if (WideCharToMultiByte(codePage, WC_ERR_INVALID_CHARS, wide.data(), wideSize,
                                   encoded.data(), byteSize, nullptr, nullptr) == byteSize) {
                std::wstring roundTrip(static_cast<size_t>(wideSize), L'\0');
                if (MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, encoded.data(), byteSize,
                                        roundTrip.data(), wideSize) == wideSize && roundTrip == wide) return true;
            }
        }
        error = "文案包含源表编码无法保存的字符";
        return false;
    }
#else
    if (gb18030) {
        error = "当前平台无法写入 GB18030 源表";
        return false;
    }
    try {
        (void)ordered_json(std::string(text)).dump();
    } catch (const ordered_json::type_error&) {
        error = "词条包含无效的 UTF-8 字符";
        return false;
    }
#endif
    encoded.assign(text);
    return true;
}

bool decodeSourceText(std::string& text, bool gb18030, std::string& error) {
#ifdef _WIN32
    if (gb18030) {
        constexpr UINT codePage = 54936;
        const int size = static_cast<int>(text.size());
        const int wideSize = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
        if (wideSize) {
            std::wstring wide(static_cast<size_t>(wideSize), L'\0');
            MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, text.data(), size, wide.data(), wideSize);
            const int byteSize = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), wideSize,
                                                      nullptr, 0, nullptr, nullptr);
            if (byteSize) {
                text.resize(static_cast<size_t>(byteSize));
                if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), wideSize,
                                       text.data(), byteSize, nullptr, nullptr) == byteSize) return true;
            }
        }
        error = "源表的 GB18030 编码无效";
        return false;
    }
#else
    (void)gb18030;
#endif
    return decodeDxTableText(text, error);
}

bool sameTableFile(const fs::path& requested, const fs::path& source, std::string& error) {
    std::error_code ec;
    if (fs::equivalent(requested, source, ec)) return true;
    error = "源表位置已改变，请刷新后重试";
    return false;
}

bool writeSourceIfUnchanged(const fs::path& requested, const fs::path& source, const std::string& original,
                            const std::string& bytes, std::string& error) {
    static std::mutex writes;
    std::lock_guard<std::mutex> lock(writes);
    const auto unchanged = [&] {
        if (!sameTableFile(requested, source, error)) return false;
        std::string current;
        if (!readFileBin(source, current, error)) return false;
        if (current == original) return true;
        error = "表已被其他人修改，请刷新后重试";
        return false;
    };
    if (!unchanged()) return false;
    if (bytes == original) return true;

    auto suffix = genCreatorUuid();
    std::replace(suffix.begin(), suffix.end(), '/', '_');
    auto temporary = source;
    temporary += ".dx-strings-" + suffix + ".tmp";
    if (!writeFileAtomic(temporary, bytes, error)) return false;
    std::error_code ec;
    bool replaced = false;
    if (unchanged()) {
#ifdef _WIN32
        replaced = MoveFileExW(temporary.c_str(), source.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        if (!replaced) ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
#else
        fs::rename(temporary, source, ec);
        replaced = !ec;
#endif
        if (!replaced) error = fileError(source, ec);
    }
    if (!replaced) {
        fs::remove(temporary, ec);
        return false;
    }
    std::lock_guard<std::mutex> cacheLock(tableCacheMutex);
    tableCache.erase(requested);
    tableCache.erase(source);
    return true;
}

} // namespace

struct DxStringTableSource::Snapshot {
    fs::path requested, file;
    std::string bytes;
    bool gb18030 = false;
    StringRows rows;
    std::vector<size_t> starts;

    static std::shared_ptr<const DxStringTableSource> parse(const fs::path& requested, const fs::path& file,
        std::string bytes, std::string readOnlyReason, std::string& error, bool keepGb18030 = false) {
        auto snapshot = std::make_shared<Snapshot>();
        snapshot->requested = requested;
        snapshot->file = file;
        snapshot->bytes = std::move(bytes);
        const auto raw = std::string_view(snapshot->bytes);
        const size_t bom = raw.substr(0, 3) == "\xef\xbb\xbf" ? 3 : 0;
        std::string text = keepGb18030 ? std::string(raw.substr(bom)) : snapshot->bytes;
        if (!decodeSourceText(text, keepGb18030, error)) return {};
        snapshot->gb18030 = keepGb18030 || text != raw.substr(bom);
        snapshot->starts.push_back(bom);
        for (size_t line = raw.find('\n', bom); line != std::string_view::npos; line = raw.find('\n', line + 1))
            snapshot->starts.push_back(line + 1);
        auto result = std::make_shared<DxStringTableSource>();
        if (!parseTextRows(requested, std::move(text), result->table, error, &snapshot->rows)) return {};
        result->editable = readOnlyReason.empty();
        result->readOnlyReason = std::move(readOnlyReason);
        result->snapshot = std::move(snapshot);
        return result;
    }
};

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

std::shared_ptr<const DxStringTableSource> readDxStringTableSource(const fs::path& productUiRoot,
    std::string_view tablePath, std::string_view locale, std::string& error) {
    error.clear();
    const auto txt = tablePathFor(productUiRoot, tablePath, locale, error);
    if (!txt) return {};
    const auto revision = tableRevision(*txt, error);
    if (revision.source.empty()) return {};
    if (revision.source != *txt) {
        auto result = std::make_shared<DxStringTableSource>();
        result->readOnlyReason = "当前语言只有 KBT，维护词条需要 TXT 源表";
        return parseKbt(revision.source, result->table, error) ? result : nullptr;
    }

    std::string bytes;
    if (!readFileBin(*txt, bytes, error)) return {};
    std::error_code ec;
    const auto file = fs::canonical(*txt, ec);
    const bool local = !ec && fs::equivalent(file.parent_path(), txt->parent_path(), ec);
    return DxStringTableSource::Snapshot::parse(*txt, file, std::move(bytes),
        local ? "" : "源表链接指向其他目录，此处只能查看", error);
}

std::shared_ptr<const DxStringTableSource> editDxStringTableSource(const DxStringTableSource& source,
    DxStringEdit action, std::string_view oldKey, std::string_view key, std::string_view value, std::string& error) {
    error.clear();
    if (!source.editable || !source.snapshot) {
        error = source.readOnlyReason.empty() ? "请选择可编辑的 TXT 源表" : source.readOnlyReason;
        return {};
    }
    const auto& snapshot = *source.snapshot;
    const auto old = snapshot.rows.find(oldKey);
    if (action != DxStringEdit::Add && old == snapshot.rows.end()) {
        error = "请选择已有词条";
        return {};
    }

    std::string row;
    if (action != DxStringEdit::Delete) {
        if (key.find_first_not_of(" \t\r\n\v\f") == std::string_view::npos ||
            key.find_first_of("\t\r\n") != std::string_view::npos || key.find('\0') != std::string_view::npos) {
            error = "ID 不能为空，也不能包含换行或制表符";
            return {};
        }
        if (value.find('\0') != std::string_view::npos) {
            error = "文案包含空字符";
            return {};
        }
        if ((action == DxStringEdit::Add || key != oldKey) && snapshot.rows.find(key) != snapshot.rows.end()) {
            error = "本表已有该 ID";
            return {};
        }
        std::string encoded;
        if (!encodeSourceText(key, snapshot.gb18030, row, error) ||
            !encodeSourceText(escapeText(value), snapshot.gb18030, encoded, error)) return {};
        row += '\t';
        row += std::to_string(encoded.size());
        row += '\t';
        row += encoded;
    }

    auto bytes = snapshot.bytes;
    if (action == DxStringEdit::Add) {
        const char* eol = bytes.find("\r\n") != std::string::npos ? "\r\n" : "\n";
        if (bytes.back() == '\n') bytes += row + eol;
        else bytes += eol + row;
    } else {
        size_t begin = snapshot.starts[old->second];
        const bool hasNext = old->second + 1 < snapshot.starts.size();
        const size_t after = hasNext ? snapshot.starts[old->second + 1] : bytes.size();
        if (action == DxStringEdit::Delete) {
            // 保留文件原有的末行换行风格。
            if (!hasNext && begin > 0) {
                --begin;
                if (begin > 0 && bytes[begin - 1] == '\r') --begin;
            }
            bytes.erase(begin, after - begin);
        } else {
            size_t end = hasNext ? after - 1 : after;
            if (end > begin && bytes[end - 1] == '\r') --end;
            bytes.replace(begin, end - begin, row);
        }
    }
    const auto result = DxStringTableSource::Snapshot::parse(snapshot.requested, snapshot.file, std::move(bytes),
        "", error, snapshot.gb18030);
    if (!result || !writeSourceIfUnchanged(snapshot.requested, snapshot.file, snapshot.bytes,
                                          result->snapshot->bytes, error)) return {};
    return result;
}

std::shared_ptr<const DxStringTable> dxStringTableFor(const fs::path& productUiRoot, std::string_view tablePath,
                                                     std::string_view locale, std::string& error) {
    error.clear();
    const auto txt = tablePathFor(productUiRoot, tablePath, locale, error);
    if (!txt) return {};
    std::lock_guard<std::mutex> lock(tableCacheMutex);
    auto& cached = tableCache[*txt];
    const auto now = TableClock::now();
    if (now >= cached.checkAfter) {
        cached.checkAfter = now + std::chrono::seconds(1);
        std::string statusError;
        const auto revision = tableRevision(*txt, statusError);
        if (!(revision == cached.revision) || !statusError.empty()) {
            cached.revision = revision;
            cached.error = std::move(statusError);
            cached.table.reset();
            if (!revision.source.empty()) {
                auto table = std::make_shared<DxStringTable>();
                const bool valid = revision.source == *txt ? parseText(*txt, *table, cached.error) :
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
