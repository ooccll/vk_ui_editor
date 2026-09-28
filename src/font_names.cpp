// font_names.cpp — 对应 slice_exporter._resolve_font_display_names
#include "font_names.h"

#include "json_util.h"
#include "win_process.h"

#include <cctype>
#include <map>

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


} // namespace

FontDisplayNames resolveFontDisplayNames(const std::string& fontPath) {
    FontDisplayNames result;
    if (fontPath.empty()) return result;

    const std::string ext = lowerExt(fontPath);
    if (ext != ".ttf" && ext != ".otf" && ext != ".ttc" && ext != ".otc") return result;

    static std::map<std::string, FontDisplayNames> cache;
    const std::string absPath = fs::absolute(u8path(fontPath)).string();
    std::string cacheKey = absPath;
    for (char& c : cacheKey) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto cached = cache.find(cacheKey);
    if (cached != cache.end()) return cached->second;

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
#endif

    cache[cacheKey] = result;
    return result;
}

} // namespace pr