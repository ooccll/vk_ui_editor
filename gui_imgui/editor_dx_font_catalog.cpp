#include "editor_game_font.h"
#include "ccreator_export.h"
#include "dx_text_catalog.h"
#include "editor_context.h"
#include "editor_ui.h"
#include "editor_preview.h"
#include "editor_test_driver.h"
#include "editor_workspace.h"
#include "editor_ai_controller.h"
#include "editor_platform.h"
#include "ui_widgets.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <string_view>
#include <utility>

namespace editor {
namespace {

using Panel = DxFontCatalogPanel;
using Edit = Panel::Edit;
constexpr char title[] = "DX 字体方案与公共颜色库";

const ordered_json& catalog(const Panel& panel) { return pr::member(panel.snapshot, "catalog"); }
const char* collection(const Panel& panel) { return panel.showColors ? "colors" : "schemes"; }
const ordered_json& rows(const Panel& panel) { return pr::member(catalog(panel), collection(panel)); }

const ordered_json* selectedRow(const Panel& panel) {
    const auto& data = rows(panel);
    if (panel.selected < 0 || !data.is_array()) return nullptr;
    if (panel.showColors) return size_t(panel.selected) < data.size() ? &data[panel.selected] : nullptr;
    for (const auto& row : data) if (row.value("id", -1) == panel.selected) return &row;
    return nullptr;
}

std::string colorKey(std::string name) {
    for (auto& c : name) if (c >= 'A' && c <= 'Z') c = char(c + 'a' - 'A');
    return name;
}

ordered_json catalogRequest(const Panel& panel) {
    return {{"project", panel.project}, {"productUiRoot", panel.resource},
        {"resource_key", workspacePathKey(panel.resource)}};
}

void startJob(Panel& panel, ordered_json action = nullptr, ordered_json openReferences = ordered_json::array()) {
    if (panel.task.valid() || panel.resource.empty()) return;
    auto request = catalogRequest(panel);
    panel.saving = !action.is_null();
    if (panel.saving) {
        request["action"] = std::move(action);
        request["openReferences"] = std::move(openReferences);
        request["diskRevision"] = panel.snapshot.value("diskRevision", "");
    } else request["includeReferences"] = false;
    panel.status = panel.saving ? "正在检查引用并保存制作配置…" : "正在读取制作配置…";
    panel.task = std::async(std::launch::async, ccreator::updateDxFontCatalog, std::move(request));
}

void refreshFontPreviews(Application& app, WorkspaceState& st, Panel& panel) {
    std::string error;
    pr::dxTextCatalogFor(u8path(panel.resource), error, true);
    if (!error.empty()) {
        if (!panel.status.empty()) panel.status += '\n';
        panel.status += "预览读取失败：" + error;
    }
    ++app.gameFontGeneration;
    const auto root = workspacePathKey(panel.resource);
    const auto invalidate = [&](WorkspaceState& view) {
        if (!view.hdProject) return;
        const auto paths = pr::detectProjectPaths(documentContextPath(view));
        if (paths.productUiRoot.empty() || workspacePathKey(paths.productUiRoot) != root) return;
        view.panels.inspectorUi.invalidateDxFontSchemeChoices();
        invalidateViewTexturePreview(view);
    };
    if (app.sessionReady) for (auto& view : app.session.workspaces) invalidate(*view);
    else invalidate(st);
}

void cancelEdit(Panel& panel) {
    panel.edit = Edit::None;
    panel.form = {};
    panel.draft = nullptr;
    panel.originalDraft = nullptr;
    panel.staleDraft = false;
}

void pollJob(Application& app, WorkspaceState& st, Panel& panel) {
    if (!panel.task.valid() || panel.task.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    const auto saving = std::exchange(panel.saving, false);
    const auto reloading = std::exchange(panel.reloading, false);
    try {
        auto result = panel.task.get();
        if (!result.value("ok", false)) {
            panel.status = result.value("error", "无法读取 DX 字体配置");
            return;
        }
        if (saving) {
            panel.selected = panel.edit == Edit::Remove ? -1 : result.value("selected", panel.selected);
            if (!panel.showColors && !panel.colorSelection && panel.selected >= 0) {
                panel.search.clear();
                panel.scrollToSelected = true;
            }
            cancelEdit(panel);
        }
        panel.snapshot = std::move(result);
        ++panel.catalogGeneration;
        panel.referencesRequested = !pr::member(panel.snapshot, "references").is_object();
        panel.referenceStatus.clear();
        panel.sampleKey = nullptr;
        panel.status = saving ? "制作配置已保存" : reloading ? "已重新载入" : "";
        if (!selectedRow(panel)) panel.selected = -1;
        if (saving || reloading) refreshFontPreviews(app, st, panel);
    } catch (const std::exception& exception) {
        panel.status = exception.what();
    }
}

void pollReferences(Panel& panel) {
    if (panel.referenceTask.valid() &&
        panel.referenceTask.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const bool current = panel.referenceGeneration == panel.catalogGeneration && panel.snapshot.is_object();
        try {
            auto result = panel.referenceTask.get();
            if (current) {
                if (!result.value("ok", false)) panel.referenceStatus = result.value("error", "无法读取引用");
                else if (result.value("diskRevision", "") != panel.snapshot.value("diskRevision", ""))
                    panel.referenceStatus = "制作配置已变化，请重新载入查看引用";
                else panel.snapshot["references"] = std::move(result["references"]);
            }
        } catch (const std::exception& error) {
            if (current) panel.referenceStatus = error.what();
        }
    }
    if (panel.referencesRequested && !panel.referenceTask.valid() && !panel.task.valid()) {
        panel.referenceGeneration = panel.catalogGeneration;
        panel.referencesRequested = false;
        panel.referenceTask = std::async(std::launch::async, ccreator::updateDxFontCatalog, catalogRequest(panel));
    }
}

bool inputString(const char* label, std::string& input, const char* hint = nullptr, int* direction = nullptr) {
    struct State { std::string& text; int* direction; } state{input, direction};
    const auto callback = [](ImGuiInputTextCallbackData* data) {
        auto& state = *static_cast<State*>(data->UserData);
        if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory) {
            *state.direction = data->EventKey == ImGuiKey_UpArrow ? -1 : 1;
        } else {
            state.text.resize(size_t(data->BufTextLen));
            data->Buf = state.text.data();
        }
        return 0;
    };
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_CallbackResize;
    if (direction) flags |= ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_EnterReturnsTrue;
    if (hint) return ImGui::InputTextWithHint(label, hint, input.data(), input.capacity() + 1, flags, callback, &state);
    return ImGui::InputText(label, input.data(), input.capacity() + 1, flags, callback, &state);
}

std::string fieldSearchKey(std::string text) {
    text.erase(std::remove_if(text.begin(), text.end(), [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }), text.end());
    return colorKey(std::move(text));
}

const ordered_json* findColorRow(const Panel& panel, const std::string& name) {
    const auto key = colorKey(name);
    for (const auto& row : pr::member(catalog(panel), "colors")) {
        if (colorKey(row.value("name", "")) == key) return &row;
    }
    return nullptr;
}

bool isShadowedColor(const Panel& panel, const ordered_json& row) {
    return findColorRow(panel, row.value("name", "")) != &row;
}

using Rgb = std::array<int, 3>;

bool validColorRgb(const Rgb& rgb) {
    return std::all_of(rgb.begin(), rgb.end(), [](int channel) { return channel >= 0 && channel <= 255; });
}

std::string colorHex(const Rgb& rgb) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string hex = "#";
    for (const int channel : rgb) {
        const auto value = std::clamp(channel, 0, 255);
        hex.push_back(digits[value / 16]);
        hex.push_back(digits[value % 16]);
    }
    return hex;
}

bool parseColorHex(std::string hex, Rgb& rgb) {
    constexpr std::string_view digits = "0123456789abcdef";
    hex = colorKey(std::move(hex));
    if (!hex.empty() && hex.front() == '#') hex.erase(0, 1);
    if (hex.size() != 6) return false;
    for (size_t i = 0; i < rgb.size(); ++i) {
        const auto high = digits.find(hex[i * 2]);
        const auto low = digits.find(hex[i * 2 + 1]);
        if (high == digits.npos || low == digits.npos) return false;
        rgb[i] = static_cast<int>(high * 16 + low);
    }
    return true;
}

std::string colorRgbText(const Rgb& rgb) {
    return std::to_string(rgb[0]) + ", " + std::to_string(rgb[1]) + ", " + std::to_string(rgb[2]);
}

bool colorMatches(const ordered_json& row, const std::string& query) {
    if (query.empty()) return true;
    const auto rgb = row["rgb"].get<Rgb>();
    const auto key = fieldSearchKey(query);
    return fieldSearchKey(row.value("name", "") + " " + colorRgbText(rgb) + " " + colorHex(rgb)).find(key) != std::string::npos;
}

ImVec4 colorSwatchValue(const Rgb& rgb) {
    return {std::clamp(rgb[0], 0, 255) / 255.0f, std::clamp(rgb[1], 0, 255) / 255.0f,
            std::clamp(rgb[2], 0, 255) / 255.0f, 1.0f};
}

std::string fontLabel(const ordered_json& font) {
    auto name = font.value("name", "");
    if (name.empty()) name = font.value("asset", "");
    const double size = font.value("size", 0.0);
    auto sizeText = std::to_string(size);
    if (const auto dot = sizeText.find('.'); dot != std::string::npos) {
        sizeText.erase(sizeText.find_last_not_of('0') + 1);
        if (sizeText.back() == '.') sizeText.pop_back();
    }
    return std::to_string(font.value("id", 0)) + " · " + name + " · " + sizeText + "px";
}

template <typename Value>
void rememberChoice(std::vector<Value>& recent, const Value& value) {
    recent.erase(std::remove(recent.begin(), recent.end(), value), recent.end());
    recent.insert(recent.begin(), value);
    if (recent.size() > 6) recent.pop_back();
}

struct FormOption {
    const ordered_json* row;
    std::string key;
    std::string label;
    std::string tooltip;
    bool current;
    int rank;
};

struct FormSearch {
    bool enter;
    bool edited;
    int direction;
};

FormSearch drawFormSearch(Application& app, Panel& panel, WorkspaceState& st, const std::string& control, const char* hint) {
    auto& form = panel.form;
    if (ImGui::IsWindowAppearing()) {
        form.search.clear();
        form.activeResult = -1;
        form.focusSearch = true;
    }
    if (std::exchange(form.focusSearch, false)) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);
    const auto previous = form.search;
    const bool composing = aiImeComposing(app);
    const bool escape = !composing && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    int direction = 0;
    const bool enter = inputString("##search", form.search, hint, &direction);
    recordUiControl(st, control + "-search");
    if (escape) ImGui::CloseCurrentPopup();
    const bool blocked = aiImeEnterBlocked(app);
    if (enter && blocked) form.focusSearch = true;
    return {enter && !blocked, form.search != previous, composing ? 0 : direction};
}

const ordered_json* drawFormOptions(Panel& panel, WorkspaceState& st, const std::string& control,
                                    const FormSearch& search, std::vector<FormOption>& options, bool showSwatches) {
    if (options.empty()) {
        panel.form.activeResult = -1;
        ImGui::TextDisabled("没有匹配项");
        return nullptr;
    }
    std::stable_sort(options.begin(), options.end(), [](const FormOption& a, const FormOption& b) { return a.rank < b.rank; });
    const bool hasRecent = panel.form.search.empty() && options.front().rank < options.back().rank;
    auto& active = panel.form.activeResult;
    const bool reset = search.edited || active < 0;
    if (reset) {
        const auto current = std::find_if(options.begin(), options.end(), [](const FormOption& option) { return option.current; });
        active = hasRecent || !panel.form.search.empty() || current == options.end() ? 0 : int(current - options.begin());
    }
    const int count = int(options.size());
    const int previous = active;
    active = std::clamp(active + search.direction, 0, count - 1);
    const ordered_json* picked = search.enter ? options[active].row : nullptr;
    const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
    const float boxHeight = rowHeight * std::min(count, 8) + ImGui::GetStyle().WindowPadding.y * 2.0f;
    if (hasRecent) ImGui::TextDisabled("最近使用在前");
    if (ImGui::BeginChild("##options", {0, boxHeight})) {
        ImGuiListClipper clipper;
        clipper.Begin(count, rowHeight);
        if (reset || active != previous) clipper.IncludeItemByIndex(active);
        while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& option = options[i];
            ImGui::PushID(option.key.c_str());
            const auto pos = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            if (ImGui::Selectable("##choice", i == active, 0, {0, ImGui::GetTextLineHeight()})) picked = option.row;
            if (ImGui::IsItemVisible()) {
                recordUiControl(st, control + "-option:" + option.key);
                auto* draw = ImGui::GetWindowDrawList();
                const float swatch = ImGui::GetTextLineHeight() * 0.75f;
                const float padding = ImGui::GetStyle().FramePadding.x;
                const float textWidth = width - (showSwatches ? swatch + padding * 2.0f : 0.0f);
                draw->PushClipRect(pos, {pos.x + std::max(0.0f, textWidth), pos.y + rowHeight}, true);
                draw->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), option.label.c_str());
                draw->PopClipRect();
                if (showSwatches && textWidth > 0.0f) {
                    const ImVec2 min{pos.x + width - swatch - padding, pos.y + (ImGui::GetTextLineHeight() - swatch) * 0.5f};
                    const ImVec2 max{min.x + swatch, min.y + swatch};
                    draw->AddRectFilled(min, max, ImGui::GetColorU32(colorSwatchValue((*option.row)["rgb"].get<Rgb>())));
                    draw->AddRect(min, max, ImGui::GetColorU32(ImGuiCol_Border));
                }
                if (!option.tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("%s", option.tooltip.c_str());
            }
            if (i == active && (reset || active != previous)) ImGui::SetScrollHereY(0.5f);
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    if (picked) ImGui::CloseCurrentPopup();
    return picked;
}

void fontChoice(Application& app, Panel& panel, WorkspaceState& st, ordered_json& value) {
    const std::string control = "dx-font-resource";
    const int id = value.get<int>();
    const auto& fonts = pr::member(catalog(panel), "fonts");
    const auto found = std::find_if(fonts.begin(), fonts.end(), [id](const auto& font) { return font.value("id", -1) == id; });
    const auto current = found == fonts.end() ? std::string("请选择字体") : fontLabel(*found);
    const bool opened = ImGui::BeginCombo("字体资源", current.c_str(), ImGuiComboFlags_HeightLarge);
    if (!opened) {
        recordUiControl(st, control);
        if (found != fonts.end() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("%s\n%s", current.c_str(), found->value("asset", "").c_str());
        return;
    }
    const auto search = drawFormSearch(app, panel, st, control, "编号、字体名称、字号或文件");
    const auto query = fieldSearchKey(panel.form.search);
    auto options = std::vector<FormOption>();
    for (const auto& font : fonts) {
        const int candidate = font.value("id", -1);
        auto key = std::to_string(candidate);
        auto label = fontLabel(font);
        auto file = font.value("asset", "");
        if (!query.empty() && fieldSearchKey(label + " " + file).find(query) == std::string::npos) continue;
        const auto& recent = panel.recentFontResources;
        const auto rank = query.empty() ? int(std::find(recent.begin(), recent.end(), candidate) - recent.begin()) : int(query != key);
        options.push_back({&font, std::move(key), std::move(label), std::move(file), candidate == id, rank});
    }
    if (const auto* picked = drawFormOptions(panel, st, control, search, options, false)) {
        const int candidate = picked->value("id", -1);
        value = candidate;
        rememberChoice(panel.recentFontResources, candidate);
    }
    ImGui::EndCombo();
    recordUiControl(st, control);
}

ordered_json& schemeColorField(ordered_json& draft, Panel::ColorField field) {
    if (field == Panel::ColorField::Outline) return draft["outline"]["color"];
    if (field == Panel::ColorField::Shadow) return draft["shadow"]["color"];
    return draft["color"];
}

void colorChoice(Application& app, Panel& panel, WorkspaceState& st, const char* label, const std::string& control, Panel::ColorField field) {
    auto& value = schemeColorField(panel.draft, field);
    const auto current = pr::strOr(value, "");
    const auto* currentRow = findColorRow(panel, current);
    ImGui::PushID(control.c_str());
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine();
    const auto& style = ImGui::GetStyle();
    const auto fieldWidth = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("管理").x - 2.0f * style.FramePadding.x - style.ItemSpacing.x;
    ImGui::SetNextItemWidth(std::max(1.0f, fieldWidth));
    const bool opened = ImGui::BeginCombo("##color", current.c_str(), ImGuiComboFlags_HeightLarge);
    if (opened) {
        const auto search = drawFormSearch(app, panel, st, control, "名称、RGB 或十六进制");
        auto options = std::vector<FormOption>();
        std::set<std::string> names;
        for (const auto& row : pr::member(catalog(panel), "colors")) {
            const auto name = row.value("name", "");
            const auto key = colorKey(name);
            if (!names.insert(key).second || !colorMatches(row, panel.form.search)) continue;
            const auto& recent = panel.recentColors;
            const auto rank = panel.form.search.empty() ? int(std::find(recent.begin(), recent.end(), key) - recent.begin()) : int(key != fieldSearchKey(panel.form.search));
            const auto rgb = row["rgb"].get<Rgb>();
            options.push_back({&row, name, name + " · " + colorRgbText(rgb), colorHex(rgb), &row == currentRow, rank});
        }
        if (const auto* picked = drawFormOptions(panel, st, control, search, options, true)) {
            const auto name = picked->value("name", "");
            value = name;
            rememberChoice(panel.recentColors, colorKey(name));
        }
        ImGui::EndCombo();
    }
    recordUiControl(st, control);
    if (currentRow) {
        const auto last = ImGui::GetItemRectMax();
        const float frame = ImGui::GetFrameHeight();
        const float side = frame * 0.52f;
        const ImVec2 max{last.x - frame - style.FramePadding.x, last.y - (frame - side) * 0.5f};
        const ImVec2 min{max.x - side, max.y - side};
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, max, ImGui::GetColorU32(colorSwatchValue((*currentRow)["rgb"].get<Rgb>())));
        draw->AddRect(min, max, ImGui::GetColorU32(ImGuiCol_Border));
    }
    ImGui::SameLine();
    if (ImGui::Button("管理")) panel.manageColorField = field;
    recordUiControl(st, control + "-manage");
    ImGui::PopID();
}

void drawColorFields(Panel& panel, WorkspaceState& st) {
    auto& value = panel.draft["rgb"];
    auto rgb = value.get<Rgb>();
    const auto swatch = colorSwatchValue(rgb);
    float channels[]{swatch.x, swatch.y, swatch.z};
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("颜色");
    ImGui::SameLine();
    if (ImGui::ColorEdit3("##picker", channels, ImGuiColorEditFlags_Uint8 | ImGuiColorEditFlags_NoInputs)) {
        for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = static_cast<int>(std::lround(channels[i] * 255.0f));
        value = rgb;
        panel.form.hex = colorHex(rgb);
        panel.form.hexValid = true;
    }
    recordUiControl(st, "dx-font-color-picker");
    if (ImGui::InputInt3("RGB", rgb.data())) {
        value = rgb;
        if (validColorRgb(rgb)) {
            panel.form.hex = colorHex(rgb);
            panel.form.hexValid = true;
        }
    }
    recordUiControl(st, "dx-font-rgb");
    if (inputString("十六进制", panel.form.hex, "#RRGGBB")) {
        panel.form.hexValid = parseColorHex(panel.form.hex, rgb);
        if (panel.form.hexValid) value = rgb;
    }
    recordUiControl(st, "dx-font-hex");
    if (!panel.form.hexValid) ImGui::TextWrapped("请输入六位十六进制颜色，例如 #FF9900。");
    else if (!validColorRgb(value.get<Rgb>())) ImGui::TextWrapped("RGB 各通道必须为 0 到 255 的整数。");
}

void drawSchemeEffect(Application& app, Panel& panel, WorkspaceState& st, Panel::ColorField field, const char* label,
                      const char* colorLabel, const char* sizeLabel, const std::string& control, const char* sizeKey) {
    auto& effect = panel.draft[field == Panel::ColorField::Outline ? "outline" : "shadow"];
    auto& remembered = field == Panel::ColorField::Outline ? panel.form.outlineWidth : panel.form.shadowSize;
    int size = effect.value(sizeKey, 0);
    bool enabled = size > 0;
    if (ImGui::Checkbox(label, &enabled)) {
        size = enabled ? remembered : 0;
        effect[sizeKey] = size;
    }
    recordUiControl(st, control + "-enabled");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFrameHeight() * 4);
    if (ImGui::InputInt(sizeLabel, &size, 0)) {
        effect[sizeKey] = size;
        if (size > 0) remembered = size;
    }
    recordUiControl(st, control + (field == Panel::ColorField::Outline ? "-width" : "-size"));
    colorChoice(app, panel, st, colorLabel, control + "-color", field);
}

void drawFields(Application& app, Panel& panel, WorkspaceState& st) {
    auto& draft = panel.draft;
    if (!panel.showColors && panel.edit == Edit::Update) ImGui::Text("编号 %d", panel.selected);
    inputString("名称", draft["name"].get_ref<std::string&>());
    recordUiControl(st, "dx-font-name");
    if (panel.showColors) { drawColorFields(panel, st); return; }
    fontChoice(app, panel, st, draft["font"]);
    ImGui::InputDouble("缩放", &draft["scale"].get_ref<double&>(), 0.05, 0.25, "%.4g");
    recordUiControl(st, "dx-font-scale");
    colorChoice(app, panel, st, "文字颜色", "dx-font-text-color", Panel::ColorField::Text);
    drawSchemeEffect(app, panel, st, Panel::ColorField::Outline, "字边", "字边颜色", "字边宽度", "dx-font-outline", "width");
    drawSchemeEffect(app, panel, st, Panel::ColorField::Shadow, "阴影", "阴影颜色", "阴影大小", "dx-font-shadow", "size");
}

void drawReferences(Panel& panel, const ordered_json& selected) {
    const auto key = panel.showColors ? colorKey(selected.value("name", "")) : std::to_string(panel.selected);
    const auto& reference = pr::member(pr::member(panel.snapshot, "references"), collection(panel));
    const auto& summary = pr::member(reference, key.c_str());
    const auto count = summary.is_object() ? summary.value("count", 0) : 0;
    const auto heading = std::string(panel.showColors ? "预制和 Lua 引用" : "制作预制引用") + "（" +
        std::to_string(count) + " 处）###font-reference-files";
    if (reference.is_object() && ImGui::CollapsingHeader(heading.c_str())) {
        const auto& paths = pr::member(summary, "paths");
        if (paths.empty()) ImGui::TextDisabled("无");
        else {
            ImGui::BeginChild("##font-reference-files", ImVec2(0, ImGui::GetFrameHeight() * 6),
                ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
            ImGuiListClipper clipper;
            clipper.Begin(int(paths.size()));
            while (clipper.Step()) for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
                ImGui::BulletText("%s", paths[index].get_ref<const std::string&>().c_str());
            ImGui::EndChild();
        }
    }
    if (panel.showColors) {
        std::vector<const ordered_json*> matches;
        for (const auto& scheme : pr::member(catalog(panel), "schemes")) {
            const auto text = colorKey(scheme.value("color", ""));
            const auto& outline = pr::member(scheme, "outline");
            const auto& shadow = pr::member(scheme, "shadow");
            const auto outlineColor = colorKey(pr::strOr(pr::member(outline, "color"), ""));
            const auto shadowColor = colorKey(pr::strOr(pr::member(shadow, "color"), ""));
            if (key == text || key == outlineColor || key == shadowColor) matches.push_back(&scheme);
        }
        const auto label = "引用此颜色的字体方案（" + std::to_string(matches.size()) + "）###font-reference-schemes";
        if (!ImGui::CollapsingHeader(label.c_str())) return;
        if (matches.empty()) { ImGui::TextDisabled("无"); return; }
        ImGui::BeginChild("##font-reference-schemes", ImVec2(0, ImGui::GetFrameHeight() * 6), ImGuiChildFlags_Borders);
        ImGui::BeginDisabled(panel.edit != Edit::None || panel.colorSelection.has_value());
        for (const auto* scheme : matches) {
            const int id = scheme->value("id", -1);
            const auto display = std::to_string(id) + " · " + scheme->value("name", "");
            if (ImGui::Selectable(display.c_str())) {
                panel.showColors = false;
                panel.selected = id;
                panel.search.clear();
                panel.scrollToSelected = true;
            }
        }
        ImGui::EndDisabled();
        ImGui::EndChild();
    }
}

void beginEdit(Panel& panel, Edit edit, const ordered_json* row) {
    panel.edit = edit;
    panel.status.clear();
    panel.form = {};
    if (edit == Edit::Remove) return;
    if (edit != Edit::Add) {
        panel.draft = *row;
        if (edit == Edit::Copy) {
            panel.draft["name"].get_ref<std::string&>() += " 副本";
            panel.draft.erase("id");
            panel.draft.erase("sourceRow");
        }
    } else if (panel.showColors) {
        panel.draft = {{"name", ""}, {"rgb", {255, 255, 255}}};
    } else {
        const auto& fonts = pr::member(catalog(panel), "fonts");
        const auto& colors = pr::member(catalog(panel), "colors");
        const auto color = colors.empty() ? "" : colors.front().value("name", "");
        const int defaultFont = fonts.empty() ? -1 : fonts.front().value("id", -1);
        const int font = row ? row->value("font", defaultFont) : defaultFont;
        panel.draft = {{"name", ""}, {"font", font},
            {"scale", 1.0}, {"color", color}, {"outline", {{"width", 0}, {"color", "black"}}},
            {"shadow", {{"size", 0}, {"color", "black"}}}};
    }
    if (panel.showColors) {
        panel.form.hex = colorHex(panel.draft["rgb"].get<Rgb>());
    } else {
        panel.draft["scale"] = panel.draft.value("scale", 1.0);
        panel.form.outlineWidth = std::max(1, panel.draft["outline"].value("width", 0));
        panel.form.shadowSize = std::max(1, panel.draft["shadow"].value("size", 0));
    }
}

ordered_json unsavedReferences(const Application& app, const WorkspaceState& st, const Panel& panel,
                               const ordered_json* selected) {
    auto references = ordered_json::array();
    if (panel.edit != Edit::Remove && (!panel.showColors || panel.edit != Edit::Update ||
        panel.draft.value("name", "") == selected->value("name", ""))) return references;
    const auto add = [&](const WorkspaceState& view) {
        if (!view.hdProject || !view.editDocument->dirty()) return;
        const auto paths = pr::detectProjectPaths(documentContextPath(view));
        if (paths.productUiRoot.empty() || workspacePathKey(paths.productUiRoot) != workspacePathKey(panel.resource)) return;
        for (const auto& component : view.editDocument->doc.arr) {
            if (!component.is_object()) continue;
            if (panel.showColors) {
                if (component.value("__type__", "") != "cc.LabelExt") continue;
                const auto name = component.value("fontSchemeColorName", "");
                if (colorKey(name) == colorKey(selected->value("name", ""))) {
                    references.push_back({{"name", name}});
                    return;
                }
            } else for (const char* key : {"fontSchemeId", "normalFontSchemeId", "hoverFontSchemeId",
                        "pressedFontSchemeId", "disabledFontSchemeId", "checkedNormalFontSchemeId"}) {
                const auto& id = pr::member(component, key);
                if (id.is_number_integer() && id == panel.selected) {
                    references.push_back({{"id", panel.selected}});
                    return;
                }
            }
        }
    };
    if (app.sessionReady) for (const auto& view : app.session.workspaces) add(*view);
    else add(st);
    return references;
}

void saveEdit(Application& app, Panel& panel, WorkspaceState& st, const ordered_json* selected) {
    ordered_json action{{"collection", collection(panel)}};
    if (panel.edit == Edit::Remove) {
        action["action"] = "remove";
        action["key"] = panel.selected;
    } else if (panel.edit == Edit::Update) {
        action["action"] = "update";
        action["key"] = panel.selected;
        action["patch"] = panel.draft;
    } else {
        action["action"] = "create";
        action["value"] = panel.draft;
    }
    startJob(panel, std::move(action), unsavedReferences(app, st, panel, selected));
}

inspector::SchemeSample makeSample(const ordered_json& row, const std::string& resource,
                                  const std::string& project, const pr::DxFontSchemeOptions& options,
                                  const std::string& backend, const std::string& text, int width, int height) {
    inspector::SchemeSample sample;
    const auto table = pr::dxTextCatalogFor(u8path(resource),sample.error);
    if (!table) return sample;
    pr::DxFontScheme draft;
    draft.fontId = row.value("font",-1);
    draft.scale = row.value("scale",1.);
    draft.colorName = row.value("color","");
    const auto effect = [&](const char* name, const char* amount, int& size, std::string& color) {
        const auto& values = pr::member(row,name);
        size = pr::intOr(pr::member(values,amount),0);
        color = pr::strOr(pr::member(values,"color"),"");
    };
    effect("outline","width",draft.outlineWidth,draft.outlineColorName);
    effect("shadow","size",draft.shadowSize,draft.shadowColorName);
    const auto style = table->resolveScheme(row.value("id",-1),options,sample.error,&draft);
    if (!style) return sample;
    return inspector::renderSchemeSample(*style,(u8path(project)/"assets").u8string(),backend,text,width,height);
}

void drawSchemeSample(Application& app, WorkspaceState& st, Panel& panel, const ordered_json& row) {
    const float dpi = app.theme.scale;
    ImGui::Separator();
    inputString("试样文字", panel.sampleText);
    recordUiControl(st, "dx-font-sample-text");
    if (ImGui::RadioButton("深色背景", !panel.sampleLight)) panel.sampleLight = false;
    ImGui::SameLine();
    if (ImGui::RadioButton("浅色背景", panel.sampleLight)) panel.sampleLight = true;
    recordUiControl(st, "dx-font-sample-light");
    const float width = std::max(32.f,ImGui::GetContentRegionAvail().x);
    const int innerWidth = std::max(1,int(width/dpi)-16), height = 96;
    pr::DxFontSchemeOptions options;
    options.locale = st.preview.dxLocale;
    options.fontOffset = st.preview.dxFontSizeOffset;
    const auto& backend = app.platform.previewTextBackend;
    ordered_json key = {row, panel.sampleText, options.locale, options.fontOffset, backend,
                        innerWidth, panel.snapshot.value("diskRevision","")};
    if (!std::isfinite(row.value("scale", 1.0))) key[0]["scale"] = nullptr;
    if (panel.sampleJob.valid() && panel.sampleJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        inspector::SchemeSample result;
        try { result = panel.sampleJob.get(); }
        catch (const std::exception& e) { result.error = e.what(); }
        if (panel.pendingSampleKey == key) {
            panel.sampleKey = key;
            panel.sampleError = std::move(result.error);
            panel.missingGlyphs = std::move(result.missing);
            panel.sampleTexture.reset();
            if (!result.image.empty()) {
                auto* srv = uploadUiTexture(app,result.image);
                if (!srv) panel.sampleError = "试样纹理上传失败";
                else panel.sampleTexture = std::shared_ptr<void>(srv, [](void* texture) {
                    static_cast<ID3D11ShaderResourceView*>(texture)->Release();
                });
                panel.sampleWidth = result.image.width;
                panel.sampleHeight = result.image.height;
            }
        }
    }
    if (panel.sampleKey != key && !panel.sampleJob.valid()) {
        panel.pendingSampleKey = key;
        panel.sampleJob = std::async(std::launch::async,makeSample,row,panel.resource,panel.project,options,
                                     backend,panel.sampleText,innerWidth,height);
    }
    const ImVec2 p = ImGui::GetCursorScreenPos(), size(width,(height+12)*dpi);
    const ImVec2 end(p.x + size.x,p.y + size.y);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p,end,panel.sampleLight ? IM_COL32(242,242,242,255) : IM_COL32(32,37,43,255));
    if (panel.sampleKey == key && panel.sampleTexture) {
        draw->PushClipRect(p,end,true);
        const ImVec2 start(p.x+8*dpi,p.y+6*dpi);
        draw->AddImage(reinterpret_cast<ImTextureID>(panel.sampleTexture.get()),start,
                       {start.x+float(panel.sampleWidth)*dpi,start.y+float(panel.sampleHeight)*dpi});
        draw->PopClipRect();
    }
    ImGui::Dummy(size);
    recordUiControl(st,"dx-font-sample");
    if (panel.sampleKey == key) {
        if (!panel.sampleError.empty()) ImGui::TextWrapped("%s", panel.sampleError.c_str());
        if (!panel.missingGlyphs.empty()) ImGui::TextWrapped("缺字：%s", panel.missingGlyphs.c_str());
    }
}

std::string schemeFontDescription(const Panel& panel, const ordered_json& scheme) {
    const int fontId = scheme.value("font", -1);
    const auto& fonts = pr::member(catalog(panel), "fonts");
    const auto resource = std::find_if(fonts.begin(), fonts.end(), [fontId](const auto& row) {
        return row.value("id", -1) == fontId;
    });
    if (resource == fonts.end()) return "字体资源 " + std::to_string(fontId) + " 不可用";
    auto name = resource->value("name", "");
    if (name.empty()) name = resource->value("asset", "");
    return name + " · " + std::to_string(resource->value("size", 0)) + "px";
}

ImU32 colorSwatch(const ordered_json& row) {
    return ImGui::GetColorU32(colorSwatchValue(row["rgb"].get<Rgb>()));
}

ImU32 schemeSwatch(const Panel& panel, const std::string& name) {
    if (name.empty()) return 0;
    const auto* row = findColorRow(panel, name);
    return row ? colorSwatch(*row) : 0;
}

struct ListChoice {
    int id;
    bool activate;
};

std::optional<ListChoice> drawList(Panel& panel, WorkspaceState& st) {
    if (std::exchange(panel.focusSearch, false)) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);
    const bool changed = inputString("##font-catalog-search", panel.search,
        panel.showColors ? "搜索名称、RGB 或 Hex" : "搜索编号或名称");
    recordUiControl(st, "dx-font-search");

    struct Match { int id, score; const ordered_json* row; };
    std::vector<Match> matches;
    const inspector::DxFontSchemeFilter filter(panel.search);
    int index = 0;
    for (const auto& row : rows(panel)) {
        const int id = panel.showColors ? index++ : row.value("id", -1);
        const int score = panel.showColors ? (colorMatches(row, panel.search) ? 0 : -1)
            : filter.score(id, row.value("name", ""));
        if (score >= 0) matches.push_back({id, score, &row});
    }
    if (!panel.search.empty() && !panel.showColors) {
        std::stable_sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) { return a.score < b.score; });
    }
    ImGui::TextDisabled("%zu / %zu 条", matches.size(), rows(panel).size());

    std::optional<ListChoice> clicked;
    ImGui::BeginChild("##dx-font-catalog-list", ImVec2(0, 0));
    if (changed) ImGui::SetScrollY(0);
    if (matches.empty() && panel.snapshot.is_object()) ImGui::TextDisabled("没有匹配的条目");
    const auto spacing = ImGui::GetStyle().ItemSpacing;
    const float textHeight = ImGui::GetTextLineHeight();
    const float rowHeight = 2 * textHeight + spacing.y;
    ImGuiListClipper clipper;
    clipper.Begin(int(matches.size()));
    if (panel.scrollToSelected) {
        const auto active = std::find_if(matches.begin(), matches.end(), [&](const Match& item) { return item.id == panel.selected; });
        if (active != matches.end()) clipper.IncludeItemByIndex(int(active - matches.begin()));
    }
    while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const auto& [id, score, row] = matches[i];
        ImGui::PushID(id);
        if (ImGui::Selectable("##row", id == panel.selected, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0, rowHeight)))
            clicked = ListChoice{id, ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)};
        recordUiControl(st, "dx-font-row:" + std::to_string(id));
        if (panel.scrollToSelected && id == panel.selected) ImGui::SetScrollHereY(0.35f);
        auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        const float pad = textHeight * 0.35f;
        min.x += pad;
        min.y += spacing.y * 0.5f;
        auto* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(min, max, true);
        const auto name = row->value("name", "");
        const auto label = panel.showColors ? name : std::to_string(id) + " · " + name;
        draw->AddText(min, ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
        min.y += textHeight;
        ImU32 swatches[3]{};
        int count = 0;
        std::string summary;
        if (panel.showColors) {
            summary = colorRgbText((*row)["rgb"].get<Rgb>());
            if (isShadowedColor(panel, *row)) summary += "  ·  被遮蔽";
            swatches[count++] = colorSwatch(*row);
        } else {
            summary = schemeFontDescription(panel, *row);
            swatches[count++] = schemeSwatch(panel, row->value("color", ""));
            const auto& outline = pr::member(*row, "outline");
            const auto& shadow = pr::member(*row, "shadow");
            swatches[count++] = pr::intOr(pr::member(outline, "width"), 0) > 0
                ? schemeSwatch(panel, pr::strOr(pr::member(outline, "color"), "")) : 0;
            swatches[count++] = pr::intOr(pr::member(shadow, "size"), 0) > 0
                ? schemeSwatch(panel, pr::strOr(pr::member(shadow, "color"), "")) : 0;
        }
        const float swatchSize = textHeight * 0.7f;
        const float stride = swatchSize + pad;
        const float swatchLeft = max.x - count * stride;
        draw->PushClipRect(min, {swatchLeft - pad, max.y}, true);
        draw->AddText(min, ImGui::GetColorU32(ImGuiCol_TextDisabled), summary.c_str());
        draw->PopClipRect();
        for (int j = 0; j < count; ++j) {
            const ImVec2 a(swatchLeft + j * stride, min.y + (textHeight - swatchSize) * 0.5f);
            const ImVec2 b(a.x + swatchSize, a.y + swatchSize);
            if (swatches[j]) draw->AddRectFilled(a, b, swatches[j], 2.f);
            draw->AddRect(a, b, ImGui::GetColorU32(ImGuiCol_Border), 2.f);
        }
        draw->PopClipRect();
        ImGui::PopID();
    }
    panel.scrollToSelected = false;
    ImGui::EndChild();
    return clicked;
}

bool prepareCatalog(Application& app, const WorkspaceState& st, bool colors) {
    auto& panel = app.dxFontCatalog;
    if (panel.task.valid()) return false;
    const auto paths = pr::detectProjectPaths(documentContextPath(st));
    Panel next;
    if (workspacePathKey(panel.resource) == workspacePathKey(paths.productUiRoot)) {
        next.recentFontResources = std::move(panel.recentFontResources);
        next.recentColors = std::move(panel.recentColors);
    }
    next.referenceTask = std::move(panel.referenceTask);
    next.sampleJob = std::move(panel.sampleJob);
    next.sampleText = std::move(panel.sampleText);
    next.sampleLight = panel.sampleLight;
    next.showColors = colors;
    next.project = paths.projectRoot;
    next.resource = paths.productUiRoot;
    next.requested = true;
    next.focusSearch = true;
    if (!paths.isHd || next.resource.empty()) next.status = "未找到当前 DX 工程的制作配置";
    else startJob(next);
    panel = std::move(next);
    return true;
}

void changePage(Panel& panel, bool colors) {
    panel.showColors = colors;
    panel.selected = -1;
    panel.search.clear();
    panel.status.clear();
    panel.focusSearch = true;
}

void startEdit(Panel& panel, Edit edit, const ordered_json* row) {
    beginEdit(panel, edit, row);
    panel.originalDraft = panel.draft;
}

bool hasDraftChanges(const Panel& panel) {
    return panel.edit != Edit::None && panel.edit != Edit::Remove &&
        (panel.draft != panel.originalDraft || (panel.showColors && !panel.form.hexValid));
}

void enterColorSelection(Panel& panel) {
    const auto field = std::exchange(panel.manageColorField, Panel::ColorField::None);
    const auto current = colorKey(pr::strOr(schemeColorField(panel.draft, field), ""));
    const auto* selected = panel.edit == Edit::Update ? selectedRow(panel) : nullptr;
    panel.colorSelection.emplace(Panel::ColorSelection{field, panel.edit, panel.selected, panel.staleDraft,
        std::move(panel.search), std::move(panel.draft), std::move(panel.originalDraft),
        selected ? *selected : ordered_json{}, std::move(panel.form)});
    cancelEdit(panel);
    changePage(panel, true);
    int index = 0;
    for (const auto& row : rows(panel)) {
        if (colorKey(row.value("name", "")) == current) {
            panel.selected = index;
            panel.scrollToSelected = true;
            break;
        }
        ++index;
    }
}

void returnToScheme(Panel& panel, const std::string& color = {}) {
    auto previous = std::move(*panel.colorSelection);
    panel.colorSelection.reset();
    changePage(panel, false);
    panel.edit = previous.edit;
    panel.selected = previous.scheme;
    panel.search = std::move(previous.search);
    panel.draft = std::move(previous.draft);
    panel.originalDraft = std::move(previous.originalDraft);
    panel.form = std::move(previous.form);
    panel.focusSearch = false;
    panel.scrollToSelected = true;
    const auto* current = selectedRow(panel);
    panel.staleDraft = previous.staleDraft || (!previous.originalScheme.is_null() &&
        (!current || *current != previous.originalScheme));
    if (panel.staleDraft) panel.status = "磁盘上的原方案已变化，请取消编辑后重新打开该方案";
    if (!color.empty()) {
        schemeColorField(panel.draft, previous.field) = color;
        rememberChoice(panel.recentColors, colorKey(color));
    }
}

bool validTarget(Application& app, const WorkspaceState& st, const Panel::Target& target) {
    return target.document.lock() == st.editDocument && target.token &&
        st.editDocument->objectToken(target.component) == target.token && !aiDocumentBusy(app, st);
}

bool applySelection(Application& app, WorkspaceState& st, Panel& panel) {
    if (panel.colorSelection) {
        const auto* color = selectedRow(panel);
        if (color && !isShadowedColor(panel, *color)) returnToScheme(panel, color->value("name", ""));
        return false;
    }
    if (!panel.target) return false;
    const auto& target = *panel.target;
    if (!validTarget(app, st, target)) {
        panel.status = "原控件已失效，请从属性栏重新打开字体方案";
        return false;
    }
    auto& ui = st.panels.inspectorUi;
    if (!ui.applyDxFontScheme(*st.editDocument, target.component, target.path, panel.selected)) {
        panel.status = ui.error;
        return false;
    }
    return true;
}

bool leaveEdit(Panel& panel, Panel::LeaveEdit action, int row = -1) {
    using Leave = Panel::LeaveEdit;
    cancelEdit(panel);
    if (action == Leave::Close) return true;
    if (action == Leave::ReturnToScheme) returnToScheme(panel);
    if (action == Leave::SelectRow) {
        panel.selected = row;
        panel.status.clear();
    }
    if (action == Leave::Reload) {
        panel.reloading = true;
        panel.scrollToSelected = true;
        startJob(panel);
    }
    return false;
}

bool requestLeaveEdit(Panel& panel, Panel::LeaveEdit action, int row = -1) {
    if (!hasDraftChanges(panel)) return leaveEdit(panel, action, row);
    panel.leaveEdit = action;
    panel.nextRow = row;
    ImGui::OpenPopup("未保存的修改");
    return false;
}

bool drawDiscardPrompt(Panel& panel, WorkspaceState& st) {
    bool closing = false;
    if (!ImGui::BeginPopupModal("未保存的修改", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return false;
    const bool close = ui::modalCloseButton();
    recordUiControl(st, "dx-font-discard-title-close");
    ImGui::TextUnformatted("当前修改尚未保存。可以继续编辑后保存，也可以放弃修改。");
    const ui::DialogButton buttons[] = {{"继续编辑", "dx-font-continue-edit"}, {"放弃修改", "dx-font-discard-edit"}};
    const int action = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons, ui::DialogOptions{-1});
    if (action == 1)
        closing = leaveEdit(panel, panel.leaveEdit, panel.nextRow);
    if (close || action >= 0) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return closing;
}

bool drawFooter(Application& app, WorkspaceState& st, Panel& panel, bool closeRequested) {
    const bool editing = panel.edit != Edit::None;
    const bool selectColor = panel.colorSelection.has_value();
    const bool selecting = selectColor || (!panel.showColors && panel.target);
    const auto* selected = selectedRow(panel);
    const bool canApply = !editing && selecting && selected && (selectColor
        ? !isShadowedColor(panel, *selected) : validTarget(app, st, *panel.target));
    const bool canSave = !panel.staleDraft && (!editing || !panel.showColors || panel.edit == Edit::Remove ||
        (panel.form.hexValid && validColorRgb(panel.draft["rgb"].get<Rgb>())));
    const char* save = panel.edit == Edit::Remove ? "确认删除" : panel.showColors ? "保存颜色" : "保存方案";
    const ui::DialogButton buttons[] = {
        {"重新载入", "dx-font-reload"},
        {selectColor ? "返回字体方案" : "关闭", "dx-font-close"},
        editing ? ui::DialogButton{"取消编辑", "dx-font-cancel"}
                : ui::DialogButton{selectColor ? "使用此颜色" : "应用到当前控件",
                      selectColor ? "dx-font-use-color" : "dx-font-apply", nullptr, canApply},
        {save, "dx-font-save", nullptr, canSave},
    };
    const int count = editing ? 4 : selecting ? 3 : 2;
    const int action = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons, count, {-1});
    if (closeRequested || action == 1)
        return requestLeaveEdit(panel, selectColor ? Panel::LeaveEdit::ReturnToScheme : Panel::LeaveEdit::Close);
    if (action == 0) return requestLeaveEdit(panel, Panel::LeaveEdit::Reload);
    if (action == 2) {
        if (!editing) return applySelection(app, st, panel);
        cancelEdit(panel);
        panel.status.clear();
    }
    if (action == 3) saveEdit(app, panel, st, selected);
    return false;
}

void drawDetails(Application& app, WorkspaceState& st, Panel& panel) {
    const auto* row = selectedRow(panel);
    if (panel.edit == Edit::None && panel.snapshot.is_object()) {
        if (ImGui::Button(panel.showColors ? "新增颜色" : "新增方案")) startEdit(panel, Edit::Add, row);
        recordUiControl(st, "dx-font-add");
        ImGui::BeginDisabled(!row);
        ImGui::SameLine();
        if (ImGui::Button("复制")) startEdit(panel, Edit::Copy, row);
        recordUiControl(st, "dx-font-copy");
        ImGui::SameLine();
        if (ImGui::Button("编辑")) startEdit(panel, Edit::Update, row);
        recordUiControl(st, "dx-font-edit");
        ImGui::SameLine();
        if (ImGui::Button("删除")) startEdit(panel, Edit::Remove, row);
        recordUiControl(st, "dx-font-remove");
        ImGui::EndDisabled();
    }
    if (panel.edit != Edit::None) {
        if (panel.edit == Edit::Remove) {
            ImGui::TextWrapped("确认删除 %s？", row->at("name").get_ref<const std::string&>().c_str());
            drawReferences(panel, *row);
        } else {
            if (!panel.showColors) drawSchemeSample(app, st, panel, panel.draft);
            drawFields(app, panel, st);
        }
        return;
    }
    if (!row) {
        if (panel.snapshot.is_object()) ImGui::TextDisabled("从左侧列表选择一项");
        return;
    }
    const auto name = row->value("name", "");
    const auto caption = panel.showColors ? name : std::to_string(panel.selected) + " · " + name;
    ImGui::Spacing();
    ImGui::TextWrapped("%s", caption.c_str());
    if (!panel.showColors) {
        recordUiControl(st, "dx-font-selected:" + std::to_string(panel.selected));
        ImGui::TextDisabled("%s", schemeFontDescription(panel, *row).c_str());
        drawSchemeSample(app, st, panel, *row);
    } else {
        const auto rgb = row->value("rgb", Rgb{});
        if (validColorRgb(rgb)) {
            ImGui::ColorButton("##color-sample", colorSwatchValue(rgb));
            ImGui::SameLine();
            ImGui::Text("%s   RGB %s", colorHex(rgb).c_str(), colorRgbText(rgb).c_str());
        }
        if (isShadowedColor(panel, *row)) ImGui::TextDisabled("同名颜色的首条记录生效");
    }
    if (panel.referencesRequested || (panel.referenceTask.valid() && panel.referenceGeneration == panel.catalogGeneration &&
        !pr::member(panel.snapshot, "references").is_object())) ImGui::TextDisabled("正在扫描引用…");
    if (!panel.referenceStatus.empty()) ImGui::TextWrapped("%s", panel.referenceStatus.c_str());
    drawReferences(panel, *row);
}

} // namespace

void requestDxFontCatalog(Application& app, const WorkspaceState& st, bool colors) {
    prepareCatalog(app, st, colors);
}

void requestDxFontSchemePicker(Application& app, const WorkspaceState& st, int component,
                               const std::string& path, int current) {
    const auto token = st.editDocument->objectToken(component);
    if (!token || !prepareCatalog(app, st, false)) return;
    auto& panel = app.dxFontCatalog;
    panel.target = Panel::Target{st.editDocument, token, component, path};
    panel.selected = current;
    panel.scrollToSelected = true;
}

void drawDxFontCatalog(Application& app, WorkspaceState& st) {
    auto& panel = app.dxFontCatalog;
    pollJob(app, st, panel);
    pollReferences(panel);
    if (std::exchange(panel.requested, false)) ImGui::OpenPopup(title);
    const auto work = ImGui::GetMainViewport()->WorkSize;
    const float scale = app.theme.scale;
    ImGui::SetNextWindowSize(ImVec2(std::min(work.x - 20, 990 * scale), std::min(work.y - 20, 680 * scale)),
        ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoSavedSettings)) return;

    const bool loading = panel.task.valid();
    const bool closeRequested = ui::modalCloseButton(!loading);
    recordUiControl(st, "dx-font-title-close");
    ImGui::BeginDisabled(loading || panel.edit != Edit::None);
    if (panel.colorSelection) {
        const auto field = panel.colorSelection->field;
        ImGui::TextUnformatted(field == Panel::ColorField::Text ? "选择文字颜色" :
            field == Panel::ColorField::Outline ? "选择字边颜色" : "选择阴影颜色");
    } else {
        if (ImGui::RadioButton("字体方案", !panel.showColors) && panel.showColors) changePage(panel, false);
        ImGui::SameLine();
        if (ImGui::RadioButton("颜色管理", panel.showColors) && !panel.showColors) changePage(panel, true);
    }
    ImGui::EndDisabled();

    const auto available = ImGui::GetContentRegionAvail();
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float statusHeight = ImGui::GetTextLineHeightWithSpacing() * 2;
    const float buttonsHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    const float bodyHeight = std::max(1.f, available.y - buttonsHeight - statusHeight);
    const float leftWidth = std::floor((available.x - gap) * 0.39f);
    std::optional<ListChoice> listChoice;
    ImGui::BeginDisabled(loading);
    if (ImGui::BeginChild("##font-catalog-choices", ImVec2(leftWidth, bodyHeight), ImGuiChildFlags_Borders)) {
        if (panel.snapshot.is_object()) listChoice = drawList(panel, st);
    }
    ImGui::EndChild();
    ImGui::EndDisabled();
    bool closing = false;
    if (listChoice) {
        if (panel.edit != Edit::None) {
            if (panel.selected != listChoice->id || listChoice->activate)
                requestLeaveEdit(panel, Panel::LeaveEdit::SelectRow, listChoice->id);
        } else {
            panel.selected = listChoice->id;
            panel.status.clear();
            if (listChoice->activate && (panel.colorSelection || (!panel.showColors && panel.target)))
                closing = applySelection(app, st, panel);
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(loading);
    if (ImGui::BeginChild("##font-catalog-details", ImVec2(0, bodyHeight), ImGuiChildFlags_Borders)) {
        drawDetails(app, st, panel);
    }
    ImGui::EndChild();
    if (panel.manageColorField != Panel::ColorField::None) enterColorSelection(panel);

    closing |= drawFooter(app, st, panel, closeRequested);
    ImGui::EndDisabled();
    if (!panel.status.empty()) ImGui::TextWrapped("%s", panel.status.c_str());
    else if (panel.target && !validTarget(app, st, *panel.target)) ImGui::TextDisabled("原控件已失效");
    closing |= drawDiscardPrompt(panel, st);
    if (closing) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

} // namespace editor
