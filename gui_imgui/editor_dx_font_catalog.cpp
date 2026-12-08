#include "editor_game_font.h"
#include "ccreator_export.h"
#include "dx_text_catalog.h"
#include "editor_context.h"
#include "editor_ui.h"
#include "editor_preview.h"
#include "editor_test_driver.h"
#include "editor_workspace.h"

#include <algorithm>
#include <cmath>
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

void startJob(Panel& panel, ordered_json action = nullptr, ordered_json openReferences = ordered_json::array()) {
    if (panel.task.valid() || panel.resource.empty()) return;
    ordered_json request{{"project", panel.project}, {"productUiRoot", panel.resource},
        {"resource_key", workspacePathKey(panel.resource)}};
    panel.saving = !action.is_null();
    if (panel.saving) {
        request["action"] = std::move(action);
        request["openReferences"] = std::move(openReferences);
        request["diskRevision"] = panel.snapshot.value("diskRevision", "");
    }
    panel.status = panel.saving ? "正在检查引用并保存制作配置…" : "正在读取制作配置并扫描引用…";
    panel.task = std::async(std::launch::async, ccreator::updateDxFontCatalog, std::move(request));
}

void refreshFontPreviews(Application& app, WorkspaceState& st, Panel& panel) {
    std::string error;
    pr::dxTextCatalogFor(u8path(panel.resource), error, true);
    if (!error.empty()) panel.status += "\n预览读取失败：" + error;
    ++app.gameFontGeneration;
    const auto root = workspacePathKey(panel.resource);
    const auto invalidate = [&](WorkspaceState& view) {
        if (!view.hdProject) return;
        const auto paths = pr::detectProjectPaths(documentContextPath(view));
        if (paths.productUiRoot.empty() || workspacePathKey(paths.productUiRoot) != root) return;
        invalidateViewTexturePreview(view);
    };
    if (app.sessionReady) for (auto& view : app.session.workspaces) invalidate(*view);
    else invalidate(st);
}

void pollJob(Application& app, WorkspaceState& st, Panel& panel) {
    if (!panel.task.valid() || panel.task.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    const auto saving = std::exchange(panel.saving, false);
    try {
        auto result = panel.task.get();
        if (!result.value("ok", false)) {
            panel.status = result.value("error", "无法读取 DX 字体配置");
            return;
        }
        if (saving) {
            panel.selected = panel.edit == Edit::Remove ? -1 : result.value("selected", panel.selected);
            panel.edit = Edit::None;
            panel.draft = nullptr;
        }
        panel.snapshot = std::move(result);
        panel.sampleKey = nullptr;
        panel.status = saving ? "制作配置已保存" : "";
        if (saving) refreshFontPreviews(app, st, panel);
    } catch (const std::exception& exception) {
        panel.status = exception.what();
    }
}

bool inputString(const char* label, std::string& input) {
    return ImGui::InputText(label, input.data(), input.capacity() + 1, ImGuiInputTextFlags_CallbackResize,
        [](ImGuiInputTextCallbackData* data) {
            auto& value = *static_cast<std::string*>(data->UserData);
            value.resize(size_t(data->BufTextLen));
            data->Buf = value.data();
            return 0;
        }, &input);
}

void colorChoice(const Panel& panel, const char* label, ordered_json& value) {
    const auto current = pr::strOr(value, "");
    if (!ImGui::BeginCombo(label, current.c_str())) return;
    for (const auto& color : pr::member(catalog(panel), "colors")) {
        const auto& name = color["name"].get_ref<const std::string&>();
        if (ImGui::Selectable(name.c_str(), colorKey(current) == colorKey(name))) value = name;
    }
    ImGui::EndCombo();
}

std::string fontLabel(const ordered_json& font) {
    auto name = font.value("name", "");
    if (name.empty()) name = font.value("asset", "");
    return std::to_string(font.value("id", 0)) + " · " + name;
}

void fontChoice(const Panel& panel, ordered_json& value) {
    const int id = value.get<int>();
    const auto& fonts = pr::member(catalog(panel), "fonts");
    const auto found = std::find_if(fonts.begin(), fonts.end(), [id](const auto& font) { return font.value("id", -1) == id; });
    const auto current = found == fonts.end() ? std::string("请选择字体") : fontLabel(*found);
    if (!ImGui::BeginCombo("字体资源", current.c_str())) return;
    for (const auto& font : fonts) {
        const int choice = font.value("id", -1);
        if (ImGui::Selectable(fontLabel(font).c_str(), choice == id)) value = choice;
    }
    ImGui::EndCombo();
}

void drawFields(Panel& panel, WorkspaceState& st) {
    auto& draft = panel.draft;
    if (!panel.showColors && panel.edit == Edit::Update) ImGui::Text("编号 %d", panel.selected);
    inputString("名称", draft["name"].get_ref<std::string&>());
    recordUiControl(st, "dx-font-name");
    if (panel.showColors) {
        auto rgb = draft["rgb"].get<std::array<int, 3>>();
        float color[] = {rgb[0] / 255.0f, rgb[1] / 255.0f, rgb[2] / 255.0f};
        if (ImGui::ColorEdit3("RGB", color, ImGuiColorEditFlags_Uint8 | ImGuiColorEditFlags_DisplayRGB)) {
            for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = std::clamp(int(std::lround(color[i] * 255.0f)), 0, 255);
            draft["rgb"] = rgb;
        }
        recordUiControl(st, "dx-font-rgb");
        return;
    }
    fontChoice(panel, draft["font"]);
    recordUiControl(st, "dx-font-resource");
    ImGui::InputDouble("缩放", &draft["scale"].get_ref<double&>(), 0.05, 0.25, "%.4g");
    recordUiControl(st, "dx-font-scale");
    colorChoice(panel, "文字颜色", draft["color"]);
    int width = draft["outline"].value("width", 0);
    if (ImGui::InputInt("描边宽度", &width)) draft["outline"]["width"] = width;
    recordUiControl(st, "dx-font-outline-width");
    colorChoice(panel, "描边颜色", draft["outline"]["color"]);
    int size = draft["shadow"].value("size", 0);
    if (ImGui::InputInt("投影大小", &size)) draft["shadow"]["size"] = size;
    recordUiControl(st, "dx-font-shadow-size");
    colorChoice(panel, "投影颜色", draft["shadow"]["color"]);
}

void drawReferences(Panel& panel, const ordered_json& selected) {
    const auto key = panel.showColors ? colorKey(selected.value("name", "")) : std::to_string(panel.selected);
    const auto& reference = pr::member(pr::member(panel.snapshot, "references"), collection(panel));
    const auto& summary = pr::member(reference, key.c_str());
    const auto count = summary.is_object() ? summary.value("count", 0) : 0;
    const auto heading = std::string(panel.showColors ? "预制和 Lua 引用" : "制作预制引用") + "（" +
        std::to_string(count) + " 处）###font-reference-files";
    if (ImGui::CollapsingHeader(heading.c_str())) {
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
            const auto outline = colorKey(scheme.at("outline").value("color", ""));
            const auto shadow = colorKey(scheme.at("shadow").value("color", ""));
            if (key == text || key == outline || key == shadow) matches.push_back(&scheme);
        }
        const auto label = "引用此颜色的字体方案（" + std::to_string(matches.size()) + "）###font-reference-schemes";
        if (!ImGui::CollapsingHeader(label.c_str())) return;
        if (matches.empty()) { ImGui::TextDisabled("无"); return; }
        ImGui::BeginChild("##font-reference-schemes", ImVec2(0, ImGui::GetFrameHeight() * 6), ImGuiChildFlags_Borders);
        ImGui::BeginDisabled(panel.edit != Edit::None);
        for (const auto* scheme : matches) {
            const int id = scheme->value("id", -1);
            const auto display = std::to_string(id) + " · " + scheme->value("name", "");
            if (ImGui::Selectable(display.c_str())) {
                panel.showColors = false;
                panel.selected = id;
                panel.search.clear();
            }
        }
        ImGui::EndDisabled();
        ImGui::EndChild();
    }
}

void beginEdit(Panel& panel, Edit edit, const ordered_json* row) {
    panel.edit = edit;
    panel.status.clear();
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
        panel.draft = {{"name", ""}, {"font", fonts.empty() ? -1 : fonts.front().value("id", -1)},
            {"scale", 1.0}, {"color", color}, {"outline", {{"width", 0}, {"color", "black"}}},
            {"shadow", {{"size", 0}, {"color", "black"}}}};
    }
    if (!panel.showColors) panel.draft["scale"] = panel.draft.value("scale", 1.0);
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

void drawEdit(Application& app, Panel& panel, WorkspaceState& st, const ordered_json* selected) {
    if (panel.edit == Edit::Remove) {
        ImGui::TextWrapped("确认删除 %s？", selected->at("name").get_ref<const std::string&>().c_str());
        drawReferences(panel, *selected);
    } else drawFields(panel, st);
    if (ImGui::Button(panel.edit == Edit::Remove ? "确认删除" : "保存到制作配置")) {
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
    recordUiControl(st, "dx-font-save");
    ImGui::SameLine();
    if (ImGui::Button("取消")) {
        panel.edit = Edit::None;
        panel.draft = nullptr;
        panel.status.clear();
    }
    recordUiControl(st, "dx-font-cancel");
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

void drawList(Panel& panel, WorkspaceState& st, float scale) {
    inputString("搜索##font-catalog", panel.search);
    recordUiControl(st, "dx-font-search");
    ImGui::BeginChild("##dx-font-catalog-list", ImVec2(0, 185 * scale), ImGuiChildFlags_Borders);
    const auto filter = colorKey(panel.search);
    int index = 0;
    for (const auto& row : rows(panel)) {
        const int id = panel.showColors ? index++ : row.value("id", -1);
        auto text = row.value("name", "");
        if (!panel.showColors) text = std::to_string(id) + " · " + text;
        if (!filter.empty() && colorKey(text).find(filter) == std::string::npos) continue;
        ImGui::PushID(id);
        if (ImGui::Selectable(text.c_str(), id == panel.selected)) panel.selected = id;
        recordUiControl(st, "dx-font-row:" + std::to_string(id));
        ImGui::PopID();
    }
    ImGui::EndChild();
}

} // namespace

void requestDxFontCatalog(Application& app, const WorkspaceState& st, bool colors) {
    auto& panel = app.dxFontCatalog;
    if (!panel.task.valid()) {
        const auto paths = pr::detectProjectPaths(documentContextPath(st));
        panel = {};
        panel.showColors = colors;
        panel.project = paths.projectRoot;
        panel.resource = paths.productUiRoot;
        if (!paths.isHd || panel.resource.empty()) panel.status = "未找到当前 DX 工程的制作配置";
        else startJob(panel);
    }
    panel.requested = true;
}

void drawDxFontCatalog(Application& app, WorkspaceState& st) {
    auto& panel = app.dxFontCatalog;
    pollJob(app, st, panel);
    if (std::exchange(panel.requested, false)) ImGui::OpenPopup(title);
    ImGui::SetNextWindowSize(ImVec2(650 * app.theme.scale, 660 * app.theme.scale), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
    const bool loading = panel.task.valid();
    ImGui::BeginDisabled(loading || panel.edit != Edit::None);
    if (ImGui::RadioButton("字体方案", !panel.showColors) && panel.showColors) {
        panel.showColors = false;
        panel.selected = -1;
        panel.search.clear();
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("公共颜色库", panel.showColors) && !panel.showColors) {
        panel.showColors = true;
        panel.selected = -1;
        panel.search.clear();
    }
    if (panel.snapshot.is_object()) {
        auto file = u8path(panel.snapshot.value("source", ""));
        if (panel.showColors) file = file.parent_path() / "Color.txt";
        ImGui::TextWrapped("制作配置 %s", file.u8string().c_str());
        if (panel.edit == Edit::None) drawList(panel, st, app.theme.scale);
    }
    ImGui::EndDisabled();

    const auto* row = selectedRow(panel);
    ImGui::BeginDisabled(loading);
    if (panel.edit != Edit::None) drawEdit(app, panel, st, row);
    else if (panel.snapshot.is_object()) {
        if (ImGui::Button("新增")) beginEdit(panel, Edit::Add, row);
        recordUiControl(st, "dx-font-add");
        ImGui::BeginDisabled(!row);
        ImGui::SameLine();
        if (ImGui::Button("复制")) beginEdit(panel, Edit::Copy, row);
        recordUiControl(st, "dx-font-copy");
        ImGui::SameLine();
        if (ImGui::Button("编辑")) beginEdit(panel, Edit::Update, row);
        recordUiControl(st, "dx-font-edit");
        ImGui::SameLine();
        if (ImGui::Button("删除")) beginEdit(panel, Edit::Remove, row);
        recordUiControl(st, "dx-font-remove");
        ImGui::EndDisabled();
        if (row) drawReferences(panel, *row);
    }
    if (!panel.showColors && panel.edit != Edit::Remove) {
        if (panel.edit != Edit::None) drawSchemeSample(app, st, panel, panel.draft);
        else if (row) drawSchemeSample(app, st, panel, *row);
    }
    if (panel.edit == Edit::None && !panel.resource.empty()) {
        if (ImGui::Button("重新载入")) startJob(panel);
        recordUiControl(st, "dx-font-reload");
        ImGui::SameLine();
    }
    if (ImGui::Button("关闭")) ImGui::CloseCurrentPopup();
    recordUiControl(st, "dx-font-close");
    ImGui::EndDisabled();
    if (!panel.status.empty()) ImGui::TextWrapped("%s", panel.status.c_str());
    ImGui::EndPopup();
}

} // namespace editor
