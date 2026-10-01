// font_names.cpp — 对应 slice_exporter._resolve_font_display_names
#include "font_names.h"

#include "json_util.h"
#include "prof.h"
#include "win_process.h"

#include <cctype>
#include <map>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {
namespace {

std::string lowerExt(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    std::string ext = path.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

std::string stemOfBasename(const std::string& path) {
    size_t slash = path.find_last_of("/\\");
    std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
    const size_t dot = base.rfind('.');
    if (dot == std::string::npos || dot == 0) return base;
    return base.substr(0, dot);
}

std::string lowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// 精确读回 64 位整数：mtime 的纳秒值（约 1.8e18）超出 double 的 53 位精确范围，
// 走 numOr(默认 double) 会被舍入，导致每次都比不中而白起 PowerShell。
uint64_t exactU64(const ordered_json& v) {
    if (v.is_number_unsigned()) return v.get<uint64_t>();
    if (v.is_number_integer()) return static_cast<uint64_t>(v.get<int64_t>());
    if (v.is_number_float()) return static_cast<uint64_t>(v.get<double>());
    return 0;
}

// 查询结果只取决于字体文件内容，故按「(路径, 大小, 修改时间)」判失效。
// 单次 PowerShell 查询要 ~300ms（要起进程并载入 .NET/WPF），而它在渲染路径上是同步调用，
// 所以除了进程内缓存，还落一份到用户目录供后续进程直接命中。
struct CacheEntry {
    uint64_t size = 0;
    uint64_t mtime = 0;
    FontDisplayNames names;
};

struct NameStore {
    std::mutex mutex;
    bool diskLoaded = false;
    std::map<std::string, CacheEntry> memory;   // 本进程查过的（含磁盘读回的）
    std::map<std::string, CacheEntry> disk;     // 落盘内容（读回后与 memory 同源）
};

NameStore& nameStore() {
    static NameStore* store = new NameStore();
    return *store;
}

std::string fontNameCachePath() {
    const std::string dir = userDataDir();
    return dir.empty() ? std::string() : dir + "/font_names.json";
}

// 读回落盘缓存；失败（无用户目录/文件缺失/损坏）就当没有，退化为每次查询
void ensureDiskLoaded(NameStore& store) {
    if (store.diskLoaded) return;
    store.diskLoaded = true;
    const std::string path = fontNameCachePath();
    if (path.empty()) return;
    std::string raw;
    std::string err;
    if (!readFileBin(u8path(path), raw, err)) return;
    ordered_json doc;
    try {
        doc = ordered_json::parse(raw);
    } catch (const std::exception&) {
        return;
    }
    const ordered_json& fonts = member(doc, "fonts");
    if (!fonts.is_object()) return;
    for (auto it = fonts.begin(); it != fonts.end(); ++it) {
        const ordered_json& v = it.value();
        if (!v.is_object()) continue;
        CacheEntry entry;
        entry.size = exactU64(member(v, "size"));
        entry.mtime = exactU64(member(v, "mtime"));
        entry.names.englishName = strOr(member(v, "englishName"), "");
        entry.names.localizedName = strOr(member(v, "localizedName"), "");
        entry.names.postScriptName = strOr(member(v, "postScriptName"), "");
        if (entry.names.englishName.empty() && entry.names.localizedName.empty()) continue;
        store.disk[lowerAscii(it.key())] = std::move(entry);
    }
}

// 把新查到的结果并回落盘缓存。写失败只影响下次启动的速度，不影响正确性。
void persistName(const std::string& key, const CacheEntry& entry) {
    NameStore& store = nameStore();
    const std::string path = fontNameCachePath();
    if (path.empty()) return;
    store.disk[key] = entry;
    ordered_json fonts = ordered_json::object();
    for (const auto& kv : store.disk) {
        ordered_json item = ordered_json::object();
        item["size"] = static_cast<unsigned long long>(kv.second.size);
        item["mtime"] = static_cast<unsigned long long>(kv.second.mtime);
        item["englishName"] = kv.second.names.englishName;
        item["localizedName"] = kv.second.names.localizedName;
        item["postScriptName"] = kv.second.names.postScriptName;
        fonts[kv.first] = std::move(item);
    }
    ordered_json doc = ordered_json::object();
    doc["version"] = 1;
    doc["fonts"] = std::move(fonts);
    std::string err;
    writeFileBin(u8path(path), doc.dump(2), err);
}

} // namespace

FontDisplayNames resolveFontDisplayNames(const std::string& fontPath) {
    return resolveFontDisplayNames(fontPath, nullptr);
}

FontDisplayNames resolveFontDisplayNames(const std::string& fontPath, bool* queried) {
    if (queried != nullptr) *queried = false;
    FontDisplayNames result;
    if (fontPath.empty()) return result;

    const std::string ext = lowerExt(fontPath);
    if (ext != ".ttf" && ext != ".otf" && ext != ".ttc" && ext != ".otc") return result;

    const std::string absPath = fs::absolute(u8path(fontPath)).u8string();
    const std::string cacheKey = lowerAscii(absPath);
    std::error_code ec;
    const uint64_t fileSize = fs::file_size(u8path(fontPath), ec);
    const uint64_t fileMtime = ec ? 0
        : static_cast<uint64_t>(
              fs::last_write_time(u8path(fontPath), ec).time_since_epoch().count());

    NameStore& store = nameStore();
    {
        // 进程内命中（含磁盘读回的）：渲染线程与切图导出线程都会调用，必须加锁
        const std::lock_guard<std::mutex> lock(store.mutex);
        auto known = store.memory.find(cacheKey);
        if (known != store.memory.end() && known->second.size == fileSize
            && known->second.mtime == fileMtime) {
            return known->second.names;
        }
        ensureDiskLoaded(store);
        auto onDisk = store.disk.find(cacheKey);
        if (onDisk != store.disk.end() && onDisk->second.size == fileSize
            && onDisk->second.mtime == fileMtime) {
            store.memory[cacheKey] = onDisk->second;
            return onDisk->second.names;
        }
    }

#ifdef _WIN32
    std::string uri = absPath;
    for (char& c : uri) if (c == '\\') c = '/';
    const std::string script =
        // 显式要求 UTF-8 输出：参考实现未设置编码，结果随宿主控制台代码页漂移；
        // 这里固定为 UTF-8，使名称稳定正确（见头文件说明）。
        "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
        "Add-Type -AssemblyName PresentationCore; "
        "$uri = New-Object System.Uri('file:///" + uri + "'); "
        "$gt = New-Object System.Windows.Media.GlyphTypeface($uri); "
        "$pairs = [ordered]@{}; "
        "$en = $gt.Win32FamilyNames[[System.Globalization.CultureInfo]::GetCultureInfo('en-US')]; "
        "$zh = $gt.Win32FamilyNames[[System.Globalization.CultureInfo]::GetCultureInfo('zh-CN')]; "
        "if (-not $en) { $en = $gt.FamilyNames[[System.Globalization.CultureInfo]::GetCultureInfo('en-US')] }; "
        "if (-not $zh) { $zh = $gt.FamilyNames[[System.Globalization.CultureInfo]::GetCultureInfo('zh-CN')] }; "
        "$pairs['englishName'] = [string]$en; "
        "$pairs['localizedName'] = [string]$zh; "
        "$pairs['postScriptName'] = [string]$gt.FontUri; "
        "$pairs | ConvertTo-Json -Compress";

    const std::string commandLine = "powershell -NoProfile -ExecutionPolicy Bypass -Command \""
                                    + script + "\"";
    std::string raw;
    {
        if (queried != nullptr) *queried = true;
        ProfScope _p("fontName.powershell");
        if (runCaptureCommand(commandLine, 8000, raw)) {
            std::string trimmed = raw;
            while (!trimmed.empty() && (trimmed.back() == '\r' || trimmed.back() == '\n'
                                        || trimmed.back() == ' ' || trimmed.back() == '\t')) {
                trimmed.pop_back();
            }
            if (!trimmed.empty()) {
                ordered_json payload;
                bool parsed = true;
                try {
                    payload = ordered_json::parse(trimmed);
                } catch (const std::exception&) {
                    parsed = false;
                }
                if (parsed && payload.is_object()) {
                    result.englishName = strOr(member(payload, "englishName"), "");
                    result.localizedName = strOr(member(payload, "localizedName"), "");
                    result.postScriptName = stemOfBasename(fontPath);
                }
            }
        }
    }
#endif

    {
        const std::lock_guard<std::mutex> lock(store.mutex);
        CacheEntry entry;
        entry.size = fileSize;
        entry.mtime = fileMtime;
        entry.names = result;
        store.memory[cacheKey] = entry;
        // 只落盘成功的结果：查询失败（PowerShell 不可用等）留作进程内记忆，
        // 下次进程还会重试，不会把一次失败固化到磁盘上。
        if (!result.englishName.empty() || !result.localizedName.empty()) {
            persistName(cacheKey, entry);
        }
    }
    return result;
}

// 后台预热：只查「没查过」的字体。查询失败的（脚本不可用等）不落盘，下次进程仍会重试。
size_t warmFontDisplayNames(const std::vector<std::string>& fontPaths) {
    size_t queriedCount = 0;
    for (const std::string& path : fontPaths) {
        bool queried = false;
        resolveFontDisplayNames(path, &queried);
        if (queried) queriedCount++;
    }
    return queriedCount;
}

} // namespace pr
