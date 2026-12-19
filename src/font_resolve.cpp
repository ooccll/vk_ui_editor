// font_resolve.cpp — 文本组件 → 字体文件 → 裸表（对应 renderer 的字体解析与 _get_font）
#include "font_resolve.h"
#include "dx_text_catalog.h"
#include "json_util.h"
#include "prefab_tree.h"

#include <algorithm>
#include <cctype>
#include <mutex>

namespace pr {

PreviewFontOverride resolveDxSchemeFont(const DxFontSchemeStyle& style, const std::string& assetsRoot,
                                        const PreviewFontOverride& slot) {
    if (style.source == "fontID" && !slot.file.empty()) return slot;
    if (style.source == "system") return {resolveSystemFamilyFile(ordered_json{{"_fontFamily", style.asset}}), 0};
    return {(u8path(assetsRoot) / u8path(style.asset)).u8string(), 0};
}

namespace {

// 系统字体家族 → 文件名（与 renderer._SYSTEM_FONT_FILES 一致，键为小写）
const std::pair<const char*, const char*> kSystemFontFiles[] = {
    {"arial", "arial.ttf"},
    {"arial black", "ariblk.ttf"},
    {"tahoma", "tahoma.ttf"},
    {"verdana", "verdana.ttf"},
    {"times new roman", "times.ttf"},
    {"courier new", "cour.ttf"},
    {"georgia", "georgia.ttf"},
    {"segoe ui", "segoeui.ttf"},
    {"calibri", "calibri.ttf"},
    {"consolas", "consola.ttf"},
    {"microsoft yahei", "msyh.ttc"},
    {"msyh", "msyh.ttc"},
    {"simhei", "simhei.ttf"},
    {"simsun", "simsun.ttc"},
};

// _get_font 的默认字体链（按顺序取第一个可加载者）
const char* kDefaultFontChain[] = {
    "msyh.ttc", "simhei.ttf", "simsun.ttc", "consola.ttf",
    "arial.ttf", "NotoSansCJK-Regular.ttc", "DejaVuSans.ttf",
};

const char* kSystemFontDirs[] = {
    "C:\\Windows\\Fonts", "/usr/share/fonts", "/System/Library/Fonts",
};

std::string toLower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    size_t first = 0;
    while (first < s.size() && std::isspace(static_cast<unsigned char>(s[first]))) first++;
    size_t last = s.size();
    while (last > first && std::isspace(static_cast<unsigned char>(s[last - 1]))) last--;
    return s.substr(first, last - first);
}

bool isFile(const std::string& path) {
    std::error_code ec;
    return !path.empty() && fs::is_regular_file(u8path(path), ec);
}

bool isDirectory(const std::string& path) {
    std::error_code ec;
    return !path.empty() && fs::is_directory(u8path(path), ec);
}

std::string pathExtension(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    return toLower(path.substr(dot));
}

// 去掉 <tag ...> 形式的标记（对应 re.sub(r"<[^>]*>", "", text)）
std::string stripTags(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '<') {
            const size_t close = text.find('>', i + 1);
            if (close != std::string::npos) {
                i = close + 1;
                continue;
            }
        }
        out += text[i++];
    }
    return out;
}

} // namespace

void applyPreviewFontOverride(Node* root, const AssetIndex& index,
                              const PreviewFontOverride& font) {
    if (!root) return;
    root->previewFontFile.clear();
    root->previewFontOffsetY = 0;
    auto* text = root->label() ? root->label() : root->richText();
    auto* ext = root->getComponent("cc.LabelExt");
    // CreatorReader.fbs defaults fontID to 0. -1 keeps a private font;
    // 1 belongs to the client's independent battle-text setting.
    const int id = ext ? intOr(member(ext->json(), "fontID"), 0) : 0;
    if (text && id == 0 && !font.file.empty()) {
        const auto original = toLower(resolveFontRefPath(text->json(), index));
        if (pathExtension(original) != ".fnt") {
            root->previewFontFile = font.file;
            root->previewFontOffsetY = font.offsetY;
        }
    }
    for (auto* child : root->children) applyPreviewFontOverride(child, index, font);
}

bool textUsesSystemFont(const ordered_json& data) {
    const ordered_json& v = firstNonNull(data, "_isSystemFontUsed", "_N$isSystemFontUsed");
    if(v.is_null()&&strOr(member(data,"__type__"),"")=="cc.RichText") {
        const auto& ref=firstNonNull(data,"_N$font","_font");
        return !ref.is_object()||strOr(member(ref,"__uuid__"),"").empty();
    }
    return v.is_null() ? true : truthy(v);
}

std::string paintSystemFontFamily(const ordered_json& data, bool richText) {
    if(richText) {
        const auto& ref=firstNonNull(data,"_N$font","_font");
        if(ref.is_object()&&!strOr(member(ref,"__uuid__"),"").empty())return {};
    } else if(!textUsesSystemFont(data))return {};
    const auto family=trim(strOr(firstNonNull(data,"_N$fontFamily","_fontFamily"),""));
    return family.empty()?"Arial":family;
}

std::string resolveFontRefPath(const ordered_json& data, const AssetIndex& index) {
    if (textUsesSystemFont(data)) return "";
    const ordered_json& ref = firstNonNull(data, "_N$file", "_font", "_N$font");
    if (!ref.is_object()) return "";
    const std::string uuid = strOr(member(ref, "__uuid__"), "");
    if (uuid.empty()) return "";
    const std::string path = index.resolvePath(uuid);
    if (!isFile(path)) return "";
    return path;
}

std::string resolveLabelFontRefPath(const Node& node, const ordered_json& data, const AssetIndex& index) {
    return node.labelFontScheme ? node.previewFontFile : resolveFontRefPath(data, index);
}

std::string resolveSystemFamilyFile(const ordered_json& data) {
    if (!textUsesSystemFont(data)) return "";
    const std::string family =
        trim(strOr(firstNonNull(data, "_N$fontFamily", "_fontFamily"), ""));
    if (family.empty()) return "";
    const std::string key = toLower(family);
    std::string candidate;
    for (const auto& entry : kSystemFontFiles) {
        if (key == entry.first) {
            candidate = entry.second;
            break;
        }
    }
    if (!candidate.empty()) {
        for (const char* dir : kSystemFontDirs) {
            const fs::path path = u8path(dir) / candidate;
            if (isFile(path.u8string())) return path.u8string();
        }
    }
    if (isFile(family)) return family;
    return "";
}

std::string resolveUsableSystemFamilyFile(const ordered_json& data, const std::string* localizedText) {
    const std::string path = resolveSystemFamilyFile(data);
    if (path.empty()) return "";
    const std::string text = localizedText ? *localizedText
        : strOr(firstNonNull(data, "_N$string", "_string"), "");
    const std::string stripped = stripTags(text);
    if (!stripped.empty()) {
        const FontTables* tables = loadFontTables(path);
        // 参考实现：读不出表或文件打不开都视为"覆盖"（不触发回退）
        if (tables != nullptr && !fontCoversText(*tables, stripped)) return "";
    }
    return path;
}

std::string resolveTruetypeFontPath(const ordered_json& data, const AssetIndex& index) {
    const std::string path = resolveFontRefPath(data, index);
    const std::string ext = pathExtension(path);
    if (ext != ".ttf" && ext != ".otf" && ext != ".ttc" && ext != ".otc") return "";
    return path;
}

std::string textComponentFontFile(const ordered_json& data, const AssetIndex& index,
                                 bool labelMode, const std::string* localizedText) {
    std::string path = labelMode ? resolveTruetypeFontPath(data, index)
                                 : resolveFontRefPath(data, index);
    if (path.empty()) path = resolveUsableSystemFamilyFile(data, localizedText);
    return path;
}

const FontHandle& acquireFont(const std::string& resolvedPath) {
    static std::map<std::string, FontHandle> cache;
    // 进程内全局缓存：GUI 的后台线程（切图导出含文本）与渲染线程可能并发调用，必须加锁
    static std::mutex cacheMutex;
    const std::lock_guard<std::mutex> lock(cacheMutex);
    auto cached = cache.find(resolvedPath);
    if (cached != cache.end()) return cached->second;

    FontHandle handle;
    if (isFile(resolvedPath)) {
        handle.tables = loadFontTables(resolvedPath);
        if (handle.tables != nullptr) {
            handle.file = resolvedPath;
            return cache.emplace(resolvedPath, std::move(handle)).first->second;
        }
    }
    for (const char* name : kDefaultFontChain) {
        for (const char* dir : kSystemFontDirs) {
            const fs::path path = u8path(dir) / name;
            if (!isFile(path.u8string())) continue;
            const FontTables* tables = loadFontTables(path.u8string());
            if (tables != nullptr) {
                handle.tables = tables;
                handle.file = path.u8string();
                return cache.emplace(resolvedPath, std::move(handle)).first->second;
            }
        }
    }
    // 最后按目录枚举（对应 _get_font 的 C:\Windows\Fonts 扫描）
    for (const char* dir : kSystemFontDirs) {
        if (!isDirectory(dir)) continue;
        std::vector<std::string> candidates;
        std::error_code ec;
        for (fs::directory_iterator it(u8path(dir), ec), end; it != end; it.increment(ec)) {
            if (ec) break;
            if (!it->is_regular_file(ec)) continue;
            const std::string name = toLower(it->path().filename().u8string());
            const size_t dot = name.find_last_of('.');
            const std::string ext = dot == std::string::npos ? "" : name.substr(dot);
            if (ext == ".ttf" || ext == ".ttc") candidates.push_back(it->path().u8string());
        }
        std::sort(candidates.begin(), candidates.end());
        for (const std::string& path : candidates) {
            const FontTables* tables = loadFontTables(path);
            if (tables != nullptr) {
                handle.tables = tables;
                handle.file = path;
                return cache.emplace(resolvedPath, std::move(handle)).first->second;
            }
        }
    }

    return cache.emplace(resolvedPath, std::move(handle)).first->second;
}

} // namespace pr
