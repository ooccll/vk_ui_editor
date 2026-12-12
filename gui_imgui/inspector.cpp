#include "inspector.h"
#include "directory_monitor.h"
#include "component_materials.h"
#include "dx_button.h"
#include "dx_button_tips.h"
#include "dx_toggle.h"
#include "dx_editor_components.h"
#include "dx_layout.h"
#include "dx_widget.h"
#include "dx_text_catalog.h"
#include "file_open_dialog.h"
#include "inspector_visibility.h"
#include "ui_widgets.h"
#include "imgui_internal.h"
#include "asset_index.h"
#include "glyph_raster.h"
#include "font_names.h"
#include "font_tables.h"
#include "html_parser.h"
#include "json_util.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <string_view>
#include <thread>
#include <utility>

namespace inspector {
namespace {
const ImVec4 kEditableTextColor(1, 0.55f, 0, 1);
constexpr const char* kHdNineSliceUnsupported = "HD 工程暂不支持修改图片的九宫格元数据";
// 仅由 UI 线程访问；跨 Inspector/分页共享，并随 gui_state.json 落盘。
// 按引用类型分组，组内最近使用过的搜索词排在前面。
std::map<std::string, std::vector<std::string>> referenceSearchHistory;
constexpr size_t kReferenceSearchHistoryLimit = 10;
std::string referenceSearchType(const std::string& type) { return type.empty() ? "Object" : type; }
std::string trimSearchTerm(const std::string& value) {
    size_t begin = 0, end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return value.substr(begin, end - begin);
}
void pushEditableTextColor(bool readOnly) {
    const bool disabled = readOnly || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled);
    ImGui::PushStyleColor(ImGuiCol_Text, disabled ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : kEditableTextColor);
}
std::string token(const std::string& s) {
    std::string out;
    for (char c : s) { if (c == '~') out += "~0"; else if (c == '/') out += "~1"; else out += c; }
    return out;
}
std::string fieldId(int id, const std::string& path) { return std::to_string(id) + ":" + path; }
bool isLabelManualFontProperty(std::string_view name) {
    return name == "fontSize" || name == "font" || name == "useSystemFont";
}
bool isLabelExtWritingProperty(std::string_view name) {
    if (name.rfind("_N$", 0) == 0) name.remove_prefix(3);
    else if (!name.empty() && name.front() == '_') name.remove_prefix(1);
    return name == "writingMode" || name == "columnDirection" || name == "verticalCharacterSpacing" ||
           name == "verticalColumnSpacing" || name == "verticalOverflow";
}
int layoutPropertyInt(const ordered_json& object, const char* name, int fallback, bool dxProject = false) {
    const auto value = propertyValue(object, propertyFor(object, name, dxProject));
    return value.is_number() ? value.get<int>() : fallback;
}
bool layoutPropertyVisible(const ordered_json& object, const Property& property, bool dxProject) {
    if (objectType(object) != "cc.Layout") return true;

    const int type = layoutPropertyInt(object, "type", 0);
    const int resize = layoutPropertyInt(object, "resizeMode", 0);
    const std::string name = property.name.empty() ? property.key : property.name;
    if (dxProject && name == "affectedByScale") return false;
    const bool wrap = dxProject && type == pr::dxlayout::wrap;
    if (name == "wrapRowReverse" || name == "wrapItemVerticalAlign") return wrap;
    if (wrap) return name != "cellSize" && name != "startAxis" && name != "spacingModeX" && name != "spacingModeY";
    if (name == "cellSize") {
        return type == 3 && resize == 2; // GRID + CHILDREN
    }
    if (name == "startAxis") {
        return type == 3;
    }
    const bool showPadding = type != 0 || resize == 1; // NONE only shows padding when resizing the container.
    if (name == "paddingLeft" || name == "paddingRight") {
        return showPadding && type != 2;
    }
    if (name == "paddingTop" || name == "paddingBottom") {
        return showPadding && type != 1;
    }
    if (name == "spacingX" || name == "spacingModeX") {
        return type == 1 || type == 3;
    }
    if (name == "spacingY" || name == "spacingModeY") {
        return type == 2 || type == 3;
    }
    if (name == "verticalDirection") {
        return type == 2 || type == 3;
    }
    if (name == "horizontalDirection") {
        return type == 1 || type == 3;
    }
    return true;
}
bool cellMarginsOverrideSpacing(const ordered_json& objects, int layoutId) {
    if (layoutPropertyInt(objects[layoutId], "type", 0) == 0) return false;
    const int owner = nodeOfComponent(objects, layoutId);
    if (owner < 0) return false;
    for (int node = owner, visited = 0; node >= 0 && node < int(objects.size()) && visited < int(objects.size());
         node = parentNodeId(objects, node), ++visited) {
        if (pr::member(objects[node], "_active") == false) return false;
        if (node == owner) continue;
        for (int comp : compIds(objects, node)) {
            if (objectType(objects[comp]) == "cc.PageView" &&
                refId(pr::firstNonNull(objects[comp], "_N$content", "_content", "content")) == owner)
                return false;
        }
    }
    for (int child : childIds(objects, owner)) {
        if (pr::member(objects[child], "_active") == false) continue;
        for (int comp : compIds(objects, child)) {
            if (objectType(objects[comp]) == pr::dxlayout::cellMarginType && pr::dxlayout::cellMargins(objects[comp]).any())
                return true;
        }
    }
    return false;
}
float luaVariableNameOffset(size_t count, float scale) {
    const auto lastIndex = "[" + std::to_string(count > 0 ? count - 1 : 0) + "]";
    return ImGui::CalcTextSize("-").x + 2 * ImGui::GetStyle().FramePadding.x +
        ImGui::CalcTextSize(lastIndex.c_str()).x + 6 * scale;
}
bool luaTableMemberList(const std::string& ownerType, const std::string& path) {
    return ownerType == "cc.LuaVariableTable" && path == "/luaVariableTable";
}
bool luaBindingList(const std::string& ownerType, const std::string& path) {
    return ownerType == "cc.LuaBind" && (path == "/variables" || path == "/variablesTable" || path == "/constVariables");
}
float propertyRowIndent(const std::string& ownerType, const std::string& arrayPath, int depth, float scale) {
    if (luaTableMemberList(ownerType, arrayPath)) return ImGui::GetStyle().IndentSpacing;
    return luaBindingList(ownerType, arrayPath) ? 0.0f : depth * 8.0f * scale;
}
bool luaVariableList(const std::string& ownerType, const std::string& path) {
    return (ownerType == "cc.LuaBind" && path == "/variables") || luaTableMemberList(ownerType, path);
}
void fitPropertyComboOptions(float textWidth) {
    const auto& style = ImGui::GetStyle();
    const float maximum = std::max(1.0f, ImGui::GetWindowViewport()->WorkSize.x - 2 * style.WindowPadding.x);
    const float width = std::min(maximum, std::max(ImGui::CalcItemWidth(), textWidth + 2 * style.FramePadding.x + style.ScrollbarSize));
    // Set only width so ImGui keeps its default popup height.
    ImGui::SetNextWindowSize(ImVec2(width, 0));
}
std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}
std::string trim(std::string s) {
    const auto begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return {};
    const auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}
std::u32string fontSchemeSearchText(std::string_view text) {
    std::u32string result;
    bool gap = false;
    for (char32_t character : pr::utf8ToCodepoints(std::string(text))) {
        if (character == U' ' || character == U'\u3000' || character == U'\u00a0' || character == U'·' ||
            (character >= U'\t' && character <= U'\r')) {
            gap = true;
            continue;
        }
        if (character >= U'！' && character <= U'～') character -= U'！' - U'!';
        if (character >= U'A' && character <= U'Z') character += U'a' - U'A';
        if (gap && !result.empty()) result += U' ';
        result += character;
        gap = false;
    }
    return result;
}
int fontSchemeWordScore(std::u32string_view name, std::u32string_view word) {
    if (name == word) return 0;
    const auto start = name.find(word);
    if (start == 0) return 1;
    if (start != std::u32string_view::npos) return 2;
    size_t index = 0;
    for (const auto character : name) if (character == word[index] && ++index == word.size()) return 3;
    return -1;
}
bool dxFontSchemeProperty(const ordered_json& objects, int id, const std::string& field) {
    const auto type = objectType(objects[id]);
    if (type == "cc.LabelExt") return field == "fontSchemeId";
    if (type == "cc.Button") return dxbutton::schemeField(field);
    return dxtoggle::fontField(field) && (type == "cc.Toggle" || (type == "cc.ButtonExt" &&
        dxbutton::component(objects, nodeOfComponent(objects, id), "cc.Toggle") >= 0));
}
std::string fitCaption(std::string text, float width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
    while (!text.empty() && ImGui::CalcTextSize((text + "...").c_str()).x > width) {
        size_t n = text.size() - 1;
        while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xc0) == 0x80) --n;
        text.resize(n);
    }
    return text + "...";
}
std::string displayPath(std::string path) {
    std::replace(path.begin(), path.end(), '/', '\\');
    return path;
}
std::string spriteFileName(std::string name) {
    const auto separator = name.find_last_of("/\\");
    if (separator != std::string::npos) name.erase(0, separator + 1);
    if (name.size() >= 4 && lower(name.substr(name.size() - 4)) == ".png") name.resize(name.size() - 4);
    return name;
}
// 把资源相对来源路径插入目录树；沿路的目录与叶子各计一次帧数，目录帧数即递归聚合值。
void insertAtlasSource(AtlasTreeNode& root, const std::string& source) {
    AtlasTreeNode* node = &root;
    size_t begin = 0;
    while (begin < source.size()) {
        const size_t end = source.find('\\', begin);
        const std::string part = source.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        if (part.empty()) break;
        const bool leaf = end == std::string::npos;
        const std::string id = node->id.empty() ? part : node->id + "\\" + part;
        auto& child = node->children.emplace(part, AtlasTreeNode{}).first->second;
        if (child.id.empty()) { child.id = id; child.label = part; }
        child.directory = !leaf;
        ++child.frames;
        if (leaf) break;
        node = &child;
        begin = end + 1;
    }
}
// 目录筛选匹配自身及子路径；叶子图集只匹配精确来源路径。
bool atlasFilterMatches(const std::string& filter, const std::string& source) {
    if (filter.empty()) return true;
    if (source == filter) return true;
    return source.size() > filter.size() && source.compare(0, filter.size(), filter) == 0 &&
        source[filter.size()] == '\\';
}
bool assetMatches(const std::string& expected, const std::string& actual) {
    return expected.empty() || expected == "Object" || expected == "cc.Asset" || isAssignable(actual, expected) ||
        (expected == "cc.Font" && (actual == "cc.TTFFont" || actual == "cc.BitmapFont"));
}
bool fontType(const std::string& type) {
    return type == "cc.Font" || type == "cc.TTFFont" || type == "cc.BitmapFont";
}
bool textComponentType(const std::string& type) {
    return type == "cc.Label" || type == "cc.RichText";
}
bool isLabelString(const std::string& type, const Property& property) {
    return type == "cc.Label" && property.name == "string";
}
std::string fontSample(const ordered_json& object) {
    const auto value = object.value("_string", object.value("_N$string", ordered_json()));
    std::string text = value.is_string() ? value.get<std::string>() : "";
    if (objectType(object) == "cc.RichText") {
        struct PlainText : pr::HtmlHandler {
            std::string text;
            void handleData(const std::string& value) override { text += value; }
            void handleStartTag(const std::string& tag, const pr::HtmlAttrs&) override { if (tag == "br") text += '\n'; }
            void handleEndTag(const std::string&) override {}
        } plain;
        pr::parseHtml(text, plain);
        text = plain.text;
    }
    return text;
}
int resizeBuffer(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        s->resize(data->BufSize);
        data->Buf = s->data();
    }
    return 0;
}
std::string scalarText(const ordered_json& v) {
    return v.is_string() ? v.get<std::string>() : v.dump();
}
std::string parseNumber(const std::string& text, bool integer, bool unsignedValue, ordered_json& value) {
    const char* begin = text.data();
    const char* end = begin + text.size();
    if (begin != end && *begin == '+') ++begin;
    if (integer) {
        if (unsignedValue && (text.empty() || text.front() != '-')) {
            uint64_t n = 0; const auto r = std::from_chars(begin, end, n);
            if (r.ec != std::errc() || r.ptr != end || begin == end) return "需要有效整数";
            value = n;
        } else {
            int64_t n = 0; const auto r = std::from_chars(begin, end, n);
            if (r.ec != std::errc() || r.ptr != end || begin == end) return "需要有效整数";
            value = n;
        }
    } else {
        double n = 0; const auto r = std::from_chars(begin, end, n);
        if (r.ec != std::errc() || r.ptr != end || begin == end || !std::isfinite(n)) return "需要有效数值";
        value = n;
    }
    return "";
}
std::string wheelNumberText(double value) {
    char buffer[128];
    // 15 significant digits hide arithmetic noise (0.5 + 0.1) without snapping the input to a grid.
    const auto r = std::to_chars(buffer, buffer + sizeof(buffer), value == 0 ? 0 : value, std::chars_format::general, 15);
    return std::string(buffer, r.ptr);
}
std::string incrementNumber(const ordered_json& value, double delta, const Property& p,
                            std::string& text) {
    const double current = value.get<double>();
    if (current < p.min || current > p.max) return "数值超出允许范围";
    if (!std::isfinite(delta)) return "滚轮调整后的数值超出允许范围";
    const long double candidate = value.is_number_unsigned() ? static_cast<long double>(value.get<uint64_t>()) + delta :
        value.is_number_integer() ? static_cast<long double>(value.get<int64_t>()) + delta :
        static_cast<long double>(current) + delta;
    if (candidate < p.min || candidate > p.max) {
        const double bound = candidate < p.min ? p.min : p.max;
        if (p.integer) {
            char buffer[128];
            std::snprintf(buffer, sizeof(buffer), "%.0f", candidate < p.min ? std::ceil(bound) : std::floor(bound));
            text = buffer;
        } else text = wheelNumberText(bound);
        return "";
    }
    if (p.integer) {
        // Keep integer arithmetic exact even for fields above the double precision limit.
        if (delta >= std::ldexp(1.0, 63) || delta <= -std::ldexp(1.0, 63)) return "滚轮调整后的整数溢出";
        const int64_t amount = static_cast<int64_t>(delta);
        if (value.is_number_unsigned()) {
            const uint64_t n = value.get<uint64_t>(), magnitude = amount < 0 ? uint64_t(-amount) : uint64_t(amount);
            if (amount > 0 && n > std::numeric_limits<uint64_t>::max() - magnitude) return "滚轮调整后的整数溢出";
            if (amount < 0 && n < magnitude) text = std::to_string(-int64_t(magnitude - n));
            else text = std::to_string(amount < 0 ? n - magnitude : n + magnitude);
        } else {
            const int64_t n = value.get<int64_t>();
            if ((amount < 0 && n < std::numeric_limits<int64_t>::min() - amount) ||
                (amount > 0 && n > std::numeric_limits<int64_t>::max() - amount)) return "滚轮调整后的整数溢出";
            text = std::to_string(n + amount);
        }
    } else {
        double next = static_cast<double>(candidate);
        if (!std::isfinite(next)) return "滚轮调整后的数值溢出";
        const double epsilon = std::numeric_limits<double>::epsilon();
        if (std::abs(next) <= epsilon * std::abs(current) + epsilon * std::abs(delta)) next = 0;
        text = wheelNumberText(next);
    }
    return "";
}
std::string spriteTexturePath(const pr::AssetIndex& index, const pr::SpriteMeta& meta) {
    std::string path = meta.rawTextureUuid.empty() ? "" : index.resolveTexturePath(meta.rawTextureUuid);
    if (!path.empty()) return path;
    if (meta.plist.empty()) return "";
    const size_t dot = meta.plist.find_last_of('.');
    return (dot == std::string::npos ? meta.plist : meta.plist.substr(0, dot)) + ".png";
}
pr::Image rotateSpritePreview(const pr::Image& src) {
    pr::Image out(src.height, src.width);
    for (int y = 0; y < out.height; ++y) for (int x = 0; x < out.width; ++x) {
        const uint8_t* s = src.at(src.width - 1 - y, x);
        uint8_t* d = out.at(x, y);
        std::memcpy(d, s, 4);
    }
    return out;
}
bool loadSpritePreview(const std::string& prefabPath, const std::string& uuid, pr::Image& out,
                       std::string& error, std::string& cachedPath, pr::Image& atlas) {
    if (uuid.empty()) { error = "没有选择 SpriteFrame"; return false; }
    const auto index = pr::AssetIndex::forPrefab(prefabPath);
    const auto* meta = index->resolveSpriteFrame(uuid);
    if (meta == nullptr) { error = "找不到 SpriteFrame：" + uuid; return false; }
    const std::string texture = spriteTexturePath(*index, *meta);
    if (texture.empty()) { error = "找不到 SpriteFrame 的源纹理：" + meta->sprite; return false; }
    if (cachedPath != texture || atlas.empty()) {
        cachedPath.clear();
        atlas = pr::Image();
        if (!pr::decodePng(texture, atlas, error)) return false;
        cachedPath = texture;
    }
    if (meta->width <= 0 || meta->height <= 0) { error = "SpriteFrame 尺寸无效：" + meta->sprite; return false; }
    const int cropW = static_cast<int>(std::nearbyint(meta->rotated ? meta->height : meta->width));
    const int cropH = static_cast<int>(std::nearbyint(meta->rotated ? meta->width : meta->height));
    out = pr::cropImage(atlas, static_cast<int>(std::nearbyint(meta->trimX)),
                        static_cast<int>(std::nearbyint(meta->trimY)),
                        static_cast<int>(std::nearbyint(meta->trimX)) + cropW,
                        static_cast<int>(std::nearbyint(meta->trimY)) + cropH);
    if (meta->rotated) out = rotateSpritePreview(out);
    if (out.empty()) error = "SpriteFrame 图片为空";
    return !out.empty();
}
ordered_json* findSpriteMetaEntry(ordered_json& meta, const std::string& key, const std::string& uuid) {
    auto& subMetas = meta["subMetas"];
    if (!subMetas.is_object()) return nullptr;
    auto direct = subMetas.find(key);
    if (direct != subMetas.end() && direct->is_object() &&
        (uuid.empty() || direct->value("uuid", "") == uuid)) return &direct.value();
    for (auto it = subMetas.begin(); it != subMetas.end(); ++it)
        if (it.value().is_object() && it.value().value("uuid", "") == uuid) return &it.value();
    return nullptr;
}
void checkerboard(ImDrawList* draw, ImVec2 start, ImVec2 end, float cell) {
    draw->PushClipRect(start, end, true);
    for (int y = 0; start.y + y * cell < end.y; ++y)
        for (int x = 0; start.x + x * cell < end.x; ++x) {
            const ImVec2 p(start.x + x * cell, start.y + y * cell);
            draw->AddRectFilled(p, ImVec2(p.x + cell, p.y + cell),
                                (x + y) % 2 ? IM_COL32(49, 49, 53, 255) : IM_COL32(65, 65, 70, 255));
        }
    draw->PopClipRect();
}
void clippedText(ImDrawList* draw, ImVec2 pos, float width, const std::string& text, ImU32 color) {
    std::string label = text;
    if (ImGui::CalcTextSize(label.c_str()).x > width) {
        const float dots = ImGui::CalcTextSize("...").x;
        while (!label.empty() && ImGui::CalcTextSize(label.c_str()).x + dots > width) {
            size_t at = label.size() - 1;
            while (at > 0 && (static_cast<unsigned char>(label[at]) & 0xc0) == 0x80) --at;
            label.resize(at);
        }
        label += "...";
    }
    draw->PushClipRect(pos, ImVec2(pos.x + width, pos.y + ImGui::GetTextLineHeight()), true);
    draw->AddText(pos, color, label.c_str());
    draw->PopClipRect();
}
bool copyIconButton(const char* id, const char* tooltip, ImVec4* outRect = nullptr) {
    const float size = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    // 必须在悬停提示之前取矩形：SetTooltip 会另开工具提示窗口，覆盖 LastItemData。
    if (outRect) *outRect = ImVec4(p.x, p.y, p.x + size, p.y + size);
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    draw->AddRectFilled(p, ImVec2(p.x + size, p.y + size), ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_Button), 2);
    draw->AddRect(ImVec2(p.x + size * 0.26f, p.y + size * 0.20f), ImVec2(p.x + size * 0.68f, p.y + size * 0.66f), color);
    draw->AddRect(ImVec2(p.x + size * 0.36f, p.y + size * 0.34f), ImVec2(p.x + size * 0.78f, p.y + size * 0.80f), color);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
    return pressed;
}
bool deleteIconButton(const char* id, const char* tooltip) {
    const float size = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    draw->AddRectFilled(p, ImVec2(p.x + size, p.y + size),
        ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_Button), 2);
    draw->AddLine(ImVec2(p.x + size * .23f, p.y + size * .30f), ImVec2(p.x + size * .77f, p.y + size * .30f), color);
    draw->AddRect(ImVec2(p.x + size * .30f, p.y + size * .35f), ImVec2(p.x + size * .70f, p.y + size * .79f), color);
    draw->AddRect(ImVec2(p.x + size * .41f, p.y + size * .19f), ImVec2(p.x + size * .59f, p.y + size * .30f), color);
    for (float x : {.44f, .56f})
        draw->AddLine(ImVec2(p.x + size * x, p.y + size * .43f), ImVec2(p.x + size * x, p.y + size * .70f), color);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
    return pressed;
}
bool folderIconButton(const char* id, const char* tooltip) {
    const float size = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    draw->AddRectFilled(p, ImVec2(p.x + size, p.y + size),
        ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_Button), 2);
    // 文件夹：上方标签页 + 下方主体轮廓。
    draw->AddRect(ImVec2(p.x + size * .20f, p.y + size * .30f), ImVec2(p.x + size * .46f, p.y + size * .40f), color);
    draw->AddRect(ImVec2(p.x + size * .20f, p.y + size * .38f), ImVec2(p.x + size * .80f, p.y + size * .74f), color);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
    return pressed;
}
// 资源来源路径可能混用正/反斜杠，传给 Windows Shell 前统一为本机格式。
std::string nativePath(const std::string& file) {
    fs::path path = u8path(file);
    path.make_preferred();
    return path.u8string();
}

// Creator saves the path as spelled under assets, including paths through junctions.
fs::path relativePrefabNotePath(fs::path selected, fs::path assets) {
    selected = selected.lexically_normal().make_preferred();
    assets = assets.lexically_normal().make_preferred();
    const auto samePart = [](const fs::path& a, const fs::path& b) {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
    };
    if (!samePart(selected.root_path(), assets.root_path())) return {};
    auto [filePart, assetPart] = std::mismatch(selected.begin(), selected.end(), assets.begin(), assets.end(), samePart);
    fs::path relative;
    for (; assetPart != assets.end(); ++assetPart) relative /= "..";
    for (; filePart != selected.end(); ++filePart) relative /= *filePart;
    return relative;
}

// 打开目录并选中其中的文件；传入目录时直接打开该目录；两者都不存在时打开其父目录。
void revealInExplorer(const std::string& file) {
    const fs::path path = u8path(nativePath(file));
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        ShellExecuteW(nullptr, L"open", path.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (fs::is_regular_file(path, ec)) {
        const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        PIDLIST_ABSOLUTE item = nullptr;
        HRESULT result = SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr);
        if (SUCCEEDED(result)) {
            result = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
            CoTaskMemFree(item);
        }
        if (SUCCEEDED(apartment)) CoUninitialize();
        if (SUCCEEDED(result)) return;
    }
    const std::wstring parent = path.parent_path().wstring();
    if (!parent.empty()) ShellExecuteW(nullptr, L"open", parent.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
// 图集帧名形如 <根名>_<相对目录>_<图集名>_<切图文件名>，下划线在目录名和
// 文件名里原样保留（如 Match_3、Btn_Cancel），所以只能按已知的图集来源路径拼出前缀、再取余下部分，
// 不能反向截取下划线。纯路径解析不依赖切图文件是否存在，也供缩略图显示名称使用。
fs::path sourceSpriteRelativePath(const std::string& projectRoot, const AssetChoice& choice) {
    const size_t frame = choice.name.find_first_of("/\\");
    if (frame == std::string::npos) return {};
    std::string source = displayPath(choice.source);
    // VK 有时从 client/mui 扫到图集。树中仍显示相对 assets 的路径，帧名前缀则从 UIAtlas2 开始。
    if (source.rfind("..\\", 0) == 0) {
        const auto mui = pr::clientMuiForProject(u8path(projectRoot));
        source = displayPath(u8path(choice.path).lexically_relative(mui).u8string());
    }
    const size_t first = source.find('\\');
    if (first == std::string::npos) return {};
    const std::string root = source.substr(0, first), rest = source.substr(first + 1);
    const size_t last = rest.find_last_of('\\');
    const std::string dir = last == std::string::npos ? std::string() : rest.substr(0, last);
    const std::string stem = u8path(last == std::string::npos ? rest : rest.substr(last + 1)).stem().u8string();
    std::string prefix = root + "_";
    for (char ch : dir) prefix += ch == '\\' ? '_' : ch;
    if (!dir.empty()) prefix += "_";
    prefix += stem + "_";
    const std::string key = choice.name.substr(frame + 1);
    if (key.rfind(prefix, 0) != 0 || key.size() == prefix.size()) return {};
    fs::path folder = u8path(root);
    if (!dir.empty()) folder /= u8path(dir);
    folder /= u8path(stem);
    return folder / u8path(key.substr(prefix.size()));
}
// 独立图片可以直接定位；图集帧只定位到未打包的切图或其源目录。
std::string sourceSpriteFile(const std::string& projectRoot, const AssetChoice& choice) {
    const auto relative = sourceSpriteRelativePath(projectRoot, choice);
    if (relative.empty()) return lower(u8path(choice.path).extension().u8string()) == ".plist" ? "" : choice.path;
    if (projectRoot.empty()) return {};
    const fs::path file = u8path(projectRoot) / relative;
    const auto folder = file.parent_path();
    std::error_code ec;
    if (fs::is_regular_file(file, ec)) return file.u8string();
    if (fs::is_directory(folder, ec)) return folder.u8string();
    return {};
}
} // namespace

DxFontSchemeFilter::DxFontSchemeFilter(std::string_view query) : query_(fontSchemeSearchText(query)) {
    for (size_t start = 0; start < query_.size();) {
        const auto end = query_.find(U' ', start);
        words_.push_back(query_.substr(start, end == std::u32string::npos ? end : end - start));
        if (end == std::u32string::npos) break;
        start = end + 1;
    }
}

int DxFontSchemeFilter::score(int id, std::string_view name) const {
    if (words_.empty()) return 0;
    const auto number = fontSchemeSearchText(std::to_string(id));
    const auto title = fontSchemeSearchText(name);
    if (query_ == number || query_ == title || query_ == number + U' ' + title) return 0;
    if (words_.size() == 1) {
        const int numberScore = fontSchemeWordScore(number, query_);
        const int titleScore = fontSchemeWordScore(title, query_);
        if (numberScore < 0 && titleScore < 0) return -1;
        return 1 + std::min(numberScore < 0 ? 4 : numberScore, titleScore < 0 ? 4 : titleScore);
    }
    int score = 0;
    for (const auto& word : words_) {
        const int match = number == word ? 0 : fontSchemeWordScore(title, word);
        if (match < 0) return -1;
        score = std::max(score, match);
    }
    return 1 + score;
}

Inspector::~Inspector() { invalidateAssets(); }
void Inspector::invalidateAssets(bool resumePicker) {
    const auto previousPreview = previewInfo();
    if (catalog_) {
        { std::lock_guard<std::mutex> lock(catalog_->mutex); catalog_->canceled = true; }
        catalog_->loaded.notify_all();
    }
    if (catalogWorker_.joinable()) catalogWorker_.join();
    if (fontNameWorker_.joinable()) fontNameWorker_.join();
    catalog_.reset(); catalogProject_.clear();
    {
        std::lock_guard<std::mutex> lock(previewMutex_);
        imageStopped_ = true;
    }
    imageWake_.notify_one();
    if (imageWorker_.joinable()) imageWorker_.join();
    {
        std::lock_guard<std::mutex> lock(previewMutex_);
        imageStopped_ = false;
        previewRequested_ = false;
        thumbnails_.clear(); thumbnailQueue_.clear(); thumbnailInFlight_.clear();
        ++thumbnailGeneration_;
        ++previewInfo_.serial;
        previewInfo_.active = previewInfo_.loading = false;
        previewImage_ = pr::Image();
    }
    if (resumePicker && picker_.open) {
        // Preserve search/selection and unsaved nine-slice drafts. Clean metadata
        // can be reread on the next draw without closing the popup.
        if (!picker_.nineSliceDirty && !picker_.nineSliceDrag) {
            const bool editing = picker_.nineSliceEditing;
            resetNineSliceEditor();
            picker_.nineSliceEditing = editing;
        }
        if (previousPreview.active) {
            {
                std::lock_guard<std::mutex> lock(previewMutex_);
                previewInfo_.active = previewInfo_.loading = previewRequested_ = true;
                previewInfo_.error.clear();
            }
            ensureImageWorker(); imageWake_.notify_one();
        }
    }
}
void Inspector::refreshDxAssets(const std::set<std::string>& files, const std::shared_ptr<const pr::AssetIndex>& previous,
                                const std::shared_ptr<const pr::AssetIndex>& next) {
    invalidateTextures(files, previous);
    invalidateTextures(files, next);
    if (picker_.open && !picker_.nineSliceDirty && !picker_.nineSliceDrag) {
        const bool editing = picker_.nineSliceEditing;
        resetNineSliceEditor();
        picker_.nineSliceEditing = editing;
    }
    if (catalog_) {
        auto replacement = std::make_shared<AssetCatalog>();
        replacement->dxIndex = next;
        replacement->ready = true;
        catalog_->canceled = true;
        catalog_->loaded.notify_all();
        catalog_ = std::move(replacement);
    }
    displayIndex_ = next;
}
void Inspector::invalidateTextures(const std::set<std::string>& paths, const std::shared_ptr<const pr::AssetIndex>& index) {
    std::lock_guard<std::mutex> lock(previewMutex_);
    auto changed = [&](const std::string& uuid) {
        if (!index) return true;
        const auto* frame = index->resolveSpriteFrame(uuid);
        if (!frame) return false;
        const auto resource = DirectoryMonitor::normalizeRoot(frame->plist);
        const auto texture = DirectoryMonitor::normalizeRoot(spriteTexturePath(*index, *frame));
        return paths.count(resource + ".meta") || paths.count(resource) ||
               paths.count(texture) || paths.count(texture + ".meta");
    };
    ++imageEpoch_;
    if (changed(thumbnailInFlight_)) discardThumbnail_ = true;
    for (auto it = thumbnails_.begin(); it != thumbnails_.end();)
        if (changed(it->first)) it = thumbnails_.erase(it); else ++it;
    if (previewInfo_.active && (previewIsFont_ || changed(previewUuid_))) {
        ++previewInfo_.serial;
        previewInfo_.loading = previewRequested_ = true;
        imageWake_.notify_one();
    }
}

void Inspector::reset() {
    multi_ = {};
    finishTextEdit();
    richTextWidthRequest_ = 0;
    fontSchemeQuery_ = {};
    polygon_ = {};
    referenceDrafts_.clear(); referenceIdentity_.clear(); referenceOpacityFocused_ = false; wheelSlider_ = false;
    referenceDropChoice_ = ReferenceDropChoice{};
    referenceClick_ = {};
    referenceFocusKey_.clear(); restoreReferenceFocus_ = false;
    pssPicker_.close();
    clearPreview();
    requestThumbnails({});
    drafts_.clear(); actions_.clear(); error.clear(); controlRects.clear(); propertyLabels.clear(); picker_ = Picker{}; drawnNode_ = -1;
    copyTipText_.clear(); copyTipUntil_ = 0; copyTipAnchor_ = ImVec4(0, 0, 0, 0);
    componentSearch_[0] = 0; componentMenuNode_ = newComponent_ = -1; componentMenuPrefab_.clear();
    pasteDocument_ = removalDocument_ = nullptr; pasteNode_ = removalNode_ = removalComponent_ = -1;
    pasteSelection_.clear(); componentMessage_.clear(); removalRequested_ = false;
    pastePreview_.clear(); pastePreviewRevision_ = pasteClipboardRevision_ = UINT64_MAX; pickerInvalidated_ = false;
    if (ImGui::GetCurrentContext() && wheelInput_ && ImGui::GetKeyOwner(ImGuiKey_MouseWheelY) == wheelInput_)
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGuiKeyOwner_NoOwner);
    wheelInput_ = wheelWindow_ = 0; wheelFrame_ = -1; wheelRemainder_ = 0;
}
void Inspector::prepareWheel(bool enabled) {
    auto& g = *GImGui;
    if (wheelInput_ && ImGui::GetKeyOwner(ImGuiKey_MouseWheelY) == wheelInput_)
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGuiKeyOwner_NoOwner);
    const bool focused = wheelSlider_ ? (referenceOpacityFocused_ && g.NavId == wheelInput_ &&
        (!g.ActiveId || g.ActiveId == wheelInput_)) :
        (g.ActiveId == wheelInput_ && g.InputTextState.ID == wheelInput_);
    if (!enabled || !wheelInput_ || wheelFrame_ != g.FrameCount || !focused || g.IO.AppFocusLost ||
        (g.OpenPopupStack.Size && (!wheelInPicker_ || !picker_.open || !picker_.nineSliceEditing ||
            !g.OpenPopupStack.back().Window || !ImGui::FindWindowByID(wheelWindow_) ||
            !ImGui::IsWindowWithinBeginStackOf(ImGui::FindWindowByID(wheelWindow_), g.OpenPopupStack.back().Window)))) {
        wheelRemainder_ = 0; return;
    }
    ImVec2 position = g.IO.MousePos;
    // Use this frame's queued position, including moving out and wheeling in the same frame.
    // With trickling enabled, a mouse move after a key/button/wheel waits until the next frame.
    for (const auto& event : g.InputEventsQueue) {
        if (event.Type == ImGuiInputEventType_MousePos && !g.IO.WantSetMousePos)
            position = ImVec2(event.MousePos.PosX, event.MousePos.PosY);
        else if (event.Type == ImGuiInputEventType_Focus && !event.AppFocused.Focused) {
            wheelRemainder_ = 0; return;
        } else if (g.IO.ConfigInputTrickleEventQueue &&
            (event.Type == ImGuiInputEventType_MouseWheel || event.Type == ImGuiInputEventType_MouseButton ||
             event.Type == ImGuiInputEventType_Key || event.Type == ImGuiInputEventType_Text)) break;
    }
    if (wheelSlider_) for (const auto& event : g.InputEventsQueue) {
        if (event.Type == ImGuiInputEventType_MouseButton && event.MouseButton.Down &&
            !ImRect(ImVec2(wheelRect_.x, wheelRect_.y), ImVec2(wheelRect_.z, wheelRect_.w)).Contains(position)) {
            referenceOpacityFocused_ = false; wheelRemainder_ = 0; return;
        }
    }
    ImGuiWindow *hovered = nullptr, *underMoving = nullptr;
    ImGui::FindHoveredWindowEx(position, false, &hovered, &underMoving);
    if (hovered && hovered->ID == wheelWindow_ &&
        ImRect(ImVec2(wheelRect_.x, wheelRect_.y), ImVec2(wheelRect_.z, wheelRect_.w)).Contains(position)) {
        // A preceding panel scroll must not reclaim the wheel while its lock timer is still running.
        g.WheelingWindow = nullptr;
        g.WheelingWindowReleaseTimer = 0;
        g.WheelingWindowStartFrame = -1;
        g.WheelingWindowWheelRemainder = ImVec2(0, 0);
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, wheelInput_);
    } else wheelRemainder_ = 0;
}
Inspector::PreviewInfo Inspector::previewInfo() const {
    std::lock_guard<std::mutex> lock(previewMutex_);
    return previewInfo_;
}
bool Inspector::takePreviewImage(uint64_t& serial, pr::Image& image) {
    std::lock_guard<std::mutex> lock(previewMutex_);
    if (serial == previewInfo_.serial) return false;
    serial = previewInfo_.serial;
    image = previewImage_;
    return true;
}
void Inspector::setPreviewTexture(ImTextureID texture) { previewTexture_ = texture; }
void Inspector::clearPreview() {
    std::lock_guard<std::mutex> lock(previewMutex_);
    previewRequested_ = false;
    ++previewInfo_.serial;
    previewInfo_.active = false;
    previewInfo_.loading = false;
    previewInfo_.label.clear();
    previewInfo_.error.clear();
    previewInfo_.fontPreview = false;
    previewInfo_.font = FontPreviewMetadata{};
    previewInfo_.width = previewInfo_.height = 0;
    previewImage_ = pr::Image();
}
void Inspector::startPreview(const ordered_json& value, const std::string& label) {
    clearPreview();
    resetNineSliceEditor();
    const bool spriteFrame = value.is_object() && value.contains("__uuid__") &&
                             value["__uuid__"].is_string() &&
                             picker_.property.type == "cc.SpriteFrame";
    const bool font = fontType(picker_.property.type) && value.is_object() && value.contains("__uuid__") && value["__uuid__"].is_string();
    {
        std::lock_guard<std::mutex> lock(previewMutex_);
        previewInfo_.active = spriteFrame || font;
        previewInfo_.label = label;
        previewInfo_.loading = spriteFrame || font;
        previewInfo_.error.clear();
        previewUuid_ = spriteFrame || font ? value["__uuid__"].get<std::string>() : "";
        previewRequested_ = spriteFrame || font;
        previewIsFont_ = font;
        previewInfo_.fontPreview = font;
        if (font) {
            previewFontSettings_ = {picker_.sample, picker_.originalSample, !picker_.sampleEdited,
                picker_.lightBackground, picker_.sampleSize, picker_.sampleScale, picker_.sampleWidth, picker_.sampleHeight};
        }
        ++previewInfo_.serial;
    }
    // 九宫格元数据在选择器实际绘制时按需读取，避免打开弹框期间阻塞 popup 状态。
    if (spriteFrame || font) { ensureImageWorker(); imageWake_.notify_one(); }
}
void Inspector::ensureImageWorker() {
    if (imageWorker_.joinable()) return;
    const std::string prefab = prefabPath_;
    imageWorker_ = std::thread([this, prefab] {
        std::string cachedPath;
        uint64_t epoch = 0;
        pr::Image atlas;
        pr::GlyphEngine glyphs;
        for (;;) {
            std::string uuid;
            bool preview;
            bool font = false;
            FontPreviewSettings settings;
            uint64_t serial;
            {
                std::unique_lock<std::mutex> lock(previewMutex_);
                imageWake_.wait(lock, [this] { return imageStopped_ || previewRequested_ || !thumbnailQueue_.empty(); });
                if (imageStopped_) return;
                if (epoch != imageEpoch_) { cachedPath.clear(); epoch = imageEpoch_; }
                preview = previewRequested_;
                serial = previewInfo_.serial;
                if (preview) {
                    uuid = previewUuid_; previewRequested_ = false;
                    font = previewIsFont_; settings = previewFontSettings_;
                }
                else { uuid = thumbnailQueue_.front(); thumbnailQueue_.pop_front(); thumbnailInFlight_ = uuid; discardThumbnail_ = false; }
            }
            pr::Image image;
            std::string error;
            bool ok = false;
            FontPreviewMetadata metadata;
            try {
                ok = font ? renderFontPreview(prefab, uuid, settings, glyphs, image, metadata, error) :
                    loadSpritePreview(prefab, uuid, image, error, cachedPath, atlas);
            }
            catch (const std::exception& e) { error = e.what(); }
            const int width = image.width, height = image.height;
            if (!preview && ok && std::max(width, height) > 256) {
                const float factor = 256.0f / std::max(width, height);
                image = pr::resizeBilinearRgba(image, std::max(1, int(width * factor)), std::max(1, int(height * factor)));
            }
            std::lock_guard<std::mutex> lock(previewMutex_);
            if (imageStopped_) return;
            if (preview) {
                if (previewInfo_.serial != serial) continue;
                previewImage_ = ok ? std::move(image) : pr::Image();
                previewInfo_.loading = false;
                previewInfo_.error = ok ? "" : error;
                previewInfo_.width = ok ? width : 0;
                previewInfo_.height = ok ? height : 0;
                previewInfo_.font = std::move(metadata);
                ++previewInfo_.serial;
            } else {
                thumbnailInFlight_.clear();
                if (discardThumbnail_) continue;
                auto it = thumbnails_.find(uuid);
                if (it == thumbnails_.end()) continue;
                auto& t = it->second;
                t.loading = false; t.error = error;
                t.width = width; t.height = height;
                t.image = ok ? std::move(image) : pr::Image();
            }
        }
    });
}
void Inspector::requestThumbnails(const std::vector<std::string>& uuids) {
    if (!uuids.empty()) ensureImageWorker();
    std::lock_guard<std::mutex> lock(previewMutex_);
    // Replace stale scroll requests instead of decoding everything the user has passed.
    thumbnailQueue_.clear();
    for (const auto& uuid : uuids) {
        auto& t = thumbnails_[uuid];
        t.touched = ++thumbnailClock_;
        if (t.loading && uuid != thumbnailInFlight_) thumbnailQueue_.push_back(uuid);
    }
    while (thumbnails_.size() > 256) {
        auto oldest = thumbnails_.end();
        for (auto it = thumbnails_.begin(); it != thumbnails_.end(); ++it)
            if (it->first != thumbnailInFlight_ &&
                (oldest == thumbnails_.end() || it->second.touched < oldest->second.touched)) oldest = it;
        if (oldest == thumbnails_.end()) break;
        thumbnails_.erase(oldest);
    }
    imageWake_.notify_one();
}
Inspector::ThumbnailInfo Inspector::thumbnailInfo(const std::string& uuid) const {
    std::lock_guard<std::mutex> lock(previewMutex_);
    auto it = thumbnails_.find(uuid);
    return it == thumbnails_.end() ? ThumbnailInfo{} : static_cast<const ThumbnailInfo&>(it->second);
}
std::vector<Inspector::ThumbnailImage> Inspector::takeThumbnailImages() {
    std::vector<ThumbnailImage> out;
    std::lock_guard<std::mutex> lock(previewMutex_);
    for (auto& entry : thumbnails_) if (!entry.second.image.empty()) {
        out.push_back({entry.first, thumbnailGeneration_, std::move(entry.second.image)});
        entry.second.image = pr::Image();
        if (out.size() == 4) break;
    }
    return out;
}
std::vector<std::string> Inspector::thumbnailKeys() const {
    std::vector<std::string> out;
    std::lock_guard<std::mutex> lock(previewMutex_);
    for (const auto& entry : thumbnails_) out.push_back(entry.first);
    return out;
}
uint64_t Inspector::thumbnailGeneration() const {
    std::lock_guard<std::mutex> lock(previewMutex_);
    return thumbnailGeneration_;
}
void Inspector::setThumbnailTexture(const std::string& uuid, uint64_t generation, ImTextureID texture) {
    std::lock_guard<std::mutex> lock(previewMutex_);
    auto it = thumbnails_.find(uuid);
    if (generation != thumbnailGeneration_ || it == thumbnails_.end()) return;
    it->second.texture = texture;
    if (texture == 0) it->second.error = "无法创建缩略图纹理";
}
ordered_json Inspector::pickerState() const {
    std::lock_guard<std::mutex> lock(previewMutex_);
    ordered_json expanded = ordered_json::array();
    for (const auto& entry : picker_.treeOpen) if (entry.second) expanded.push_back(entry.first);
    return {{"open", picker_.open}, {"current", picker_.value}, {"pending", picker_.pending},
        {"grid", picker_.grid}, {"atlas", picker_.atlasFilter}, {"expanded", expanded},
        {"thumbnailSize", picker_.thumbnailSize},
        {"atlasScrollY", picker_.atlasTreeScrollY},
        {"previewMode", picker_.previewMode}, {"nineSliceEditing", picker_.nineSliceEditing},
        {"nineSliceAvailable", picker_.nineSliceAvailable}, {"nineSliceDirty", picker_.nineSliceDirty},
        {"nineSliceLeft", picker_.nineSliceLeft}, {"nineSliceRight", picker_.nineSliceRight},
        {"nineSliceTop", picker_.nineSliceTop}, {"nineSliceBottom", picker_.nineSliceBottom},
        {"search", picker_.search}, {"cachedThumbnails", thumbnails_.size()},
        {"fontFilter", picker_.fontFilter}, {"sample", picker_.sample}, {"samplePreset", picker_.samplePreset},
        {"sampleSize", picker_.sampleSize}, {"lightBackground", picker_.lightBackground},
        {"revealCurrent", picker_.revealCurrent}, {"revealPending", picker_.revealPending},
        {"copyTip", ImGui::GetTime() < copyTipUntil_ ? copyTipText_ : ""}};
}
void Inspector::resetNineSliceEditor() {
    picker_.nineSliceLoaded = false;
    picker_.nineSliceDirty = false;
    picker_.nineSliceAvailable = false;
    picker_.nineSliceLeft = picker_.nineSliceRight = picker_.nineSliceTop = picker_.nineSliceBottom = 0;
    picker_.nineSliceAppliedLeft = picker_.nineSliceAppliedRight = 0;
    picker_.nineSliceAppliedTop = picker_.nineSliceAppliedBottom = 0;
    picker_.nineSliceDrag = 0;
    picker_.nineSliceInputConsumed = false;
    picker_.nineSliceMetaPath.clear();
    picker_.nineSliceMetaBytes.clear();
    picker_.nineSliceSpriteKey.clear();
    picker_.nineSliceError.clear();
    picker_.nineSliceEditing = false;
}
void Inspector::loadNineSliceEditor(const std::string& uuid) {
    picker_.nineSliceLoaded = true;
    picker_.nineSliceError.clear();
    if (uuid.empty() || prefabPath_.empty()) return;
    try {
        const auto index = pr::AssetIndex::forPrefab(prefabPath_);
        const auto* sprite = index->resolveSpriteFrame(uuid);
        if (!sprite || sprite->plist.empty()) return;
        const fs::path metaPath = u8path(sprite->plist + ".meta");
        std::string bytes, error;
        if (!readFileBin(metaPath, bytes, error)) {
            picker_.nineSliceError = "无法读取图片元数据：" + error;
            return;
        }
        ordered_json meta = ordered_json::parse(bytes, nullptr, false);
        if (!meta.is_object()) {
            picker_.nineSliceError = "图片元数据格式无效";
            return;
        }
        ordered_json* entry = findSpriteMetaEntry(meta, sprite->sprite, uuid);
        if (!entry) {
            picker_.nineSliceError = "图片元数据中找不到当前帧";
            return;
        }
        auto border = [&](const char* key) {
            const auto& value = (*entry)[key];
            if (!value.is_number()) return 0;
            const double number = value.get<double>();
            if (!std::isfinite(number)) return 0;
            if (number <= 0) return 0;
            if (number >= std::numeric_limits<int>::max()) return std::numeric_limits<int>::max();
            return std::max(0, static_cast<int>(std::llround(number)));
        };
        const int width = std::max(1, static_cast<int>(std::llround(sprite->width)));
        const int height = std::max(1, static_cast<int>(std::llround(sprite->height)));
        picker_.nineSliceLeft = border("borderLeft");
        picker_.nineSliceRight = border("borderRight");
        picker_.nineSliceTop = border("borderTop");
        picker_.nineSliceBottom = border("borderBottom");
        picker_.nineSliceLeft = std::min(picker_.nineSliceLeft, std::max(0, width - picker_.nineSliceRight - 1));
        picker_.nineSliceRight = std::min(picker_.nineSliceRight, std::max(0, width - picker_.nineSliceLeft - 1));
        picker_.nineSliceTop = std::min(picker_.nineSliceTop, std::max(0, height - picker_.nineSliceBottom - 1));
        picker_.nineSliceBottom = std::min(picker_.nineSliceBottom, std::max(0, height - picker_.nineSliceTop - 1));
        picker_.nineSliceAppliedLeft = picker_.nineSliceLeft;
        picker_.nineSliceAppliedRight = picker_.nineSliceRight;
        picker_.nineSliceAppliedTop = picker_.nineSliceTop;
        picker_.nineSliceAppliedBottom = picker_.nineSliceBottom;
        picker_.nineSliceMetaPath = metaPath.u8string();
        picker_.nineSliceMetaBytes = std::move(bytes);
        picker_.nineSliceSpriteKey = sprite->sprite;
        picker_.nineSliceAvailable = true;
    } catch (const std::exception& e) {
        picker_.nineSliceError = std::string("读取图片元数据失败：") + e.what();
    }
}
bool Inspector::applyNineSliceEditor() {
    if (!picker_.nineSliceAvailable || picker_.nineSliceMetaPath.empty()) return false;
    if (!pr::hdProjectRoot(prefabPath_).empty() || !pr::hdProjectRoot(picker_.nineSliceMetaPath).empty()) {
        picker_.nineSliceError = kHdNineSliceUnsupported;
        return false;
    }
    std::string bytes, error;
    if (!readFileBin(u8path(picker_.nineSliceMetaPath), bytes, error)) {
        picker_.nineSliceError = "无法读取图片元数据：" + error;
        return false;
    }
    if (bytes != picker_.nineSliceMetaBytes) {
        picker_.nineSliceError = "图片元数据已被外部修改，请重新打开选择器";
        return false;
    }
    ordered_json meta = ordered_json::parse(bytes, nullptr, false);
    if (!meta.is_object()) {
        picker_.nineSliceError = "图片元数据格式无效";
        return false;
    }
    const std::string uuid = picker_.pending.is_object() ? picker_.pending.value("__uuid__", "") : "";
    ordered_json* entry = findSpriteMetaEntry(meta, picker_.nineSliceSpriteKey, uuid);
    if (!entry) {
        picker_.nineSliceError = "图片元数据中找不到当前帧";
        return false;
    }
    (*entry)["borderLeft"] = picker_.nineSliceLeft;
    (*entry)["borderRight"] = picker_.nineSliceRight;
    (*entry)["borderTop"] = picker_.nineSliceTop;
    (*entry)["borderBottom"] = picker_.nineSliceBottom;
    const std::string serialized = meta.dump(2);
    if (!writeFileAtomic(u8path(picker_.nineSliceMetaPath), serialized, error)) {
        picker_.nineSliceError = "保存九宫格失败：" + error;
        return false;
    }
    picker_.nineSliceMetaBytes = serialized;
    picker_.nineSliceAppliedLeft = picker_.nineSliceLeft;
    picker_.nineSliceAppliedRight = picker_.nineSliceRight;
    picker_.nineSliceAppliedTop = picker_.nineSliceTop;
    picker_.nineSliceAppliedBottom = picker_.nineSliceBottom;
    picker_.nineSliceDirty = false;
    picker_.nineSliceError.clear();
    if (assetApplied) assetApplied();
    return true;
}
ordered_json Inspector::editNineSlice(const std::string& prefab, const ordered_json& parameters) {
    const bool edits = parameters.contains("left") || parameters.contains("right") ||
        parameters.contains("top") || parameters.contains("bottom");
    if (edits && !pr::hdProjectRoot(prefab).empty())
        return {{"ok",false},{"error",{{"code","unsupported_project"},{"message",kHdNineSliceUnsupported}}}};
    // Use a separate inspector so an AI command never overwrites a human picker draft.
    prefabPath_ = prefab;
    picker_.pending = {{"__uuid__",parameters.at("uuid")}};
    loadNineSliceEditor(parameters.at("uuid").get<std::string>());
    if(!picker_.nineSliceAvailable) return {{"ok",false},{"error",{{"code","resource_unavailable"},{"message",picker_.nineSliceError.empty()?"该资源不支持九宫格编辑":picker_.nineSliceError}}}};
    const auto index=pr::AssetIndex::forPrefab(prefab);
    const auto* sprite=index->resolveSpriteFrame(parameters.at("uuid").get<std::string>());
    auto left=parameters.value("left",picker_.nineSliceLeft), right=parameters.value("right",picker_.nineSliceRight);
    auto top=parameters.value("top",picker_.nineSliceTop), bottom=parameters.value("bottom",picker_.nineSliceBottom);
    if(!sprite||left+int64_t(right)>=sprite->width||top+int64_t(bottom)>=sprite->height)
        return {{"ok",false},{"error",{{"code","invalid_arguments"},{"message","九宫格边距不能超过图片尺寸"}}}};
    picker_.nineSliceLeft=left;picker_.nineSliceRight=right;picker_.nineSliceTop=top;picker_.nineSliceBottom=bottom;
    updateNineSliceDirty(); const bool changed=picker_.nineSliceDirty;
    if(changed&&!applyNineSliceEditor())return {{"ok",false},{"error",{{"code","write_failed"},{"message",picker_.nineSliceError}}}};
    return {{"ok",true},{"changed",changed},{"path",picker_.nineSliceMetaPath},{"left",left},{"right",right},{"top",top},{"bottom",bottom}};
}
void Inspector::updateNineSliceDirty() {
    picker_.nineSliceDirty = picker_.nineSliceLeft != picker_.nineSliceAppliedLeft ||
        picker_.nineSliceRight != picker_.nineSliceAppliedRight || picker_.nineSliceTop != picker_.nineSliceAppliedTop ||
        picker_.nineSliceBottom != picker_.nineSliceAppliedBottom;
}
void Inspector::drawNineSliceEditor(const PreviewInfo& preview, ImVec2 imageMin, ImVec2 imageMax,
                                    ImVec2 clipMin, ImVec2 clipMax) {
    if (!picker_.nineSliceEditing || !picker_.nineSliceAvailable || preview.width <= 0 || preview.height <= 0) return;
    const int width = preview.width, height = preview.height;
    picker_.nineSliceRight = std::clamp(picker_.nineSliceRight, 0, width - 1);
    picker_.nineSliceLeft = std::clamp(picker_.nineSliceLeft, 0, width - picker_.nineSliceRight - 1);
    picker_.nineSliceBottom = std::clamp(picker_.nineSliceBottom, 0, height - 1);
    picker_.nineSliceTop = std::clamp(picker_.nineSliceTop, 0, height - picker_.nineSliceBottom - 1);
    updateNineSliceDirty();
    const float factor = (imageMax.x - imageMin.x) / float(width);
    if (!(factor > 0) || !std::isfinite(factor)) return;
    auto positions = [&]() {
        return ImVec4(imageMin.x + picker_.nineSliceLeft * factor, imageMin.y + picker_.nineSliceTop * factor,
                      imageMax.x - picker_.nineSliceRight * factor, imageMax.y - picker_.nineSliceBottom * factor);
    };
    ImVec4 lines = positions();
    const float hit = std::max(5.0f * scale_, 8.0f);
    // Submit the hit target in the image's child window. Include a small margin so zero borders are draggable.
    const ImVec2 hitMin(std::max(clipMin.x, imageMin.x - hit), std::max(clipMin.y, imageMin.y - hit));
    const ImVec2 hitMax(std::min(clipMax.x, imageMax.x + hit), std::min(clipMax.y, imageMax.y + hit));
    const ImGuiID canvasId = ImGui::GetID("##reference-nine-slice-canvas");
    bool hovered = false;
    if (hitMax.x > hitMin.x && hitMax.y > hitMin.y) {
        // ItemAdd avoids changing the image's scroll extent with the overlay's hit margin.
        const ImRect bounds(hitMin, hitMax);
        if (ImGui::ItemAdd(bounds, canvasId)) {
            bool held = false;
            ImGui::ButtonBehavior(bounds, canvasId, &hovered, &held, ImGuiButtonFlags_MouseButtonLeft);
        }
        record("reference-nine-slice-canvas");
    }
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (hovered && picker_.nineSliceDrag == 0) {
        int nearest = 0;
        float best = hit;
        auto candidate = [&](int edge, float distance) {
            if (distance <= best) { nearest = edge; best = distance; }
        };
        candidate(4, std::fabs(mouse.y - lines.w));
        candidate(3, std::fabs(mouse.y - lines.y));
        candidate(2, std::fabs(mouse.x - lines.z));
        candidate(1, std::fabs(mouse.x - lines.x));
        if (nearest) {
            ImGui::SetMouseCursor(nearest <= 2 ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) picker_.nineSliceDrag = nearest;
        }
    }
    if (picker_.nineSliceDrag != 0) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::GetActiveID() != canvasId || ImGui::GetIO().AppFocusLost)
            picker_.nineSliceDrag = 0;
        else {
            ImGui::SetMouseCursor(picker_.nineSliceDrag <= 2 ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
            if (picker_.nineSliceDrag == 1)
                picker_.nineSliceLeft = int(std::round(std::clamp((mouse.x - imageMin.x) / factor, 0.0f, float(width - picker_.nineSliceRight - 1))));
            else if (picker_.nineSliceDrag == 2)
                picker_.nineSliceRight = int(std::round(std::clamp((imageMax.x - mouse.x) / factor, 0.0f, float(width - picker_.nineSliceLeft - 1))));
            else if (picker_.nineSliceDrag == 3)
                picker_.nineSliceTop = int(std::round(std::clamp((mouse.y - imageMin.y) / factor, 0.0f, float(height - picker_.nineSliceBottom - 1))));
            else
                picker_.nineSliceBottom = int(std::round(std::clamp((imageMax.y - mouse.y) / factor, 0.0f, float(height - picker_.nineSliceTop - 1))));
            updateNineSliceDirty();
        }
    }
    lines = positions();
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 lineColor = IM_COL32(255, 194, 64, 235);
    draw->PushClipRect(clipMin, clipMax, true);
    draw->AddLine(ImVec2(lines.x, imageMin.y), ImVec2(lines.x, imageMax.y), lineColor, std::max(1.0f, 2 * scale_));
    draw->AddLine(ImVec2(lines.z, imageMin.y), ImVec2(lines.z, imageMax.y), lineColor, std::max(1.0f, 2 * scale_));
    draw->AddLine(ImVec2(imageMin.x, lines.y), ImVec2(imageMax.x, lines.y), lineColor, std::max(1.0f, 2 * scale_));
    draw->AddLine(ImVec2(imageMin.x, lines.w), ImVec2(imageMax.x, lines.w), lineColor, std::max(1.0f, 2 * scale_));
    draw->AddRect(ImVec2(lines.x, lines.y), ImVec2(lines.z, lines.w), IM_COL32(255, 255, 255, 170), 0, 0, std::max(1.0f, scale_));
    draw->PopClipRect();
    auto lineRect = [&](const char* edge, ImRect rect) {
        rect.ClipWith(ImRect(clipMin, clipMax));
        if (!rect.IsInverted()) controlRects[std::string("reference-nine-slice-") + edge + "-line"] =
            ImVec4(rect.Min.x, rect.Min.y, rect.Max.x, rect.Max.y);
    };
    lineRect("left", ImRect(lines.x - hit, imageMin.y, lines.x + hit, imageMax.y));
    lineRect("right", ImRect(lines.z - hit, imageMin.y, lines.z + hit, imageMax.y));
    lineRect("top", ImRect(imageMin.x, lines.y - hit, imageMax.x, lines.y + hit));
    lineRect("bottom", ImRect(imageMin.x, lines.w - hit, imageMax.x, lines.w + hit));
}
void Inspector::drawNineSliceInputs(const PreviewInfo& preview) {
    if (!picker_.nineSliceEditing || !picker_.nineSliceAvailable) return;
    ImGui::Spacing();
    if (ImGui::BeginTable("##reference-nine-slice-values", 2, ImGuiTableFlags_SizingStretchSame)) {
        auto input = [&](const char* label, const char* key, int index, int& value, int opposite, int limit) {
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            const std::string control = std::string("reference-nine-slice-") + key;
            record(control + "-label");
            ImGui::PushID(key);
            char* buffer = picker_.nineSliceBuffers[index];
            const ImGuiID inputId = ImGui::GetID("##value");
            // Keep a text draft until Enter/deactivation; drawing and other edits use the last valid value.
            if (ImGui::GetActiveID() != inputId && GImGui->InputTextDeactivatedState.ID != inputId)
                std::snprintf(buffer, sizeof(picker_.nineSliceBuffers[index]), "%d", value);
            const float button = ImGui::GetFrameHeight();
            const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
            ImGui::SetNextItemWidth(std::max(20 * scale_, ImGui::GetContentRegionAvail().x - 2 * (button + gap)));
            const bool submitted = ImGui::InputText("##value", buffer, sizeof(picker_.nineSliceBuffers[index]),
                ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue);
            const bool deactivated = ImGui::IsItemDeactivatedAfterEdit();
            if (ImGui::IsItemActive() || deactivated || submitted) picker_.nineSliceInputConsumed = true;
            const double ticks = numericWheelTicks(true);
            if (submitted || deactivated || ticks != 0) {
                ordered_json number;
                const std::string error = parseNumber(buffer, true, false, number);
                if (error.empty()) {
                    value = int(std::clamp(number.get<double>() + ticks * (ImGui::GetIO().KeyShift ? 10 : 1),
                        0.0, double(std::max(0, limit - opposite - 1))));
                    std::snprintf(buffer, sizeof(picker_.nineSliceBuffers[index]), "%d", value);
                    if (auto* state = ImGui::GetInputTextState(inputId)) state->ReloadUserBufAndKeepSelection();
                    ImGui::MarkItemEdited(inputId);
                    picker_.nineSliceError.clear();
                    updateNineSliceDirty();
                } else picker_.nineSliceError = std::string(label) + "：" + error;
            }
            record(control);
            for (int direction : {-1, 1}) {
                ImGui::SameLine(0, gap);
                if (ImGui::Button(direction < 0 ? "-" : "+", ImVec2(button, button))) {
                    value = std::clamp(value + direction * (ImGui::GetIO().KeyCtrl ? 4 : 1), 0, std::max(0, limit - opposite - 1));
                    picker_.nineSliceError.clear();
                    updateNineSliceDirty();
                }
                record(control + (direction < 0 ? "-minus" : "-plus"));
            }
            ImGui::PopID();
        };
        input("左边距（px）", "left", 0, picker_.nineSliceLeft, picker_.nineSliceRight, preview.width);
        input("右边距（px）", "right", 1, picker_.nineSliceRight, picker_.nineSliceLeft, preview.width);
        input("上边距（px）", "top", 2, picker_.nineSliceTop, picker_.nineSliceBottom, preview.height);
        input("下边距（px）", "bottom", 3, picker_.nineSliceBottom, picker_.nineSliceTop, preview.height);
        ImGui::EndTable();
    }
    const float buttonWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * .5f;
    ImGui::BeginDisabled(!picker_.nineSliceDirty);
    if (ImGui::Button("应用九宫格", ImVec2(buttonWidth, 0))) applyNineSliceEditor();
    record("reference-nine-slice-apply");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!picker_.nineSliceDirty);
    if (ImGui::Button("还原", ImVec2(-1, 0))) {
        picker_.nineSliceLeft = picker_.nineSliceAppliedLeft;
        picker_.nineSliceRight = picker_.nineSliceAppliedRight;
        picker_.nineSliceTop = picker_.nineSliceAppliedTop;
        picker_.nineSliceBottom = picker_.nineSliceAppliedBottom;
        picker_.nineSliceDirty = false;
        picker_.nineSliceError.clear();
    }
    record("reference-nine-slice-revert");
    ImGui::EndDisabled();
    if (!picker_.nineSliceError.empty()) ImGui::TextWrapped("%s", picker_.nineSliceError.c_str());
}
void Inspector::selectPending(const ordered_json& value, const std::string& label) {
    const bool changed = picker_.pending != value;
    picker_.pending = value;
    picker_.pendingLabel = displayPath(label);
    std::snprintf(picker_.pendingText, sizeof(picker_.pendingText), "%s", picker_.pendingLabel.c_str());
    if (changed) {
        picker_.previewAuto = true;
        startPreview(value, picker_.pendingLabel);
    }
    if (catalog_ && catalog_->ready && value.is_object()) {
        for (const auto& c : catalog_->items()) if (value.value("__uuid__", "") == c.uuid) {
            if (picker_.property.type == "cc.SpriteFrame" && picker_.search[0] != '\0')
                syncAtlasTreeSelection(c.source);
            setReferenceLog(c.path + "\n" + c.uuid); break;
        }
    } else setReferenceLog(label);
}
void Inspector::syncAtlasTreeSelection(const std::string& source) {
    if (source.empty()) return;
    picker_.atlasFilter = source;
    for (size_t pos = source.find('\\'); pos != std::string::npos; pos = source.find('\\', pos + 1))
        picker_.treeOpen[source.substr(0, pos)] = true;
    picker_.atlasScrollSelection = true;
}
void Inspector::setReferenceLog(const std::string& text) {
    const auto normalized = displayPath(text);
    if (normalized == picker_.logText.c_str()) return;
    picker_.logText = normalized;
    picker_.logText.push_back('\0');
}
std::string Inspector::referenceLog() const { return picker_.logText.c_str(); }
void Inspector::closePicker(bool commit) {
    if (commit) queue(picker_.id, picker_.path, picker_.pending, picker_.luaArrayMember);
    recordPickerSearchTerm();
    clearPreview();
    resetNineSliceEditor();
    picker_.open = false;
    picker_.requested = false;
    requestThumbnails({});
}
bool Inspector::hasDrafts() const {
    for (const auto& kv : drafts_) if (kv.second.touched) return true;
    return !actions_.empty();
}
void Inspector::forgetRemovedObjects(const std::set<int>& objects) {
    if (liveTextDraft_ && objects.count(liveTextDraft_->id)) finishTextEdit();
    if (objects.count(fontSchemeQuery_.component)) fontSchemeQuery_ = {};
    if(objects.count(pssComponent_) || objects.count(pssNode_))pssPicker_.close();
    if (objects.empty()) return;
    for (auto it = drafts_.begin(); it != drafts_.end();) {
        if (objects.count(it->second.id)) {
            if (error == it->second.error) error.clear();
            it = drafts_.erase(it);
        } else ++it;
    }
    actions_.erase(std::remove_if(actions_.begin(), actions_.end(),
        [&](const Action& action) { return objects.count(action.id); }), actions_.end());
    if ((picker_.open || picker_.requested) &&
        (objects.count(picker_.id) || objects.count(refId(picker_.pending)) || objects.count(refId(picker_.value)))) {
        closePicker(false); pickerInvalidated_ = true;
    }
}
ordered_json Inspector::componentClipboardState() const {
    auto entries = ordered_json::array();
    if (componentClipboard_) for (const auto& entry : componentClipboard_->entries())
        entries.push_back({{"id", entry.entryId}, {"type", entry.type}, {"source", entry.sourcePath},
            {"node", entry.sourceNodePath}, {"component", entry.sourceComponent}, {"selected", pasteSelection_.count(entry.entryId) != 0}});
    return {{"entries", entries}, {"message", componentMessage_}};
}
bool Inspector::conflictAt(const ImVec2& position) const {
    for (const auto& entry : drafts_) if (entry.second.conflicted) {
        const auto found = controlRects.find(entry.first);
        if (found != controlRects.end()) {
            const auto& rect = found->second;
            if (position.x >= rect.x && position.x <= rect.z && position.y >= rect.y && position.y <= rect.w) return true;
        }
    }
    return false;
}
void Inspector::queue(int id, const std::string& path, const ordered_json& value, bool luaArrayMember) {
    actions_.push_back({id, path, value});
    actions_.back().luaArrayMember = luaArrayMember;
}
void Inspector::queueDxFontScheme(int id, const std::string& path, int schemeId) {
    queue(id, path, schemeId);
    actions_.back().dxFontScheme = true;
    error.clear();
}
void Inspector::record(const std::string& key) {
    const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    controlRects[key] = ImVec4(a.x, a.y, b.x, b.y);
}
void Inspector::copyButton(const char* id, const char* tooltip, const char* text) {
    ImVec4 rect;
    if (!copyIconButton(id, tooltip, &rect)) return;
    ImGui::SetClipboardText(text);
    const char* copied = ImGui::GetClipboardText();
    if (copied && std::strcmp(copied, text) == 0) {
        copyTipText_ = "已成功复制：" + std::string(text);
        copyTipUntil_ = ImGui::GetTime() + 2.0;
        copyTipAnchor_ = rect;
    }
}
void Inspector::drawCopyTip() {
    if (ImGui::GetTime() >= copyTipUntil_) { copyTipText_.clear(); return; }
    // 成功反馈优先于悬停提示，并独立于鼠标是否仍悬停在复制按钮上。
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiViewport* vp = ImGui::GetWindowViewport();
    const float margin = 8.0f * scale_;
    const float width = std::min(520.0f * scale_,
        std::max(1.0f, vp->WorkSize.x - 2 * style.WindowPadding.x - 16 * scale_));
    const ImVec2 textSize = ImGui::CalcTextSize(copyTipText_.c_str(), nullptr, false, width);
    const ImVec2 winSize(textSize.x + style.WindowPadding.x * 2.0f, textSize.y + style.WindowPadding.y * 2.0f);
    // 固定锚在被点击的复制按钮旁：默认落按钮右侧、顶边对齐；右侧放不下则翻到左侧。
    // 位置取自点击瞬间记录的按钮矩形，之后不再随鼠标或界面变化（按钮消失也保持原位）。
    const float rightSpace = vp->WorkPos.x + vp->WorkSize.x - margin - copyTipAnchor_.z;
    const float leftSpace = copyTipAnchor_.x - margin - vp->WorkPos.x;
    const bool placeRight = rightSpace >= winSize.x || leftSpace < winSize.x;
    ImVec2 pos(placeRight ? copyTipAnchor_.z + margin : copyTipAnchor_.x - margin - winSize.x, copyTipAnchor_.y);
    pos.x = std::min(pos.x, vp->WorkPos.x + vp->WorkSize.x - winSize.x - margin);
    pos.y = std::min(pos.y, vp->WorkPos.y + vp->WorkSize.y - winSize.y - margin);
    pos.x = std::max(pos.x, vp->WorkPos.x + margin);
    pos.y = std::max(pos.y, vp->WorkPos.y + margin);
    // 显式给位置后，BeginTooltipEx 不再把提示挪到鼠标处（imgui 对 Tooltip 窗口尊重 SetNextWindowPos）。
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    if (ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_None)) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextUnformatted(copyTipText_.c_str());
        record("copy-success-tip");
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}
void Inspector::itemTooltip(const std::string& text, float scale) {
    if (text.empty() || !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) return;
    if (ImGui::BeginTooltip()) {
        const float viewportWidth = ImGui::GetWindowViewport()->WorkSize.x;
        const float width = std::min(360.0f * scale,
            std::max(1.0f, viewportWidth - 2 * ImGui::GetStyle().WindowPadding.x - 16 * scale));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextUnformatted(text.c_str());
        record("property-tooltip");
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}
void Inspector::finishTextEdit() {
    liveTextDraft_ = nullptr; liveTextSession_ = 0; liveTextInput_ = 0; liveTextFrame_ = -1;
}
std::string Inspector::setDxLocalizationId(int id, const std::string& previousTable, const std::string& key) {
    if (key.empty()) return document_->setDxStringBinding(id, "", "");
    const auto hasKey = [&](const std::string& table) {
        std::string readError;
        const auto entries = pr::dxStringTableFor(dxResources_, table, {}, readError);
        return entries && entries->entries.count(key);
    };
    const bool hasPreviousTable = pr::isDxStringTable(previousTable);
    if (hasPreviousTable && hasKey(previousTable)) return document_->setDxStringBinding(id, previousTable, key);

    std::string table, listError;
    for (const auto& candidate : pr::dxStringTables(dxResources_, listError)) {
        if (candidate == previousTable || !hasKey(candidate)) continue;
        if (!table.empty()) return "多个字符串表包含此 ID，请点击「选择」指定词条";
        table = candidate;
    }
    if (table.empty() && hasPreviousTable) table = previousTable;
    if (table.empty()) return listError.empty() ? "未找到此字符串 ID，请点击「选择」查找词条" : listError;
    return document_->setDxStringBinding(id, table, key);
}
bool Inspector::commitDraft(Draft& d) {
    if (!d.touched) return true;
    if (dxLabelManualFontLocked(d.id, d.path)) {
        d.error.clear();
        d.id = -1;
        d.touched = d.conflicted = d.externalConflict = false;
        return true;
    }
    if (d.externalConflict) return false;
    if (liveTextDraft_ && liveTextDraft_ != &d) finishTextEdit();
    if (d.applyTemporary) {
        ordered_json value;
        d.error = parseNumber(std::string(d.buffer.c_str()), d.integer, false, value);
        if (d.error.empty()) d.error = d.applyTemporary(value.get<double>());
        if (!d.error.empty()) return false;
        d.original = value; d.touched = false;
        return true;
    }
    std::string cap = d.widgetOffset;
    if (!cap.empty()) cap[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(cap[0])));
    if (!document_->validObject(d.id) || document_->value(d.id, d.path) != d.storedOriginal ||
        (d.dxStringTable && document_->value(d.id, "/tablePath") != *d.dxStringTable) ||
        (!cap.empty() && propertyValue(document_->doc.arr[d.id], propertyFor(document_->doc.arr[d.id], "isAbsolute" + cap)) != d.originalAbsolute)) {
        d.conflicted = true;
        d.error = "此属性已在其他分页修改，请恢复当前值后重新输入";
        return false;
    }
    const std::string text(d.buffer.c_str());
    if (d.dxStringTable) {
        const auto key = dxbutton::trim(text);
        if (key != d.original)
            d.error = setDxLocalizationId(d.id, pr::strOr(*d.dxStringTable, ""), key);
        else d.error.clear();
        if (!d.error.empty()) return false;
        if (key != text) {
            d.buffer = key;
            d.buffer.resize(d.buffer.size() + 128, '\0');
        }
        d.original = key;
        d.storedOriginal = document_->value(d.id, d.path);
        d.dxStringTable = document_->value(d.id, "/tablePath");
        d.touched = d.conflicted = false;
        return true;
    }
    if (!d.widgetOffset.empty()) {
        d.error = document_->setWidgetOffset(d.id, d.widgetOffset, text);
        if (!d.error.empty()) return false;
        d.touched = false;
        // 下一帧从文档重建带单位的显示文本。
        d.original = nullptr;
        d.storedOriginal = document_->value(d.id, d.path);
        d.conflicted = false;
        return true;
    }
    ordered_json value;
    if (d.original.is_number()) {
        d.error = parseNumber(text, d.integer, d.original.is_number_unsigned(), value);
        if (!d.error.empty()) return false;
    } else value = text;
    const bool clamped = value.is_number() && value.get<double>() < d.clampMinimum;
    if (clamped) value = d.clampMinimum;
    d.error.clear();
    const auto e = liveTextDraft_ == &d
        ? document_->setTextDuringEdit(d.id, d.path, value.get<std::string>(), liveTextSession_)
        : document_->set(d.id, d.path, value);
    if (!e.empty()) { d.error = e; return false; }
    if (clamped) {
        d.buffer = scalarText(value);
        d.buffer.resize(d.buffer.size() + 128, '\0');
    }
    d.original = value; d.storedOriginal = document_->value(d.id, d.path); d.touched = false; d.conflicted = false;
    return true;
}
double Inspector::numericWheelTicks(bool inPicker, bool slider) {
    if (!(slider ? (referenceOpacityFocused_ && (ImGui::IsItemFocused() || ImGui::IsItemActive())) : ImGui::IsItemActive()) || (GImGui->LastItemData.ItemFlags & ImGuiItemFlags_Disabled)) return 0;
    wheelInPicker_ = inPicker; wheelSlider_ = slider;
    const ImGuiID input = ImGui::GetItemID();
    if (wheelInput_ != input) wheelRemainder_ = 0;
    wheelInput_ = input; wheelWindow_ = ImGui::GetCurrentWindow()->ID; wheelFrame_ = ImGui::GetFrameCount();
    ImRect rect = GImGui->LastItemData.Rect;
    rect.ClipWith(ImGui::GetCurrentWindow()->ClipRect);
    wheelRect_ = ImVec4(rect.Min.x, rect.Min.y, rect.Max.x, rect.Max.y);
    if (!ImGui::IsItemHovered() || ImGui::GetKeyOwner(ImGuiKey_MouseWheelY) != input) return 0;
    const auto& io = ImGui::GetIO();
    if (io.MouseWheel == 0) return 0;
    if (wheelFast_ != io.KeyShift) { wheelFast_ = io.KeyShift; wheelRemainder_ = 0; }
    wheelRemainder_ += io.MouseWheel;
    const double ticks = std::trunc(wheelRemainder_);
    wheelRemainder_ -= ticks;
    return ticks;
}
void Inspector::adjustWithWheel(Draft& d, const Property& property) {
    const double ticks = numericWheelTicks();
    if (ticks == 0) return;
    const ImGuiID input = ImGui::GetItemID();
    const auto& io = ImGui::GetIO();
    auto fail = [&](const std::string& message) { d.error = message; error = message; };
    std::string number(d.buffer.c_str()), suffix;
    Property numeric = property;
    bool absolute = d.originalAbsolute;
    if (!d.widgetOffset.empty()) {
        auto trim = [&]() {
            const auto begin = number.find_first_not_of(" \t\r\n");
            number = begin == std::string::npos ? "" : number.substr(begin, number.find_last_not_of(" \t\r\n") - begin + 1);
        };
        trim();
        if (!number.empty() && number.back() == '%') { absolute = false; number.pop_back(); }
        else if (number.size() >= 2 && lower(number.substr(number.size() - 2)) == "px") {
            absolute = true; number.resize(number.size() - 2);
        }
        trim();
        if (number.size() >= 2 && number[0] == '+' && (number[1] == '+' || number[1] == '-')) {
            fail("边距的正负号无效"); return;
        }
        suffix = absolute ? "px" : "%";
        if (!absolute) { numeric.min *= 100; numeric.max *= 100; }
    }
    ordered_json current;
    auto message = parseNumber(number, d.integer, d.original.is_number_unsigned(), current);
    std::string next;
    if (message.empty()) message = incrementNumber(current, ticks * property.wheelStep * (io.KeyShift ? 10 : 1), numeric, next);
    if (!message.empty()) { fail(message); return; }
    const auto previousBuffer = d.buffer;
    const bool previousTouched = d.touched;
    d.buffer = next + suffix; d.buffer.resize(d.buffer.size() + 128, '\0'); d.touched = true;
    if (!commitDraft(d)) {
        d.buffer = previousBuffer; d.touched = previousTouched; error = d.error; return;
    }
    if (!d.widgetOffset.empty()) {
        d.original = document_->value(d.id, d.path); d.originalAbsolute = absolute;
    }
    if (auto* state = ImGui::GetInputTextState(input)) state->ReloadUserBufAndKeepSelection();
    ImGui::MarkItemEdited(input);
    error.clear();
}
std::string Inspector::validateStateFont(EditDocument& document, const Action& a) {
    const auto& objects = document.doc.arr;
    const auto type = isDx_ && document.validObject(a.id) ? objectType(objects[a.id]) : "";
    const bool dxButton = type == "cc.Button";
    const bool dxToggle = type == "cc.Toggle" || (type == "cc.ButtonExt" &&
        dxbutton::component(objects, nodeOfComponent(objects, a.id), "cc.Toggle") >= 0);
    const auto key = a.path.size() > 1 ? a.path.substr(1) : std::string{};
    const bool assigningFont = ((dxButton && dxbutton::schemeField(key)) ||
                                (dxToggle && dxtoggle::fontField(key))) && a.value != -1;
    const bool selectingLabel = (dxButton || dxToggle) && key == "labelTransTarget" && !a.value.is_null();
    const auto hasScheme = [&](const char* field) { return pr::intOr(pr::member(objects[a.id], field), -1) >= 0; };
    const bool movingStyledLabel = selectingLabel && (dxToggle ?
        std::any_of(std::begin(dxtoggle::fonts), std::end(dxtoggle::fonts),
                    [&](const auto& state) { return hasScheme(state.key); }) :
        !document.value(a.id, a.path).is_null() &&
        std::any_of(std::begin(dxbutton::states), std::end(dxbutton::states),
                    [&](const auto& state) { return hasScheme(state.scheme); }));
    if (assigningFont || movingStyledLabel) {
        const int target = refId(movingStyledLabel ? a.value : document.value(a.id, "/labelTransTarget"));
        const int label = dxbutton::component(objects, target, "cc.Label");
        const int ext = dxbutton::component(objects, target, "cc.LabelExt");
        if (label >= 0 && (ext < 0 || !objects[ext].value("_enabled",true) || objects[ext].value("fontSchemeId",-1) < 0)) {
            auto index = displayIndex_.lock();
            if (!index) index = pr::AssetIndex::forPrefab(prefabPath_);
            const auto file = objects[label].value("_N$file", ordered_json{});
            if (!file.is_object() || !index || lower(u8path(index->resolvePath(file.value("__uuid__", ""))).extension().u8string()) != ".ttf") {
                return "TargetLabel 的字体引用必须是可解析的 TTF";
            }
        }
    }
    return {};
}

std::string Inspector::validateDxFontScheme(EditDocument& document, int component, const std::string& path, int schemeId) {
    if (!document.isDxProject() || !document.validObject(component) || path.size() < 2 ||
        path.front() != '/' || path.find('/', 1) != std::string::npos || schemeId < -1)
        return "字体方案的属性已失效";
    const auto& objects = document.doc.arr;
    const auto& object = objects[component];
    const auto property = document.describeProperty(component, path.substr(1));
    if (property.key.empty() || property.readOnly || path != "/" + token(storageKey(object, property)) ||
        !dxFontSchemeProperty(objects, component, property.name))
        return "字体方案的属性已失效";
    if (schemeId == -1) return {};
    if (objectType(object) == "cc.LabelExt") {
        if (dxbutton::component(objects, nodeOfComponent(objects, component), "cc.Label") < 0)
            return "字体方案需要同节点的 Label";
        refreshDxLabelSchemes();
        if (!labelSchemeError_.empty()) return labelSchemeError_;
        if (!validLabelSchemes_.count(schemeId)) return "字体方案已不存在或不可用";
    } else {
        const int target = refId(document.value(component, "/labelTransTarget"));
        if (auto message = dxbutton::schemeTargetError(objects, component, target); !message.empty()) return message;
        return validateStateFont(document, {component, path, schemeId});
    }
    return {};
}

bool Inspector::applyDxFontScheme(EditDocument& document, int component, const std::string& path, int schemeId) {
    fontSchemeQuery_ = {};
    queueDxFontScheme(component, path, schemeId);
    return flush(document);
}
bool Inspector::applyDxNamedColor(EditDocument& document, int component, const std::string& path, const std::string& name) {
    const auto& objects = document.doc.arr;
    if (!document.isDxProject() || !document.validObject(component) || objectType(objects[component]) != "cc.LabelExt" ||
        dxbutton::component(objects, nodeOfComponent(objects, component), "cc.Label") < 0) {
        error = "颜色方案的原组件已失效";
        return false;
    }
    const auto property = document.describeProperty(component, "fontSchemeColorName");
    if (property.key.empty() || property.readOnly || path != "/" + token(storageKey(objects[component], property))) {
        error = "颜色方案的属性已失效";
        return false;
    }
    error.clear();
    std::string colorName;
    if (!name.empty()) {
        const auto catalog = pr::dxTextCatalogFor(dxResources_, error, true);
        if (!catalog) return false;
        const auto* color = catalog->findColor(name);
        if (!color) {
            error = "颜色方案已不存在，请重新载入后选择";
            return false;
        }
        colorName = color->name;
    }
    queue(component, path, colorName);
    return flush(document);
}
std::string Inspector::syncSpriteSize(EditDocument& document, const Action& a) {
    if (document.validObject(a.id) && objectType(document.doc.arr[a.id]) == "cc.Sprite" &&
             (a.path == "/_spriteFrame" || a.path == "/_sizeMode")) {
        const auto& sprite = document.doc.arr[a.id];
        const auto frame = sprite.value("_spriteFrame", ordered_json());
        const int mode = sprite.value("_sizeMode", 1), owner = nodeOfComponent(document.doc.arr, a.id);
        if (mode != 0 && document.validObject(owner) && frame.is_object() && frame.contains("__uuid__") && frame["__uuid__"].is_string()) {
            const auto index = pr::AssetIndex::forPrefab(prefabPath_);
            if (const auto* meta = index->resolveSpriteFrame(frame["__uuid__"].get<std::string>())) {
                auto size = document.doc.arr[owner].value("_contentSize", ordered_json{{"__type__", "cc.Size"}});
                size["width"] = mode == 2 && meta->rawWidth > 0 ? meta->rawWidth : meta->width;
                size["height"] = mode == 2 && meta->rawHeight > 0 ? meta->rawHeight : meta->height;
                return document.set(owner, "/_contentSize", size);
            }
        }
    }
    return {};
}
bool Inspector::flush(EditDocument& document) {
    if (document_ != &document || !actions_.empty() || (liveTextDraft_ &&
        (ImGui::GetActiveID() != liveTextInput_ || ImGui::GetIO().AppFocusLost))) finishTextEdit();
    document_ = &document;
    forgetRemovedObjects(document.removedObjects);
    bool ok = true;
    for (const auto& a : actions_) {
        if (dxLabelManualFontLocked(a.id, a.path)) {
            ok = false;
            error = "当前字体方案控制此属性。清除方案后可继续编辑原设置。";
            continue;
        }
        if (a.path == "@dxStringBinding") {
            const auto message = document.setDxStringBinding(a.id, a.value.at(0), a.value.at(1));
            if (!message.empty()) { ok=false; error=message; }
            else error.clear();
            continue;
        }
        if (retargetDxWidget && !a.resize && document.isDxProject() && document.validObject(a.id) &&
            objectType(document.doc.arr[a.id]) == "cc.Widget" && a.path.size() > 1 &&
            propertyFor(document.doc.arr[a.id], a.path.substr(1)).name == "target") {
            const auto message = retargetDxWidget(document, a.id, a.path, a.value);
            if (!message.empty()) { error = message; ok = false; }
            continue;
        }
        auto fontMessage = a.dxFontScheme ? validateDxFontScheme(document, a.id, a.path, a.value.get<int>()) :
                                           validateStateFont(document, a);
        if (!fontMessage.empty()) {
            error = std::move(fontMessage); ok = false; continue;
        }
        if (a.textFontPreset) {
            const auto e = document.applyAtomic([&](EditDocument& next) -> std::string {
                if (!next.validObject(a.id) || !textComponentType(objectType(next.doc.arr[a.id])))
                    return "字号预设的文字组件已失效";
                for (const auto* name : {"fontSize", "lineHeight"}) {
                    const auto message = next.setProperty(a.id, propertyFor(next.doc.arr[a.id], name), a.value);
                    if (!message.empty()) return message;
                }
                return {};
            });
            if (!e.empty()) { error = e; ok = false; }
            else {
                // 成功后丢弃两项旧草稿，避免失焦或保存时把预设覆盖回去。
                for (auto it = drafts_.begin(); it != drafts_.end();) {
                    const auto& d = it->second;
                    const auto name = d.id == a.id ? propertyFor(document.doc.arr[a.id], d.path.substr(1)).name : "";
                    if (name == "fontSize" || name == "lineHeight") {
                        if (error == d.error) error.clear();
                        it = drafts_.erase(it);
                    } else ++it;
                }
            }
            continue;
        }
        if (!a.resize && !a.value.is_null() && document.validObject(a.id) &&
            objectType(document.doc.arr[a.id]) == "cc.LuaVariable" && a.path.size() > 1 &&
            a.path.find('/', 1) == std::string::npos &&
            propertyFor(document.doc.arr[a.id], a.path.substr(1)).name == "node") {
            // 数组成员仅在首次绑定时初始化名称；普通变量每次绑定都自动命名。
            const auto& binding = document.doc.arr[a.id];
            const bool updateName = !a.luaArrayMember ||
                (propertyValue(binding, propertyFor(binding, "node")).is_null() &&
                 propertyValue(binding, propertyFor(binding, "name")) == "");
            const auto e = document.applyAtomic([&](EditDocument& next) -> std::string {
                const auto message = next.set(a.id, a.path, a.value);
                if (!message.empty()) return message;
                const int node = refId(a.value);
                if (!next.validObject(node) || !isNode(next.doc.arr[node])) return "Lua 绑定节点已失效";
                if (!updateName) return {};
                return next.setProperty(a.id, propertyFor(next.doc.arr[a.id], "name"),
                    next.doc.arr[node].value("_name", ""));
            });
            if (!e.empty()) { error = e; ok = false; }
            else if (updateName) {
                // 丢弃旧名称草稿，让下一帧显示新值，避免失焦或保存时覆盖回去。
                for (auto it = drafts_.begin(); it != drafts_.end();) {
                    const auto& d = it->second;
                    if (d.id == a.id && propertyFor(document.doc.arr[a.id], d.path.substr(1)).name == "name") {
                        if (error == d.error) error.clear();
                        it = drafts_.erase(it);
                    } else ++it;
                }
            }
            continue;
        }
        EditDocument::HistoryTransaction transaction(document);
        std::set<int> removedObjects;
        if (a.resize && a.removeIndex >= 0) {
            const auto array = document.value(a.id, a.path);
            if (array.is_array() && a.removeIndex < int(array.size())) {
                auto scan = [&](auto&& self, const ordered_json& j) -> void {
                    const int id = refId(j);
                    if (document.validObject(id) && isValueObjectType(objectType(document.doc.arr[id])) && removedObjects.insert(id).second)
                        self(self, document.doc.arr[id]);
                    if (j.is_structured()) for (const auto& v : j) self(self, v);
                };
                scan(scan, array[a.removeIndex]);
            }
        }
        const auto e = a.resize ? document.resizeArray(a.id, a.path, a.removeIndex, a.elementType)
                                : document.set(a.id, a.path, a.value);
        if (!e.empty()) { error = e; ok = false; }
        else if (a.resize) {
            for (auto it = drafts_.begin(); it != drafts_.end();) {
                const auto& d = it->second;
                if (!document.validObject(d.id) || removedObjects.count(d.id) ||
                    (d.id == a.id && d.path.rfind(a.path + "/", 0) == 0)) it = drafts_.erase(it);
                else ++it;
            }
        }
        else if (auto message = syncSpriteSize(document, a); !message.empty()) {
            error = message; ok = false;
        }
    }
    actions_.clear();
    return ok;
}
bool Inspector::commitAll(EditDocument& document) {
    finishTextEdit();
    document_ = &document;
    bool ok = flush(document);
    for (auto& kv : referenceDrafts_) if (!commitDraft(kv.second)) { error = kv.second.error; ok = false; }
    for (auto& kv : drafts_) if (!commitDraft(kv.second)) { error = kv.second.error; ok = false; }
    if (ok) error.clear();
    return ok;
}
void Inspector::externalReloaded() {
    finishTextEdit(); actions_.clear();
    richTextWidthRequest_ = 0;
    fontSchemeQuery_ = {};
    if(picker_.open || picker_.requested) closePicker(false);
    pssPicker_.close();
    std::string retained;
    for(auto& entry:drafts_) {
        auto& draft=entry.second;
        if(!draft.touched) {draft.id=-1;continue;}
        draft.conflicted=draft.externalConflict=true;
        draft.error="预制已外部重载，此输入草稿已保留，请恢复当前值后重新输入";
        retained += entry.first+" = "+std::string(draft.buffer.c_str())+"\n";
    }
    if(!retained.empty()) error="外部重载前未提交的输入草稿：\n"+retained;
}
ordered_json Inspector::searchAssets(const std::string& prefabPath, const ordered_json& query) {
    prefabPath_ = prefabPath;
    ensureCatalog();
    ordered_json result = {{"loading", !catalog_->ready.load()}, {"items", ordered_json::array()}};
    if (!catalog_->ready) return result;
    const auto text = lower(query.value("query", std::string()));
    const auto type = query.value("type", std::string());
    const int limit = std::clamp(query.value("limit", 30), 1, 100);
    std::lock_guard<std::mutex> guard(catalog_->mutex);
    if (!catalog_->error.empty()) result["error"] = catalog_->error;
    for (const auto& item : catalog_->items()) {
        if (!type.empty() && !isAssignable(item.type, type)) continue;
        if (!text.empty() && item.searchText.find(text) == std::string::npos) continue;
        result["items"].push_back({{"uuid", item.uuid}, {"name", item.name}, {"path", item.path}, {"type", item.type}});
        if (result["items"].size() >= static_cast<size_t>(limit)) break;
    }
    return result;
}

void Inspector::ensureCatalog() {
    const auto paths = pr::detectProjectPaths(prefabPath_);
    if (catalog_ && catalogProject_ == paths.projectRoot) return;
    // 初始化资源列表时，弹窗已经可能启动当前帧的预览；只停止旧的列表扫描。
    if (catalog_) catalog_->canceled = true;
    if (catalogWorker_.joinable()) catalogWorker_.join();
    catalogProject_ = paths.projectRoot;
    catalog_ = std::make_shared<AssetCatalog>();
    const auto catalog = catalog_;
    const auto prefab = prefabPath_;
    catalogWorker_ = std::thread([catalog, paths, prefab] {
        std::vector<AssetChoice> choices;
        try {
        if (paths.isHd) {
            auto index = pr::AssetIndex::forPrefab(prefab);
            { std::lock_guard<std::mutex> lock(catalog->mutex); catalog->dxIndex = std::move(index); catalog->ready = true; }
            catalog->loaded.notify_all();
            return;
        }
        std::set<std::string> uuids, roots;
        roots.insert((u8path(paths.projectRoot) / "assets").u8string());
        if (!paths.atlasRoot.empty()) {
            roots.insert(paths.atlasRoot);
            // Match AssetIndex's standalone texture root even without an assets junction.
            roots.insert((u8path(paths.atlasRoot).parent_path() / "Texture").u8string());
        }
        auto collect = [&](auto&& self, const ordered_json& meta, const fs::path& resource,
                           const std::string& display, bool sub) -> void {
            if (!meta.is_object() || catalog->canceled) return;
            const auto uuid = meta.contains("uuid") && meta["uuid"].is_string() ? meta["uuid"].get<std::string>() : "";
            auto type = pr::creatorAssetType(meta, resource);
            if (sub && type == "cc.Texture2D") type = "cc.SpriteFrame";
            if (!uuid.empty() && uuids.insert(uuid).second)
                choices.push_back({uuid, display, resource.u8string(), type});
            if (meta.contains("subMetas") && meta["subMetas"].is_object())
                for (auto it = meta["subMetas"].begin(); it != meta["subMetas"].end(); ++it)
                    self(self, it.value(), resource, resource.stem().u8string() + "/" + it.key(), true);
        };
        for (const auto& root : roots) {
            std::error_code ec;
            fs::recursive_directory_iterator it(u8path(root), fs::directory_options::skip_permission_denied, ec), end;
            while (!ec && it != end && !catalog->canceled) {
                const auto file = it->path();
                if (it->is_regular_file(ec) && lower(file.extension().u8string()) == ".meta") {
                    std::string bytes, err;
                    if (readFileBin(file, bytes, err)) {
                        auto j = ordered_json::parse(bytes, nullptr, false);
                        if (j.is_object()) {
                            auto resource = file; resource.replace_extension();
                            collect(collect, j, resource, resource.filename().u8string(), false);
                        }
                    }
                }
                it.increment(ec);
            }
        }
        std::sort(choices.begin(), choices.end(), [](const AssetChoice& a, const AssetChoice& b) {
            return a.name != b.name ? a.name < b.name : a.path < b.path;
        });
        for (auto& c : choices) {
            if (fontType(c.type)) catalog->bitmapFontByUuid.emplace(c.uuid, c.type == "cc.BitmapFont");
            c.source = displayPath(u8path(c.path).lexically_relative(u8path(paths.projectRoot) / "assets").u8string());
            c.searchText = lower(displayPath(c.name + " " + c.path + " " + c.uuid));
        }
        } catch (const std::exception& e) { catalog->error = e.what(); }
        { std::lock_guard<std::mutex> lock(catalog->mutex); catalog->choices = std::move(choices); catalog->ready = true; }
        catalog->loaded.notify_all();
    });
}
void Inspector::ensureFontNames() {
    if (fontNameWorker_.joinable()) {
        if (fontNameCatalog_.lock() == catalog_) return;
        fontNameWorker_.join();
    }
    const auto catalog = catalog_;
    fontNameCatalog_ = catalog;
    fontNameWorker_ = std::thread([catalog] {
        {
            std::unique_lock<std::mutex> lock(catalog->mutex);
            catalog->loaded.wait(lock, [&] { return catalog->ready || catalog->canceled; });
        }
        if (catalog->canceled) return;
        for (const auto& c : catalog->items()) {
            if (catalog->canceled) return;
            if (c.type != "cc.TTFFont") continue;
            try {
                if (!pr::loadFontTables(c.path)) continue;
                const auto names = pr::resolveFontDisplayNames(c.path);
                const auto family = names.localizedName.empty() ? names.englishName : names.localizedName;
                if (!family.empty()) {
                    std::lock_guard<std::mutex> lock(catalog->mutex);
                    catalog->fontFamilies[c.uuid] = family;
                }
            } catch (const std::exception&) { /* Optional names fall back to the filename. */ }
        }
    });
}
std::string Inspector::referenceName(const ordered_json& v) const {
    if (v.is_null()) return "None";
    const int id = refId(v);
    if (id >= 0 && document_->validObject(id)) {
        const auto& o = document_->doc.arr[id];
        if (objectType(o) == "cc.Node") return displayPath(nodePath(document_->doc.arr, id));
        const int owner = nodeOfComponent(document_->doc.arr, id);
        return objectType(o) + (owner >= 0 ? " (" + displayPath(nodePath(document_->doc.arr, owner)) + ")" : "");
    }
    if (v.is_object() && v.contains("__uuid__") && v["__uuid__"].is_string()) {
        const auto uuid = v["__uuid__"].get<std::string>();
        if (const char* name = builtinMaterialName(uuid)) return name;
        if (catalog_ && catalog_->ready) {
            std::lock_guard<std::mutex> lock(catalog_->mutex);
            for (const auto& c : catalog_->items()) if (c.uuid == uuid) return displayPath(c.name);
        }
        auto index = displayIndex_.lock();
        if (!index) index = pr::AssetIndex::forPrefab(prefabPath_);
        if (const auto* frame = index->resolveSpriteFrame(uuid)) return displayPath(frame->sprite);
        const auto file = index->resolvePath(uuid);
        if (!file.empty()) return u8path(file).filename().u8string();
        return uuid;
    }
    return v.dump();
}
void Inspector::drawReferenceProperties(const std::string& identity, const ordered_json& values, float scale,
    const std::function<std::string(const std::string&, double)>& apply) {
    scale_ = scale;
    richTextWidthRequest_ = 0;
    controlRects.clear(); propertyLabels.clear();
    if (referenceIdentity_ != identity) {
        referenceIdentity_ = identity; referenceDrafts_.clear(); referenceOpacityFocused_ = false; error.clear();
    }
    ImGui::PushID(identity.c_str());
    const bool open = ImGui::CollapsingHeader("Node###reference-node", ImGuiTreeNodeFlags_DefaultOpen);
    record("reference:section");
    itemTooltip("此节点是临时节点，用来显示参考图，不会保存到prefab中", scale_);
    auto input = [&](const char* field, double minimum, double maximum, bool integer) {
        const std::string key = std::string("reference:") + field;
        const auto value = values.at(field);
        auto& draft = referenceDrafts_[key];
        if (draft.buffer.empty() || (!draft.touched && draft.original != value)) {
            draft.original = value; draft.error.clear(); draft.integer = integer;
            draft.buffer = scalarText(value); draft.buffer.resize(draft.buffer.size() + 128, '\0');
        }
        draft.applyTemporary = [apply, field = std::string(field), minimum, maximum](double number) {
            if (!std::isfinite(number) || number < minimum || number > maximum)
                return std::string("数值超出允许范围");
            return apply(field, number);
        };
        Property property; property.integer = integer; property.min = minimum; property.max = maximum;
        property.wheelStep = 1;
        ImGui::PushID(field); ImGui::SetNextItemWidth(-1);
        drawScalarInput(draft, property, "##value", true);
        record(key); propertyLabels[key + ":value"] = draft.buffer.c_str();
        ImGui::PopID();
    };
    auto row = [&](const char* label, const char* key) {
        ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
        const auto caption = inspectorLabel(label, language_);
        ImGui::TextWrapped("%s", caption.c_str());
        record(std::string("reference:") + key + ":label");
        propertyLabels[std::string("reference:") + key + ":label"] = caption;
        ImGui::TableSetColumnIndex(1);
    };
    if (open && ImGui::BeginTable("##fields", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 0.43f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        for (bool size : {false, true}) {
            row(size ? "Size" : "Position", size ? "size" : "position");
            const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2;
            for (int axis = 0; axis < 2; ++axis) {
                const char* field = size ? (axis ? "height" : "width") : (axis ? "y" : "x");
                if (axis) ImGui::SameLine();
                ImGui::BeginGroup();
                ImGui::BeginChild(field, ImVec2(width, ImGui::GetFrameHeight()), ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(size ? (axis ? "H" : "W") : (axis ? "Y" : "X"));
                ImGui::SameLine(0, 3 * scale_);
                input(field, size ? 1 : -std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), false);
                ImGui::EndChild(); ImGui::EndGroup();
            }
        }
        row("Opacity", "opacity");
        float percent = values.at("opacity").get<float>();
        ImGui::SetNextItemWidth(-1);
        pushEditableTextColor(false);
        bool changed = ImGui::SliderFloat("##reference-opacity", &percent, 0, 100, "%.0f%%",
            ImGuiSliderFlags_AlwaysClamp);
        ImGui::PopStyleColor();
        if (ImGui::IsItemClicked()) referenceOpacityFocused_ = true;
        else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::GetIO().AppFocusLost)
            referenceOpacityFocused_ = false;
        const auto ticks = numericWheelTicks(false, true);
        if (ticks) {
            percent = std::clamp(percent + float(ticks) * (ImGui::GetIO().KeyShift ? 10.f : 1.f), 0.f, 100.f);
            changed = true;
            if (auto* state = ImGui::GetInputTextState(ImGui::GetItemID())) state->ReloadUserBufAndKeepSelection();
        }
        if (changed) {
            if (!std::isfinite(percent)) error = "需要有效百分比";
            else error = apply("opacity", std::clamp(double(percent), 0., 100.));
        }
        record("reference:opacity");
        propertyLabels["reference:opacity:value"] = wheelNumberText(percent) + "%";
        itemTooltip("拖动调整透明度；Ctrl+单击输入百分比；点击后滚轮每格调整 1%，Shift 调整 10%", scale_);
        ImGui::EndTable();
    }
    ImGui::Spacing(); ImGui::PopID();
}

void Inspector::drawScalarInput(Draft& d, const Property& p, const char* label, bool showError, bool liveText) {
    const bool hadError = !d.error.empty();
    if (hadError) ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.32f, 0.12f, 0.12f, 1));
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_CallbackResize;
    if (d.original.is_number()) flags |= ImGuiInputTextFlags_CharsScientific;
    bool submit = false;
    pushEditableTextColor(p.readOnly);
    if (p.multiline && d.original.is_string())
        ImGui::InputTextMultiline(label, d.buffer.data(), d.buffer.size(), ImVec2(-1, 76 * scale_), flags, resizeBuffer, &d.buffer);
    else submit = ImGui::InputText(label, d.buffer.data(), d.buffer.size(), flags | ImGuiInputTextFlags_EnterReturnsTrue, resizeBuffer, &d.buffer);
    ImGui::PopStyleColor();
    const bool edited = ImGui::IsItemEdited();
    if (edited) {
        d.touched = true; d.error.clear();
        if (liveText && liveTextDraft_ != &d) {
            finishTextEdit(); liveTextDraft_ = &d; liveTextInput_ = ImGui::GetItemID();
        }
    }
    if (liveTextDraft_ == &d) liveTextFrame_ = ImGui::GetFrameCount();
    if (d.original.is_number()) adjustWithWheel(d, p);
    if ((liveText && edited) || submit || ImGui::IsItemDeactivatedAfterEdit()) {
        if (!commitDraft(d)) error = d.error;
        else error.clear();
    }
    // 多行回车仍插入换行，同时作为连续编辑的分界。
    if (liveTextDraft_ == &d && (submit || ImGui::IsItemDeactivated() || ImGui::GetIO().AppFocusLost ||
        (ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Enter, false)))) finishTextEdit();
    if (hadError) ImGui::PopStyleColor();
    if (!d.error.empty() && showError) {
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", d.error.c_str());
    }
}
void Inspector::drawScalar(int id, const std::string& path, const Property& p, const ordered_json& v,
                           const char* label, const std::string& controlKey) {
    const auto type = objectType(document_->doc.arr[id]);
    const bool labelString = isLabelString(type, p);
    const std::string key = controlKey.empty() ? fieldId(id, labelString ? "/_string" : path) : controlKey;
    ImGui::PushID(key.c_str());
    const bool fontPresets = !p.readOnly && v.is_number() && p.name == "fontSize" && textComponentType(type);
    const bool prefabNote = isDx_ && !p.readOnly && type == dxcomponent::loadPrefab && p.name == "prefabPath";
    const float presetButtonWidth = ImGui::GetFrameHeight();
    const float buttonWidth = prefabNote ? ImGui::CalcTextSize("浏览").x + 2 * ImGui::GetStyle().FramePadding.x : presetButtonWidth;
    ImGui::SetNextItemWidth(fontPresets || prefabNote
        ? std::max(1.0f, ImGui::GetContentRegionAvail().x - buttonWidth - ImGui::GetStyle().ItemSpacing.x)
        : -1);
    std::string clippedCaption;
    if (v.is_boolean()) {
        bool b = v.get<bool>();
        if (ui::checkbox(label, &b, scale_)) queue(id, path, b);
    } else if (p.enums.is_object() && (v.is_number() || v.is_string())) {
        auto enumType = p.type;
        if (enumType.empty() && (p.key == "_srcBlendFactor" || p.key == "_dstBlendFactor")) enumType = "BlendFactor";
        std::string current = v.dump();
        std::vector<std::string> captions;
        captions.reserve(p.enums.size());
        float optionWidth = 0;
        for (auto it = p.enums.begin(); it != p.enums.end(); ++it) {
            captions.push_back(inspectorEnumLabel(enumType, it.key(), language_));
            optionWidth = std::max(optionWidth, ImGui::CalcTextSize(captions.back().c_str()).x);
            if (it.value() == v) current = captions.back();
        }
        propertyLabels[key + ":value"] = current;
        const float previewWidth = std::max(0.0f, ImGui::CalcItemWidth() - ImGui::GetFrameHeight() - ImGui::GetStyle().FramePadding.x);
        if (language_ == InspectorLanguage::Chinese) fitPropertyComboOptions(optionWidth);
        pushEditableTextColor(p.readOnly);
        const bool open = ImGui::BeginCombo(label, current.c_str());
        if (open) {
            size_t index = 0;
            for (auto it = p.enums.begin(); it != p.enums.end(); ++it, ++index) {
                const auto& caption = captions[index];
                const auto widgetLabel = caption == it.key() ? caption : caption + "###" + it.key();
                if (ImGui::Selectable(widgetLabel.c_str(), it.value() == v)) queue(id, path, it.value());
                record(key + ":option:" + it.key());
                propertyLabels[key + ":option:" + it.key()] = caption;
            }
            ImGui::EndCombo();
        } else if (language_ == InspectorLanguage::Chinese && ImGui::CalcTextSize(current.c_str()).x > previewWidth) {
            clippedCaption = current;
        }
        ImGui::PopStyleColor();
    } else if (v.is_number() || v.is_string()) {
        auto& d = drafts_[key];
        const bool idle = !d.touched && liveTextDraft_ != &d;
        const bool storageChanged = d.path != path;
        if (d.id != id || (storageChanged && !labelString) || (idle && (storageChanged || d.original != v))) {
            d.id = id; d.path = path; d.original = v; d.error.clear();
            d.storedOriginal = document_->value(id, path); d.conflicted = d.externalConflict = false;
            d.touched = false; d.integer = p.integer;
            d.clampMinimum = controlKey.empty() ? -std::numeric_limits<double>::infinity() : p.min;
            d.buffer = scalarText(v); d.buffer.resize(d.buffer.size() + 128, '\0');
        } else if (labelString && storageChanged) {
            // The first edit can add _string while _N$string's input is active.
            // Keep the buffer, conflict snapshot and live undo group for the same string.
            d.path = path;
        }
        const bool liveText = textComponentType(type) && p.name == "string" && v.is_string();
        drawScalarInput(d, p, label, type != "cc.Widget", liveText);
    } else ImGui::TextDisabled("%s", scalarText(v).c_str());
    record(key);
    if (labelString) {
        record(fieldId(id, path));
        record(fieldId(id, "/_N$string"));
    }
    if (!clippedCaption.empty()) itemTooltip(clippedCaption, scale_);
    if (drafts_.count(key) && drafts_[key].conflicted && ImGui::BeginPopupContextItem("##draft_conflict")) {
        if (ImGui::MenuItem("恢复当前值")) { drafts_[key].id = -1; drafts_[key].touched = false; drafts_[key].conflicted = drafts_[key].externalConflict = false; error.clear(); }
        record("draft-restore:" + key);
        if (labelString) record("draft-restore:" + fieldId(id, "/_N$string"));
        ImGui::EndPopup();
    }
    if (prefabNote) {
        ImGui::SameLine();
        if (ImGui::Button("浏览##prefab-note")) {
            const COMDLG_FILTERSPEC filter{L"预制文件 (*.prefab)", L"*.prefab"};
            const auto assets = u8path(groupProject_) / "assets";
            const auto owner = static_cast<HWND>(ImGui::GetMainViewport()->PlatformHandleRaw);
            const auto selected = editor::pickOpenFileDialog(owner, L"选择预制", assets / "Prefab", &filter, 1);
            if (!selected.empty()) {
                const auto relative = relativePrefabNotePath(selected, assets);
                if (lower(selected.extension().u8string()) != ".prefab") error = "请选择 .prefab 文件";
                else if (relative.empty()) error = "无法保存相对于 DX 工程 assets 的预制路径";
                else {
                    drafts_.erase(key);
                    queue(id, path, relative.generic_u8string());
                }
            }
        }
        record(key + ":browse");
    }
    if (fontPresets) {
        ImGui::SameLine();
        if (ImGui::Button("…##font-presets", ImVec2(presetButtonWidth, 0))) ImGui::OpenPopup("##font-presets-menu");
        record(key + ":presets");
        itemTooltip("选择字号，同时设置字号和行高", scale_);
        if (ImGui::BeginPopup("##font-presets-menu", ImGuiWindowFlags_NoSavedSettings)) {
            static const struct { int size; const char* caption; } presets[] = {
                {20, "20-辅助说明，三级按钮"},
                {24, "24-次级内容"},
                {26, "26-正文，二级按钮"},
                {30, "30-中小面板标题，一级按钮"},
                {38, "38-大型面板标题"},
            };
            const auto lineHeight = propertyValue(document_->doc.arr[id], propertyFor(document_->doc.arr[id], "lineHeight"));
            for (const auto& preset : presets) {
                if (ImGui::Selectable(preset.caption, v == preset.size && lineHeight == preset.size)) {
                    Action action{id, path, preset.size};
                    action.textFontPreset = true;
                    actions_.push_back(std::move(action));
                }
                const auto optionKey = key + ":preset:" + std::to_string(preset.size);
                record(optionKey);
                propertyLabels[optionKey] = preset.caption;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    ImGui::PopID();
}
void Inspector::drawSpriteFrameReference(int id, const std::string& path, const Property& p, const ordered_json& v) {
    const std::string key = fieldId(id, path);
    ensureCatalog();
    const auto fullDisplay = v.is_null() ? std::string() : displayPath(referenceName(v));
    const auto display = v.is_null() ? std::string() : spriteFileName(fullDisplay);
    propertyLabels[key + ":value"] = display;

    const float buttonWidth = ImGui::CalcTextSize("选择").x + 2 * ImGui::GetStyle().FramePadding.x;
    ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - buttonWidth - ImGui::GetStyle().ItemSpacing.x));
    std::string text = display;
    text.push_back('\0');
    pushEditableTextColor(true);
    ImGui::InputText("##sprite-frame-value", text.data(), text.size(), ImGuiInputTextFlags_ReadOnly);
    ImGui::PopStyleColor();
    record(key);
    ImGui::SameLine();
    if (ImGui::Button("选择")) {
        if (flush(*document_)) {
            const auto current = document_->value(id, path);
            const auto currentDisplay = current.is_null() ? std::string() : displayPath(referenceName(current));
            openReferencePicker(id, path, p, current, currentDisplay);
        }
    }
    record(key + ":choose");
}
void Inspector::openReferencePicker(int id, const std::string& path, const Property& p,
                                    const ordered_json& value, const std::string& display, bool luaArrayMember) {
    picker_.requested = true; picker_.open = true; picker_.id = id; picker_.path = path;
    picker_.property = p; picker_.value = value; picker_.pending = value;
    picker_.luaArrayMember = luaArrayMember;
    picker_.currentLabel = picker_.pendingLabel = displayPath(display);
    std::snprintf(picker_.currentText, sizeof(picker_.currentText), "%s", picker_.currentLabel.c_str());
    std::snprintf(picker_.pendingText, sizeof(picker_.pendingText), "%s", picker_.pendingLabel.c_str());
    picker_.atlasReady = false; picker_.atlasScrollSelection = false; picker_.previewMode = 0;
    picker_.previewAuto = true;
    setReferenceLog(display);
    resetPickerSearch();
    picker_.genericAsset = value.is_object() && value.contains("__uuid__");
    if (fontType(p.type)) {
        const auto& owner = document_->doc.arr[id];
        picker_.originalSample = fontSample(owner);
        const auto size = owner.value("_fontSize", ordered_json(32));
        picker_.sampleSize = size.is_number() ? std::clamp(size.get<float>(), 8.0f, 128.0f) : 32;
        picker_.sampleEdited = picker_.lightBackground = false;
        picker_.samplePreset = picker_.originalSample.empty() ? -1 : 0;
        const std::string sample = picker_.originalSample.empty() ? "中文字体 AaBb 0123456789" : picker_.originalSample;
        std::snprintf(picker_.sample, sizeof(picker_.sample), "%s", sample.c_str());
        picker_.fontFilter = 0; picker_.sampleSerial = 0;
        picker_.sampleScale = scale_;
    }
    startPreview(value, picker_.pendingLabel);
}
std::vector<int> Inspector::nodeReferenceCandidates(int id, const Property& p, int node, std::string& reason) const {
    if (p.readOnly) { reason = "该引用为只读，不能设置"; return {}; }
    if (!document_->validObject(id) || !document_->validObject(node) || !isNode(document_->doc.arr[node])) {
        reason = "节点或引用字段已失效"; return {};
    }
    if (p.type.empty() || p.type == "Object" || p.type == "cc.Node") {
        if (isDx_ && objectType(document_->doc.arr[id]) == "cc.Widget" && p.name == pr::dxwidget::target) {
            reason = widgetSizeTargetError(document_->doc.arr, id, node);
            if (!reason.empty()) return {};
        }
        if (objectType(document_->doc.arr[id]) == "cc.Widget" && p.name == "target") {
            reason = widgetPositionTargetError(document_->doc.arr, id, node, isDx_);
            if (!reason.empty()) return {};
        }
        if (isDx_) {
            const auto& objects = document_->doc.arr;
            const auto type = objectType(objects[id]);
            if (type == "cc.Button") reason = dxbutton::referenceError(objects, id, p.name, node);
            else if (type == "cc.Toggle" || (type == "cc.ButtonExt" &&
                dxbutton::component(objects, nodeOfComponent(objects, id), "cc.Toggle") >= 0))
                reason = dxtoggle::referenceError(objects, id, p.name, node);
            if (!reason.empty()) return {};
        }
        return {node};
    }
    std::vector<int> candidates;
    for (int component : compIds(document_->doc.arr, node)) {
        if (!document_->validObject(component) || !isComponent(document_->doc.arr[component])) continue;
        if (p.type == "cc.Component" || isAssignable(objectType(document_->doc.arr[component]), p.type)) {
            if (isDx_) {
                const auto error = dxScrollbarReferenceError(document_->doc.arr, id, p.name, component);
                if (!error.empty()) { reason = error; continue; }
            }
            candidates.push_back(component);
        }
    }
    if (candidates.empty() && reason.empty()) reason = "该节点没有匹配的组件：" + p.type;
    return candidates;
}
void Inspector::drawNodeReference(int id, const std::string& path, const Property& p,
                                  const ordered_json& value, const std::string& display, bool validReference,
                                  float availableWidth, bool luaArrayMember) {
    const auto key = fieldId(id, path);
    const float buttonWidth = ImGui::CalcTextSize("选择").x + 2 * ImGui::GetStyle().FramePadding.x;
    const float width = availableWidth > 0 ? availableWidth : ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(std::max(1.0f, width - buttonWidth - ImGui::GetStyle().ItemSpacing.x));
    std::string text = display;
    const int referenced = refId(value);
    bool editBoxComponent = false;
    int targetNode = -1;
    const auto& objects = document_->doc.arr;
    if (validReference && document_->validObject(referenced)) {
        const auto& target = objects[referenced];
        if (isNode(target)) {
            targetNode = referenced;
            text = target.value("_name", "");
        } else if (isComponent(target)) {
            targetNode = nodeOfComponent(objects, referenced);
            if (isDx_ && (p.name == "background" || p.name == "textLabel" || p.name == "placeholderLabel") &&
                objectType(objects[id]) == "cc.EditBox" && document_->validObject(targetNode) && isNode(objects[targetNode])) {
                auto type = objectType(target);
                if (type.rfind("cc.", 0) == 0) type.erase(0, 3);
                text = objects[targetNode].value("_name", "") + "<" + type + ">";
                editBoxComponent = true;
            }
        }
    }
    propertyLabels[key + ":value"] = text;
    text.push_back('\0');
    pushEditableTextColor(p.readOnly);
    if (restoreReferenceFocus_ && referenceFocusKey_ == key) {
        ImGui::SetKeyboardFocusHere();
        restoreReferenceFocus_ = false;
    }
    ImGui::InputText("##node-reference-value", text.data(), text.size(), ImGuiInputTextFlags_ReadOnly);
    ImGui::PopStyleColor();
    record(key);
    if (editBoxComponent && ImGui::CalcTextSize(text.c_str()).x >
        ImGui::GetItemRectSize().x - 2 * ImGui::GetStyle().FramePadding.x)
        itemTooltip(text.c_str(), scale_);
    const bool canReveal = revealNodeReference && document_->validObject(targetNode) && isNode(objects[targetNode]);
    const auto& io = ImGui::GetIO();
    const ImGuiID referenceItem = ImGui::GetItemID();
    if (ImGui::IsItemClicked()) {
        referenceClick_ = {};
        if (canReveal && !io.KeyCtrl && !io.KeyShift && ImGui::GetMouseClickedCount(0) == 1)
            referenceClick_ = {referenceItem, document_, targetNode, document_->objectToken(targetNode), io.MouseClickedTime[0]};
    }
    if (referenceClick_.item == referenceItem && ImGui::IsMouseReleased(0)) {
        const auto click = referenceClick_;
        referenceClick_ = {};
        // InputText 的拖动选文和节点拖放都不应被解释为定位点击。
        const bool textSelected = GImGui->InputTextState.ID == referenceItem && GImGui->InputTextState.HasSelection();
        if (canReveal && ImGui::IsItemActive() && ImGui::IsItemHovered() && !textSelected && !ImGui::GetDragDropPayload() &&
            !io.KeyCtrl && !io.KeyShift && io.MouseDragMaxDistanceSqr[0] < io.MouseDragThreshold * io.MouseDragThreshold &&
            click.pressedAt == io.MouseClickedTime[0] && click.document == document_ &&
            click.node == targetNode && click.token == document_->objectToken(targetNode)) {
            referenceFocusKey_ = key;
            revealNodeReference(*document_, targetNode, click.token);
        }
    }
    if (ImGui::BeginDragDropTarget()) {
        const auto* payload = ImGui::GetDragDropPayload();
        if (payload && payload->IsDataType(kNodeDragType) && payload->DataSize == sizeof(NodeDragPayload)) {
            const auto source = *static_cast<const NodeDragPayload*>(payload->Data);
            std::string reason;
            std::vector<int> candidates;
            if (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled) reason = "当前不能修改引用";
            else if (!nodeDragValid || !nodeDragValid(source) || source.document != document_)
                reason = "拖动节点不属于当前文档，或已失效";
            else candidates = nodeReferenceCandidates(id, p, source.node, reason);
            if (candidates.empty()) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
                ImGui::SetTooltip("%s", reason.c_str());
                if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) error = reason;
            } else if (const auto* accepted = ImGui::AcceptDragDropPayload(kNodeDragType, ImGuiDragDropFlags_AcceptBeforeDelivery)) {
                if (accepted->IsDelivery()) {
                    if (commitAll(*document_)) {
                        error.clear();
                        if (candidates.size() == 1) queue(id, path, mkRef(candidates.front()), luaArrayMember);
                        else {
                            referenceDropChoice_ = ReferenceDropChoice{};
                            auto& choice = referenceDropChoice_;
                            choice.source = source; choice.owner = id; choice.ownerToken = document_->objectToken(id);
                            choice.path = path; choice.property = p; choice.requested = true;
                            choice.luaArrayMember = luaArrayMember;
                            for (int candidate : candidates) choice.candidates.emplace_back(candidate, document_->objectToken(candidate));
                        }
                    }
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(p.readOnly);
    if (ImGui::Button("选择")) openReferencePicker(id, path, p, value, display, luaArrayMember);
    record(key + ":choose");
    ImGui::EndDisabled();
}
void Inspector::drawReferenceDropChoice() {
    auto& choice = referenceDropChoice_;
    if (choice.requested) { ImGui::OpenPopup("选择匹配组件"); choice.requested = false; }
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(540 * scale_, viewport->WorkSize.x - 24 * scale_), 0), ImGuiCond_Appearing);
    bool open = true;
    ui::centerNextModal("选择匹配组件");
    if (!ImGui::BeginPopupModal("选择匹配组件", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        if (choice.owner >= 0) choice = ReferenceDropChoice{};
        return;
    }
    ui::updateModalCenterState("选择匹配组件");
    bool valid = choice.source.document == document_ && nodeDragValid && nodeDragValid(choice.source) &&
        document_->validObject(choice.owner) && document_->objectToken(choice.owner) == choice.ownerToken;
    std::string reason;
    const auto currentCandidates = valid ? nodeReferenceCandidates(choice.owner, choice.property, choice.source.node, reason) : std::vector<int>{};
    for (const auto& candidate : choice.candidates)
        valid = valid && document_->objectToken(candidate.first) == candidate.second &&
            std::find(currentCandidates.begin(), currentCandidates.end(), candidate.first) != currentCandidates.end();
    if (!valid) {
        error = "引用字段或拖入节点已失效";
        choice = ReferenceDropChoice{}; ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return;
    }
    ImGui::TextUnformatted("该节点包含多个匹配组件，请选择：");
    bool confirm = false;
    for (const auto& candidate : choice.candidates) {
        const auto caption = referenceName(mkRef(candidate.first)) + "  (#" + std::to_string(candidate.first) + ")";
        ImGui::PushID(candidate.first);
        if (ImGui::Selectable(caption.c_str(), choice.pending == candidate.first,
            ImGuiSelectableFlags_NoAutoClosePopups | ImGuiSelectableFlags_AllowDoubleClick)) {
            choice.pending = candidate.first;
            confirm = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        }
        record("reference-drop-component:" + std::to_string(candidate.first));
        ImGui::PopID();
    }
    ImGui::Separator();
    const ui::DialogButton buttons[] = {
        {"确定", "reference-drop-confirm", ui::kPrimaryButton, choice.pending >= 0},
        {"取消", "reference-drop-cancel"},
    };
    const int clicked = ui::dialogButtons([&](const char* key) { record(key); }, buttons, {0, ui::DialogEnterPolicy::RespectInput, 1});
    confirm = confirm || clicked == 0;
    const bool cancel = clicked == 1;
    if (cancel || confirm) {
        if (confirm && !cancel) queue(choice.owner, choice.path, mkRef(choice.pending), choice.luaArrayMember);
        choice = ReferenceDropChoice{}; ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
void Inspector::drawLuaBindingHeaders(int id, const std::string& path, size_t count,
                                      const char* nameCaption, const char* valueCaption, bool group) {
    const float indent = luaTableMemberList(objectType(document_->doc.arr[id]), path) ? ImGui::GetStyle().IndentSpacing : 0;
    ImGui::TableNextRow();
    if (luaTableMemberList(objectType(document_->doc.arr[id]), path)) {
        ImGui::TableSetColumnIndex(0);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent + luaVariableNameOffset(count, scale_));
        const auto caption = inspectorLabel("Node", language_);
        ImGui::TablePushBackgroundChannel();
        ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(caption.c_str());
        const auto key = fieldId(id, path) + ":node-header";
        record(key); propertyLabels[key] = caption;
        ImGui::TablePopBackgroundChannel();
        return;
    }
    for (int column = 0; column < (valueCaption ? 2 : 1); ++column) {
        ImGui::TableSetColumnIndex(column);
        if (column == 0) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent + luaVariableNameOffset(count, scale_) +
            (group ? ImGui::GetTreeNodeToLabelSpacing() : 0));
        const auto caption = inspectorLabel(column == 0 ? nameCaption : valueCaption, language_);
        ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(caption.c_str());
        const auto key = fieldId(id, path) + (column == 0 ? ":name-header" :
            (std::string(valueCaption) == "Node" ? ":node-header" : ":value-header"));
        record(key); propertyLabels[key] = caption;
    }
}
void Inspector::drawArrayFooter(int id, const std::string& path, const Property& p, size_t count, int depth) {
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    const float indent = propertyRowIndent(objectType(document_->doc.arr[id]), path, depth, scale_);
    if (indent) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3 * scale_, ImGui::GetStyle().ItemSpacing.y));
    ImGui::BeginDisabled(p.readOnly);
    ImGui::AlignTextToFramePadding();
    if (ImGui::SmallButton("+")) actions_.push_back({id, path, nullptr, true, -1, p.type});
    itemTooltip("添加数组元素", scale_);
    record(fieldId(id, path) + ":add");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%d", int(count));
    record(fieldId(id, path) + ":count");
    propertyLabels[fieldId(id, path) + ":count"] = std::to_string(count);
    ImGui::EndDisabled(); ImGui::PopStyleVar();
}
void Inspector::drawLuaBindingRow(int id, const std::string& path, const Property& p,
                                   int bindingId, int index, const std::string& arrayPath) {
    const auto& binding = document_->doc.arr[bindingId];
    const auto type = objectType(binding);
    const bool group = type == "cc.LuaVariableTable";
    const bool constant = type == "cc.LuaConstVariable";
    const bool member = luaTableMemberList(objectType(document_->doc.arr[id]), arrayPath);
    const auto count = document_->doc.arr[id].at(ordered_json::json_pointer(arrayPath)).size();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3 * scale_, ImGui::GetStyle().ItemSpacing.y));
    ImGui::BeginDisabled(p.readOnly);
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    if (member)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetStyle().IndentSpacing);
    const float nameX = ImGui::GetCursorPosX() + luaVariableNameOffset(count, scale_) +
        (group ? ImGui::GetTreeNodeToLabelSpacing() : 0);
    ImGui::AlignTextToFramePadding();
    if (ImGui::SmallButton("-")) actions_.push_back({id, arrayPath, nullptr, true, index, p.type});
    itemTooltip("删除数组元素", scale_);
    record(fieldId(id, path) + ":remove");
    ImGui::SameLine(); ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(p.label.c_str());
    record(fieldId(id, path) + ":label");
    propertyLabels[fieldId(id, path) + ":label"] = p.label;
    bool open = false;
    if (group) {
        ImGui::SameLine();
        const auto groupKey = "lua-binding-group:" + std::to_string(document_->objectToken(bindingId));
        ImGui::SetNextItemStorageID(ImHashStr(groupKey.c_str(), 0, ImHashData(&document_, sizeof(document_))));
        ImGui::SetNextItemOpen(true, ImGuiCond_Once);
        // Only the arrow toggles the group; the adjacent name input owns its entire hit area.
        open = ImGui::TreeNodeEx("##binding-group", ImGuiTreeNodeFlags_NoTreePushOnOpen |
            ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_FramePadding, "");
        record(fieldId(id, path) + ":expand");
    }
    if (!member) {
        const auto nameProperty = propertyFor(binding, group ? "tableName" : "name");
        const auto namePath = "/" + token(storageKey(binding, nameProperty));
        ImGui::SameLine(); ImGui::SetCursorPosX(nameX);
        ImGui::BeginDisabled(nameProperty.readOnly);
        drawScalar(bindingId, namePath, nameProperty, propertyValue(binding, nameProperty));
        ImGui::EndDisabled();
        ImGui::TableSetColumnIndex(1);
    }
    if (group) {
        const auto membersProperty = propertyFor(binding, "luaVariableTable");
        const auto membersPath = "/" + token(storageKey(binding, membersProperty));
        const auto members = propertyValue(binding, membersProperty);
        ImGui::BeginDisabled(membersProperty.readOnly);
        if (open && members.is_array()) {
            drawLuaBindingHeaders(bindingId, membersPath, members.size(), nullptr, "Node");
            for (size_t i = 0; i < members.size(); ++i) {
                Property element = membersProperty; element.array = false;
                element.label = "[" + std::to_string(i) + "]"; element.tooltip.clear();
                drawValue(bindingId, membersPath + "/" + std::to_string(i), element, members[i], 1, int(i), membersPath);
            }
        }
        if (open) drawArrayFooter(bindingId, membersPath, membersProperty, members.is_array() ? members.size() : 0);
        ImGui::EndDisabled();
    } else if (constant) {
        const auto valueProperty = propertyFor(binding, "value");
        ImGui::BeginDisabled(valueProperty.readOnly);
        drawScalar(bindingId, "/" + token(storageKey(binding, valueProperty)), valueProperty, propertyValue(binding, valueProperty));
        ImGui::EndDisabled();
    } else {
        const auto nodeProperty = propertyFor(binding, "node");
        const auto nodePath = "/" + token(storageKey(binding, nodeProperty));
        const auto nodeValue = propertyValue(binding, nodeProperty);
        float availableWidth = 0;
        if (member) {
            ImGui::SameLine(); ImGui::SetCursorPosX(nameX);
            const auto* table = ImGui::GetCurrentTable();
            availableWidth = table->Columns[table->RightMostEnabledColumn].WorkMaxX - ImGui::GetCursorScreenPos().x;
            ImGui::TablePushBackgroundChannel();
        }
        ImGui::PushID(fieldId(bindingId, nodePath).c_str());
        drawNodeReference(bindingId, nodePath, nodeProperty, nodeValue, displayPath(referenceName(nodeValue)),
            true, availableWidth, member);
        ImGui::PopID();
        if (member) ImGui::TablePopBackgroundChannel();
    }
    ImGui::EndDisabled(); ImGui::PopStyleVar();
}
void Inspector::drawTextColorPresets(int id, const std::string& path, const ordered_json& value) {
    const auto& node = document_->doc.arr[id];
    if (objectType(node) != "cc.Node" || propertyFor(node, path.substr(1)).name != "color") return;
    const auto refs = node.value("_components", ordered_json::array());
    if (!refs.is_array() || !std::any_of(refs.begin(), refs.end(), [&](const ordered_json& ref) {
        const int component = refId(ref);
        return document_->validObject(component) && textComponentType(objectType(document_->doc.arr[component]));
    })) return;

    const auto key = fieldId(id, path);
    const float frame = ImGui::GetFrameHeight();
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - frame));
    if (ImGui::Button("…##color-presets", ImVec2(frame, 0))) ImGui::OpenPopup("##color-presets-menu");
    record(key + ":presets");
    itemTooltip("选择文字颜色预设", scale_);
    const auto maximum = ImGui::GetWindowViewport()->WorkSize;
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0),
        ImVec2(std::max(frame, maximum.x - 16 * scale_), std::max(frame, maximum.y - 16 * scale_)));
    if (!ImGui::BeginPopup("##color-presets-menu", ImGuiWindowFlags_NoSavedSettings)) return;
    static const struct { const char* name; unsigned rgb; int alpha; } presets[] = {
        {"大标题、醒目文本", 0xFFFFFF, 255},
        {"小标题、次级醒目文本、次级描述文本", 0xD7F6FF, 255},
        {"描述文本", 0xAED6E0, 255},
        {"置灰态", 0xD7F6FF, 153},
        {"完成、增益、正向颜色", 0x95FF95, 255},
        {"失败、减益、负面颜色", 0xFF8288, 255},
        {"提醒、数值、标题、地点颜色", 0xFFEA88, 255},
        {"条件、NPC颜色", 0x76FEFF, 255},
        {"用于亮底的深色字体", 0x245460, 255},
        {"品质灰色", 0xB6D4DC, 255},
        {"品质绿色", 0x82FF82, 255},
        {"品质蓝色", 0x73D6FF, 255},
        {"品质紫色", 0xFFB0F3, 255},
        {"品质橙色", 0xFFCF65, 255},
    };
    for (size_t i = 0; i < std::size(presets); ++i) {
        const auto& preset = presets[i];
        const int r = (preset.rgb >> 16) & 255, g = (preset.rgb >> 8) & 255, b = preset.rgb & 255;
        char hex[16]; std::snprintf(hex, sizeof(hex), "  #%06X", preset.rgb);
        const std::string caption = std::string(preset.name) + hex + (preset.alpha == 255 ? "" : "  A153");
        const float swatch = ImGui::GetFontSize(), gap = ImGui::GetStyle().ItemInnerSpacing.x;
        const auto pos = ImGui::GetCursorScreenPos();
        const bool selected = value.value("r", 255) == r && value.value("g", 255) == g &&
            value.value("b", 255) == b && value.value("a", 255) == preset.alpha;
        const auto optionKey = key + ":preset:" + std::to_string(i);
        if (ImGui::Selectable(("##preset-" + std::to_string(i)).c_str(), selected, ImGuiSelectableFlags_SpanAvailWidth,
                              ImVec2(swatch + gap + ImGui::CalcTextSize(caption.c_str()).x, frame))) {
            auto next = value;
            next["r"] = r; next["g"] = g; next["b"] = b; next["a"] = preset.alpha;
            queue(id, path, next);
        }
        record(optionKey); propertyLabels[optionKey] = caption;
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 a(pos.x, pos.y + (frame - swatch) * .5f), z(a.x + swatch, a.y + swatch);
        ImGui::RenderColorRectWithAlphaCheckerboard(draw, a, z, IM_COL32(r, g, b, preset.alpha), swatch * .5f, ImVec2(0, 0));
        draw->AddRect(a, z, ImGui::GetColorU32(ImGuiCol_Border));
        draw->AddText(ImVec2(z.x + gap, a.y), ImGui::GetColorU32(ImGuiCol_Text), caption.c_str());
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
void Inspector::drawValue(int id, const std::string& path, const Property& p, const ordered_json& v, int depth,
                          int removeIndex, const std::string& arrayPath, const std::string& controlKey) {
    if (depth > 16) return;
    const auto ownerType = objectType(document_->doc.arr[id]);
    const bool labelString = isLabelString(ownerType, p);
    const std::string key = controlKey.empty() ? fieldId(id, labelString ? "/_string" : path) : controlKey;
    ImGui::PushID(key.c_str());
    const int ref = refId(v);
    const auto bindingType = document_->validObject(ref) ? objectType(document_->doc.arr[ref]) : "";
    if (removeIndex >= 0 && ((luaVariableList(ownerType, arrayPath) && bindingType == "cc.LuaVariable") ||
        (ownerType == "cc.LuaBind" && ((arrayPath == "/variablesTable" && bindingType == "cc.LuaVariableTable") ||
                                     (arrayPath == "/constVariables" && bindingType == "cc.LuaConstVariable"))))) {
        drawLuaBindingRow(id, path, p, ref, removeIndex, arrayPath);
        ImGui::PopID(); return;
    }
    const bool fallbackTips = objectType(document_->doc.arr[id]) != "cc.Widget";
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    const float indent = propertyRowIndent(ownerType, arrayPath, depth, scale_);
    if (indent) ImGui::Indent(indent);
    if (removeIndex >= 0) {
        ImGui::BeginDisabled(p.readOnly);
        if (ImGui::SmallButton("-")) actions_.push_back({id, arrayPath, nullptr, true, removeIndex, p.type});
        if (fallbackTips && ImGui::IsItemHovered()) ImGui::SetTooltip("删除数组元素");
        record(fieldId(id, path) + ":remove");
        ImGui::EndDisabled(); ImGui::SameLine();
    }
    const auto originalLabel = p.label.empty() ? p.name : p.label;
    const auto label = inspectorLabel(originalLabel, language_);
    const auto type = objectType(v);
    const bool inlineReference = ref >= 0 && document_->validObject(ref) && isValueObjectType(objectType(document_->doc.arr[ref]));
    const bool vector = type == "cc.Vec2" || type == "cc.Vec3" || type == "cc.Vec4" || type == "cc.Size";
    const bool color = type == "cc.Color";
    const bool reference = !inlineReference && (ref >= 0 || (v.is_object() && v.contains("__uuid__")) ||
        (!p.array && v.is_null() && p.type != "String" && p.type != "Number" && p.type != "Boolean"));
    const bool nodeReference = reference && !isAssetType(p.type) && !(v.is_object() && v.contains("__uuid__"));
    const bool isArray = v.is_array() || (p.array && v.is_null());
    const bool expandable = inlineReference || isArray ||
        (v.is_object() && !vector && !color && !reference);
    const bool animationComponent = ownerType == "cc.Animation" || (!isDx_ && ownerType == "cc.SkeletonAnimation");
    const bool animationClipRow = animationComponent && animation_.clips != nullptr &&
        (path.rfind("/_clips/", 0) == 0 || (isDx_ && path == "/_defaultClip")) && reference;
    bool open = false;
    if (expandable) {
        if (isArray) ImGui::SetNextItemOpen(true, ImGuiCond_Once);
        const auto pos = ImGui::GetCursorScreenPos();
        open = ImGui::TreeNodeEx("##expand", ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_NoTreePushOnOpen, "");
        record(fieldId(id, path) + ":expand");
        ImGui::SetCursorScreenPos(ImVec2(pos.x + ImGui::GetTreeNodeToLabelSpacing(), pos.y));
        ImGui::TextWrapped("%s", label.c_str());
    } else ImGui::TextWrapped("%s", label.c_str());
    const auto labelKey = key + ":label";
    record(labelKey);
    propertyLabels[labelKey] = label;
    if (labelString) {
        for (const auto& alias : {path, std::string("/_N$string")}) {
            const auto aliasKey = fieldId(id, alias) + ":label";
            if (aliasKey == labelKey) continue;
            record(aliasKey);
            propertyLabels[aliasKey] = label;
        }
    }
    itemTooltip(p.tooltip.empty() ? (fallbackTips ? originalLabel : "") : p.tooltip, scale_);
    if (indent) ImGui::Unindent(indent);
    ImGui::TableSetColumnIndex(1);
    const bool spriteFrameReference = reference && p.type == "cc.SpriteFrame";
    ImGui::BeginDisabled(p.readOnly && !nodeReference && !spriteFrameReference);
    if (isDx_ && dxFontSchemeProperty(document_->doc.arr, id, p.name)) {
        drawDxFontSchemeInput(id, path, p, v);
    } else if (isDx_ && ownerType == "cc.LabelExt" && p.name == "fontSchemeColorName") {
        drawDxNamedColorInput(id, path, v);
    } else if (isDx_ && ownerType == dxcomponent::loadPrefab && p.name == "prefabPath") {
        drawScalar(id, path, p, v.is_string() ? v : ordered_json(""), "##value", controlKey);
    } else if (spriteFrameReference) {
        drawSpriteFrameReference(id, path, p, v);
    } else if (nodeReference) {
        const auto display = isDx_ && ownerType == dxcomponent::buttonDrag && p.name == "dragTarget" && v.is_null()
            ? "默认拖动界面根" : displayPath(referenceName(v));
        drawNodeReference(id, path, p, v, display);
    } else if (reference) {
        const std::string animationRef = v.is_object() ? v.value("__uuid__", "") : std::string();
        const AnimationClipRow* animationRow = nullptr;
        if (animationClipRow && animation_.clips != nullptr) {
            for (const auto& row : *animation_.clips) {
                if (row.ref == animationRef) { animationRow = &row; break; }
            }
        }
        const std::string display = animationRow != nullptr && animationRow->available &&
            !animationRow->name.empty() ? animationRow->name : referenceName(v);
        const bool hasAnimationButton = animationRow != nullptr;
        const char* animationButtonText =
            hasAnimationButton && animation_.playing && animation_.activeRef == animationRef ? "停止" : "播放";
        const float animationButtonWidth = hasAnimationButton
            ? ImGui::CalcTextSize(animationButtonText).x + ImGui::GetStyle().FramePadding.x * 2.0f
            : 0.0f;
        const float referenceWidth = hasAnimationButton
            ? std::max(1.0f, ImGui::GetContentRegionAvail().x - animationButtonWidth -
                ImGui::GetStyle().ItemSpacing.x)
            : -1.0f;
        pushEditableTextColor(p.readOnly);
        const bool pressed = ImGui::Button((display + "###reference").c_str(), ImVec2(referenceWidth, 0));
        ImGui::PopStyleColor();
        if (pressed) {
            openReferencePicker(id, path, p, v, display);
        }
        if (fallbackTips && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", display.c_str());
        record(fieldId(id, path));
        propertyLabels[fieldId(id, path) + ":value"] = display;
        if (hasAnimationButton) {
            ImGui::SameLine();
            const bool canPlay = animationRow->available &&
                (animation_.playClip || animation_.stopClip);
            ImGui::BeginDisabled(!canPlay);
            const std::string buttonId = std::string(animationButtonText) + "###animation-clip-play";
            const bool animationPressed = ImGui::Button(buttonId.c_str(), ImVec2(animationButtonWidth, 0));
            if (animationPressed) {
                const bool active = animation_.playing && animation_.activeRef == animationRef;
                if (active) {
                    if (animation_.stopClip) animation_.stopClip(animationRef);
                } else if (animation_.playClip) {
                    animation_.playClip(animationRef);
                }
            }
            record(fieldId(id, path) + ":animation-clip-play");
            ImGui::EndDisabled();
        }
    } else if (vector) {
        std::vector<std::string> axes = type == "cc.Size" ? std::vector<std::string>{"width", "height"} : std::vector<std::string>{"x", "y"};
        if (v.contains("z") && !(objectType(document_->doc.arr[id]) == "cc.Node" && !document_->doc.arr[id].value("_is3DNode", false))) axes.push_back("z");
        if (v.contains("w")) axes.push_back("w");
        if (path == "/@rotation" && !document_->doc.arr[id].value("_is3DNode", false)) axes = {"z"};
        const float avail = ImGui::GetContentRegionAvail().x;
        const float width = (avail - ImGui::GetStyle().ItemSpacing.x * (axes.size() - 1)) / axes.size();
        for (size_t i = 0; i < axes.size(); ++i) {
            if (i) ImGui::SameLine();
            ImGui::BeginGroup();
            ImGui::PushItemWidth(width);
            // A narrow child column keeps each axis input from taking the entire table cell.
            ImGui::BeginChild(axes[i].c_str(), ImVec2(width, ImGui::GetFrameHeight()), ImGuiChildFlags_None,
                             ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(type == "cc.Size" ? (i == 0 ? "W" : "H") : (axes[i] == "x" ? "X" : axes[i] == "y" ? "Y" : "Z"));
            ImGui::SameLine(0, 3 * scale_);
            Property axis; axis.label = axes[i]; axis.type = "cc.Float";
            axis.wheelStep = p.wheelStep; axis.min = p.min; axis.max = p.max;
            drawScalar(id, path + "/" + axes[i], axis, v.value(axes[i], ordered_json(0)));
            if (fallbackTips && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", axes[i].c_str());
            ImGui::EndChild(); ImGui::PopItemWidth(); ImGui::EndGroup();
        }
    } else if (color) {
        float c[4]; const char* keys[] = {"r", "g", "b", "a"};
        for (int i = 0; i < 4; ++i) c[i] = v.value(keys[i], 255) / 255.0f;
        if (ImGui::ColorEdit4("##color", c, ImGuiColorEditFlags_Uint8 | ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaPreview)) {
            auto next = v;
            for (int i = 0; i < 4; ++i) next[keys[i]] = int(std::round(std::clamp(c[i], 0.0f, 1.0f) * 255));
            queue(id, path, next);
        }
        record(fieldId(id, path));
        drawTextColorPresets(id, path, v);
    } else if (inlineReference) {
        const auto& o = document_->doc.arr[ref];
        ImGui::TextDisabled("%s", o.value("name", o.value("tableName", objectType(o))).c_str());
    } else if (expandable) {
        if (!isArray) ImGui::TextDisabled("%s", type.c_str());
    } else if (objectType(document_->doc.arr[id]) == "cc.SFX" && path == "/pssPath") {
        const float buttonWidth = ImGui::CalcTextSize("选择").x + 2 * ImGui::GetStyle().FramePadding.x;
        const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x - buttonWidth - ImGui::GetStyle().ItemSpacing.x);
        ImGui::BeginChild("##pss-input", ImVec2(width,ImGui::GetFrameHeight()), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
        drawScalar(id,path,p,v);
        ImGui::EndChild(); ImGui::SameLine();
        if (ImGui::Button("选择")) {
            auto draft = drafts_.find(fieldId(id,path));
            if (draft != drafts_.end() && draft->second.touched) commitDraft(draft->second);
            // Commit pending typed text before capturing the current value.
            flush(*document_);
            pssDocument_ = document_; pssComponent_ = id; pssNode_ = nodeOfComponent(document_->doc.arr,id);
            pssToken_ = document_->objectToken(id);
            pssRoot_ = sfx_.clientRoot;
            if (sfx_.pickerOpened) sfx_.pickerOpened();
            auto current = document_->value(id,path);
            pssPicker_.open(sfx_.clientRoot,current.is_string()?current.get<std::string>():"",
                sfx_.workspace,pssNode_,sfx_.service,isDx_);
        }
        record(fieldId(id,path)+":choose");
    } else drawScalar(id, path, p, v, "##value", controlKey);
    ImGui::EndDisabled();
    if (open) {
        ImGui::BeginDisabled(p.readOnly);
        if (inlineReference) drawProperties(ref, depth + 1);
        else if (v.is_array()) {
            if (luaVariableList(ownerType, path)) drawLuaBindingHeaders(id, path, v.size(), "Name", "Node");
            else if (ownerType == "cc.LuaBind" && path == "/constVariables")
                drawLuaBindingHeaders(id, path, v.size(), "Name", "Value");
            else if (ownerType == "cc.LuaBind" && path == "/variablesTable")
                drawLuaBindingHeaders(id, path, v.size(), "Table Name", nullptr, true);
            for (size_t i = 0; i < v.size(); ++i) {
                Property element = p; element.array = false; element.label = "[" + std::to_string(i) + "]";
                element.tooltip.clear();
                if (p.type.empty()) element.integer = v[i].is_number_integer();
                drawValue(id, path + "/" + std::to_string(i), element, v[i], depth + 1, int(i), path);
            }
        } else if (v.is_object()) {
            for (auto it = v.begin(); it != v.end(); ++it) {
                if (it.key() == "__type__" || it.key() == "_componentId") continue;
                Property sub; sub.label = sub.name = it.key(); sub.readOnly = p.readOnly;
                sub.tooltip = propertyFor(v, it.key()).tooltip;
                sub.integer = it.value().is_number_integer();
                if (it.key() == "target") sub.type = "cc.Node";
                if (type == "cc.ClickEvent" && it.key() == "component") {
                    sub.enums = ordered_json::object();
                    const int target = refId(v.value("target", ordered_json()));
                    if (document_->validObject(target)) for (int comp : compIds(document_->doc.arr, target)) {
                        const auto name = objectType(document_->doc.arr[comp]); sub.enums[name] = name;
                    }
                    if (it.value().is_string() && !it.value().get<std::string>().empty())
                        sub.enums[it.value().get<std::string>()] = it.value();
                }
                drawValue(id, path + "/" + token(it.key()), sub, it.value(), depth + 1);
            }
        }
        if (isArray) drawArrayFooter(id, path, p, v.size(), depth + 1);
        ImGui::EndDisabled();
    }
    ImGui::PopID();
}
void Inspector::drawWidgetOffset(int id, const std::string& name, float width) {
    const auto& o = document_->doc.arr[id];
    const auto property = propertyFor(o, name);
    std::string cap = name;
    cap[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(cap[0])));
    const auto unitValue = propertyValue(o, propertyFor(o, "isAbsolute" + cap));
    const auto value = propertyValue(o, property);
    const auto path = "/" + token(storageKey(o, property));
    const auto key = fieldId(id, path);
    if (!unitValue.is_boolean() || !value.is_number()) {
        ImGui::TextDisabled("无效边距数据"); record(key); return;
    }
    const bool absolute = unitValue.get<bool>();
    auto& d = drafts_[key];
    if (d.id < 0 || (!d.touched && (d.original != value || d.originalAbsolute != absolute))) {
        d.id = id; d.path = path; d.widgetOffset = name; d.original = value; d.originalAbsolute = absolute;
        d.storedOriginal = document_->value(id, path); d.conflicted = d.externalConflict = false;
        d.error.clear();
        char buffer[384];
        const double raw = value.is_number() ? value.get<double>() : 0;
        std::snprintf(buffer, sizeof(buffer), "%.2f%s", absolute ? raw : raw * 100.0, absolute ? "px" : "%");
        d.buffer = buffer; d.buffer.resize(d.buffer.size() + 64, '\0');
    }
    ImGui::PushID(key.c_str());
    ImGui::SetNextItemWidth(width);
    const bool hadError = !d.error.empty();
    if (hadError) ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.32f, 0.12f, 0.12f, 1));
    pushEditableTextColor(property.readOnly);
    const bool submit = ImGui::InputText("##offset", d.buffer.data(), d.buffer.size(),
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackResize, resizeBuffer, &d.buffer);
    ImGui::PopStyleColor();
    record(key);
    if (ImGui::IsItemEdited()) { d.touched = true; d.error.clear(); }
    adjustWithWheel(d, property);
    if (submit || ImGui::IsItemDeactivatedAfterEdit()) {
        if (!commitDraft(d)) error = d.error;
        else error.clear();
    }
    if (d.conflicted && ImGui::BeginPopupContextItem("##offset_conflict")) {
        if (ImGui::MenuItem("恢复当前值")) { d.id = -1; d.touched = false; d.conflicted = d.externalConflict = false; error.clear(); }
        record("draft-restore:" + key);
        ImGui::EndPopup();
    }
    if (hadError) ImGui::PopStyleColor();
    itemTooltip(property.tooltip, scale_);
    ImGui::PopID();
}

void Inspector::drawSfx(int id) {
    // cc.SFX：上方为独立后端的播放/时间控制，下方仍可编辑常规字段。
    const int owner = nodeOfComponent(document_->doc.arr, id);
    const bool active = sfx_.selectedIsSfx && sfx_.nodeId >= 0 && owner == sfx_.nodeId;
    std::string previewTip = sfx_.status;
    if (!active) previewTip = "选中该特效节点后可播放/拖动时间";
    else if (!sfx_.rootReady) previewTip = "未推导到特效数据根（该 prefab 不在带 client 的工程里？）";
    if (sfx_.warnings != nullptr) {
        for (const std::string& warning : *sfx_.warnings) {
            if (!previewTip.empty()) previewTip += "\n";
            previewTip += warning;
        }
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("特效预览");
    record(std::to_string(id) + ":sfx-panel");
    itemTooltip(previewTip, scale_);
    const auto& path = pr::member(document_->doc.arr[id], "pssPath");
    const bool hasResource = path.is_string() && !path.get_ref<const std::string&>().empty();
    const bool available = active && sfx_.rootReady && hasResource;
    const bool controllable = available && sfx_.prepared && !sfx_.failed;
    ImGui::SameLine();
    ImGui::BeginDisabled(!controllable);
    {
        if (ImGui::Button("播放")) {
            *sfx_.playing = true;
            *sfx_.time = 0.0f;
            if (sfx_.requested) *sfx_.requested = true;
            if (sfx_.retry) *sfx_.retry = true;
            if (sfx_.invalidated != nullptr) *sfx_.invalidated = true;
        }
        record(std::to_string(id) + ":sfx-play");
        if (controllable && *sfx_.playing) itemTooltip("点击从头重播", scale_);
    }
    ImGui::EndDisabled();
    if (controllable) {
        const float dur = std::max(0.1f, sfx_.duration);
        if (*sfx_.time > dur) *sfx_.time = dur;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        float t = *sfx_.time;
        const bool changed = ImGui::SliderFloat("##sfx-time", &t, 0.0f, dur, "t=%.2fs");
        if (changed || ImGui::IsItemActivated()) {
            *sfx_.time = t;
            *sfx_.playing = false;   // 点击/拖动暂停；归零停止并清除画面。
            if (sfx_.requested) *sfx_.requested = t > 0.0f;
            if (sfx_.invalidated != nullptr) *sfx_.invalidated = true;
        }
        record(std::to_string(id) + ":sfx-time");
        itemTooltip("点击或拖动暂停，拖至起点停止", scale_);
    } else if (available && sfx_.failed) {
        ImGui::SameLine();
        ImGui::TextDisabled("资源加载失败");
        itemTooltip(previewTip, scale_);
        ImGui::SameLine();
        if (ImGui::SmallButton("重试")) sfx_.retryPreparation();
        record(std::to_string(id) + ":sfx-retry");
    } else if (available) {
        ImGui::SameLine();
        ImGui::TextDisabled("资源加载中……");
        record(std::to_string(id) + ":sfx-loading");
    } else if (active && !hasResource) {
        ImGui::SameLine();
        ImGui::TextDisabled("请选择特效资源");
    }
    ImGui::Separator();
    if (ImGui::BeginTable("##fields", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 0.43f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        drawProperties(id);
        ImGui::EndTable();
    }
}

void Inspector::drawAnimation(int id) {
    if (ImGui::BeginTable("##fields", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 0.43f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        drawProperties(id);
        ImGui::EndTable();
    }
}

namespace {
void widgetGuide(ImVec2 a, ImVec2 b, float scale) {
    auto* draw = ImGui::GetWindowDrawList();
    const float length = std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y));
    for (float distance = 0; distance < length; distance += 6 * scale) {
        const float start = distance / length, end = std::min(distance + 3 * scale, length) / length;
        draw->AddLine(ImVec2(a.x + (b.x - a.x) * start, a.y + (b.y - a.y) * start),
                      ImVec2(a.x + (b.x - a.x) * end, a.y + (b.y - a.y) * end), IM_COL32(160, 160, 160, 255));
    }
}

void drawWidgetSizeDiagram(bool followWidth, bool followHeight, float scale) {
    const float width = std::min(146 * scale, ImGui::GetContentRegionAvail().x);
    const auto start = ImGui::GetCursorScreenPos();
    const float x = start.x + (ImGui::GetContentRegionAvail().x - width) * 0.5f;
    const float font = ImGui::GetTextLineHeight();
    const ImVec2 a(x + 3 * scale, start.y + font + 9 * scale);
    const ImVec2 b(x + width - font - 15 * scale, a.y + 42 * scale);
    ImGui::Dummy(ImVec2(width, b.y - start.y + 6 * scale));
    if (b.x - a.x < 24 * scale || !ImGui::IsItemVisible()) return;

    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 neutral = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const ImU32 on = IM_COL32(246, 163, 77, 255);
    const ImU32 horizontal = followWidth ? on : neutral, vertical = followHeight ? on : neutral;
    widgetGuide(a, ImVec2(b.x, a.y), scale); widgetGuide(ImVec2(b.x, a.y), b, scale);
    widgetGuide(b, ImVec2(a.x, b.y), scale); widgetGuide(ImVec2(a.x, b.y), a, scale);
    const ImVec2 inner(a.x + 8 * scale, a.y + 6 * scale), end(b.x - 8 * scale, b.y - 6 * scale);
    draw->AddRectFilled(inner, end, ImGui::GetColorU32(ImGuiCol_FrameBg));
    draw->AddRect(inner, end, neutral);
    const float lineY = a.y - 6 * scale, lineX = b.x + 7 * scale;
    draw->AddLine(ImVec2(a.x, lineY), ImVec2(b.x, lineY), horizontal);
    draw->AddLine(ImVec2(lineX, a.y), ImVec2(lineX, b.y), vertical);
    const ImVec2 head(3 * scale, 3 * scale);
    ImGui::RenderArrowPointingAt(draw, ImVec2(a.x, lineY), head, ImGuiDir_Left, horizontal);
    ImGui::RenderArrowPointingAt(draw, ImVec2(b.x, lineY), head, ImGuiDir_Right, horizontal);
    ImGui::RenderArrowPointingAt(draw, ImVec2(lineX, a.y), head, ImGuiDir_Up, vertical);
    ImGui::RenderArrowPointingAt(draw, ImVec2(lineX, b.y), head, ImGuiDir_Down, vertical);
    draw->AddText(ImVec2((a.x + b.x - ImGui::CalcTextSize("宽").x) * 0.5f, start.y), horizontal, "宽");
    draw->AddText(ImVec2(lineX + 5 * scale, (a.y + b.y - font) * 0.5f), vertical, "高");
}
} // namespace

void Inspector::drawWidgetTargetType(int id, const char* key) {
    const auto prop = document_->describeProperty(id, key);
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    ImGui::TextWrapped("%s", prop.label.c_str());
    ImGui::TableSetColumnIndex(1);
    drawScalar(id, "/" + prop.key, prop, propertyValue(document_->doc.arr[id], prop));
}

void Inspector::drawWidgetSizeFollow(int id) {
    namespace dx = pr::dxwidget;
    const auto& widget = document_->doc.arr[id];
    const auto target = pr::member(widget, dx::target);
    const bool followWidth = dx::enabled(widget, dx::width);
    const bool followHeight = dx::enabled(widget, dx::height);
    const bool fullscreen = dx::fullscreen(widget, dx::sizeType);
    ImGui::SetNextItemOpen(fullscreen || !target.is_null() || followWidth || followHeight, ImGuiCond_Once);
    const bool open = ImGui::CollapsingHeader("尺寸跟随");
    record(std::to_string(id) + ":widget-size-follow");
    if (!open) return;
    drawWidgetSizeDiagram(followWidth, followHeight, scale_);

    auto label = [&](const Property& prop) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextWrapped("%s", prop.label.c_str());
        const auto key = fieldId(id, "/" + prop.key) + ":label";
        record(key); propertyLabels[key] = prop.label;
    };
    const auto targetError = target.is_null() ? std::string() :
        widgetSizeTargetError(document_->doc.arr, id, refId(target));
    if (ImGui::BeginTable("##size-target", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("尺寸目标").x);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        drawWidgetTargetType(id, dx::sizeType);
        if (!fullscreen) {
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            const auto prop = document_->describeProperty(id, dx::target);
            label(prop);
            ImGui::TableSetColumnIndex(1);
            const auto path = "/" + prop.key;
            ImGui::PushID(prop.key.c_str());
            const auto display = target.is_null() ? inspectorEnumLabel("Reference", "None", language_) :
                targetError.empty() ? displayPath(referenceName(target)) : "无法解析的引用";
            const float width = ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x;
            drawNodeReference(id, path, prop, target, display, targetError.empty(), std::max(1.0f, width));
            ImGui::SameLine();
            ImGui::BeginDisabled(target.is_null());
            if (deleteIconButton("##clear", "清除尺寸目标")) queue(id, path, nullptr);
            record(fieldId(id, path) + ":clear");
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    const bool twoAxes = ImGui::GetContentRegionAvail().x > 240 * scale_;
    if (ImGui::BeginTable("##size-axes", twoAxes ? 4 : 2, ImGuiTableFlags_SizingStretchSame)) {
        auto field = [&](const char* name, int column) {
            const auto prop = document_->describeProperty(id, name);
            ImGui::TableSetColumnIndex(column);
            label(prop);
            ImGui::TableSetColumnIndex(column + 1);
            drawScalar(id, "/" + prop.key, prop, propertyValue(widget, prop));
        };
        ImGui::TableNextRow(); field(dx::width, 0);
        if (!twoAxes) ImGui::TableNextRow();
        field(dx::height, twoAxes ? 2 : 0);
        if (followWidth) { ImGui::TableNextRow(); field(dx::widthOffset, 0); }
        if (followHeight) {
            if (!twoAxes || !followWidth) ImGui::TableNextRow();
            field(dx::heightOffset, twoAxes ? 2 : 0);
        }
        ImGui::EndTable();
    }
    if (!fullscreen && (!targetError.empty() || (target.is_null() && (followWidth || followHeight)))) {
        ImGui::TextWrapped("%s", targetError.empty() ? "请选择尺寸目标节点。" : targetError.c_str());
        record(fieldId(id, "/sizeAnchorTarget") + ":warning");
    }
}

void Inspector::drawWidget(int id) {
    const auto& o = document_->doc.arr[id];
    const int flags = o.value("_alignFlags", 0);
    const float width = ImGui::GetContentRegionAvail().x;
    const float frame = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
    const float vgap = ImGui::GetStyle().ItemSpacing.y;
    const float offsetWidth = std::min(90.0f * scale_, width);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const auto top = inspectorLabel("Top", language_), bottom = inspectorLabel("Bottom", language_);
    const auto left = inspectorLabel("Left", language_), right = inspectorLabel("Right", language_);
    const auto horizontalCenter = inspectorLabel("Horizontal Center", language_);
    const auto verticalCenter = inspectorLabel("Vertical Center", language_);
    auto checkboxWidth = [&](const char* label) { return frame + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(label).x; };
    auto check = [&](const char* name, const char* label, int mask) {
        const auto p = propertyFor(o, name);
        bool enabled = (flags & mask) != 0;
        const auto key = fieldId(id, "/" + p.key);
        ImGui::PushID(key.c_str());
        ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(1.0f, 0.62f, 0.20f, 1));
        const auto caption = std::string(label) + "###" + name;
        if (ui::checkbox(caption.c_str(), &enabled, scale_)) queue(id, "/" + p.key, enabled);
        record(key);
        record(key + ":label");
        propertyLabels[key + ":label"] = label;
        itemTooltip(p.tooltip, scale_);
        ImGui::PopStyleColor(); ImGui::PopID();
    };
    auto horizontalEdgeHeight = [&](const char* label, bool enabled) {
        return enabled && checkboxWidth(label) + gap + offsetWidth > width ? frame * 2 + vgap : frame;
    };
    auto horizontalEdge = [&](const char* name, const char* label, const char* offset, int mask, float y) {
        const bool enabled = (flags & mask) != 0;
        const bool inlineOffset = checkboxWidth(label) + gap + offsetWidth <= width;
        const float totalWidth = checkboxWidth(label) + (enabled && inlineOffset ? gap + offsetWidth : 0);
        ImGui::SetCursorScreenPos(ImVec2(origin.x + std::max(0.0f, (width - totalWidth) * 0.5f), y));
        check(name, label, mask);
        if (enabled) {
            if (inlineOffset) ImGui::SameLine();
            else ImGui::SetCursorScreenPos(ImVec2(origin.x + (width - offsetWidth) * 0.5f, y + frame + vgap));
            drawWidgetOffset(id, offset, offsetWidth);
        }
    };
    // 用出现滚动条时的宽度给示意图定尺寸，避免滚动条显隐反过来改变内容高度。
    const float widthWithScrollbar = width + ImGui::GetCurrentWindowRead()->ScrollbarSizes.x - ImGui::GetStyle().ScrollbarSize;
    const float minSideWidth = 56.0f * scale_;
    const float square = std::clamp(widthWithScrollbar - 2 * (minSideWidth + gap), 36.0f * scale_, 88.0f * scale_);
    const float sideWidth = std::max(1.0f, (width - square - 2 * gap) * 0.5f);
    const bool compact = sideWidth < std::max(checkboxWidth(left.c_str()), checkboxWidth(right.c_str()));
    const auto sideHeight = [&](bool enabled) { return frame + (compact ? ImGui::GetTextLineHeight() + vgap : 0) + (enabled ? frame + vgap : 0); };
    const float topHeight = horizontalEdgeHeight(top.c_str(), (flags & 1) != 0);
    const float rowY = origin.y + topHeight + vgap + 5 * scale_;
    const float rowHeight = std::max({square, sideHeight((flags & 8) != 0), sideHeight((flags & 32) != 0)});
    const ImVec2 outer(origin.x + sideWidth + gap, rowY + (rowHeight - square) * 0.5f);
    const ImVec2 outerEnd(outer.x + square, outer.y + square);
    const float innerWidth = square * ((flags & 40) == 40 ? 0.70f : 0.48f);
    const float innerHeight = square * ((flags & 5) == 5 ? 0.70f : 0.48f);
    const ImVec2 inner(outer.x + (square - innerWidth) * 0.5f, outer.y + (square - innerHeight) * 0.5f);
    const ImVec2 innerEnd(inner.x + innerWidth, inner.y + innerHeight);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(outer, outerEnd, IM_COL32(77, 77, 80, 255));
    draw->AddRect(outer, outerEnd, IM_COL32(25, 25, 28, 255));
    draw->AddRectFilled(inner, innerEnd, IM_COL32(125, 125, 128, 255), 5 * scale_);
    draw->AddRect(inner, innerEnd, IM_COL32(28, 28, 31, 255), 5 * scale_);
    controlRects[std::to_string(id) + ":widget-diagram"] = ImVec4(outer.x, outer.y, outerEnd.x, outerEnd.y);
    auto arrow = [&](ImVec2 a, ImVec2 b) {
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float length = std::sqrt(dx * dx + dy * dy);
        if (length <= 0) return;
        const float ux = dx / length, uy = dy / length, head = std::min(4 * scale_, length * 0.3f);
        const ImU32 color = IM_COL32(215, 215, 215, 255);
        draw->AddLine(a, b, color, std::max(1.0f, scale_));
        draw->AddTriangleFilled(a, ImVec2(a.x + ux * head - uy * head, a.y + uy * head + ux * head),
                                ImVec2(a.x + ux * head + uy * head, a.y + uy * head - ux * head), color);
        draw->AddTriangleFilled(b, ImVec2(b.x - ux * head - uy * head, b.y - uy * head + ux * head),
                                ImVec2(b.x - ux * head + uy * head, b.y - uy * head - ux * head), color);
    };
    auto guide = [&](ImVec2 a, ImVec2 b) { widgetGuide(a, b, scale_); };
    const float cx = (outer.x + outerEnd.x) * 0.5f, cy = (outer.y + outerEnd.y) * 0.5f;
    if (flags & 1) arrow(ImVec2(cx, outer.y), ImVec2(cx, inner.y));
    if (flags & 4) arrow(ImVec2(cx, innerEnd.y), ImVec2(cx, outerEnd.y));
    if (flags & 8) arrow(ImVec2(outer.x, cy), ImVec2(inner.x, cy));
    if (flags & 32) arrow(ImVec2(innerEnd.x, cy), ImVec2(outerEnd.x, cy));
    if ((flags & 40) == 40) { guide(ImVec2(inner.x, outer.y), ImVec2(inner.x, outerEnd.y)); guide(ImVec2(innerEnd.x, outer.y), ImVec2(innerEnd.x, outerEnd.y)); }
    if ((flags & 5) == 5) { guide(ImVec2(outer.x, inner.y), ImVec2(outerEnd.x, inner.y)); guide(ImVec2(outer.x, innerEnd.y), ImVec2(outerEnd.x, innerEnd.y)); }
    horizontalEdge("isAlignTop", top.c_str(), "top", 1, origin.y);
    auto side = [&](const char* name, const char* label, const char* offset, int mask, float x) {
        const bool enabled = (flags & mask) != 0;
        float y = rowY + (rowHeight - sideHeight(enabled)) * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(x + std::max(0.0f, (sideWidth - (compact ? frame : checkboxWidth(label))) * 0.5f), y));
        check(name, compact ? "##direction" : label, mask);
        y += frame + vgap;
        if (compact) {
            ImGui::SetCursorScreenPos(ImVec2(x + std::max(0.0f, (sideWidth - ImGui::CalcTextSize(label).x) * 0.5f), y));
            ImGui::TextUnformatted(label);
            record(fieldId(id, "/" + propertyFor(o, name).key) + ":label");
            propertyLabels[fieldId(id, "/" + propertyFor(o, name).key) + ":label"] = label;
            itemTooltip(propertyFor(o, name).tooltip, scale_);
            y += ImGui::GetTextLineHeight() + vgap;
        }
        if (enabled) { ImGui::SetCursorScreenPos(ImVec2(x, y)); drawWidgetOffset(id, offset, sideWidth); }
    };
    side("isAlignLeft", left.c_str(), "left", 8, origin.x);
    side("isAlignRight", right.c_str(), "right", 32, outerEnd.x + gap);
    const float bottomY = rowY + rowHeight + vgap + 5 * scale_;
    horizontalEdge("isAlignBottom", bottom.c_str(), "bottom", 4, bottomY);
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(width, bottomY - origin.y + horizontalEdgeHeight(bottom.c_str(), (flags & 4) != 0)));
    ImGui::Spacing();
    auto center = [&](const char* name, const char* label, const char* offset, int mask) {
        ImGui::BeginGroup();
        const bool wrapLabel = checkboxWidth(label) > width;
        check(name, wrapLabel ? "##center" : label, mask);
        if (wrapLabel) {
            ImGui::SameLine(); ImGui::TextWrapped("%s", label);
            record(fieldId(id, "/" + propertyFor(o, name).key) + ":label");
            propertyLabels[fieldId(id, "/" + propertyFor(o, name).key) + ":label"] = label;
            itemTooltip(propertyFor(o, name).tooltip, scale_);
        }
        if (flags & mask) {
            if (!wrapLabel && checkboxWidth(label) + gap + offsetWidth <= width) ImGui::SameLine();
            drawWidgetOffset(id, offset, offsetWidth);
        }
        ImGui::EndGroup();
    };
    center("isAlignHorizontalCenter", horizontalCenter.c_str(), "horizontalCenter", 16);
    center("isAlignVerticalCenter", verticalCenter.c_str(), "verticalCenter", 2);
    ImGui::Separator();
    if (ImGui::BeginTable("##widget-options", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 0.36f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.64f);
        if (isDx_) drawWidgetTargetType(id, pr::dxwidget::positionType);
        if (!isDx_ || !pr::dxwidget::fullscreen(o, pr::dxwidget::positionType)) {
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            auto targetProperty = propertyFor(o, "target");
            if (isDx_) targetProperty.tooltip = "对齐同一预制内的其他节点；留空时使用直接父节点";
            const auto targetLabel = inspectorLabel("Target", language_);
            ImGui::TextWrapped("%s", targetLabel.c_str());
            const auto targetLabelKey = fieldId(id, "/" + token(storageKey(o, targetProperty))) + ":label";
            record(targetLabelKey); propertyLabels[targetLabelKey] = targetLabel;
            itemTooltip(targetProperty.tooltip, scale_);
            ImGui::TableSetColumnIndex(1);
            const auto target = propertyValue(o, targetProperty);
            const auto targetPath = "/" + token(storageKey(o, targetProperty)), targetKey = fieldId(id, targetPath);
            const auto targetError = target.is_null() ? std::string{} :
                widgetPositionTargetError(document_->doc.arr, id, refId(target), isDx_);
            const bool validTarget = targetError.empty();
            const auto noneCaption = inspectorEnumLabel("Reference", "None", language_);
            const auto display = target.is_null() ? noneCaption : validTarget ? referenceName(target) : "无法解析的引用：" + target.dump();
            propertyLabels[targetKey + ":value"] = display;
            ImGui::PushID(targetKey.c_str());
            drawNodeReference(id, targetPath, targetProperty, target, displayPath(display), validTarget);
            ImGui::PopID();
            if (!validTarget) {
                ImGui::TableNextRow(); ImGui::TableSetColumnIndex(1);
                ImGui::TextWrapped("%s，原引用已保留", targetError.c_str());
                record(targetKey + ":warning");
            }
        }
        ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
        const auto modeLabel = inspectorLabel("Align Mode", language_);
        ImGui::TextWrapped("%s", modeLabel.c_str());
        const auto modeLabelKey = fieldId(id, "/" + token(storageKey(o, propertyFor(o, "alignMode")))) + ":label";
        record(modeLabelKey); propertyLabels[modeLabelKey] = modeLabel;
        itemTooltip(propertyFor(o, "alignMode").tooltip, scale_);
        ImGui::TableSetColumnIndex(1);
        const auto mode = propertyFor(o, "alignMode");
        drawScalar(id, "/" + token(storageKey(o, mode)), mode, propertyValue(o, mode));
        ImGui::EndTable();
    }
    controlRects[std::to_string(id) + ":widget-panel"] = ImVec4(origin.x, origin.y, origin.x + width, ImGui::GetCursorScreenPos().y);
    if (isDx_) {
        ImGui::PushID(static_cast<int>(document_->objectToken(id)));
        drawWidgetSizeFollow(id);
        ImGui::PopID();
    }
}

void Inspector::drawSkew(int id, int depth) {
    const auto& o = document_->doc.arr[id];
    ImGui::PushID("##skew");
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.72f, 0.72f, 0.72f, 1));
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    if (depth) ImGui::Indent(depth * 8.0f * scale_);
    ImGui::AlignTextToFramePadding();
    const auto label = inspectorLabel("Skew", language_);
    ImGui::TextUnformatted(label.c_str());
    record(std::to_string(id) + ":skew-label");
    propertyLabels[std::to_string(id) + ":skew-label"] = label;
    if (depth) ImGui::Unindent(depth * 8.0f * scale_);
    ImGui::TableSetColumnIndex(1);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float width = std::max(1.0f, (ImGui::GetContentRegionAvail().x - spacing) / 2);
    const float labelWidth = std::max(ImGui::CalcTextSize("X").x, ImGui::CalcTextSize("Y").x);
    const char* names[] = {"skewX", "skewY"};
    for (int i = 0; i < 2; ++i) {
        if (i) ImGui::SameLine(0, spacing);
        const Property p = propertyFor(o, names[i]);
        const auto path = "/" + token(storageKey(o, p));
        // Bound each scalar to half of the value cell, as for vector axes.
        ImGui::BeginChild(names[i], ImVec2(width, ImGui::GetFrameHeight()), ImGuiChildFlags_None,
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(i == 0 ? "X" : "Y");
        record(fieldId(id, path) + ":label");
        itemTooltip(p.tooltip.empty() ? p.label : p.tooltip, scale_);
        ImGui::SameLine(labelWidth + 3 * scale_);
        ImGui::BeginDisabled(p.readOnly);
        drawScalar(id, path, p, propertyValue(o, p));
        ImGui::EndDisabled();
        ImGui::EndChild();
    }
    ImGui::PopStyleColor(); ImGui::PopID();
}

bool Inspector::labelUsesBitmapFont(const ordered_json& label, const std::vector<Property>& fields) {
    if (pr::textUsesSystemFont(label)) return false;
    const auto font = inspectorFieldValue(label, fields, "font");
    const int id = refId(font);
    if (document_->validObject(id))
        return isAssignable(objectType(document_->doc.arr[id]), "cc.BitmapFont");
    const auto uuid = pr::strOr(pr::member(font, "__uuid__"), "");
    if (!uuid.empty()) {
        auto index = displayIndex_.lock();
        if (!index) index = pr::AssetIndex::peekReadyForPrefab(prefabPath_);
        if (index) {
            const auto path = index->resolvePath(uuid);
            if (!path.empty()) return pr::creatorAssetType(nullptr, u8path(path)) == "cc.BitmapFont";
        }
        // LabelAtlas may be a subasset, so its importer in the catalog identifies it.
        if (!catalog_) ensureCatalog();
        if (catalog_->ready) {
            const auto& fonts = catalog_->dxIndex ? catalog_->dxIndex->dxFonts() : catalog_->bitmapFontByUuid;
            const auto found = fonts.find(uuid);
            if (found != fonts.end()) return found->second;
        }
    }
    return pr::numOr(pr::member(label, "_bmFontOriginalSize"), 0) > 0;
}

void Inspector::drawLabelExtWritingProperties(int id, int depth) {
    const auto& objects = document_->doc.arr;
    const auto siblings = compIds(objects, nodeOfComponent(objects, id));
    const auto match = std::find_if(siblings.begin(), siblings.end(), [&](int component) {
        return isAssignable(objectType(objects[component]), "cc.Label");
    });
    const bool hasLabel = match != siblings.end();
    const int target = hasLabel ? *match : id;
    static const ordered_json defaultLabel = {{"__type__", "cc.Label"}};
    const auto& label = hasLabel ? objects[target] : defaultLabel;
    const auto draw = [&](Property property, const char* proxy) {
        property.readOnly = property.readOnly || !hasLabel;
        auto displayed = propertyValue(label, property);
        if (property.name == "overflow") displayed = labelOverflowForWritingMode(label, displayed);
        // The row belongs to LabelExt, while the draft and undo item use Label's storage key.
        drawValue(target, "/" + token(storageKey(label, property)), property, displayed,
                  depth, -1, "", fieldId(id, std::string("/") + proxy));
    };

    auto writingMode = propertyFor(label, "writingMode");
    writingMode.tooltip = "设置同节点 Label 的排版方向；竖排文字从上往下，字形保持正立";
    draw(writingMode, "writingMode");
    if (propertyValue(label, writingMode) != 1) return;

    draw(propertyFor(label, "columnDirection"), "columnDirection");
    auto characterSpacing = propertyFor(label, "verticalCharacterSpacing");
    characterSpacing.min = 0;
    characterSpacing.tooltip = "同列字符之间的额外间距（像素）";
    draw(characterSpacing, "verticalCharacterSpacing");
    auto columnSpacing = propertyFor(label, "verticalColumnSpacing");
    columnSpacing.min = 0;
    columnSpacing.tooltip = "相邻列之间的额外间距（像素）";
    draw(columnSpacing, "verticalColumnSpacing");
    auto overflow = propertyFor(label, "overflow");
    overflow.label = "竖排尺寸模式";
    overflow.tooltip = "RESIZE_WIDTH：固定高度、自动扩宽；CLAMP：宽高均可手动调整。换列使用 Label 的 Enable Wrap Text";
    overflow.enums.erase("RESIZE_HEIGHT");
    if (isDx_ && labelAutoEllipsisEnabled(label)) {
        overflow.readOnly = true;
        overflow.tooltip = "自动省略号开启时，Overflow 固定为 CLAMP";
        propertyLabels[fieldId(id, "/verticalOverflow") + ":locked"] = "true";
    }
    draw(overflow, "verticalOverflow");
}

void Inspector::drawDxLabelOverflowOptions(int id, int depth) {
    const auto& objects = document_->doc.arr;
    const int target = dxbutton::component(objects, nodeOfComponent(objects, id), "cc.Label");
    if (target < 0) return;
    const auto& label = objects[target];
    for (const auto* option : {"autoEtc", "autoTip"}) {
        const auto field = propertyFor(label, option, true);
        const auto value = propertyValue(label, field) == true;
        drawValue(target, "/" + field.key, field, value, depth, -1, "", fieldId(id, std::string("/") + option));
    }
}

void Inspector::drawDxRichTextSizeMode(int id, const std::string& widthPath, double width) {
    const auto object = document_->objectToken(id);
    if (width > 0 && richTextWidthRequest_ == object) richTextWidthRequest_ = 0;
    const bool fixed = width > 0 || richTextWidthRequest_ == object;
    const auto key = fieldId(id, "/richTextSizeMode");
    const bool chinese = language_ == InspectorLanguage::Chinese;
    const char* label = chinese ? "尺寸模式" : "Size Mode";
    const char* natural = chinese ? "自然尺寸" : "Natural Size";
    const char* fixedWidth = chinese ? "固定宽度、自动高度" : "Fixed Width, Auto Height";

    ImGui::PushID(key.c_str());
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    ImGui::TextWrapped("%s", label);
    record(key + ":label"); propertyLabels[key + ":label"] = label;
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1);
    fitPropertyComboOptions(ImGui::CalcTextSize(fixedWidth).x);
    const bool open = ImGui::BeginCombo("##value", fixed ? fixedWidth : natural);
    if (open) {
        if (ImGui::Selectable(natural, !fixed)) {
            richTextWidthRequest_ = 0;
            drafts_.erase(fieldId(id, widthPath));
            if (width != 0) queue(id, widthPath, 0);
        }
        record(key + ":option:natural");
        if (ImGui::Selectable(fixedWidth, fixed) && width <= 0) richTextWidthRequest_ = object;
        record(key + ":option:fixed");
        ImGui::EndCombo();
    }
    record(key); propertyLabels[key + ":value"] = fixed ? fixedWidth : natural;
    if (richTextWidthRequest_ == object) {
        const char* hint = chinese ? "请在最大宽度中填写大于 0 的数值。" : "Enter a Max Width greater than 0.";
        ImGui::TextWrapped("%s", hint);
        record(key + ":hint");
        propertyLabels[key + ":hint"] = hint;
    }
    ImGui::PopID();
}

bool Inspector::dxButtonGroup(int id, const Property& p) {
    const auto path = "/" + token(storageKey(document_->doc.arr[id], p)), key = fieldId(id, path);
    ImGui::PushID(key.c_str());
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    const bool open = ImGui::TreeNodeEx(p.label.c_str(), ImGuiTreeNodeFlags_NoTreePushOnOpen);
    record(key + ":expand"); propertyLabels[key + ":label"] = p.label;
    ImGui::TableSetColumnIndex(1);
    const auto value = propertyValue(document_->doc.arr[id], p);
    if (p.type == "cc.Node") drawNodeReference(id, path, p, value, displayPath(referenceName(value)));
    else drawScalar(id, path, p, value);
    ImGui::PopID();
    return open;
}

#include "inspector_button_polygon.inl"

void Inspector::drawDxStringPreview(const std::string& control, const std::string& table, const std::string& key) {
    if (table.empty() || key.empty()) return;
    std::string readError;
    const auto resolved = pr::resolveDxString(dxResources_, table, key, {}, readError);
    const auto content = resolved.value_or(readError.empty() ? "未找到词条" : readError);
    ImGui::TextDisabled("%s", table.c_str());
    ImGui::TextWrapped("%s", content.c_str());
    propertyLabels[control + ":content"] = content;
}

void Inspector::drawDxLocalizationBinding(int id) {
    const auto& objects = document_->doc.arr;
    const auto storedTable = document_->value(id, "/tablePath");
    const auto storedKey = document_->value(id, "/key");
    const auto table = pr::strOr(storedTable, "");
    const auto key = pr::strOr(storedKey, "");
    const auto control = fieldId(id, "/key");
    const int node = nodeOfComponent(objects, id);
    const bool canBind = dxbutton::hasTextComponent(objects, node) &&
        dxbutton::component(objects, node, "cc.ClearFlag") < 0;
    auto& draft = drafts_[control];
    if (draft.id != id || (!draft.touched && (draft.storedOriginal != storedKey ||
        !draft.dxStringTable || *draft.dxStringTable != storedTable))) {
        draft = {};
        draft.id = id;
        draft.path = "/key";
        draft.original = key;
        draft.storedOriginal = storedKey;
        draft.dxStringTable = storedTable;
        draft.buffer = key;
        draft.buffer.resize(key.size() + 128, '\0');
    }

    ImGui::PushID(control.c_str());
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextWrapped("字符串ID");
    record(control + ":label");
    propertyLabels[control + ":label"] = "字符串ID";
    ImGui::TableSetColumnIndex(1);
    const auto& style = ImGui::GetStyle();
    const float buttonsWidth = ImGui::CalcTextSize("选择").x + ImGui::CalcTextSize("清除").x +
        4 * style.FramePadding.x + 2 * style.ItemSpacing.x;
    ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - buttonsWidth));
    if (canBind) drawScalarInput(draft, Property{}, "##id", false);
    else ImGui::InputText("##id", draft.buffer.data(), draft.buffer.size(), ImGuiInputTextFlags_ReadOnly);
    record(control);
    if (draft.conflicted && ImGui::BeginPopupContextItem("##string-id-conflict")) {
        if (ImGui::MenuItem("恢复当前值")) {
            draft = {};
            error.clear();
        }
        record("draft-restore:" + control);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!canBind || !openDxStringPicker);
    const bool choose = ImGui::Button("选择");
    record(control + ":choose");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(table.empty() && key.empty() && !draft.touched);
    const bool clear = ImGui::Button("清除");
    record(control + ":clear");
    ImGui::EndDisabled();
    if (choose || clear) {
        drafts_.erase(control);
        error.clear();
        if (choose) openDxStringPicker(id);
        else queue(id, "@dxStringBinding", ordered_json::array({"", ""}));
    } else if (!draft.error.empty()) {
        ImGui::TextWrapped("%s", draft.error.c_str());
    }
    if (!canBind) ImGui::TextWrapped("需要同节点的 Label 或 RichText，且未添加 ClearFlag。");
    drawDxStringPreview(control, table, key);
    ImGui::PopID();
}

namespace {
bool closePopupHeader(const ImVec2& start, float width) {
    const ImVec2 close(start.x + width - ImGui::GetFontSize(), start.y + ImGui::GetStyle().FramePadding.y);
    return ImGui::CloseButton(ImGui::GetID("##popup-close"), close);
}
} // namespace

void Inspector::drawDxStringBinding(int id) {
    const auto& objects = document_->doc.arr;
    const auto& component = objects[id];
    const auto table = pr::strOr(pr::member(component, "buttonTipsTable"), "");
    const auto key = pr::strOr(pr::member(component, "buttonTipsKey"), "");
    const auto control = fieldId(id, "/buttonTipsKey");
    const auto update = [&](const std::string& selectedTable, const std::string& selectedKey) {
        queue(id, "@dxStringBinding", ordered_json::array({selectedTable, selectedKey}));
    };

    ImGui::PushID(control.c_str());
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted("多语言");
    record(control + ":label");
    ImGui::TableSetColumnIndex(1);
    const auto caption = key.empty() ? std::string("选择词条") : key;
    const float clearWidth = (table.empty() && key.empty()) ? 0.0f :
        ImGui::CalcTextSize("清除").x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x;
    const auto buttonLabel = fitCaption(caption, ImGui::GetContentRegionAvail().x -
        ImGui::GetStyle().FramePadding.x * 2 - clearWidth) + "###choose";
    const bool choose = ImGui::Button(buttonLabel.c_str());
    record(control + ":choose");
    if (choose) {
        stringPickerSearch_[0] = 0;
        stringPickerTables_ = pr::dxStringTables(dxResources_, stringPickerError_);
        pendingStringTable_ = table.empty() && !stringPickerTables_.empty() ? stringPickerTables_.front() : table;
        ImGui::OpenPopup("词条选择");
    }
    if (!table.empty() || !key.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton("清除")) update("", "");
        record(control + ":clear");
    }
    drawDxStringPreview(control, table, key);
    ImGui::SetNextWindowSize(ImVec2(530 * scale_, 390 * scale_), ImGuiCond_Appearing);
    if (ImGui::BeginPopup("词条选择")) {
        const auto titlePosition = ImGui::GetCursorScreenPos();
        const float headerWidth = ImGui::GetContentRegionAvail().x;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("词条选择");
        const bool closeTitle = closePopupHeader(titlePosition, headerWidth);
        record(control + ":close-x");
        if (!stringPickerError_.empty()) ImGui::TextWrapped("%s", stringPickerError_.c_str());
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##table", pendingStringTable_.c_str())) {
            for (const auto& name : stringPickerTables_) {
                if (ImGui::Selectable(name.c_str(), name == pendingStringTable_)) pendingStringTable_ = name;
                record(control + ":table:" + name);
            }
            ImGui::EndCombo();
        }
        record(control + ":tables");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##search", "搜索 Key 或文案", stringPickerSearch_, sizeof(stringPickerSearch_));
        record(control + ":search");
        ImGui::BeginChild("词条", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()));
        if (pendingStringTable_.empty()) {
            if (stringPickerError_.empty()) ImGui::TextDisabled("未找到字符串表");
        } else {
            std::string readError;
            const auto strings = pr::dxStringTableFor(dxResources_, pendingStringTable_, {}, readError);
            if (!strings) {
                ImGui::TextWrapped("%s", readError.empty() ? "未找到字符串表" : readError.c_str());
            } else {
                std::vector<const decltype(pr::DxStringTable::entries)::value_type*> matches;
                for (const auto& row : strings->entries) {
                    if (!stringPickerSearch_[0] || row.first.find(stringPickerSearch_) != std::string::npos ||
                        row.second.find(stringPickerSearch_) != std::string::npos) matches.push_back(&row);
                }
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(matches.size()));
                while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                    const auto& [entry, content] = *matches[i];
                    ImGui::PushID(entry.c_str());
                    if (ImGui::Selectable("##entry", entry == key && pendingStringTable_ == table)) {
                        update(pendingStringTable_, entry);
                        ImGui::CloseCurrentPopup();
                    }
                    if (ImGui::IsItemVisible()) {
                        record(control + ":entry:" + entry);
                        const auto pos = ImGui::GetItemRectMin();
                        ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text),
                            (entry + "    " + content.substr(0, content.find('\n'))).c_str());
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
        const auto closeKey = control + ":close";
        const ui::DialogButton buttons[] = {{"关闭", closeKey.c_str()}};
        if (ui::dialogButtons([&](const char* key) { record(key); }, buttons,
                             {-1, ui::DialogEnterPolicy::Disabled}) == 0 || closeTitle)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

void Inspector::refreshDxLabelSchemes() {
    std::string error;
    auto catalog = pr::dxTextCatalogFor(dxResources_, error);
    if (catalog == labelSchemeCatalog_ && error == labelSchemeError_ && labelFontChoices_.is_object()) return;
    labelFontChoices_ = {{"None", -1}};
    validLabelSchemes_.clear();
    labelSchemeError_ = std::move(error);
    labelSchemeCatalog_ = std::move(catalog);
    if (!labelSchemeCatalog_) return;
    for (const auto& [id, scheme] : labelSchemeCatalog_->schemes) {
        std::string error;
        if (!labelSchemeCatalog_->resolveScheme(id, {}, error)) continue;
        validLabelSchemes_.insert(id);
        const auto caption = std::to_string(id) + (scheme.name.empty() ? "" : " " + scheme.name);
        labelFontChoices_[caption] = id;
    }
}

bool Inspector::dxLabelFontLocked(int labelId) {
    const auto& objects = document_->doc.arr;
    const int extensionId = dxbutton::component(objects, nodeOfComponent(objects, labelId), "cc.LabelExt");
    if (extensionId < 0) return false;
    const auto& extension = objects[extensionId];
    const auto& scheme = pr::member(extension, "fontSchemeId");
    if (!scheme.is_number_integer() || scheme < 0 || scheme > INT32_MAX || pr::member(extension, "_enabled") == false)
        return false;
    refreshDxLabelSchemes();
    return validLabelSchemes_.count(scheme.get<int>()) != 0;
}

bool Inspector::dxLabelManualFontLocked(int id, const std::string& path) {
    if (!isDx_ || path.empty() || path.front() != '/' || !document_->validObject(id)) return false;
    const auto& object = document_->doc.arr[id];
    return objectType(object) == "cc.Label" &&
        isLabelManualFontProperty(propertyFor(object, path.substr(1)).name) && dxLabelFontLocked(id);
}

bool Inspector::guardDxSchemeInputIme(ImGuiID inputId) const {
    const bool blocked = dxSchemeInputImeBlocked && dxSchemeInputImeBlocked();
    if (blocked && ImGui::GetActiveID() == inputId) {
        const auto guard = ImGui::GetID("##scheme-ime");
        ImGui::SetKeyOwner(ImGuiKey_Enter, guard, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, guard, ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_Escape, guard, ImGuiInputFlags_LockThisFrame);
    }
    return blocked;
}

void Inspector::drawDxFontSchemeInput(int id, const std::string& path, const Property& field, const ordered_json& value) {
    const bool chinese = language_ == InspectorLanguage::Chinese;
    const char* unavailable = chinese ? "（方案不可用）" : " (Unavailable)";
    const bool unset = value.is_null() || value == -1;
    const int current = value.is_number_integer() && value >= 0 && value <= INT32_MAX ? value.get<int>() : -1;
    std::string caption;
    if (current >= 0) {
        const auto choice = std::find(field.enums.begin(), field.enums.end(), value);
        const auto number = std::to_string(current);
        if (choice == field.enums.end()) caption = number + unavailable;
        else {
            const auto name = trimSearchTerm(choice.key().substr(number.size()));
            caption = name.empty() ? number : number + ' ' + name;
        }
    } else if (!unset) caption = value.dump() + unavailable;

    const auto key = fieldId(id, path);
    const auto inputId = ImGui::GetID("##font-scheme");
    auto& query = fontSchemeQuery_;
    const bool owned = query.input == inputId;
    auto buffer = owned ? query.text : caption;
    const auto& style = ImGui::GetStyle();
    const char* chooseLabel = chinese ? "选择" : "Select";
    const float buttonSpace = ImGui::CalcTextSize(chooseLabel).x + 2 * style.FramePadding.x + style.ItemSpacing.x;
    ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - buttonSpace));
    if (owned && std::exchange(query.refocus, false)) ImGui::SetKeyboardFocusHere();
    const bool imeBlocked = guardDxSchemeInputIme(inputId);
    struct Input {
        std::string& text;
        bool canNavigate;
        int move = 0;
    } input{buffer, !imeBlocked};
    const auto flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackResize |
        ImGuiInputTextFlags_CallbackHistory | (field.readOnly ? ImGuiInputTextFlags_ReadOnly : 0);
    pushEditableTextColor(field.readOnly);
    const bool entered = ImGui::InputTextWithHint("##font-scheme", chinese ? "未设置" : "Not set",
        buffer.data(), buffer.capacity() + 1, flags, [](ImGuiInputTextCallbackData* data) {
            auto& input = *static_cast<Input*>(data->UserData);
            if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
                input.text.resize(size_t(data->BufTextLen));
                data->Buf = input.text.data();
            } else if (input.canNavigate) {
                input.move = data->EventKey == ImGuiKey_DownArrow ? 1 : -1;
            }
            return 0;
        }, &input);
    ImGui::PopStyleColor();
    const bool inputActive = ImGui::IsItemActive();
    const bool deactivated = ImGui::IsItemDeactivatedAfterEdit();
    const ImVec2 anchor = ImGui::GetItemRectMin(), end = ImGui::GetItemRectMax();
    record(key);
    propertyLabels[key + ":value"] = caption;
    propertyLabels[key + ":query"] = buffer;
    if (!inputActive && ImGui::IsItemHovered() && ImGui::CalcTextSize(caption.c_str()).x + 2 * style.FramePadding.x > end.x - anchor.x)
        ImGui::SetTooltip("%s", caption.c_str());

    ImGui::SameLine();
    ImGui::BeginDisabled(!openDxFontSchemePicker);
    const bool choose = ImGui::Button(chooseLabel);
    record(key + ":choose");
    ImGui::EndDisabled();
    if (choose) {
        if (owned) query = {};
        openDxFontSchemePicker(id, path, current);
        return;
    }
    if (!field.readOnly && !imeBlocked && !unset && buffer.empty() && (entered || deactivated)) {
        queueDxFontScheme(id, path, -1);
        query = {};
        return;
    }

    const auto popup = "##dx-font-suggestions-" + std::to_string(inputId);
    auto& gui = *ImGui::GetCurrentContext();
    const auto* previous = ImGui::FindWindowByName(popup.c_str());
    const bool mouseOnResults = owned && previous && ((gui.HoveredWindow == previous && ImGui::IsMouseDown(ImGuiMouseButton_Left)) ||
        (gui.ActiveIdWindow == previous && gui.ActiveId != 0));
    if (gui.IO.AppFocusLost || field.readOnly || (!inputActive && !entered && !mouseOnResults) ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
        if (owned) query = {};
        return;
    }
    const bool changed = !owned || query.text != buffer;
    if (!owned) query = {inputId, id, caption};
    query.text = std::move(buffer);
    if (query.text == caption || trimSearchTerm(query.text).empty()) return;

    struct Candidate {
        int id, score;
        std::string caption, original;
    };
    const DxFontSchemeFilter filter(query.text);
    std::vector<Candidate> choices;
    for (auto it = field.enums.begin(); it != field.enums.end(); ++it) {
        const int scheme = pr::intOr(*it, -1);
        if (scheme < 0) continue;
        const auto number = std::to_string(scheme);
        const auto name = trimSearchTerm(it.key().substr(number.size()));
        const int score = filter.score(scheme, name);
        if (score >= 0) choices.push_back({scheme, score, name.empty() ? number : number + ' ' + name, it.key()});
    }
    std::sort(choices.begin(), choices.end(), [](const Candidate& left, const Candidate& right) {
        return left.score == right.score ? left.id < right.id : left.score < right.score;
    });
    if (changed) query.highlighted = 0;
    query.highlighted = std::clamp(query.highlighted + input.move, 0, std::max(0, int(choices.size()) - 1));
    if (entered && !imeBlocked) {
        if (!choices.empty()) {
            queueDxFontScheme(id, path, choices[query.highlighted].id);
            query = {};
            return;
        }
        query.refocus = true;
    }

    const auto* viewport = ImGui::GetWindowViewport();
    constexpr int visibleRows = 7;
    const float width = std::min(viewport->WorkSize.x, std::max(end.x - anchor.x, 280 * scale_));
    const float idealHeight = ImGui::GetTextLineHeightWithSpacing() * std::clamp(int(choices.size()), 1, visibleRows) +
        2 * style.WindowPadding.y;
    const float below = viewport->WorkPos.y + viewport->WorkSize.y - end.y;
    const float above = anchor.y - viewport->WorkPos.y;
    const bool showBelow = below >= idealHeight || below >= above;
    const float height = std::max(1.0f, std::min(idealHeight, showBelow ? below : above));
    const float x = std::clamp(anchor.x, viewport->WorkPos.x, viewport->WorkPos.x + viewport->WorkSize.x - width);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::SetNextWindowPos(ImVec2(x, showBelow ? end.y : anchor.y - height));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    if (changed) ImGui::SetNextWindowScroll(ImVec2(0, 0));
    if (ImGui::Begin(popup.c_str(), nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        if (choices.empty()) ImGui::TextDisabled("%s", chinese ? "未找到匹配的字体方案" : "No matching font schemes");
        ImGuiListClipper clipper;
        clipper.Begin(int(choices.size()));
        if (input.move && !choices.empty()) clipper.IncludeItemByIndex(query.highlighted);
        while (clipper.Step()) for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
            const auto& row = choices[index];
            ImGui::PushID(row.id);
            const auto position = ImGui::GetCursorScreenPos();
            const bool clicked = ImGui::Selectable("##choice", index == query.highlighted,
                ImGuiSelectableFlags_SelectOnClick, ImVec2(0, ImGui::GetTextLineHeight()));
            ImGui::GetWindowDrawList()->AddText(position, ImGui::GetColorU32(ImGuiCol_Text), row.caption.c_str());
            record(key + ":choice:" + std::to_string(row.id));
            record(key + ":option:" + row.original);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", row.caption.c_str());
            if (index == query.highlighted && input.move) ImGui::SetScrollHereY();
            ImGui::PopID();
            if (clicked) {
                queueDxFontScheme(id, path, row.id);
                query = {};
            }
        }
    }
    ImGui::End();
    if (query.input == inputId && !inputActive && mouseOnResults && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        query.refocus = true;
}

void Inspector::drawDxNamedColorInput(int id, const std::string& path, const ordered_json& value) {
    const bool chinese = language_ == InspectorLanguage::Chinese;
    const char* chooseLabel = chinese ? "选择" : "Select";
    const auto current = pr::strOr(value, "");
    const bool unset = value.is_null() || value == "";
    const auto* color = labelSchemeCatalog_ ? labelSchemeCatalog_->findColor(current) : nullptr;
    const auto name = unset ? std::string{} : color ? color->name : scalarText(value);
    const auto key = fieldId(id, path);
    propertyLabels[key + ":value"] = name;

    const ImVec4 swatch = color ? ImVec4(color->rgb[0] / 255.0f, color->rgb[1] / 255.0f, color->rgb[2] / 255.0f, 1.0f)
                                : ImVec4(0, 0, 0, 0);
    ImGui::BeginDisabled(!openDxNamedColorPicker);
    const bool openCurrent = ImGui::ColorButton("##current-color", swatch,
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop);
    record(key + ":current");
    ImGui::EndDisabled();

    ImGui::SameLine();
    const auto& style = ImGui::GetStyle();
    const float buttonSpace = ImGui::CalcTextSize(chooseLabel).x + 2 * style.FramePadding.x + style.ItemSpacing.x;
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x - buttonSpace);
    auto buffer = name;
    buffer.resize(buffer.size() + 1);
    const bool imeBlocked = guardDxSchemeInputIme(ImGui::GetID("##color-scheme"));
    ImGui::SetNextItemWidth(width);
    ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputText, false);
    pushEditableTextColor(false);
    const bool changed = ImGui::InputTextWithHint("##color-scheme", chinese ? "未设置" : "Not set",
        buffer.data(), buffer.size(), ImGuiInputTextFlags_CallbackResize, resizeBuffer, &buffer);
    ImGui::PopStyleColor();
    ImGui::PopItemFlag();
    record(key);
    if (!ImGui::IsItemActive() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (!unset && !color) ImGui::SetTooltip("%s%s", name.c_str(), chinese ? "（颜色不可用）" : " (Unavailable)");
        else if (ImGui::CalcTextSize(name.c_str()).x + 2 * style.FramePadding.x > width)
            ImGui::SetTooltip("%s", name.c_str());
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(!openDxNamedColorPicker);
    const bool choose = ImGui::Button(chooseLabel);
    record(key + ":choose");
    ImGui::EndDisabled();
    if (openCurrent || choose) {
        openDxNamedColorPicker(id, path, current);
    } else if (changed && !imeBlocked) {
        const auto typed = trimSearchTerm(buffer.c_str());
        const auto* selected = labelSchemeCatalog_ ? labelSchemeCatalog_->findColor(typed) : nullptr;
        if (!typed.empty() && !selected) {
            error = chinese ? "未找到颜色方案：" + typed : "Unknown color scheme: " + typed;
            return;
        }
        queue(id, path, selected ? selected->name : "");
        error.clear();
    }
}

void Inspector::drawDxLabelScheme(int id, int depth, Property field) {
    const auto& objects = document_->doc.arr;
    if (dxbutton::component(objects, nodeOfComponent(objects, id), "cc.Label") < 0) return;
    refreshDxLabelSchemes();
    const auto& object = objects[id];
    if (field.name == "fontSchemeId") field.enums = labelFontChoices_;
    if (!labelSchemeError_.empty()) field.tooltip += "\n" + labelSchemeError_;
    drawValue(id, "/" + token(storageKey(object, field)), field, propertyValue(object, field), depth);
}

void Inspector::drawDxTargetLabel(int id, int depth, const Property& p, bool toggle) {
    if (!dxButtonGroup(id, p)) return;
    const auto& owner = document_->doc.arr[id];
    const int target = refId(propertyValue(owner, p));
    if (!document_->validObject(target)) return;
    const auto file = dxResources_ / "Scheme/Elem/Font.ini";
    if (file != schemeFile_ || ImGui::GetTime() >= nextSchemeCheck_) {
        std::error_code ec;
        const auto revision = fs::last_write_time(file, ec);
        if (file != schemeFile_ || revision != schemeRevision_ || !schemeChoices_.is_object()) {
            schemeError_.clear();
            schemeChoices_ = dxbutton::fontChoices(file, schemeError_);
            schemeFile_ = file; schemeRevision_ = revision;
        }
        nextSchemeCheck_ = ImGui::GetTime() + 1;
    }
    if (!schemeError_.empty()) { ImGui::TableNextRow(); ImGui::TableSetColumnIndex(1); ImGui::TextWrapped("%s", schemeError_.c_str()); }
    const auto drawScheme = [&](const char* key, const char* name) {
        auto scheme = document_->describeProperty(id, key);
        scheme.label = name;
        scheme.enums = schemeChoices_;
        drawValue(id, "/" + token(storageKey(owner, scheme)), scheme, propertyValue(owner, scheme), depth + 1);
    };
    if (toggle) for (const auto& state : dxtoggle::fonts) drawScheme(state.key, state.name);
    else for (const auto& state : dxbutton::states) drawScheme(state.scheme, state.name);
}

void Inspector::drawDxHoverAnimation(int id, int depth, const std::vector<Property>& fields) {
    const auto& component = document_->doc.arr[id];
    const auto& atlas = pr::member(component, dxbutton::hoverAnimationAtlas);
    const auto uuid = pr::strOr(pr::member(atlas, "__uuid__"), "");
    const auto index = displayIndex_.lock();
    if (hoverAnimationAtlas_ != uuid || hoverAnimationIndex_.lock() != index) {
        hoverAnimationIndex_ = index;
        hoverAnimationAtlas_ = uuid;
        hoverAnimationGroups_ = index ? index->atlasAnimationGroups(uuid) : std::vector<pr::AtlasAnimationGroup>{};
    }

    for (auto field : fields) {
        if (!dxbutton::hoverAnimationField(field.name) || field.name == dxbutton::hoverAnimationEnabled) continue;
        const auto value = propertyValue(component, field);
        if (field.name == dxbutton::hoverAnimationGroup) {
            field.enums = {{"未配置", ""}};
            for (const auto& group : hoverAnimationGroups_) {
                if (!group.duplicateIndices)
                    field.enums[group.name + " (" + std::to_string(group.frames.size()) + " 帧)"] = group.name;
            }
            if (value.is_string() && value != "" &&
                std::none_of(field.enums.begin(), field.enums.end(), [&](const auto& choice) { return choice == value; })) {
                field.enums["无效动画组：" + value.get<std::string>()] = value;
            }
            if (!uuid.empty() && field.enums.size() == 1) field.tooltip = "图集中没有可用的动画组";
        }
        drawValue(id, "/" + field.key, field, value, depth + 1);
    }
}

void Inspector::drawDxTogglePreview(int id) {
    if (!dxTogglePreviewOption || !setDxTogglePreviewOption) return;
    struct Choice { const char* key; const char* chinese; const char* english; };
    static constexpr Choice modes[] = {
        {"automatic", "当前配置", "Current Settings"},
        {"unchecked-normal", "未选中 · 常态", "Unchecked · Normal"},
        {"unchecked-hover", "未选中 · 悬停", "Unchecked · Hover"},
        {"unchecked-pressed", "未选中 · 按下", "Unchecked · Pressed"},
        {"unchecked-disabled", "未选中 · 禁用", "Unchecked · Disabled"},
        {"checked-normal", "选中 · 常态", "Checked · Normal"},
        {"checked-hover", "选中 · 悬停", "Checked · Hover"},
        {"checked-pressed", "选中 · 按下", "Checked · Pressed"},
        {"checked-disabled", "选中 · 禁用", "Checked · Disabled"},
    };
    const bool chinese = language_ == InspectorLanguage::Chinese;
    const auto caption = [&](const Choice& choice) { return chinese ? choice.chinese : choice.english; };
    const int selected = std::clamp(dxTogglePreviewOption(id) + 1, 0, int(std::size(modes)) - 1);
    const auto key = std::to_string(id) + ":toggle-preview-state";
    ImGui::PushID(key.c_str());
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    ImGui::TextWrapped("%s", chinese ? "状态预览" : "State Preview");
    itemTooltip("只切换画布中的显示状态", scale_);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1);
    fitPropertyComboOptions(ImGui::CalcTextSize(caption(modes[4])).x);
    if (ImGui::BeginCombo("##value", caption(modes[selected]), ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < int(std::size(modes)); ++i) {
            if (ImGui::Selectable(caption(modes[i]), i == selected) && i != selected)
                setDxTogglePreviewOption(id, i - 1);
            record(key + ":option:" + modes[i].key);
        }
        ImGui::EndCombo();
    }
    record(key); propertyLabels[key + ":value"] = caption(modes[selected]);
    ImGui::PopID();
}

void Inspector::drawProperties(int id, int depth) {
    if (!document_->validObject(id)) return;
    const auto& o = document_->doc.arr[id];
    const auto type = objectType(o);
    if (type == dxbutton::localizationType) {
        if (isDx_) drawDxLocalizationBinding(id);
        return;
    }
    const bool dxToggle = isDx_ && type == "cc.Toggle";
    const bool dxButton = isDx_ && type == "cc.Button";
    const bool toggleExtension = isDx_ && type == "cc.ButtonExt" &&
        dxbutton::component(document_->doc.arr, nodeOfComponent(document_->doc.arr, id), "cc.Toggle") >= 0;
    if (dxToggle) drawDxTogglePreview(id);
    auto fields = properties(o, PropertyList::Inspector, isDx_);
    const bool labelFontLocked = isDx_ && type == "cc.Label" && dxLabelFontLocked(id);
    const bool bitmapFont = type == "cc.Label" && !labelFontLocked && labelUsesBitmapFont(o, fields);
    filterInspectorFields(fields, o, document_->doc.arr, type, bitmapFont);
    const bool isButton = isAssignable(type, "cc.Button");
    ordered_json transition;
    bool showAutoGrayEffect = true;
    bool showGrayMaterials = false;
    if (isButton) {
        transition = propertyValue(o, propertyFor(o, "transition"));
        // Creator's Button hides auto gray when a disabled sprite takes precedence.
        // Toggle has its own Inspector and always offers the checkbox.
        if (transition == 2 && !isAssignable(type, "cc.Toggle")) {
            const auto disabledSprite = propertyValue(o, propertyFor(o, "disabledSprite"));
            showAutoGrayEffect = !pr::truthy(pr::member(disabledSprite, "__uuid__"));
        }
        showGrayMaterials = showAutoGrayEffect && propertyValue(o, propertyFor(o, "enableAutoGrayEffect")) == true;
    }
    if (type == "cc.LabelExt") drawLabelExtWritingProperties(id, depth);
    bool layoutPaddingHeader = false;
    const bool marginsOverrideSpacing = isDx_ && type == "cc.Layout" && cellMarginsOverrideSpacing(document_->doc.arr, id);
    for (auto& p : fields) {
        if (type == "cc.LabelExt" && isLabelExtWritingProperty(p.name)) continue;
        if (isDx_ && type == "cc.LabelExt" && (p.name == "fontSchemeId" || p.name == "fontSchemeColorName")) {
            drawDxLabelScheme(id, depth, p);
            if (p.name == "fontSchemeColorName") drawDxLabelOverflowOptions(id, depth);
            continue;
        }
        if (toggleExtension && dxtoggle::ownsField(p.name)) continue;
        if (dxButton || dxToggle) {
            if (p.name == "labelTransTarget") {
                const int owner = dxToggle ? dxtoggle::labelOwner(document_->doc.arr, id) : id;
                drawDxTargetLabel(owner, depth, document_->describeProperty(owner, p.name), dxToggle);
                continue;
            }
            if (dxToggle && p.name == dxtoggle::checkedImagesEnabled) {
                if (transition == 2 && dxButtonGroup(id, p) && propertyValue(o, p) == true) {
                    for (const auto& state : dxtoggle::images) {
                        const auto property = document_->describeProperty(id, state.key);
                        drawValue(id, "/" + token(storageKey(o, property)), property, propertyValue(o, property), depth + 1);
                    }
                }
                continue;
            }
            if (p.name == (dxToggle ? dxtoggle::effectsEnabled : "buttonSFXEnabled")) {
                const int owner = dxToggle ? dxtoggle::effectOwner(document_->doc.arr, id) : id;
                const auto& object = document_->doc.arr[owner];
                const auto enabled = document_->describeProperty(owner, p.name);
                if (dxButtonGroup(owner, enabled) && propertyValue(object, enabled) == true) {
                    const auto drawSlot = [&](const char* key) {
                        const auto slot = document_->describeProperty(owner, key);
                        drawValue(owner, "/" + token(storageKey(object, slot)), slot, propertyValue(object, slot), depth + 1);
                    };
                    if (dxToggle) for (const auto& state : dxtoggle::effects) drawSlot(state.key);
                    else for (const auto& state : dxbutton::states) drawSlot(state.effect);
                }
                continue;
            }
            if (dxButton && p.name == "buttonHitPolygonEnabled") { drawPolygonField(id,p); continue; }
            if (p.name == "buttonTipsEnabled") {
                if (dxButtonGroup(id,p) && propertyValue(o,p) == true) {
                    drawDxStringBinding(id);
                    for (const auto& child : fields) {
                        if (child.name.rfind("buttonTips",0) != 0 || child.name == p.name ||
                            child.name == "buttonTipsTable" || child.name == "buttonTipsKey") continue;
                        if (child.name == "buttonTipsText" && !o.value("buttonTipsTable","").empty() && !o.value("buttonTipsKey","").empty()) continue;
                        if ((child.name=="buttonTipsAlignment" || child.name.rfind("buttonTipsOffset",0)==0) &&
                            o.value("buttonTipsPosition",1)!=0) continue;
                        drawValue(id,"/"+child.key,child,propertyValue(o,child),depth+1);
                    }
                }
                continue;
            }
            if (dxToggle ? dxtoggle::ownsField(p.name) : dxbutton::ownsField(p.name)) continue;
        }
        if (isDx_ && dxbutton::hasHoverAnimation(type) && dxbutton::hoverAnimationField(p.name)) {
            if (p.name == dxbutton::hoverAnimationEnabled && dxButtonGroup(id, p) && propertyValue(o, p) == true)
                drawDxHoverAnimation(id, depth, fields);
            continue;
        }
        if (!layoutPropertyVisible(o, p, isDx_)) continue;
        if (type == "cc.Node") {
            if (p.name == "skewX") { drawSkew(id, depth); continue; }
            if (p.name == "skewY" || p.name == "is3DNode") continue;
        }
        if (type == "cc.Node" && p.name == "groupIndex" && groups_.is_object()) p.enums = groups_;
        const auto key = storageKey(o, p);
        if (isDx_ && type == "cc.EditBox" && p.name == "placeholder") {
            const auto row = fieldId(id, "/placeholder");
            const int target = document_->editBoxPlaceholderLabel(id);
            const auto legacy = o.find("_N$placeholder");
            // Legacy placeholder style fields make Creator create a label during upgrade.
            if (legacy != o.end() && legacy->is_string() &&
                (target >= 0 || o.contains("_N$placeholderFontColor") || o.contains("_N$placeholderFontSize"))) {
                drawValue(id, "/_N$placeholder", p, *legacy, depth, -1, "", row);
                continue;
            }
            if (target >= 0) {
                const auto& label = document_->doc.arr[target];
                const auto text = propertyFor(label, "string");
                const auto value = propertyValue(label, text);
                drawValue(target, "/" + token(storageKey(label, text)), p, value.is_string() ? value : ordered_json(""),
                          depth, -1, "", row);
            } else {
                p.readOnly = true;
                drawValue(id, "/placeholder", p, "", depth);
            }
            continue;
        }
        if (isButton) {
            if (p.name == "enableAutoGrayEffect" && !showAutoGrayEffect) continue;
            if ((p.name == "normalMaterial" || p.name == "grayMaterial") && !showGrayMaterials) continue;
            if (p.name.find("Color") != std::string::npos && transition != 1) continue;
            if (p.name.find("Sprite") != std::string::npos && transition != 2) continue;
            if (p.name == "zoomScale" && transition != 3) continue;
            if (p.name == "duration" && transition != 1 && transition != 3) continue;
        }
        if (p.readOnly && propertyValue(o, p).is_null()) continue;
        if (isDx_ && type == "cc.Layout" && pr::dxlayout::layoutType(o) != pr::dxlayout::wrap &&
            (p.name == "spacingX" || p.name == "spacingY")) {
            const auto mode = p.name == "spacingX" ? pr::dxlayout::spacingModeX : pr::dxlayout::spacingModeY;
            if (!marginsOverrideSpacing && layoutPropertyInt(o, mode, pr::dxlayout::fixed, true) == pr::dxlayout::spaceAround) {
                p.readOnly = true;
                propertyLabels[fieldId(id, "/" + token(key)) + ":locked"] = "true";
            }
        }
        if (marginsOverrideSpacing && pr::dxlayout::isSpacingModeField(key)) {
            p.readOnly = true;
            p.tooltip = "子节点设置了外边距，当前按固定间距排列。外边距全部归零或禁用后可继续选择平均分布。";
            propertyLabels[fieldId(id, "/" + token(key)) + ":locked"] = "true";
        }
        if (type == "cc.Layout" && p.name.rfind("padding", 0) == 0 &&
            (p.name == "paddingLeft" || p.name == "paddingRight" ||
             p.name == "paddingTop" || p.name == "paddingBottom")) {
            if (!layoutPaddingHeader) {
                ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
                const auto caption = inspectorLabel("Padding", language_);
                ImGui::TextUnformatted(caption.c_str());
                const auto header = std::to_string(id) + ":layout-padding";
                record(header); propertyLabels[header] = caption;
                layoutPaddingHeader = true;
            }
            // Group captions are presentation only; keep storage paths and tooltips.
            p.label = p.name.substr(7);
            drawValue(id, "/" + token(key), p, propertyValue(o, p), depth + 1);
            continue;
        }
        if (type == "cc.LuaBind" && (p.name == "variablesTable" || p.name == "constVariables")) {
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            const auto* table = ImGui::GetCurrentTable();
            const float y = ImGui::GetCursorScreenPos().y + 4 * scale_;
            const float thickness = std::max(1.0f, ImGui::GetStyle().SeparatorSize);
            ImGui::TablePushBackgroundChannel();
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(table->WorkRect.Min.x, y),
                ImVec2(table->WorkRect.Max.x, y + thickness), ImGui::GetColorU32(ImGuiCol_Separator));
            ImGui::TablePopBackgroundChannel();
            ImGui::Dummy(ImVec2(0, 8 * scale_ + thickness));
        }
        if (labelFontLocked && isLabelManualFontProperty(p.name)) {
            p.readOnly = true;
            p.tooltip = "当前字体方案控制此属性。清除方案后可继续编辑原设置。";
            propertyLabels[fieldId(id, "/" + token(key)) + ":locked"] = "true";
        }
        auto displayed = propertyValue(o, p);
        if (isDx_ && type == "cc.RichText" && p.name == "maxWidth")
            drawDxRichTextSizeMode(id, "/" + token(key), pr::numOr(displayed, 0));
        if (type == "cc.Label" && p.name == "overflow") {
            displayed = labelOverflowForWritingMode(o, displayed);
            if (isDx_ && labelAutoEllipsisEnabled(o)) {
                p.readOnly = true;
                p.tooltip = "自动省略号开启时，Overflow 固定为 CLAMP";
                propertyLabels[fieldId(id, "/" + token(key)) + ":locked"] = "true";
            }
        }
        if (type == "cc.ParticleSystem" && p.name == "custom") displayed = particleCustomEnabled(displayed);
        drawValue(id, "/" + token(key), p, displayed, depth);
        if (dxToggle && p.name == "target") {
            const int target = refId(displayed);
            const auto size = effectiveContentSize && target >= 0 ? effectiveContentSize(target) : ordered_json{};
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(1);
            ImGui::BeginDisabled(!size.is_object());
            if (ImGui::Button("匹配目标尺寸"))
                queue(nodeOfComponent(document_->doc.arr, id), "/_contentSize", size);
            record(fieldId(id, "/target") + ":resize");
            ImGui::EndDisabled();
            itemTooltip("将目标节点当前的内容宽高应用到勾选框。", scale_);
        }
    }
}
void Inspector::referencePicker() {
    if (pickerInvalidated_) {
        const char* name = picker_.property.type == "cc.SpriteFrame" ? "选择引用 · SpriteFrame" :
            fontType(picker_.property.type) ? "选择字体引用" : "选择引用";
        if (ImGui::BeginPopupModal(name)) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); }
        pickerInvalidated_ = false;
        return;
    }
    if (picker_.property.type == "cc.SpriteFrame") spritePicker();
    else if (fontType(picker_.property.type)) fontPicker();
    else legacyReferencePicker();
}
void Inspector::pickerLabels() {
    const bool sprite = picker_.property.type == "cc.SpriteFrame";
    std::string currentCopyName, pendingCopyName, currentPath, pendingPath;
    if (catalog_ && catalog_->ready) {
        const auto currentUuid = picker_.value.is_object() ? picker_.value.value("__uuid__", "") : "";
        const auto pendingUuid = picker_.pending.is_object() ? picker_.pending.value("__uuid__", "") : "";
        for (const auto& c : catalog_->items()) {
            if (c.uuid == currentUuid) {
                picker_.currentLabel = displayPath(c.name);
                std::snprintf(picker_.currentText, sizeof(picker_.currentText), "%s", picker_.currentLabel.c_str());
                if (sprite && c.type == "cc.SpriteFrame") {
                    currentCopyName = spriteFileName(c.name);
                    currentPath = sourceSpriteFile(catalogProject_, c);
                }
                if (!sprite) break;
            }
            if (sprite && c.type == "cc.SpriteFrame") {
                if (c.uuid == pendingUuid) {
                    pendingCopyName = spriteFileName(c.name);
                    pendingPath = sourceSpriteFile(catalogProject_, c);
                }
            }
        }
    }
    // 交给资源管理器的必须是反斜杠路径，这里存下实际使用的值（也供自动化测试断言）。
    picker_.revealCurrent = currentPath.empty() ? "" : nativePath(currentPath);
    picker_.revealPending = pendingPath.empty() ? "" : nativePath(pendingPath);
    if (ImGui::BeginTable("##reference-labels", 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();
        auto label = [&](int column, const char* title, const char* key, char* text, size_t size,
                         const char* copyKey, const std::string& copyName,
                         const char* openKey, const std::string& openPath) {
            ImGui::TableSetColumnIndex(column); ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(title); ImGui::SameLine();
            const float frame = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
            ImGui::SetNextItemWidth(sprite ? std::max(1.0f, ImGui::GetContentRegionAvail().x - (frame + gap) * 2) : -1);
            ImGui::InputText((std::string("##") + key).c_str(), text, size, ImGuiInputTextFlags_ReadOnly);
            record(key);
            if (sprite) {
                ImGui::SameLine(); ImGui::BeginDisabled(copyName.empty());
                copyButton((std::string("##") + copyKey).c_str(), "复制文件名（不含 .png）", copyName.c_str());
                record(copyKey); ImGui::EndDisabled();
                ImGui::SameLine(); ImGui::BeginDisabled(openPath.empty());
                if (folderIconButton((std::string("##") + openKey).c_str(), "打开切图所在目录")) revealInExplorer(openPath);
                record(openKey); ImGui::EndDisabled();
            }
        };
        label(0, "当前引用", "reference-current", picker_.currentText, sizeof(picker_.currentText),
            "reference-copy-current-name", currentCopyName, "reference-open-current-dir", picker_.revealCurrent);
        label(1, "待选引用", "reference-pending", picker_.pendingText, sizeof(picker_.pendingText),
            "reference-copy-pending-name", pendingCopyName, "reference-open-pending-dir", picker_.revealPending);
        ImGui::EndTable();
    }
}
ordered_json searchHistoryJson() {
    ordered_json result = ordered_json::object();
    for (const auto& entry : referenceSearchHistory) if (!entry.second.empty()) result[entry.first] = entry.second;
    return result;
}
void loadSearchHistory(const ordered_json& data) {
    referenceSearchHistory.clear();
    if (!data.is_object()) return;
    for (auto it = data.begin(); it != data.end(); ++it) {
        if (!it.value().is_array()) continue;
        auto& history = referenceSearchHistory[it.key()];
        for (const auto& item : it.value()) {
            if (!item.is_string()) continue;
            const std::string term = trimSearchTerm(item.get<std::string>());
            if (term.empty() || std::find(history.begin(), history.end(), term) != history.end()) continue;
            history.push_back(term);
            if (history.size() >= kReferenceSearchHistoryLimit) break;
        }
    }
}
bool Inspector::takePickerSearchHistoryDirty() {
    const bool dirty = pickerSearchHistoryDirty_;
    pickerSearchHistoryDirty_ = false;
    return dirty;
}
void Inspector::resetPickerSearch() {
    // 每次打开弹窗都从空搜索开始，历史只通过下拉框取回。
    picker_.search[0] = '\0';
    picker_.scrollTop = false;
    picker_.scrollSelection = true;
}
void Inspector::recordPickerSearchTerm() {
    const std::string term = trimSearchTerm(picker_.search);
    if (term.empty()) return;
    auto& history = referenceSearchHistory[referenceSearchType(picker_.property.type)];
    history.erase(std::remove(history.begin(), history.end(), term), history.end());
    history.insert(history.begin(), term);
    if (history.size() > kReferenceSearchHistoryLimit) history.resize(kReferenceSearchHistoryLimit);
    pickerSearchHistoryDirty_ = true;
}
void Inspector::pickerSearchHistoryButton() {
    if (ImGui::ArrowButton("##reference-search-history", ImGuiDir_Down))
        ImGui::OpenPopup("##reference-search-history");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("历史搜索记录");
    record("reference-search-history");
    if (!ImGui::BeginPopup("##reference-search-history")) return;
    const auto found = referenceSearchHistory.find(referenceSearchType(picker_.property.type));
    const std::vector<std::string> empty;
    const auto& history = found == referenceSearchHistory.end() ? empty : found->second;
    if (history.empty()) {
        ImGui::TextDisabled("暂无历史搜索记录");
        record("reference-search-history-empty");
    } else {
        for (size_t i = 0; i < history.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(history[i].c_str(), picker_.search == history[i])) {
                std::snprintf(picker_.search, sizeof(picker_.search), "%s", history[i].c_str());
                picker_.scrollTop = true; picker_.scrollSelection = false;
                ImGui::CloseCurrentPopup();
            }
            record("reference-search-history:" + std::to_string(i));
            ImGui::PopID();
        }
    }
    ImGui::EndPopup();
}
bool Inspector::pickerSearchInput(const char* hint, float width) {
    // 回车提交时 ImGui 会在同一帧先清掉输入框的活动项，所以先记下画控件之前的活动项，
    // 用「进入这一帧时焦点就在搜索框」补上归属判断，避免该帧的回车被当成弹窗级回车。
    const ImGuiID activeBefore = ImGui::GetActiveID();
    ImGuiIO& io = ImGui::GetIO();
    // 回车后保持焦点并全选（ImGui 自带机制，仅对搜索框开口），回车因此只刷新结果、不会落到「确定」上。
    const bool keepActive = io.ConfigInputTextEnterKeepActive;
    io.ConfigInputTextEnterKeepActive = true;
    ImGui::SetNextItemWidth(width);
    const bool changed = ImGui::InputTextWithHint("##reference-search", hint, picker_.search, sizeof(picker_.search));
    io.ConfigInputTextEnterKeepActive = keepActive;
    if (changed) { picker_.scrollTop = true; picker_.scrollSelection = false; }
    const bool active = ImGui::IsItemActive();
    const ImGuiID searchId = ImGui::GetItemID();
    record("reference-search");
    return active || activeBefore == searchId;
}
bool Inspector::pickerSearch(const char* hint) {
    const float frame = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
    // 历史下拉在最左，清除按钮在最右，搜索框吃满中间剩余宽度。
    pickerSearchHistoryButton(); ImGui::SameLine();
    const bool active = pickerSearchInput(hint, std::max(1.0f, ImGui::GetContentRegionAvail().x - frame - gap));
    ImGui::SameLine();
    if (ImGui::Button("×", ImVec2(frame, frame))) {
        picker_.search[0] = '\0'; picker_.scrollTop = true; picker_.scrollSelection = false;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("清除搜索");
    record("reference-search-clear");
    ImGui::Separator();
    return active;
}
void Inspector::pickerDetails() {
    ImGui::SetNextItemOpen(false, ImGuiCond_Appearing);
    const bool details = ImGui::CollapsingHeader("资源详情");
    record("reference-details");
    if (!details) return;
    const float frame = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
    const std::string log = picker_.logText.c_str();
    const size_t newline = log.find('\n');
    std::string path = log.substr(0, newline), uuid = newline == std::string::npos ? "" : log.substr(newline + 1);
    path.push_back('\0'); uuid.push_back('\0');
    ImGui::BeginGroup();
    ImGui::TextUnformatted("路径");
    ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - frame - gap));
    ImGui::InputText("##reference-path", path.data(), path.size(), ImGuiInputTextFlags_ReadOnly);
    record("reference-path"); ImGui::SameLine();
    copyButton("##copy-path", "复制路径", path.c_str());
    record("reference-copy-path");
    ImGui::TextUnformatted("UUID");
    ImGui::InputTextMultiline("##reference-uuid", uuid.data(), uuid.size(),
        ImVec2(std::max(1.0f, ImGui::GetContentRegionAvail().x - frame - gap), ImGui::GetTextLineHeight() * 2 + ImGui::GetStyle().FramePadding.y * 2),
        ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    record("reference-uuid"); ImGui::SameLine();
    copyButton("##copy-uuid", "复制 UUID", uuid.c_str());
    record("reference-copy-uuid");
    ImGui::EndGroup(); record("reference-log");
    copyButton("##reference-copy", "复制路径和 UUID", picker_.logText.c_str());
    record("reference-copy");
}
namespace {
enum class ReferenceAction { None = -1, Clear, Confirm, Cancel };

template <class Record, class Clear>
ReferenceAction referenceActions(bool dx, Record recordButton, Clear clearReference,
                                 ui::DialogEnterPolicy enter = ui::DialogEnterPolicy::RespectInput) {
    const ui::DialogButton buttons[] = {
        {"清除引用", "reference-clear"},
        {"确定", "reference-confirm", ui::kPrimaryButton},
        {"取消", "reference-close"},
    };
    const int first = dx ? 0 : 1;
    if (!dx) {
        if (ImGui::Button(buttons[0].label)) clearReference();
        recordButton(buttons[0].key);
        ImGui::SameLine();
    }
    const int clicked = ui::dialogButtons(recordButton, buttons + first, 3 - first, {1 - first, enter, 2 - first});
    if (clicked < 0) return ReferenceAction::None;
    const auto action = static_cast<ReferenceAction>(clicked + first);
    if (action == ReferenceAction::Clear) clearReference();
    return action;
}
} // namespace

void Inspector::pickerFooter(bool confirm, bool cancel) {
    ImGui::Separator();
    const auto action = referenceActions(isDx_, [&](const char* key) { record(key); },
        [&] { selectPending(nullptr, "None"); setReferenceLog("None"); },
        picker_.nineSliceInputConsumed ? ui::DialogEnterPolicy::Disabled : ui::DialogEnterPolicy::RespectInput);
    confirm = confirm || action == ReferenceAction::Confirm;
    cancel = cancel || action == ReferenceAction::Cancel;
    if (cancel || confirm) { closePicker(confirm && !cancel); ImGui::CloseCurrentPopup(); }
}
void Inspector::fontPicker() {
    if (picker_.requested) { ImGui::OpenPopup("选择字体引用"); picker_.requested = false; }
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const ImVec2 maximum(std::max(300.0f, display.x - 24 * scale_), std::max(300.0f, display.y - 24 * scale_));
    ImGui::SetNextWindowSize(ImVec2(std::min(1040 * scale_, maximum.x), std::min(720 * scale_, maximum.y)), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(680 * scale_, maximum.x), std::min(520 * scale_, maximum.y)), maximum);
    bool windowOpen = true;
    if (!ImGui::BeginPopupModal("选择字体引用", &windowOpen, ImGuiWindowFlags_NoSavedSettings)) {
        if (picker_.open) closePicker(false);
        return;
    }
    picker_.open = true;
    ensureCatalog();
    ensureFontNames();
    pickerLabels();
    const bool searchActive = pickerSearch("搜索字体名称、路径或 UUID");
    bool confirm = false, cancel = false;
    const float gap = ImGui::GetStyle().ItemSpacing.x, frame = ImGui::GetFrameHeight();
    const float bodyHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() - 10 * scale_);
    std::vector<const AssetChoice*> matches;
    int selectedIndex = -1;
    const auto pendingUuid = picker_.pending.is_object() ? picker_.pending.value("__uuid__", "") : "";
    if (ImGui::BeginTable("##reference-body", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("##fonts", ImGuiTableColumnFlags_WidthStretch, 0.52f);
        ImGui::TableSetupColumn("##sample", ImGuiTableColumnFlags_WidthStretch, 0.48f);
        ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
        ImGui::BeginChild("##font-browser", ImVec2(0, bodyHeight));
        const char* filters[] = {"全部", "矢量字体", "位图字体"};
        for (int i = 0; i < 3; ++i) {
            if (i) ImGui::SameLine();
            const bool active = picker_.fontFilter == i;
            ImGui::BeginDisabled((i == 1 && picker_.property.type == "cc.BitmapFont") || (i == 2 && picker_.property.type == "cc.TTFFont"));
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(filters[i])) { picker_.fontFilter = i; picker_.scrollSelection = true; picker_.scrollTop = true; }
            record("font-filter:" + std::to_string(i));
            if (active) ImGui::PopStyleColor();
            ImGui::EndDisabled();
        }
        if (catalog_->ready) {
            const auto query = lower(displayPath(picker_.search));
            for (const auto& c : catalog_->items()) {
                if (!fontType(c.type) || !assetMatches(picker_.property.type, c.type)) continue;
                if (picker_.fontFilter == 1 && c.type != "cc.TTFFont") continue;
                if (picker_.fontFilter == 2 && c.type != "cc.BitmapFont") continue;
                if (!query.empty() && c.searchText.find(query) == std::string::npos) continue;
                if (c.uuid == pendingUuid) selectedIndex = int(matches.size());
                matches.push_back(&c);
            }
        }
        ImGui::TextDisabled("%d 项", int(matches.size()));
        ImGui::BeginChild("##font-choices", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoNavInputs);
        const ImVec2 pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
        controlRects["reference-choices"] = ImVec4(pos.x, pos.y, pos.x + size.x, pos.y + size.y);
        if (picker_.scrollTop) { ImGui::SetScrollY(0); picker_.scrollTop = false; }
        if (!catalog_->ready) ImGui::TextDisabled("正在读取字体...");
        else if (!catalog_->error.empty()) ImGui::TextWrapped("%s", catalog_->error.c_str());
        else if (matches.empty()) ImGui::TextDisabled("没有匹配的字体");
        else {
            const float rowHeight = ImGui::GetTextLineHeightWithSpacing() * 2 + 12 * scale_;
            ImGuiListClipper clipper;
            clipper.Begin(int(matches.size()), rowHeight + ImGui::GetStyle().ItemSpacing.y);
            if (picker_.scrollSelection && selectedIndex >= 0) clipper.IncludeItemByIndex(selectedIndex);
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto& c = *matches[i];
                const bool selected = c.uuid == pendingUuid;
                const bool current = picker_.value.is_object() && picker_.value.value("__uuid__", "") == c.uuid;
                const bool bitmap = c.type == "cc.BitmapFont";
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float width = ImGui::GetContentRegionAvail().x;
                ImGui::PushID(c.uuid.c_str()); ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
                if (ImGui::Selectable("##font", selected, ImGuiSelectableFlags_NoAutoClosePopups | ImGuiSelectableFlags_AllowDoubleClick, ImVec2(width, rowHeight))) {
                    selectPending(ordered_json{{"__uuid__", c.uuid}}, c.name);
                    confirm = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                }
                ImGui::PopItemFlag(); record("asset-choice:" + c.uuid);
                if (selected && picker_.scrollSelection) {
                    ImGui::SetScrollHereY(0.5f); picker_.scrollSelection = false;
                    setReferenceLog(c.path + "\n" + c.uuid);
                }
                auto* draw = ImGui::GetWindowDrawList();
                if (selected) draw->AddRectFilled(p, ImVec2(p.x + width, p.y + rowHeight), IM_COL32(39, 67, 104, 255));
                const float padding = 6 * scale_, leading = 42 * scale_;
                clippedText(draw, ImVec2(p.x + padding, p.y + padding), leading - padding, bitmap ? "123" : "Aa", ImGui::GetColorU32(ImGuiCol_TextDisabled));
                const char* type = bitmap ? "位图字体" : "矢量字体";
                const float typeWidth = ImGui::CalcTextSize(type).x;
                clippedText(draw, ImVec2(p.x + width - typeWidth - padding, p.y + padding), typeWidth, type, ImGui::GetColorU32(ImGuiCol_TextDisabled));
                const float mark = current ? ImGui::CalcTextSize("当前").x + padding : 0;
                clippedText(draw, ImVec2(p.x + leading, p.y + padding), width - leading - typeWidth - padding * 3 - mark, c.name, ImGui::GetColorU32(ImGuiCol_Text));
                if (current) draw->AddText(ImVec2(p.x + width - typeWidth - padding * 2 - mark, p.y + padding), IM_COL32(112, 171, 234, 255), "当前");
                clippedText(draw, ImVec2(p.x + leading, p.y + padding + ImGui::GetTextLineHeightWithSpacing()), width - leading - padding,
                            c.source, ImGui::GetColorU32(ImGuiCol_TextDisabled));
                draw->AddLine(ImVec2(p.x, p.y + rowHeight), ImVec2(p.x + width, p.y + rowHeight), IM_COL32(59, 59, 65, 255));
                ImGui::PopID();
            }
        }
        ImGui::EndChild(); ImGui::EndChild();

        ImGui::TableSetColumnIndex(1);
        ImGui::BeginChild("##font-sample", ImVec2(0, bodyHeight), ImGuiChildFlags_None, ImGuiWindowFlags_AlwaysVerticalScrollbar);
        PreviewInfo preview = previewInfo();
        if (preview.fontPreview && !preview.loading && !pendingUuid.empty()) {
            std::string family;
            {
                std::lock_guard<std::mutex> lock(catalog_->mutex);
                const auto found = catalog_->fontFamilies.find(pendingUuid);
                if (found != catalog_->fontFamilies.end()) family = found->second;
            }
            if (!family.empty()) {
                preview.font.family = family;
                std::lock_guard<std::mutex> lock(previewMutex_);
                if (previewInfo_.serial == preview.serial) previewInfo_.font.family = family;
            }
        }
        if (!preview.loading && preview.fontPreview && preview.serial != picker_.sampleSerial) {
            picker_.sampleSerial = preview.serial;
            if (!picker_.sampleEdited && !preview.font.text.empty()) {
                std::snprintf(picker_.sample, sizeof(picker_.sample), "%s", preview.font.text.c_str());
                picker_.samplePreset = preview.font.preset;
            }
        }
        ImGui::TextUnformatted("文字试样");
        bool changed = false;
        const char* presets[] = {"当前文本", "中文", "字母", "数字"};
        const char* samples[] = {picker_.originalSample.c_str(), "中文字体测试", "AaBbCc XxYyZz", "0123456789+-"};
        const float presetWidth = std::max(1.0f, (ImGui::GetContentRegionAvail().x - gap * 3) / 4);
        for (int i = 0; i < 4; ++i) {
            if (i) ImGui::SameLine();
            ImGui::BeginDisabled(i == 0 && picker_.originalSample.empty());
            const bool active = picker_.samplePreset == i;
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(presets[i], ImVec2(presetWidth, 0))) {
                std::snprintf(picker_.sample, sizeof(picker_.sample), "%s", samples[i]);
                picker_.samplePreset = i; picker_.sampleEdited = changed = true;
            }
            record("font-preset:" + std::to_string(i));
            if (active) ImGui::PopStyleColor();
            ImGui::EndDisabled();
        }
        ImGui::TextUnformatted("预览文字");
        if (ImGui::InputTextMultiline("##font-text", picker_.sample, sizeof(picker_.sample),
            ImVec2(-1, ImGui::GetTextLineHeight() * 2 + ImGui::GetStyle().FramePadding.y * 2))) {
            picker_.sampleEdited = changed = true; picker_.samplePreset = -1;
        }
        record("font-sample-text");
        ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted("字号"); ImGui::SameLine();
        ImGui::SetNextItemWidth(std::min(120 * scale_, ImGui::GetContentRegionAvail().x));
        if (ImGui::InputFloat("##font-size", &picker_.sampleSize, 1, 8, "%.0f px")) {
            if (!std::isfinite(picker_.sampleSize)) picker_.sampleSize = 32;
            picker_.sampleSize = std::clamp(picker_.sampleSize, 8.0f, 128.0f);
            changed = true;
        }
        record("font-sample-size");
        controlRects["font-sample-size"].z -= (frame + ImGui::GetStyle().ItemInnerSpacing.x) * 2;
        if (ImGui::GetContentRegionAvail().x > 120 * scale_) ImGui::SameLine();
        ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted("背景"); ImGui::SameLine();
        for (int i = 0; i < 2; ++i) {
            if (i) ImGui::SameLine();
            ImGui::PushID(i);
            const ImVec4 color = i ? ImVec4(0.93f, 0.93f, 0.95f, 1) : ImVec4(0.09f, 0.09f, 0.11f, 1);
            if (ImGui::ColorButton("##font-background", color, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, ImVec2(frame, frame))) {
                picker_.lightBackground = i != 0; changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", i ? "浅色背景" : "深色背景");
            if (picker_.lightBackground == (i != 0)) {
                auto* draw = ImGui::GetWindowDrawList();
                draw->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), IM_COL32(76, 142, 240, 255), 2, 0, 2 * scale_);
            }
            record("font-background:" + std::to_string(i)); ImGui::PopID();
        }
        const bool detailsOpen = ImGui::GetStateStorage()->GetBool(ImGui::GetID("资源详情"), false);
        const float reserve = ImGui::GetTextLineHeightWithSpacing() * 6 +
            (detailsOpen ? ImGui::GetTextLineHeightWithSpacing() * 6 + ImGui::GetFrameHeightWithSpacing() * 2 : 0);
        const float canvas = std::max(64 * scale_, std::min(240 * scale_, ImGui::GetContentRegionAvail().y - reserve));
        const ImVec4 background = picker_.lightBackground ? ImVec4(0.93f, 0.93f, 0.95f, 1) : ImVec4(0.09f, 0.09f, 0.11f, 1);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
        ImGui::BeginChild("##font-preview-canvas", ImVec2(0, canvas));
        const ImVec2 viewport = ImGui::GetWindowSize(), padding = ImGui::GetStyle().WindowPadding;
        // Reserve scrollbar width consistently while an async result changes the content height.
        const int width = std::max(32, int(viewport.x - padding.x * 2 - ImGui::GetStyle().ScrollbarSize));
        const int height = std::max(32, int(viewport.y - padding.y * 2));
        if (picker_.sampleWidth != width || picker_.sampleHeight != height || picker_.sampleScale != scale_) {
            picker_.sampleWidth = width; picker_.sampleHeight = height; picker_.sampleScale = scale_; changed = true;
        }
        if (!preview.active) ImGui::TextDisabled("未选择字体");
        else if (preview.loading || changed) ImGui::TextDisabled("正在生成试样...");
        else if (!preview.error.empty()) ImGui::TextWrapped("%s", preview.error.c_str());
        else if (!preview.font.hasGlyphs) ImGui::TextDisabled(picker_.sample[0] ? "没有可预览的字形" : "预览文字为空");
        else if (previewTexture_) { ImGui::Image(previewTexture_, ImVec2(float(preview.width), float(preview.height))); record("reference-preview"); }
        ImGui::EndChild(); ImGui::PopStyleColor();
        if (changed && picker_.pending.is_object()) startPreview(picker_.pending, picker_.pendingLabel);
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##font-preview-name", picker_.pendingText, sizeof(picker_.pendingText), ImGuiInputTextFlags_ReadOnly);
        const std::string fontLine = preview.font.nativeSize ? preview.font.type + " · 原生字号 " + std::to_string(preview.font.nativeSize) + " px" :
            preview.font.family.empty() ? "" : preview.font.type + " · " + preview.font.family;
        clippedText(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail().x, fontLine, ImGui::GetColorU32(ImGuiCol_TextDisabled));
        ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeight()));
        if (preview.font.glyphCount) ImGui::TextDisabled("包含 %zu 个字形", preview.font.glyphCount);
        else ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeight()));
        if (!preview.font.missing.empty()) {
            ImGui::TextWrapped("缺少字形：%s", preview.font.missing.c_str()); record("font-missing-glyphs");
        }
        ImGui::Separator(); pickerDetails();
        ImGui::EndChild(); ImGui::EndTable();
    }
    if (!matches.empty() && (!ImGui::IsAnyItemActive() || searchActive)) {
        int step = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) step = -1;
        else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) step = 1;
        if (step) {
            const int index = selectedIndex < 0 ? (step > 0 ? 0 : int(matches.size()) - 1) : std::clamp(selectedIndex + step, 0, int(matches.size()) - 1);
            selectPending(ordered_json{{"__uuid__", matches[index]->uuid}}, matches[index]->name);
            picker_.scrollSelection = true;
        }
    }
    // 搜索框里按回车只刷新结果；只有搜索框没在编辑时，回车才落到「确定」上。
    if (searchActive && !picker_.nineSliceInputConsumed && ui::consumeModalInputEnter()) {
        picker_.scrollTop = true;
        picker_.scrollSelection = false;
    }
    pickerFooter(confirm, cancel);
    ImGui::EndPopup();
}
void Inspector::legacyReferencePicker() {
    if (picker_.requested) { ImGui::OpenPopup("选择引用"); picker_.requested = false; }
    ImGui::SetNextWindowSize(ImVec2(760 * scale_, 560 * scale_), ImGuiCond_Appearing);
    bool windowOpen = true;
    if (!ImGui::BeginPopupModal("选择引用", &windowOpen, ImGuiWindowFlags_NoSavedSettings)) {
        if (picker_.open) closePicker(false);
        return;
    }
    picker_.open = true;
    const ImVec2 windowPos = ImGui::GetWindowPos(), windowSize = ImGui::GetWindowSize();
    controlRects["reference-window"] = ImVec4(windowPos.x, windowPos.y,
        windowPos.x + windowSize.x, windowPos.y + windowSize.y);
    const bool generic = picker_.property.type.empty() || picker_.property.type == "Object";
    if (generic) {
        int mode = picker_.genericAsset ? 1 : 0;
        ImGui::RadioButton("节点/组件", &mode, 0); ImGui::SameLine(); ImGui::RadioButton("资源", &mode, 1);
        picker_.genericAsset = mode == 1;
    }
    const bool asset = generic ? picker_.genericAsset : isAssetType(picker_.property.type) ||
        (picker_.value.is_object() && picker_.value.contains("__uuid__"));
    if (asset) ensureCatalog();

    // 所有节点都保留在层级树中。禁用节点仍可展开，保留层级关系。
    if (!asset) {
        const bool searchActive = pickerSearch("搜索节点名称、路径或类型");
        const auto query = lower(displayPath(picker_.search));
        const auto expected = picker_.property.type == "Object" ? "" : picker_.property.type;
        auto canSelectNode = [&](int id) {
            std::string reason;
            return (expected.empty() || expected == "cc.Node") &&
                !nodeReferenceCandidates(picker_.id, picker_.property, id, reason).empty();
        };
        auto canSelectComponent = [&](int id) {
            if (!document_->validObject(id) || !isComponent(document_->doc.arr[id])) return false;
            const auto type = objectType(document_->doc.arr[id]);
            if (isDx_ && !dxScrollbarReferenceError(document_->doc.arr, picker_.id, picker_.property.name, id).empty())
                return false;
            if (expected.empty() || expected == "cc.Component") return true;
            return isAssignable(type, expected);
        };
        struct ReferenceInfo {
            std::string name, type, path, copy;
            bool valid = true;
        };
        auto describe = [&](const ordered_json& value) {
            ReferenceInfo out;
            if (value.is_null()) {
                out.name = "None"; out.type = "无"; out.path = "（未设置）"; out.copy = "None";
                return out;
            }
            const int id = refId(value);
            if (!document_->validObject(id)) {
                out.name = "无法解析的引用"; out.type = "未知"; out.path = value.dump();
                out.copy = value.dump(); out.valid = false;
                return out;
            }
            const auto& object = document_->doc.arr[id];
            out.type = objectType(object);
            if (isNode(object)) {
                out.name = object.value("_name", "(unnamed)");
                out.path = displayPath(nodePath(document_->doc.arr, id));
                out.copy = out.path;
            } else {
                const int owner = nodeOfComponent(document_->doc.arr, id);
                out.name = out.type.empty() ? "组件" : out.type;
                out.path = owner >= 0 ? displayPath(nodePath(document_->doc.arr, owner)) : "（未挂载）";
                out.copy = owner >= 0 ? out.path + "\\" + out.name : out.name;
            }
            return out;
        };
        auto nodeSelfMatch = [&](int id) {
            if (query.empty()) return true;
            const auto& node = document_->doc.arr[id];
            const std::string haystack = lower(displayPath(node.value("_name", "") + " " +
                nodePath(document_->doc.arr, id)));
            if (haystack.find(query) != std::string::npos) return true;
            for (int component : compIds(document_->doc.arr, id)) {
                if (!document_->validObject(component)) continue;
                const auto text = lower(objectType(document_->doc.arr[component]) + " " +
                    nodePath(document_->doc.arr, id));
                if (text.find(query) != std::string::npos) return true;
            }
            return false;
        };
        auto subtreeMatch = [&](auto&& self, int id) -> bool {
            if (nodeSelfMatch(id)) return true;
            for (int component : compIds(document_->doc.arr, id)) {
                if (!document_->validObject(component)) continue;
                const auto text = lower(objectType(document_->doc.arr[component]) + " " +
                    nodePath(document_->doc.arr, id));
                if (text.find(query) != std::string::npos) return true;
            }
            for (int child : childIds(document_->doc.arr, id)) if (self(self, child)) return true;
            return false;
        };
        const int pendingId = refId(picker_.pending);
        const int root = rootId(document_->doc.arr);
        auto pendingUnder = [&](int node) {
            int target = pendingId;
            if (target >= 0 && document_->validObject(target) && !isNode(document_->doc.arr[target]))
                target = nodeOfComponent(document_->doc.arr, target);
            std::set<int> visited;
            while (target >= 0 && document_->validObject(target) && visited.insert(target).second) {
                if (target == node) return true;
                target = parentNodeId(document_->doc.arr, target);
            }
            return false;
        };
        bool confirm = false;
        bool cancel = false;
        int matched = 0;
        const float frame = ImGui::GetFrameHeight();
        const auto& style = ImGui::GetStyle();
        const float footerHeight = frame + style.ItemSpacing.y * 2 + style.CellPadding.y * 2 +
            std::max(1.0f, style.SeparatorSize);
        const float bodyHeight = std::max(160.0f * scale_, ImGui::GetContentRegionAvail().y - footerHeight);
        if (ImGui::BeginTable("##reference-tree-body", 2,
                              ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable)) {
            ImGui::TableSetupColumn("##reference-tree", ImGuiTableColumnFlags_WidthStretch, 0.64f);
            ImGui::TableSetupColumn("##reference-selected", ImGuiTableColumnFlags_WidthStretch, 0.36f);
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            ImGui::BeginChild("##reference-tree", ImVec2(0, bodyHeight), ImGuiChildFlags_Borders);
            const ImVec2 treePos = ImGui::GetWindowPos(), treeSize = ImGui::GetWindowSize();
            controlRects["reference-choices"] = ImVec4(treePos.x, treePos.y, treePos.x + treeSize.x, treePos.y + treeSize.y);
            if (picker_.scrollTop) { ImGui::SetScrollY(0); picker_.scrollTop = false; }
            ImGui::TextDisabled("可选节点/组件");
            const float noneHeight = ImGui::GetTextLineHeightWithSpacing() + 6 * scale_;
            const bool noneSelected = picker_.pending.is_null();
            if (ImGui::Selectable("None", noneSelected, ImGuiSelectableFlags_AllowDoubleClick |
                                  ImGuiSelectableFlags_NoAutoClosePopups, ImVec2(-1, noneHeight))) {
                selectPending(nullptr, "None");
                confirm = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            }
            record("node-choice:None");

            auto drawComponent = [&](int component, int depth, bool ancestorMatch) {
                if (!document_->validObject(component)) return;
                const auto type = objectType(document_->doc.arr[component]);
                const std::string path = displayPath(nodePath(document_->doc.arr, nodeOfComponent(document_->doc.arr, component)));
                const std::string searchText = lower(type + " " + path);
                const bool matches = query.empty() || ancestorMatch || searchText.find(query) != std::string::npos;
                if (!matches) return;
                const bool selectable = canSelectComponent(component);
                const bool selected = pendingId == component;
                const bool current = refId(picker_.value) == component;
                ++matched;
                ImGui::PushID(std::string("component:" + std::to_string(component)).c_str());
                if (!selectable) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen |
                    ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
                if (selected) flags |= ImGuiTreeNodeFlags_Selected;
                const bool open = ImGui::TreeNodeEx("component", flags, "%s", type.c_str());
                record("node-choice:" + std::to_string(component));
                if (selectable && ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
                    selectPending(mkRef(component), referenceName(mkRef(component)));
                    confirm = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                }
                if (current || selected) {
                    const char* mark = current && selected ? "当前 · 待选" : current ? "当前" : "待选";
                    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                    const ImVec2 size = ImGui::CalcTextSize(mark);
                    ImGui::GetWindowDrawList()->AddText(ImVec2(max.x - size.x - 8 * scale_, min.y +
                        (max.y - min.y - size.y) * 0.5f), current && selected ? IM_COL32(116, 174, 232, 255) :
                        current ? IM_COL32(145, 145, 154, 255) : IM_COL32(111, 190, 147, 255), mark);
                }
                if (!selectable) ImGui::PopStyleColor();
                ImGui::PopID();
            };
            auto drawNode = [&](auto&& self, int node, bool ancestorMatch) -> void {
                if (!document_->validObject(node) || !isNode(document_->doc.arr[node])) return;
                const bool selfMatch = nodeSelfMatch(node);
                const bool branchMatch = query.empty() || ancestorMatch || subtreeMatch(subtreeMatch, node);
                if (!branchMatch) return;
                const bool revealChildren = query.empty() || ancestorMatch || selfMatch;
                const auto children = childIds(document_->doc.arr, node);
                const auto components = compIds(document_->doc.arr, node);
                const bool hasChildren = !children.empty() || !components.empty();
                const bool selectable = canSelectNode(node);
                const bool selected = pendingId == node;
                const bool current = refId(picker_.value) == node;
                if (selectable && (query.empty() || selfMatch || ancestorMatch)) ++matched;
                ImGui::PushID(std::string("node:" + std::to_string(node)).c_str());
                if (!selectable) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
                if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
                if (selected) flags |= ImGuiTreeNodeFlags_Selected;
                if (!query.empty() && hasChildren && branchMatch) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
                if (query.empty() && picker_.scrollSelection && hasChildren &&
                    (node == root || pendingUnder(node))) {
                    ImGui::SetNextItemOpen(true, ImGuiCond_Always);
                }
                const std::string name = document_->doc.arr[node].value("_name", "(unnamed)");
                const bool open = ImGui::TreeNodeEx("node", flags, "%s", name.c_str());
                record("node-choice:" + std::to_string(node));
                if (selectable && ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
                    selectPending(mkRef(node), referenceName(mkRef(node)));
                    confirm = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                }
                if (selected && picker_.scrollSelection) {
                    ImGui::SetScrollHereY(0.5f); picker_.scrollSelection = false;
                }
                if (node == root && pendingId < 0 && picker_.scrollSelection) picker_.scrollSelection = false;
                if (current || selected) {
                    const char* mark = current && selected ? "当前 · 待选" : current ? "当前" : "待选";
                    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                    const ImVec2 size = ImGui::CalcTextSize(mark);
                    ImGui::GetWindowDrawList()->AddText(ImVec2(max.x - size.x - 8 * scale_, min.y +
                        (max.y - min.y - size.y) * 0.5f), current && selected ? IM_COL32(116, 174, 232, 255) :
                        current ? IM_COL32(145, 145, 154, 255) : IM_COL32(111, 190, 147, 255), mark);
                }
                if (!selectable) ImGui::PopStyleColor();
                ImGui::PopID();
                if (open && hasChildren) {
                    for (int component : components) drawComponent(component, 0, revealChildren);
                    for (int child : children) self(self, child, revealChildren);
                    ImGui::TreePop();
                }
            };
            if (root >= 0) drawNode(drawNode, root, false);
            if (matched == 0) ImGui::TextDisabled("没有匹配的可选节点或组件");
            ImGui::EndChild();

            ImGui::TableSetColumnIndex(1);
            ImGui::BeginChild("##reference-selected", ImVec2(0, bodyHeight), ImGuiChildFlags_Borders);
            ImGui::TextUnformatted("选中项");
            ImGui::Separator();
            const auto selectedInfo = describe(picker_.pending);
            ImGui::TextUnformatted("名称");
            ImGui::TextWrapped("%s", selectedInfo.name.c_str());
            ImGui::TextUnformatted("类型");
            ImGui::TextWrapped("%s", selectedInfo.type.c_str());
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("所属路径");
            ImGui::SameLine();
            copyButton("##reference-copy-path", "复制路径", selectedInfo.copy.c_str());
            record("reference-copy-path");
            std::string selectedPath = selectedInfo.path;
            selectedPath.push_back('\0');
            ImGui::InputTextMultiline("##reference-selected-path", selectedPath.data(), selectedPath.size(),
                ImVec2(-1, std::max(frame, ImGui::GetContentRegionAvail().y)),
                ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
            record("reference-selected-path");
            ImGui::EndChild();
            ImGui::EndTable();
        }
        ImGui::Separator();
        const auto action = referenceActions(isDx_, [&](const char* key) { record(key); },
            [&] { selectPending(nullptr, "None"); setReferenceLog("None"); });
        confirm = confirm || action == ReferenceAction::Confirm;
        cancel = cancel || action == ReferenceAction::Cancel;
        // 搜索框里按回车只刷新结果；只有搜索框没在编辑时，回车才落到「确定」上。
        if (searchActive && ui::consumeModalInputEnter()) {
            picker_.scrollTop = true; picker_.scrollSelection = false;
        }
        if (cancel || confirm) { closePicker(confirm && !cancel); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
        return;
    }

    ImGui::TextUnformatted(picker_.property.type == "cc.SpriteFrame" ? "当前 Sprite Frame" : "当前引用");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##reference-current", picker_.pendingText, sizeof(picker_.pendingText), ImGuiInputTextFlags_ReadOnly);
    record("reference-current");

    const float clearWidth = ImGui::CalcTextSize("清空").x + ImGui::GetStyle().FramePadding.x * 2;
    // 历史下拉在最左，清空按钮在最右，搜索框吃满中间剩余宽度。
    pickerSearchHistoryButton(); ImGui::SameLine();
    const bool searchActive = pickerSearchInput(
        "搜索", std::max(100.0f, ImGui::GetContentRegionAvail().x - clearWidth - ImGui::GetStyle().ItemSpacing.x));
    ImGui::SameLine();
    if (ImGui::Button("清空", ImVec2(clearWidth, 0))) {
        picker_.search[0] = '\0'; picker_.scrollTop = true; picker_.scrollSelection = false;
    }
    record("reference-search-clear");
    ImGui::Separator();
    const auto query = lower(displayPath(picker_.search));
    const float logHeight = ImGui::GetTextLineHeight() * 4 + ImGui::GetStyle().FramePadding.y * 2;
    const float footerHeight = logHeight + ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeightWithSpacing() +
                               ImGui::GetStyle().ItemSpacing.y * 3 + 2;
    const float bodyHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y - footerHeight);
    {
        ImGui::BeginChild("##choices", ImVec2(0, bodyHeight), ImGuiChildFlags_Borders);
        const ImVec2 choicesPos = ImGui::GetWindowPos(), choicesSize = ImGui::GetWindowSize();
        controlRects["reference-choices"] = ImVec4(choicesPos.x, choicesPos.y,
            choicesPos.x + choicesSize.x, choicesPos.y + choicesSize.y);
        if (picker_.scrollTop) { ImGui::SetScrollY(0); picker_.scrollTop = false; }
        if (asset) {
            if (!catalog_->ready) ImGui::TextDisabled("正在读取资源...");
            else {
                std::lock_guard<std::mutex> lock(catalog_->mutex);
                if (!catalog_->error.empty()) ImGui::TextWrapped("%s", catalog_->error.c_str());
                int matched = 0;
                for (const auto& c : catalog_->items()) {
                    if (!assetMatches(picker_.property.type, c.type)) continue;
                    if (picker_.property.name == dxbutton::hoverAnimationAtlas &&
                        lower(u8path(c.path).extension().u8string()) != ".plist") continue;
                    if (!query.empty() && lower(displayPath(c.name + " " + c.path + " " + c.uuid)).find(query) == std::string::npos) continue;
                    ++matched; ImGui::PushID(c.uuid.c_str());
                    const bool selected = picker_.pending.is_object() && picker_.pending.value("__uuid__", "") == c.uuid;
                    const auto name = displayPath(c.name);
                    if (ImGui::Selectable(name.c_str(), selected)) selectPending(ordered_json{{"__uuid__", c.uuid}}, name);
                    record("asset-choice:" + c.uuid);
                    // 保留最近悬停的信息，鼠标移到日志区后仍能选中、复制。
                    if (ImGui::IsItemHovered()) setReferenceLog(c.path + "\n" + c.uuid);
                    ImGui::PopID();
                }
                if (!matched) ImGui::TextDisabled("没有匹配的资源");
            }
        } else {
            int matched = 0;
            for (size_t i = 0; i < document_->doc.arr.size(); ++i) {
                const auto& o = document_->doc.arr[i]; const auto t = objectType(o);
                const auto expected = picker_.property.type == "Object" ? "" : picker_.property.type;
                if (expected == "cc.Node" ? t != "cc.Node" :
                    (!expected.empty() && expected != "cc.Component" && !isAssignable(t, expected))) continue;
                if (expected == "cc.Component" && (t == "cc.Node" || nodeOfComponent(document_->doc.arr, int(i)) < 0)) continue;
                if (expected.empty() || expected == "cc.Component")
                    if (t == "cc.Prefab" || t == "cc.PrefabInfo" || (t != "cc.Node" && nodeOfComponent(document_->doc.arr, int(i)) < 0)) continue;
                if (objectType(document_->doc.arr[picker_.id]) == "cc.Widget" && picker_.property.name == "target") {
                    bool ancestor = false;
                    for (int n = nodeOfComponent(document_->doc.arr, picker_.id), count = 0; n >= 0 && count++ < int(document_->doc.arr.size());) {
                        n = parentNodeId(document_->doc.arr, n); if (n == int(i)) { ancestor = true; break; }
                    }
                    if (!ancestor) continue;
                }
                const auto display = displayPath(referenceName(mkRef(int(i))));
                if (!query.empty() && lower(display).find(query) == std::string::npos) continue;
                ++matched; ImGui::PushID(int(i));
                const bool selected = refId(picker_.pending) == int(i);
                if (ImGui::Selectable(display.c_str(), selected)) selectPending(mkRef(int(i)), display);
                record("node-choice:" + std::to_string(i));
                if (ImGui::IsItemHovered()) setReferenceLog(display);
                ImGui::PopID();
            }
            if (!matched) ImGui::TextDisabled("没有匹配的节点或组件");
        }
        ImGui::EndChild();
    }
    ImGui::Separator();
    ImGui::TextUnformatted("日志");
    ImGui::InputTextMultiline("##reference-log", picker_.logText.data(), picker_.logText.size(),
        ImVec2(ImGui::GetContentRegionAvail().x, logHeight),
        ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    record("reference-log");
    const auto action = referenceActions(isDx_, [&](const char* key) { record(key); },
        [&] { selectPending(nullptr, "None"); setReferenceLog("None"); });
    // 搜索框里按回车只刷新结果，不选中也不关闭弹窗。
    if (searchActive && ui::consumeModalInputEnter()) {
        picker_.scrollTop = true; picker_.scrollSelection = false;
    }
    if (action == ReferenceAction::Cancel) { closePicker(false); ImGui::CloseCurrentPopup(); }
    else if (action == ReferenceAction::Confirm) { closePicker(true); ImGui::CloseCurrentPopup(); }
    ImGui::EndPopup();
}
void Inspector::drawAtlasTree(const AtlasTreeNode& node) {
    for (const auto& entry : node.children) {
        const AtlasTreeNode& child = entry.second;
        ImGui::PushID(child.id.c_str());
        const bool selected = picker_.atlasFilter == child.id;
        const std::string label = child.label + " (" + std::to_string(child.frames) + ")";
        if (child.directory) {
            // 展开箭头独立成一个按钮，只改展开状态；行内文本用 Selectable 只改筛选。
            bool& open = picker_.treeOpen[child.id];
            if (ImGui::ArrowButton("##toggle", open ? ImGuiDir_Down : ImGuiDir_Right)) open = !open;
            record("atlas-toggle:" + child.id);
            ImGui::SameLine(0, 4 * scale_);
            if (ImGui::Selectable(label.c_str(), selected)) {
                picker_.search[0] = '\0';
                picker_.atlasFilter = child.id;
                picker_.scrollSelection = true; picker_.scrollTop = true;
                picker_.atlasScrollSelection = false;
            }
            record("atlas-choice:" + child.id);
            if (selected && picker_.atlasScrollSelection) {
                ImGui::SetScrollHereY(0.5f);
                picker_.atlasScrollSelection = false;
            }
            if (open) {
                ImGui::Indent(16 * scale_);
                drawAtlasTree(child);
                ImGui::Unindent(16 * scale_);
            }
        } else {
            // 叶子没有箭头，用等宽占位保持与目录同级对齐。
            ImGui::Dummy(ImVec2(ImGui::GetFrameHeight(), 0));
            ImGui::SameLine(0, 4 * scale_);
            if (ImGui::Selectable(label.c_str(), selected)) {
                picker_.search[0] = '\0';
                picker_.atlasFilter = child.id;
                picker_.scrollSelection = true; picker_.scrollTop = true;
                picker_.atlasScrollSelection = false;
            }
            record("atlas-choice:" + child.id);
            if (selected && picker_.atlasScrollSelection) {
                ImGui::SetScrollHereY(0.5f);
                picker_.atlasScrollSelection = false;
            }
        }
        ImGui::PopID();
    }
}
void Inspector::spritePicker() {
    if (picker_.requested) { ImGui::OpenPopup("选择引用 · SpriteFrame"); picker_.requested = false; }
    const auto* viewport = ImGui::GetMainViewport();
    const ImVec2 maximum(std::max(1.0f, viewport->WorkSize.x - 64 * scale_),
                        std::max(1.0f, viewport->WorkSize.y - 64 * scale_));
    const bool viewportResized = picker_.spriteDialogWorkSize.x != viewport->WorkSize.x ||
                                 picker_.spriteDialogWorkSize.y != viewport->WorkSize.y;
    picker_.spriteDialogWorkSize = viewport->WorkSize;
    // Follow the host on open/resize; retain manual placement between resizes.
    const ImGuiCond cond = viewportResized ? ImGuiCond_Always : ImGuiCond_Appearing;
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), cond, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(maximum, cond);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(680 * scale_, maximum.x), std::min(480 * scale_, maximum.y)), maximum);
    bool windowOpen = true;
    if (!ImGui::BeginPopupModal("选择引用 · SpriteFrame", &windowOpen, ImGuiWindowFlags_NoSavedSettings)) {
        if (picker_.open) closePicker(false);
        return;
    }
    const ImVec2 windowPos = ImGui::GetWindowPos(), windowSize = ImGui::GetWindowSize();
    controlRects["reference-window"] = ImVec4(windowPos.x, windowPos.y, windowPos.x + windowSize.x, windowPos.y + windowSize.y);
    picker_.open = true;
    picker_.nineSliceInputConsumed = false;
    if (!picker_.nineSliceLoaded && picker_.pending.is_object())
        loadNineSliceEditor(picker_.pending.value("__uuid__", ""));
    ensureCatalog();
    bool confirm = false, cancel = false;
    pickerLabels();
    const float gap = ImGui::GetStyle().ItemSpacing.x, frame = ImGui::GetFrameHeight();
    const bool searchActive = pickerSearch("搜索名称、路径或 UUID");

    std::vector<const AssetChoice*> matches;
    AtlasTreeNode atlasTree;
    int totalFrames = 0, hiddenByAtlas = 0;
    if (catalog_->ready) {
        const auto currentUuid = picker_.value.is_object() ? picker_.value.value("__uuid__", "") : "";
        std::string currentAtlas;
        // 图集身份用已规范化的相对来源路径（= 树的节点 ID），跨盘符/分隔符都稳定。
        std::set<std::string> atlasSources, atlasDirs;
        for (const auto& c : catalog_->items()) {
            if (c.type != "cc.SpriteFrame") continue;
            ++totalFrames;
            if (c.uuid == currentUuid) currentAtlas = c.source;
            atlasSources.insert(c.source);
            insertAtlasSource(atlasTree, c.source);
            for (size_t pos = c.source.find('\\'); pos != std::string::npos; pos = c.source.find('\\', pos + 1))
                atlasDirs.insert(c.source.substr(0, pos));
        }
        for (const auto& c : catalog_->items()) if (c.uuid == currentUuid) {
            picker_.currentLabel = displayPath(c.name);
            std::snprintf(picker_.currentText, sizeof(picker_.currentText), "%s", picker_.currentLabel.c_str());
            break;
        }
        // 打开窗口时定位当前引用所在图集并自动展开其全部父目录；定位不到或图集已失效时退回「全部」。
        if (!picker_.atlasReady) {
            picker_.atlasFilter = currentAtlas;
            picker_.atlasReady = true;
            picker_.treeOpen.clear();
            for (size_t pos = currentAtlas.find('\\'); pos != std::string::npos; pos = currentAtlas.find('\\', pos + 1))
                picker_.treeOpen[currentAtlas.substr(0, pos)] = true;
            // 目录多时定位到的图集在可视区外，展开后同时滚到它，省去手动滚动查找。
            // 只在打开这一帧请求一次，避免每帧强制回滚、影响用户自己滚动左树。
            picker_.atlasScrollSelection = !currentAtlas.empty();
        }
        if (!picker_.atlasFilter.empty() && !atlasSources.count(picker_.atlasFilter) &&
            !atlasDirs.count(picker_.atlasFilter)) picker_.atlasFilter.clear();
        const auto query = lower(displayPath(picker_.search));
        for (const auto& c : catalog_->items()) {
            if (c.type != "cc.SpriteFrame") continue;
            if (!query.empty() && c.searchText.find(query) == std::string::npos) continue;
            if (query.empty() && !atlasFilterMatches(picker_.atlasFilter, c.source)) { ++hiddenByAtlas; continue; }
            matches.push_back(&c);
        }
    }
    const std::string pendingUuid = picker_.pending.is_object() ? picker_.pending.value("__uuid__", "") : "";
    int selectedIndex = -1;
    for (int i = 0; i < int(matches.size()); ++i) if (matches[i]->uuid == pendingUuid) { selectedIndex = i; break; }
    const float bodyHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() - 10 * scale_);
    int columns = 1;
    std::vector<std::string> requested;
    if (ImGui::BeginTable("##reference-body", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("##atlases", ImGuiTableColumnFlags_WidthStretch, 0.22f);
        ImGui::TableSetupColumn("##browser", ImGuiTableColumnFlags_WidthStretch, 0.52f);
        ImGui::TableSetupColumn("##preview", ImGuiTableColumnFlags_WidthStretch, 0.26f);
        // Reserve the complete title/zoom row and two labeled inputs even in a narrow dialog.
        const float zoomWidth = ImGui::CalcTextSize("预览").x + ImGui::CalcTextSize("适应").x +
            ImGui::CalcTextSize("1×").x + ImGui::CalcTextSize("2×").x + ImGui::CalcTextSize("4×").x +
            ImGui::GetStyle().FramePadding.x * 8 + gap * 4;
        const float fieldsWidth = 2 * ImGui::CalcTextSize("左边距（px）").x + gap;
        const float minimumPreviewWidth = std::max(zoomWidth, fieldsWidth) +
            ImGui::GetStyle().ScrollbarSize + ImGui::GetStyle().CellPadding.x * 2 + gap;
        auto* table = ImGui::GetCurrentTable();
        if (table->MinColumnWidth > 0 && table->Columns[2].WidthGiven < minimumPreviewWidth)
            ImGui::TableSetColumnWidth(1, table->Columns[1].WidthGiven -
                (minimumPreviewWidth - table->Columns[2].WidthGiven));
        ImGui::TableNextRow();
        // 左列：图集文件树，「全部」置顶；目录节点递归筛选，叶子节点只筛选该图集。
        ImGui::TableSetColumnIndex(0);
        ImGui::BeginChild("##reference-atlases", ImVec2(0, bodyHeight), ImGuiChildFlags_Borders);
        ImGui::TextUnformatted("图集");
        ImGui::Separator();
        if (ImGui::Selectable(("全部 (" + std::to_string(totalFrames) + ")").c_str(), picker_.atlasFilter.empty())) {
            picker_.search[0] = '\0';
            picker_.atlasFilter.clear(); picker_.scrollSelection = true; picker_.scrollTop = true;
            picker_.atlasScrollSelection = false;
        }
        record("atlas-choice:all");
        if (catalog_->ready)
            drawAtlasTree(atlasTree);
        picker_.atlasTreeScrollY = ImGui::GetScrollY();
        ImGui::EndChild();
        // 中列：缩略图网格。
        ImGui::TableSetColumnIndex(1);
        ImGui::BeginChild("##reference-browser", ImVec2(0, bodyHeight));
        if (ui::viewButton("##grid-view", picker_.grid, true)) { picker_.grid = true; picker_.scrollSelection = true; }
        record("reference-grid"); ImGui::SameLine();
        if (ui::viewButton("##list-view", !picker_.grid, false)) { picker_.grid = false; picker_.scrollSelection = true; }
        record("reference-list"); ImGui::SameLine();
        ImGui::SetNextItemWidth(std::min(140 * scale_, ImGui::GetContentRegionAvail().x));
        if (ImGui::SliderFloat("缩略图", &picker_.thumbnailSize, 64, 160, "%.0f px", ImGuiSliderFlags_AlwaysClamp))
            picker_.scrollSelection = true;
        record("reference-thumbnail-size");
        ImGui::TextDisabled("%d 项", int(matches.size()));
        if (matches.empty() && hiddenByAtlas > 0)
            ImGui::TextDisabled("当前筛选没有匹配，「全部」还有 %d 项", hiddenByAtlas);
        ImGui::BeginChild("##choices", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoNavInputs);
        const ImVec2 choicesPos = ImGui::GetWindowPos(), choicesSize = ImGui::GetWindowSize();
        controlRects["reference-choices"] = ImVec4(choicesPos.x, choicesPos.y, choicesPos.x + choicesSize.x, choicesPos.y + choicesSize.y);
        if (picker_.scrollTop) { ImGui::SetScrollY(0); picker_.scrollTop = false; }
        if (!catalog_->ready) ImGui::TextDisabled("正在读取资源...");
        else if (!catalog_->error.empty()) ImGui::TextWrapped("%s", catalog_->error.c_str());
        else if (matches.empty()) ImGui::TextDisabled("没有匹配的资源");
        else {
            const float thumb = picker_.thumbnailSize * scale_;
            const float available = ImGui::GetContentRegionAvail().x;
            columns = picker_.grid ? std::max(1, int((available + gap) / (thumb + 32 * scale_ + gap))) : 1;
            const float cellWidth = std::max(1.0f, (available - gap * (columns - 1)) / columns);
            const float pictureHeight = picker_.grid ? thumb : 40 * scale_;
            const float cellHeight = picker_.grid ? pictureHeight + ImGui::GetTextLineHeightWithSpacing() * 2 + 12 * scale_ :
                std::max(pictureHeight + 8 * scale_, ImGui::GetTextLineHeightWithSpacing() * 2 + 8 * scale_);
            const float stride = cellHeight + ImGui::GetStyle().ItemSpacing.y;
            const int rows = (int(matches.size()) + columns - 1) / columns;
            ImGuiListClipper clipper;
            clipper.Begin(rows, stride);
            if (picker_.scrollSelection && selectedIndex >= 0) clipper.IncludeItemByIndex(selectedIndex / columns);
            while (clipper.Step()) {
                const int first = std::max(0, (clipper.DisplayStart - 1) * columns);
                const int last = std::min(int(matches.size()), (clipper.DisplayEnd + 1) * columns);
                for (int i = first; i < last; ++i) requested.push_back(matches[i]->uuid);
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                    for (int col = 0; col < columns; ++col) {
                        const int index = row * columns + col;
                        if (index >= int(matches.size())) break;
                        if (col) ImGui::SameLine(0, gap);
                        const auto& c = *matches[index];
                        const bool selected = c.uuid == pendingUuid;
                        const ImVec2 pos = ImGui::GetCursorScreenPos();
                        ImGui::PushID(c.uuid.c_str());
                        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
                        if (ImGui::Selectable("##asset", selected, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_NoAutoClosePopups,
                                              ImVec2(cellWidth, cellHeight))) {
                            selectPending(ordered_json{{"__uuid__", c.uuid}}, c.name);
                            confirm = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                        }
                        ImGui::PopItemFlag();
                        record("asset-choice:" + c.uuid);
                        if (ImGui::BeginPopupContextItem("##asset-context")) {
                            const auto target = sourceSpriteFile(catalogProject_, c);
                            if (ImGui::MenuItem("打开切图所在目录", nullptr, false, !target.empty())) revealInExplorer(target);
                            record("asset-open-dir:" + c.uuid);
                            ImGui::EndPopup();
                        }
                        if (selected && picker_.scrollSelection) {
                            ImGui::SetScrollHereY(0.5f); picker_.scrollSelection = false;
                            setReferenceLog(c.path + "\n" + c.uuid);
                        }
                        auto* draw = ImGui::GetWindowDrawList();
                        draw->AddRectFilled(pos, ImVec2(pos.x + cellWidth, pos.y + cellHeight),
                            ImGui::IsItemHovered() ? IM_COL32(43, 44, 50, 255) : IM_COL32(29, 29, 33, 255), 2 * scale_);
                        draw->AddRect(pos, ImVec2(pos.x + cellWidth, pos.y + cellHeight), IM_COL32(63, 63, 69, 255), 2 * scale_);
                        const float padding = 4 * scale_;
                        const float imageWidth = picker_.grid ? std::min(thumb, cellWidth - padding * 2) : pictureHeight;
                        const ImVec2 imagePos(pos.x + (picker_.grid ? (cellWidth - imageWidth) * 0.5f : padding), pos.y + padding);
                        const ImVec2 imageEnd(imagePos.x + imageWidth, imagePos.y + pictureHeight);
                        controlRects["asset-thumbnail-area:" + c.uuid] = ImVec4(imagePos.x, imagePos.y, imageEnd.x, imageEnd.y);
                        checkerboard(draw, imagePos, imageEnd, 8 * scale_);
                        const auto info = thumbnailInfo(c.uuid);
                        if (info.texture && info.width > 0 && info.height > 0) {
                            const float fit = std::min({1.0f, imageWidth / info.width, pictureHeight / info.height});
                            const ImVec2 size(info.width * fit, info.height * fit);
                            ImVec2 p(imagePos.x + (imageWidth - size.x) * 0.5f, imagePos.y + (pictureHeight - size.y) * 0.5f);
                            if (fit == 1.0f) { p.x = std::round(p.x); p.y = std::round(p.y); }
                            draw->AddImage(info.texture, p, ImVec2(p.x + size.x, p.y + size.y));
                            controlRects["asset-thumbnail:" + c.uuid] = ImVec4(p.x, p.y, p.x + size.x, p.y + size.y);
                        } else clippedText(draw, ImVec2(imagePos.x + padding, imagePos.y + padding), imageWidth - padding * 2,
                                           info.error.empty() ? "..." : "!", ImGui::GetColorU32(ImGuiCol_TextDisabled));
                        if (selected) draw->AddRect(pos, ImVec2(pos.x + cellWidth, pos.y + cellHeight), IM_COL32(76, 142, 240, 255), 2 * scale_, 0, 2 * scale_);
                        const bool current = picker_.value.is_object() && picker_.value.value("__uuid__", "") == c.uuid;
                        if (current) {
                            const ImVec2 mark(pos.x + padding, pos.y + padding);
                            const ImVec2 labelSize = ImGui::CalcTextSize("当前");
                            draw->AddRectFilled(mark, ImVec2(mark.x + labelSize.x + padding * 2, mark.y + labelSize.y + padding), IM_COL32(43, 103, 191, 255), 2);
                            draw->AddText(ImVec2(mark.x + padding, mark.y + padding * 0.5f), IM_COL32(255, 255, 255, 255), "当前");
                        }
                        const ImVec2 textPos(pos.x + (picker_.grid ? padding : imageWidth + padding * 3),
                            picker_.grid ? imageEnd.y + padding : pos.y + padding);
                        const float textWidth = cellWidth - (textPos.x - pos.x) - padding;
                        const std::string frameName = u8path(c.name).filename().u8string();
                        const auto sourceSprite = sourceSpriteRelativePath(catalogProject_, c);
                        const std::string sliceName = sourceSprite.empty() ? frameName : sourceSprite.filename().u8string();
                        propertyLabels["asset-slice-name:" + c.uuid] = sliceName;
                        propertyLabels["asset-frame-name:" + c.uuid] = frameName;
                        clippedText(draw, textPos, textWidth, sliceName, ImGui::GetColorU32(ImGuiCol_Text));
                        clippedText(draw, ImVec2(textPos.x, textPos.y + ImGui::GetTextLineHeightWithSpacing()), textWidth,
                                    frameName, ImGui::GetColorU32(ImGuiCol_TextDisabled));
                        ImGui::PopID();
                    }
                }
            }
        }
        ImGui::EndChild(); ImGui::EndChild();
        std::sort(requested.begin(), requested.end());
        requested.erase(std::unique(requested.begin(), requested.end()), requested.end());
        requestThumbnails(requested);

        ImGui::TableSetColumnIndex(2);
        ImGui::BeginChild("##reference-details", ImVec2(0, bodyHeight));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("预览");
        record("reference-preview-title");
        const char* modes[] = {"适应", "1×", "2×", "4×"};
        for (int i = 0; i < 4; ++i) {
            ImGui::SameLine();
            ImGui::PushID(i);
            const bool active = picker_.previewMode == i;
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(modes[i])) { picker_.previewMode = i; picker_.previewAuto = false; }
            record("reference-zoom:" + std::to_string(i));
            if (active) ImGui::PopStyleColor();
            ImGui::PopID();
        }
        const PreviewInfo preview = previewInfo();
        const bool canEditNineSlice = preview.active && !preview.loading && preview.error.empty() &&
            preview.width > 0 && preview.height > 0 && picker_.nineSliceAvailable;
        bool nineSliceEditing = picker_.nineSliceEditing;
        ImGui::BeginDisabled(!canEditNineSlice && !nineSliceEditing);
        if (ui::checkbox("九宫格编辑", &nineSliceEditing, scale_)) {
            picker_.nineSliceEditing = nineSliceEditing;
            picker_.nineSliceDrag = 0;
        }
        record("reference-nine-slice-toggle");
        ImGui::EndDisabled();
        if (!picker_.nineSliceAvailable && !picker_.nineSliceError.empty()) {
            ImGui::SameLine(); ImGui::TextDisabled("%s", picker_.nineSliceError.c_str());
        }
        const bool detailsOpen = ImGui::GetStateStorage()->GetBool(ImGui::GetID("资源详情"), false);
        const float detailsHeight = detailsOpen ? ImGui::GetTextLineHeightWithSpacing() * 6 + ImGui::GetFrameHeightWithSpacing() * 2 : 0;
        const float nineSliceHeight = picker_.nineSliceEditing
            ? 5 * ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2 : 0;
        const float canvas = std::max(40 * scale_, std::min(ImGui::GetContentRegionAvail().x,
            ImGui::GetContentRegionAvail().y - frame - ImGui::GetTextLineHeightWithSpacing() * 3 - detailsHeight - nineSliceHeight));
        // 自动模式始终容纳整图，不让上一张大图的滚动条挤压本张图的适应判断。
        ImGui::BeginChild("##reference-preview-canvas", ImVec2(0, canvas), ImGuiChildFlags_None,
            picker_.previewAuto ? ImGuiWindowFlags_NoScrollbar : ImGuiWindowFlags_HorizontalScrollbar);
        const ImRect canvasClip = ImGui::GetCurrentWindow()->InnerClipRect;
        controlRects["reference-preview-viewport"] = ImVec4(canvasClip.Min.x, canvasClip.Min.y, canvasClip.Max.x, canvasClip.Max.y);
        const ImVec2 avail = ImGui::GetContentRegionAvail(), origin = ImGui::GetCursorScreenPos();
        if (picker_.previewAuto) {
            ImGui::SetScrollX(0); ImGui::SetScrollY(0);
            if (preview.active && !preview.loading && preview.error.empty() && preview.width > 0 && preview.height > 0)
                picker_.previewMode = preview.width <= avail.x && preview.height <= avail.y ? 1 : 0;
        }
        checkerboard(ImGui::GetWindowDrawList(), origin, ImVec2(origin.x + avail.x, origin.y + avail.y), 10 * scale_);
        if (!preview.active) ImGui::TextDisabled("未选择图片");
        else if (preview.loading) ImGui::TextDisabled("正在读取预览...");
        else if (!preview.error.empty()) ImGui::TextWrapped("预览失败：%s", preview.error.c_str());
        else if (previewTexture_ && preview.width > 0 && preview.height > 0) {
            const float factor = picker_.previewMode == 0 ? std::min(avail.x / preview.width, avail.y / preview.height) :
                picker_.previewMode == 1 ? 1.0f : picker_.previewMode == 2 ? 2.0f : 4.0f;
            const ImVec2 size(preview.width * factor, preview.height * factor);
            const ImVec2 cursor = ImGui::GetCursorPos();
            ImGui::SetCursorPos(ImVec2(cursor.x + std::max(0.0f, (avail.x - size.x) * 0.5f), cursor.y + std::max(0.0f, (avail.y - size.y) * 0.5f)));
            const ImVec2 imageMin = ImGui::GetCursorScreenPos();
            ImGui::Image(previewTexture_, size);
            record("reference-preview");
            const ImVec2 imageMax(imageMin.x + size.x, imageMin.y + size.y);
            if (picker_.nineSliceEditing)
                drawNineSliceEditor(preview, imageMin, imageMax, canvasClip.Min, canvasClip.Max);
        }
        ImGui::EndChild();
        if (canEditNineSlice && picker_.nineSliceEditing) drawNineSliceInputs(preview);
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##preview-name", picker_.pendingText, sizeof(picker_.pendingText), ImGuiInputTextFlags_ReadOnly);
        ImGui::TextDisabled("%d × %d px", preview.width, preview.height);
        ImGui::Separator();
        pickerDetails();
        ImGui::EndChild(); ImGui::EndTable();
    }
    if (!matches.empty() && (!ImGui::IsAnyItemActive() || searchActive)) {
        int step = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) step = -columns;
        else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) step = columns;
        else if (!searchActive && ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) step = -1;
        else if (!searchActive && ImGui::IsKeyPressed(ImGuiKey_RightArrow)) step = 1;
        if (step) {
            const int index = selectedIndex < 0 ? (step > 0 ? 0 : int(matches.size()) - 1) :
                std::clamp(selectedIndex + step, 0, int(matches.size()) - 1);
            selectPending(ordered_json{{"__uuid__", matches[index]->uuid}}, matches[index]->name);
            picker_.scrollSelection = true;
        }
    }
    if (searchActive && !picker_.nineSliceInputConsumed && ui::consumeModalInputEnter()) {
        picker_.scrollTop = true;
        picker_.scrollSelection = false;
    }
    pickerFooter(confirm, cancel);
    ImGui::EndPopup();
}
void Inspector::drawAddComponent(int nodeId) {
    ImGui::Separator(); ImGui::Spacing();
    const float buttonWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * .5f;
    if (ImGui::Button("粘贴组件", ImVec2(buttonWidth, 0))) {
        pasteDocument_ = document_; pasteNode_ = nodeId; pasteNodeToken_ = document_->objectToken(nodeId);
        pasteSelection_.clear(); componentMessage_.clear();
        pastePreviewRevision_ = pasteClipboardRevision_ = UINT64_MAX;
        ImGui::OpenPopup("##paste-components");
    }
    record("component-paste");
    ImGui::SameLine();
    if (ImGui::Button("添加组件", ImVec2(-1, 0))) {
        componentSearch_[0] = 0; componentMenuNode_ = nodeId; componentMenuPrefab_ = prefabPath_;
        ImGui::OpenPopup("##add-component");
    }
    record("component-add");
    drawPasteComponents(nodeId);
    const auto viewport = ImGui::GetMainViewport();
    const float width = std::min(360 * scale_, viewport->WorkSize.x - 24 * scale_);
    ImGui::SetNextWindowSize(ImVec2(width, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("##add-component", ImGuiWindowFlags_NoSavedSettings)) return;
    if (componentMenuNode_ != nodeId || componentMenuPrefab_ != prefabPath_) {
        ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return;
    }
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##component-search", "搜索组件名称、类型或分类", componentSearch_, sizeof(componentSearch_));
    record("component-search");
    ImGui::Separator();
    const std::string query = lower(componentSearch_);
    const float height = std::min(360 * scale_, viewport->WorkSize.y * 0.5f);
    std::string selected;
    if (ImGui::BeginChild("##component-list", ImVec2(0, height))) {
        std::string category;
        bool expanded = false, any = false;
        for (const auto& choice : componentCatalog(isDx_)) {
            // 仅精简添加菜单，其他入口继续使用完整组件目录。
            if (choice.category == "碰撞组件" || choice.category == "其他组件" ||
                choice.category == "物理组件" || choice.category == "物理组件/Collider" ||
                choice.category == "物理组件/Joint") continue;
            if (!query.empty() && lower(choice.name + " " + choice.type + " " + choice.category).find(query) == std::string::npos) continue;
            any = true;
            if (query.empty()) {
                if (category != choice.category) {
                    category = choice.category;
                    expanded = ImGui::CollapsingHeader(category.c_str());
                    record("component-category:" + category);
                }
                if (!expanded) continue;
            }
            const auto reason = document_->canAddComponent(nodeId, choice.type);
            ImGui::PushID(choice.type.c_str());
            ImGui::BeginDisabled(!reason.empty());
            const auto label = choice.name + (query.empty() ? "" : "  (" + choice.category + ")");
            if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_NoAutoClosePopups)) selected = choice.type;
            record("component-choice:" + choice.type);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", (choice.type + (reason.empty() ? "" : "\n" + reason)).c_str());
            ImGui::PopID();
        }
        if (!any) ImGui::TextDisabled("没有匹配的组件");
    }
    ImGui::EndChild();
    if (!selected.empty() && commitAll(*document_)) {
        error = document_->addComponent(nodeId, selected, &newComponent_);
        if (error.empty()) ImGui::CloseCurrentPopup();
    }
    if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
void Inspector::drawPasteComponents(int nodeId) {
    const auto viewport = ImGui::GetMainViewport();
    const float width = std::min(480 * scale_, viewport->WorkSize.x - 24 * scale_);
    ImGui::SetNextWindowSize(ImVec2(width, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("##paste-components", ImGuiWindowFlags_NoSavedSettings)) return;
    if (pasteDocument_ != document_ || pasteNode_ != nodeId || pasteNodeToken_ != document_->objectToken(nodeId)) {
        ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return;
    }
    const auto titlePosition = ImGui::GetCursorScreenPos();
    const float headerWidth = ImGui::GetContentRegionAvail().x;
    const float closeSpace = isDx_ ? ImGui::GetFontSize() + ImGui::GetStyle().ItemSpacing.x : 0.0f;
    if (isDx_) ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("已复制组件");
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - closeSpace -
        ImGui::CalcTextSize("清空").x - ImGui::GetStyle().FramePadding.x * 2);
    ImGui::BeginDisabled(componentClipboard_->entries().empty());
    const bool clear = ImGui::Button("清空"); record("component-clipboard-clear");
    ImGui::EndDisabled();
    if (clear) { componentClipboard_->clear(); pasteSelection_.clear(); }
    if (isDx_) {
        const bool close = closePopupHeader(titlePosition, headerWidth);
        record("component-paste-close-x");
        if (close) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    }
    ImGui::Separator();
    std::vector<ComponentSnapshot> selected;
    if (pastePreviewRevision_ != document_->revision || pasteClipboardRevision_ != componentClipboard_->revision() ||
        pastePreviewSelection_ != pasteSelection_) {
        pastePreview_.clear();
        for (const auto& entry : componentClipboard_->entries()) {
            const auto individual = document_->inspectPasteComponents(nodeId, {entry});
            if (!individual.items.empty()) pastePreview_[entry.entryId] = individual.items.front();
            if (pasteSelection_.count(entry.entryId)) selected.push_back(entry);
        }
        const auto preview = document_->inspectPasteComponents(nodeId, selected);
        for (const auto& item : preview.items) pastePreview_[item.entryId] = item;
        pastePreviewRevision_ = document_->revision; pasteClipboardRevision_ = componentClipboard_->revision();
        pastePreviewSelection_ = pasteSelection_;
    }
    uint64_t erase = 0;
    const float height = std::min(320 * scale_, viewport->WorkSize.y * .40f);
    if (ImGui::BeginChild("##paste-component-list", ImVec2(0, height))) {
        if (componentClipboard_->entries().empty()) ImGui::TextDisabled("没有已复制的组件");
        for (const auto& entry : componentClipboard_->entries()) {
            ImGui::PushID(std::to_string(entry.entryId).c_str());
            bool checked = pasteSelection_.count(entry.entryId) != 0;
            const auto state = pastePreview_[entry.entryId];
            const auto status = std::string("  ·  ") + (!state.error.empty() ? "冲突" : state.overwritten ? "覆盖" : "新增");
            const auto label = fitCaption(entry.type, ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() -
                ImGui::GetStyle().ItemInnerSpacing.x - ImGui::CalcTextSize(status.c_str()).x) + status;
            if (ui::checkbox(label.c_str(), &checked, scale_)) {
                if (checked) {
                    for (const auto& other : componentClipboard_->entries()) if (other.type == entry.type) pasteSelection_.erase(other.entryId);
                    pasteSelection_.insert(entry.entryId);
                } else pasteSelection_.erase(entry.entryId);
            }
            record("component-paste-choice:" + std::to_string(entry.entryId));
            const bool untitledSource = entry.sourcePath.rfind("untitled:", 0) == 0;
            itemTooltip(entry.type + "\n" + (untitledSource ? "未命名预制" : entry.sourcePath) + "\n" + entry.sourceNodePath +
                (state.error.empty() ? "" : "\n" + state.error), scale_);
            if (ImGui::BeginPopupContextItem("##clipboard-entry-context")) {
                if (ImGui::MenuItem("删除")) erase = entry.entryId;
                record("component-clipboard-delete:" + std::to_string(entry.entryId));
                ImGui::EndPopup();
            }
            const auto source = (untitledSource ? std::string("未命名预制") : u8path(entry.sourcePath).filename().u8string()) + "  /  " + entry.sourceNodePath;
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", source.c_str());
            ImGui::PopStyleColor();
            if (!state.error.empty()) ImGui::TextWrapped("%s", state.error.c_str());
            ImGui::Separator(); ImGui::PopID();
        }
    }
    ImGui::EndChild();
    if (erase) { componentClipboard_->erase(erase); pasteSelection_.erase(erase); }
    ImGui::Separator();
    const ui::DialogButton buttons[] = {
        {"粘贴所选", "component-paste-confirm", ui::kPrimaryButton, !pasteSelection_.empty()},
        {"取消", "component-paste-cancel"},
    };
    const int clicked = ui::dialogButtons([&](const char* key) { record(key); }, buttons, {0, ui::DialogEnterPolicy::RespectInput, 1});
    const bool confirm = clicked == 0;
    const bool cancel = clicked == 1;
    if (confirm && commitAll(*document_)) {
        selected.clear();
        for (const auto& entry : componentClipboard_->entries()) if (pasteSelection_.count(entry.entryId)) selected.push_back(entry);
        const auto result = document_->pasteComponents(nodeId, selected);
        error = result.error; componentMessage_.clear();
        int added = 0, overwritten = 0, cleared = 0;
        for (const auto& item : result.items) {
            if (!item.error.empty()) componentMessage_ += item.type + "：" + item.error + "\n";
            else { added += !item.overwritten; overwritten += item.overwritten; cleared += item.clearedReferences; newComponent_ = item.targetId; }
        }
        if (error.empty() && (added || overwritten)) {
            componentMessage_ = "已新增 " + std::to_string(added) + " 个，覆盖 " + std::to_string(overwritten) + " 个组件\n" + componentMessage_;
            if (cleared) componentMessage_ += "已清空 " + std::to_string(cleared) + " 个无法映射的引用";
            forgetRemovedObjects(result.removedObjects);
            ImGui::CloseCurrentPopup();
        }
    }
    if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
    if (!componentMessage_.empty()) ImGui::TextWrapped("%s", componentMessage_.c_str());
    if (cancel) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
void Inspector::drawRemoveComponent(int nodeId) {
    if (removalRequested_) {
        removalRequested_ = false;
        const auto removal = document_->inspectRemoveComponent(nodeId, removalComponent_);
        error = removal.error;
        if (error.empty()) {
            if (removal.components.size() > 1) ImGui::OpenPopup("删除组件确认");
            else if (commitAll(*document_)) {
                const auto result = document_->removeComponent(nodeId, removalComponent_);
                error = result.error;
                if (error.empty()) { forgetRemovedObjects(result.removedObjects); componentMessage_ = "已删除组件"; }
            }
        }
    }
    const auto viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(420 * scale_, viewport->WorkSize.x - 24 * scale_), 0), ImGuiCond_Appearing);
    ui::centerNextModal("删除组件确认");
    bool open = true;
    if (!ImGui::BeginPopupModal("删除组件确认", isDx_ ? &open : nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ui::updateModalCenterState("删除组件确认");
    const auto removal = document_->inspectRemoveComponent(nodeId, removalComponent_);
    if (removalDocument_ != document_ || removalNode_ != nodeId || removalToken_ != document_->objectToken(removalComponent_) || !removal.error.empty()) {
        ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return;
    }
    ImGui::TextWrapped("将删除以下组件及其依赖者：");
    if (ImGui::BeginChild("##remove-component-list", ImVec2(0, std::min(180 * scale_, viewport->WorkSize.y * .3f))))
        for (int id : removal.components) ImGui::TextWrapped("%s", objectType(document_->doc.arr[id]).c_str());
    ImGui::EndChild(); ImGui::Separator();
    const ui::DialogButton buttons[] = {
        {"删除", "component-delete-confirm", ui::kDangerButton},
        {"取消", "component-delete-cancel"},
    };
    const int clicked = ui::dialogButtons([&](const char* key) { record(key); }, buttons, {0, ui::DialogEnterPolicy::RespectInput, 1});
    const bool confirm = clicked == 0;
    const bool cancel = clicked == 1;
    if (confirm && commitAll(*document_)) {
        const auto result = document_->removeComponent(nodeId, removalComponent_);
        error = result.error;
        if (error.empty()) {
            forgetRemovedObjects(result.removedObjects);
            componentMessage_ = "已删除 " + std::to_string(result.components.size()) + " 个组件";
            ImGui::CloseCurrentPopup();
        }
    }
    if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
    if (cancel) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
#include "inspector_multi.inl"

void Inspector::draw(EditDocument& document, int nodeId, const std::string& prefabPath, float scale,
                     ComponentClipboard& clipboard, const std::shared_ptr<const pr::AssetIndex>& displayIndex,
                     const std::vector<int>& selection) {
    displayIndex_ = displayIndex;
    if (document_ != &document || drawnNode_ != nodeId) {
        finishTextEdit();
        richTextWidthRequest_ = 0;
        fontSchemeQuery_ = {};
    }
    if (!referenceIdentity_.empty()) {
        referenceDrafts_.clear(); referenceIdentity_.clear(); referenceOpacityFocused_ = false; error.clear();
    }
    if (pssPicker_.isOpen() && (pssDocument_ != &document || pssNode_ != nodeId || pssRoot_ != sfx_.clientRoot ||
        !document.validObject(pssComponent_) || document.objectToken(pssComponent_) != pssToken_)) pssPicker_.close();
    document_ = &document; prefabPath_ = prefabPath; scale_ = scale; controlRects.clear(); propertyLabels.clear();
    componentClipboard_ = &clipboard;
    forgetRemovedObjects(document.removedObjects);
    if (drawnNode_ != nodeId) { ImGui::SetScrollY(0); drawnNode_ = nodeId; }
    if (!document.validObject(nodeId) || objectType(document.doc.arr[nodeId]) != "cc.Node") {
        drawPasteComponents(nodeId); drawRemoveComponent(nodeId);
        pssPicker_.draw(scale,controlRects);
        ImGui::TextDisabled("未选择节点"); return;
    }
    const auto detectedPaths = displayIndex ? pr::ProjectPaths{} : pr::detectProjectPaths(prefabPath);
    const auto& paths = displayIndex ? displayIndex->paths() : detectedPaths;
    isDx_ = paths.isHd;
    dxResources_ = u8path(paths.productUiRoot);
    if (selection.size() > 1) {
        drawMulti(document, selection);
        return;
    }
    multi_ = {};
    const auto& project = paths.projectRoot;
    if (catalog_ && catalogProject_ != project) invalidateAssets();
    if (project != groupProject_) {
        groupProject_ = project; groups_ = ordered_json::object();
        std::string bytes, err;
        if (readFileBin(u8path(project) / "settings" / "project.json", bytes, err)) {
            const auto settings = ordered_json::parse(bytes, nullptr, false);
            if (settings.is_object() && settings.contains("group-list") && settings["group-list"].is_array())
                for (size_t i = 0; i < settings["group-list"].size(); ++i)
                    if (settings["group-list"][i].is_string()) groups_[settings["group-list"][i].get<std::string>()] = i;
        }
        if (groups_.empty()) groups_["default"] = 0;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2 * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(5 * scale, 3 * scale));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.12f, 0.12f, 0.13f, 1));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.20f, 0.20f, 0.22f, 1));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.25f, 0.25f, 0.27f, 1));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.29f, 0.29f, 0.31f, 1));
    const Property active = propertyFor(document.doc.arr[nodeId], "_active");
    drawScalar(nodeId, "/_active", active, document.doc.arr[nodeId].value("_active", true), "##active");
    itemTooltip(active.tooltip, scale_);
    ImGui::SameLine();
    const Property name = propertyFor(document.doc.arr[nodeId], "_name");
    drawScalar(nodeId, "/_name", name, document.doc.arr[nodeId].value("_name", ""), "##node-name");
    itemTooltip(name.tooltip, scale_);
    ImGui::Separator();
    int copyComponent = -1;
    ImVec4 copyComponentRect{};
    auto section = [&](int id, const std::string& title, bool component) {
        ImGui::PushID(id);
        const float textWidth = ImGui::GetContentRegionAvail().x - ImGui::GetTreeNodeToLabelSpacing() -
            (component ? 3 * ImGui::GetFrameHeight() + 3 * ImGui::GetStyle().ItemSpacing.x : 0);
        const auto caption = fitCaption(title, textWidth);
        if (id == newComponent_) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        const bool open = ImGui::CollapsingHeader((caption + "###section").c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
        record(std::to_string(id) + ":section");
        const auto headerMin = ImGui::GetItemRectMin(), headerMax = ImGui::GetItemRectMax();
        if (id == newComponent_) { ImGui::SetScrollHereY(0.1f); newComponent_ = -1; }
        const auto headerTip = objectType(document.doc.arr[id]) == pr::dxlayout::cellMarginType
            ? "挂在 Layout 的直接子节点上，为四边预留空间。禁用组件可暂时取消外边距。"
            : component ? propertyFor(ordered_json{{"__type__", "cc.Component"}}, "@header").tooltip : "";
        itemTooltip(headerTip.empty() ? title : headerTip, scale_);
        if (component) {
            const auto pos = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(headerMax.x - 3 * ImGui::GetFrameHeight() - 2 * ImGui::GetStyle().ItemSpacing.x, headerMin.y));
            if (copyIconButton("##copy-component", "复制组件", &copyComponentRect)) copyComponent = id;
            record(std::to_string(id) + ":component-copy");
            ImGui::SameLine();
            if (deleteIconButton("##delete-component", "删除组件")) {
                removalDocument_ = document_; removalNode_ = nodeId; removalComponent_ = id;
                removalToken_ = document.objectToken(id); removalRequested_ = true;
            }
            record(std::to_string(id) + ":component-delete");
            ImGui::SameLine();
            const Property enabled = document.describeProperty(id, "_enabled");
            drawScalar(id, "/_enabled", enabled, document.doc.arr[id].value("_enabled", true), "##enabled");
            itemTooltip(enabled.tooltip, scale_);
            ImGui::SetCursorScreenPos(pos);
        }
        if (open && paths.isHd && objectType(document.doc.arr[id]) == dxcomponent::followAlpha) {
            ImGui::TextWrapped("启用后，当前节点的透明度会在运行时跟随全局界面透明度变化。子节点沿用原有的透明度级联设置。");
            itemTooltip("同步嵌套 Prefab 的跟随设置请在源 Prefab 中修改。", scale_);
        } else if (open && objectType(document.doc.arr[id]) == "cc.SFX") drawSfx(id);
        else if (open && (objectType(document.doc.arr[id]) == "cc.Animation" ||
                          (!paths.isHd && objectType(document.doc.arr[id]) == "cc.SkeletonAnimation"))) drawAnimation(id);
        else if (open && objectType(document.doc.arr[id]) == "cc.Widget") drawWidget(id);
        else if (open && ImGui::BeginTable("##fields", 2, ImGuiTableFlags_SizingStretchProp)) {
            const float propertyWidth = objectType(document.doc.arr[id]) == "cc.LuaBind" ? 0.5f : 0.43f;
            ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, propertyWidth);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1 - propertyWidth);
            drawProperties(id);
            ImGui::EndTable();
        }
        ImGui::Spacing(); ImGui::PopID();
    };
    section(nodeId, "Node", false);
    std::vector<int> components;
    const auto refs = document.doc.arr[nodeId].value("_components", ordered_json::array());
    if (refs.is_array()) for (const auto& ref : refs) {
        const int id = refId(ref);
        if (document.validObject(id)) components.push_back(id);
    }
    const auto findComponent = [&](const char* type) {
        return std::find_if(components.begin(), components.end(), [&](int id) {
            return objectType(document.doc.arr[id]) == type;
        });
    };
    const auto sprite = findComponent("cc.Sprite");
    const auto spriteExt = findComponent("cc.SpriteExt");
    if (sprite != components.end() && spriteExt != components.end()) {
        if (spriteExt < sprite) std::rotate(spriteExt, spriteExt + 1, sprite + 1);
        else std::rotate(sprite + 1, spriteExt, spriteExt + 1);
    }
    for (int id : components) {
        auto type = objectType(document.doc.arr[id]);
        if (const auto title = dxcomponent::displayName(type)) {
            if (!isDx_) continue;
            type = title;
        } else if (type.rfind("cc.", 0) == 0) type.erase(0, 3);
        section(id, type.empty() ? "Component" : type, true);
    }
    if (copyComponent >= 0 && commitAll(document)) {
        ComponentSnapshot snapshot;
        error = document.copyComponent(nodeId, copyComponent, snapshot);
        if (error.empty()) {
            componentMessage_.clear();
            clipboard.store(std::move(snapshot));
            copyTipText_ = "已复制组件：" + objectType(document.doc.arr[copyComponent]);
            copyTipUntil_ = ImGui::GetTime() + 2;
            copyTipAnchor_ = copyComponentRect;
        }
    }
    drawRemoveComponent(nodeId);
    drawAddComponent(nodeId);
    referencePicker();
    polygonEditor();
    drawReferenceDropChoice();
    pssPicker_.draw(scale_,controlRects);
    std::string pssChoice;
    if (pssPicker_.takeChoice(pssChoice) && pssDocument_ == &document && document.objectToken(pssComponent_) == pssToken_) {
        const auto value = document.value(pssComponent_,"/pssPath");
        if (value != pssChoice) {
            queue(pssComponent_,"/pssPath",pssChoice);
            if(sfx_.pickerApplied)sfx_.pickerApplied();
        }
    }
    if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
    if (!componentMessage_.empty()) ImGui::TextWrapped("%s", componentMessage_.c_str());
    drawCopyTip();
    if (liveTextDraft_ && (liveTextFrame_ != ImGui::GetFrameCount() || ImGui::GetActiveID() != liveTextInput_))
        finishTextEdit();
    ImGui::PopStyleColor(4); ImGui::PopStyleVar(2);
}

} // namespace inspector
