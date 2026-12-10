#include "editor_localization.h"
#include "dx_button_tips.h"
#include "editor_ai_controller.h"
#include "editor_context.h"
#include "editor_search.h"
#include "editor_test_driver.h"
#include "editor_workspace.h"

namespace editor {
namespace {

using Panel = DxLocalizationPanel;
constexpr char panelTitle[] = "DX 多语言字符串表";
constexpr char editTitle[] = "维护词条";
constexpr int browsePageSize = 100;

std::string lower(std::string value) {
    for (auto& c : value) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return value;
}

bool matches(const std::string& value, const std::string& query) {
    return query.empty() || lower(value).find(query) != std::string::npos;
}

void syncEntries(Panel& panel) {
    panel.entries = panel.source ? std::shared_ptr<const pr::DxStringTable>{panel.source, &panel.source->table} : nullptr;
}

void loadTable(Panel& panel) {
    panel.selected.clear();
    panel.status.clear();
    panel.source = panel.table.empty() ? nullptr :
        pr::readDxStringTableSource(panel.root, panel.table, panel.locale, panel.status);
    syncEntries(panel);
}

Panel::BrowseData loadBrowseTables(const std::filesystem::path& root, const std::vector<std::string>& tables,
                                  const std::string& locale) {
    Panel::BrowseData result;
    for (const auto& name : tables) {
        std::string error;
        auto base = pr::dxStringTableFor(root, name, {}, error);
        if (!error.empty() && result.error.empty()) result.error = name + "：" + error;
        if (!locale.empty()) {
            auto translation = pr::dxStringTableFor(root, name, locale, error);
            if (!error.empty() && result.error.empty()) result.error = name + "：" + error;
            if (!base) base = std::move(translation);
            else if (translation) {
                auto merged = std::make_shared<pr::DxStringTable>(*base);
                for (const auto& [key, value] : translation->entries) merged->entries.insert_or_assign(key, value);
                base = std::move(merged);
            }
        }
        if (base) result.tables.push_back({name, std::move(base)});
    }
    return result;
}

void startBrowseLoad(Application& app, Panel& panel) {
    panel.browseRows.clear();
    panel.browse = {};
    panel.selectedRow = -1;
    panel.browsePage = 0;
    panel.resetBrowseScroll = true;
    auto task = std::make_shared<std::packaged_task<Panel::BrowseData()>>(
        [root = panel.root, tables = panel.tables, locale = panel.locale] { return loadBrowseTables(root, tables, locale); });
    panel.browseLoad = task->get_future();
    app.jobs.launch([task] { (*task)(); });
}

void filterBrowseRows(Panel& panel) {
    panel.browseRows.clear();
    panel.selectedRow = -1;
    panel.browsePage = 0;
    panel.resetBrowseScroll = true;
    const auto id = lower(inspector::dxbutton::trim(panel.idFilter));
    const auto content = lower(inspector::dxbutton::trim(panel.contentFilter));
    for (const auto& table : panel.browse.tables) {
        if (!panel.tableFilter.empty() && panel.tableFilter != table.name) continue;
        for (const auto& entry : table.data->entries) {
            if (!matches(entry.first, id) || !matches(entry.second, content)) continue;
            if (panel.selectedTable == table.name && panel.selectedId == entry.first)
                panel.selectedRow = static_cast<int>(panel.browseRows.size());
            panel.browseRows.push_back({&table.name, &entry});
        }
    }
    panel.scrollToSelection = panel.selectedRow >= 0;
    if (panel.scrollToSelection) panel.browsePage = panel.selectedRow / browsePageSize;
}

void pollBrowseLoad(Panel& panel) {
    if (!panel.browseLoad.valid() || panel.browseLoad.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    try {
        panel.browse = panel.browseLoad.get();
        filterBrowseRows(panel);
    } catch (const std::exception& error) {
        panel.browse.error = error.what();
    }
}

void openPanel(Application& app, WorkspaceState& st) {
    auto& panel = st.dxLocalization;
    panel.requested = false;
    const auto context = documentContextPath(st);
    const auto paths = pr::detectProjectPaths(context.empty() ? st.prefabRoot : context);
    panel.root = u8path(paths.productUiRoot);
    if (paths.isHd) panel.prefabRoot = paths.prefabRoot;
    panel.tables = pr::dxStringTables(panel.root, panel.status);
    if (panel.tables.empty()) {
        if (panel.status.empty()) panel.status = "未找到字符串表";
    } else {
        std::string error;
        panel.locales = pr::dxStringLocales(panel.root, error);
        if (std::find(panel.locales.begin(), panel.locales.end(), st.preview.dxLocale) != panel.locales.end())
            panel.locale = st.preview.dxLocale;
        panel.table = std::find(panel.tables.begin(), panel.tables.end(), panel.selectedTable) != panel.tables.end()
            ? panel.selectedTable : panel.tables.front();
        startBrowseLoad(app, panel);
    }
    ImGui::OpenPopup(panelTitle);
}

using Usage = std::map<std::pair<std::string, std::string>, size_t>;

Usage currentUsage(const WorkspaceState& st) {
    Usage used;
    if (!st.editDocument->hasDocument()) return used;
    for (const auto& component : st.editDocument->doc.arr) {
        const auto table = inspector::dxbutton::activeStringTable(component);
        if (table.empty()) continue;
        const bool localization = inspector::objectType(component) == inspector::dxbutton::localizationType;
        const auto key = pr::strOr(pr::member(component, localization ? "key" : "buttonTipsKey"), "");
        ++used[{table, localization ? key : inspector::dxbutton::trim(key)}];
    }
    return used;
}

bool usesStoredString(const ordered_json& objects, int node, const std::string& table, const std::string& key) {
    bool foundLocalization = false;
    for (int id : compIds(objects, node)) {
        const auto& component = objects[id];
        const auto type = inspector::objectType(component);
        if (!foundLocalization && type == inspector::dxbutton::localizationType &&
            pr::member(component, "_enabled") != false) {
            foundLocalization = true;
            if (pr::member(component, "tablePath") == table && pr::member(component, "key") == key) return true;
        } else if (type == "cc.Button" || type == "cc.Toggle") {
            using inspector::dxbutton::trim;
            if (trim(pr::strOr(pr::member(component, "buttonTipsTable"), "")) == table &&
                trim(pr::strOr(pr::member(component, "buttonTipsKey"), "")) == key) return true;
        }
    }
    return false;
}

Panel::ProjectReferences scanProjectReferences(const std::string& root, const std::string& table,
                                               const std::string& key) {
    Panel::ProjectReferences result;
    std::error_code filesystemError;
    if (root.empty() || (!fs::exists(u8path(root), filesystemError) && !filesystemError)) return result;
    std::vector<ResultRow> rows;
    if (!scanDirectoryRows(root, rows, result.error)) return result;
    for (const auto& row : rows) {
        try {
            PrefabDoc prefab;
            if (auto error = prefab.load(u8path(row.path)); !error.empty()) throw std::runtime_error(error);
            for (int node = 0; node < int(prefab.arr.size()); ++node) {
                if (isNode(prefab.arr[node]) && usesStoredString(prefab.arr, node, table, key)) {
                    result.nodes.push_back("assets/Prefab/" + toSlashPath(row.relPath) + "  /  " + nodePath(prefab.arr, node));
                }
            }
        } catch (const std::exception&) {
            if (++result.unreadable == 1) result.error = "无法检查 " + toSlashPath(row.relPath);
        }
    }
    std::sort(result.nodes.begin(), result.nodes.end());
    return result;
}

bool drawProjectReferences(Application& app, WorkspaceState& st) {
    auto& panel = st.dxLocalization;
    if (!panel.references && !panel.referenceScan.valid()) {
        auto scan = std::make_shared<std::packaged_task<Panel::ProjectReferences()>>(
            [root = panel.prefabRoot, table = panel.table, key = panel.selected] {
                return scanProjectReferences(root, table, key);
            });
        panel.referenceScan = scan->get_future();
        app.jobs.launch([scan] { (*scan)(); });
    }
    if (panel.referenceScan.valid()) {
        if (panel.referenceScan.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ImGui::TextUnformatted("正在检查工程内已保存预制的引用…");
            return false;
        }
        try {
            panel.references.emplace(panel.referenceScan.get());
        } catch (const std::exception& error) {
            panel.references.emplace();
            panel.references->error = error.what();
        }
    }
    const auto& result = *panel.references;
    if (!result.error.empty()) {
        if (result.unreadable) ImGui::TextWrapped("有 %zu 个预制无法检查。%s", result.unreadable, result.error.c_str());
        else ImGui::TextWrapped("%s", result.error.c_str());
    }
    if (!result.nodes.empty()) {
        ImGui::TextWrapped("已保存预制中有 %zu 个节点引用原 ID。继续后需要重新绑定。", result.nodes.size());
        const float height = ImGui::GetTextLineHeightWithSpacing() * std::min<std::size_t>(result.nodes.size(), 7);
        if (ImGui::BeginChild("##dx-string-references", ImVec2(0, height + 10 * app.theme.scale),
                              ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
            ImGuiListClipper clipper;
            clipper.Begin(int(result.nodes.size()));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                ImGui::TextUnformatted(result.nodes[i].c_str());
                recordUiControl(st, "dx-strings-reference:" + result.nodes[i]);
            }
        }
        ImGui::EndChild();
    } else if (result.error.empty()) {
        ImGui::TextUnformatted("工程内的已保存预制没有引用原 ID。");
    }
    return true;
}

bool targetComponentValid(const WorkspaceState& st) {
    const auto& panel = st.dxLocalization;
    const auto& document = *st.editDocument;
    return panel.targetToken != 0 && panel.documentIdentity == document.identity() &&
        document.objectToken(panel.targetComponent) == panel.targetToken;
}

bool canBindSelected(const WorkspaceState& st) {
    const auto& panel = st.dxLocalization;
    const auto& objects = st.editDocument->doc.arr;
    int node = st.selection.selectedNodeId;
    if (panel.targetComponent >= 0) {
        if (!targetComponentValid(st)) return false;
        if (inspector::objectType(objects[panel.targetComponent]) != inspector::dxbutton::localizationType) return false;
        node = nodeOfComponent(objects, panel.targetComponent);
    }
    return inspector::dxbutton::hasTextComponent(objects, node) &&
        inspector::dxbutton::component(objects, node, "cc.ClearFlag") < 0;
}

std::string bindSelected(WorkspaceState& st) {
    auto& document = *st.editDocument;
    if (!st.panels.inspectorUi.commitAll(document)) return st.panels.inspectorUi.error;
    if (!canBindSelected(st)) return "绑定目标已失效，请重新打开字符串表";
    const auto& panel = st.dxLocalization;
    const auto& row = panel.browseRows[panel.selectedRow];
    const auto& table = *row.table;
    const auto& key = row.entry->first;
    if (panel.targetComponent >= 0) return document.setDxStringBinding(panel.targetComponent, table, key);
    const int node = st.selection.selectedNodeId;
    const int existing = inspector::dxbutton::component(document.doc.arr, node, inspector::dxbutton::localizationType);
    if (existing >= 0) return document.setDxStringBinding(existing, table, key);
    return document.applyAtomic([&](inspector::EditDocument& staged) -> std::string {
        int component = -1;
        if (auto error = staged.addComponent(node, inspector::dxbutton::localizationType, &component); !error.empty()) return error;
        if (auto error = staged.set(component, "/tablePath", table); !error.empty()) return error;
        return staged.set(component, "/key", key);
    });
}

bool drawTableFilter(WorkspaceState& st, std::string& selected, bool allowAll) {
    auto& panel = st.dxLocalization;
    bool changed = false;
    const char* empty = allowAll ? "全部字符串表" : "字符串表";
    if (ImGui::BeginCombo("##string-table", selected.empty() ? empty : selected.c_str())) {
        const auto option = [&](const std::string& name, const char* label, const std::string& id) {
            if (ImGui::Selectable(label, selected == name) && selected != name) {
                selected = name;
                changed = true;
            }
            recordUiControl(st, "dx-strings-table:" + id);
        };
        if (allowAll) option({}, empty, "all");
        for (const auto& name : panel.tables) option(name, name.c_str(), name);
        ImGui::EndCombo();
    }
    recordUiControl(st, "dx-strings-table");
    return changed;
}

bool drawLocale(WorkspaceState& st) {
    auto& panel = st.dxLocalization;
    bool changed = false;
    if (ImGui::BeginCombo("##string-locale", panel.locale.empty() ? "基础语言" : panel.locale.c_str())) {
        const auto option = [&](const std::string& locale, const char* label) {
            if (ImGui::Selectable(label, locale == panel.locale) && panel.locale != locale) {
                panel.locale = locale;
                changed = true;
            }
            recordUiControl(st, "dx-strings-locale:" + locale);
        };
        option({}, "基础语言");
        for (const auto& locale : panel.locales) option(locale, locale.c_str());
        ImGui::EndCombo();
    }
    recordUiControl(st, "dx-strings-locale");
    return changed;
}

void drawBrowseFilters(Application& app, WorkspaceState& st) {
    auto& panel = st.dxLocalization;
    const bool showLocale = !panel.locales.empty();
    if (!ImGui::BeginTable("##browse-filters", showLocale ? 4 : 3,
                           ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoPadOuterX)) return;
    ImGui::TableSetupColumn("字符串表", ImGuiTableColumnFlags_WidthStretch, 1.3f);
    ImGui::TableSetupColumn("词条 ID", ImGuiTableColumnFlags_WidthStretch, 1);
    ImGui::TableSetupColumn("内容", ImGuiTableColumnFlags_WidthStretch, 1);
    if (showLocale) ImGui::TableSetupColumn("预览语言", ImGuiTableColumnFlags_WidthStretch, 0.7f);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("字符串表");
    ImGui::SetNextItemWidth(-1);
    const bool tableChanged = drawTableFilter(st, panel.tableFilter, true);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("词条 ID");
    ImGui::SetNextItemWidth(-1);
    const bool idChanged = ImGui::InputTextWithHint("##id-filter", "按 ID 筛选", panel.idFilter, sizeof(panel.idFilter));
    recordUiControl(st, "dx-strings-search-id");
    recordUiControl(st, "dx-strings-search");
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("内容");
    ImGui::SetNextItemWidth(-1);
    const bool contentChanged = ImGui::InputTextWithHint("##content-filter", "按内容筛选",
                                                        panel.contentFilter, sizeof(panel.contentFilter));
    recordUiControl(st, "dx-strings-search-content");
    bool localeChanged = false;
    if (showLocale) {
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("预览语言");
        ImGui::SetNextItemWidth(-1);
        localeChanged = drawLocale(st);
    }
    ImGui::EndTable();
    if (tableChanged || idChanged || contentChanged) {
        panel.selectedTable.clear();
        panel.selectedId.clear();
        panel.status.clear();
        filterBrowseRows(panel);
    }
    if (localeChanged) {
        panel.status.clear();
        startBrowseLoad(app, panel);
    }
}

void drawFilters(Application& app, WorkspaceState& st) {
    auto& panel = st.dxLocalization;
    if (panel.page == Panel::Page::Browse) {
        drawBrowseFilters(app, st);
        return;
    }
    if (panel.page == Panel::Page::Maintain) {
        ImGui::SetNextItemWidth(235 * app.theme.scale);
        if (drawTableFilter(st, panel.table, false)) {
            panel.tableFilter = panel.table;
            filterBrowseRows(panel);
            loadTable(panel);
        }
        ImGui::SameLine();
        if (!panel.locales.empty()) {
            ImGui::SetNextItemWidth(115 * app.theme.scale);
            if (drawLocale(st)) {
                loadTable(panel);
                startBrowseLoad(app, panel);
            }
            ImGui::SameLine();
        }
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##string-search", panel.page == Panel::Page::Used ? "搜索表名或 ID" : "搜索 ID 或内容",
                             panel.search, sizeof(panel.search));
    recordUiControl(st, "dx-strings-search");
}

void drawBrowsePager(WorkspaceState& st) {
    auto& panel = st.dxLocalization;
    const int count = static_cast<int>(panel.browseRows.size());
    const int pages = std::max(1, (count + browsePageSize - 1) / browsePageSize);
    if (panel.browseLoad.valid()) ImGui::TextDisabled("正在读取字符串表…");
    else ImGui::Text("共 %d 条  ·  每页 %d 条", count, browsePageSize);
    ImGui::SameLine();
    const auto pageButton = [&](const char* label, const char* control, int page) {
        ImGui::BeginDisabled(page < 0 || page >= pages);
        if (ImGui::Button(label)) {
            panel.browsePage = page;
            panel.selectedRow = -1;
            panel.selectedTable.clear();
            panel.selectedId.clear();
            panel.scrollToSelection = false;
            panel.resetBrowseScroll = true;
        }
        recordUiControl(st, control);
        ImGui::EndDisabled();
    };
    pageButton("上一页", "dx-strings-previous", panel.browsePage - 1);
    ImGui::SameLine();
    ImGui::Text("%d / %d", panel.browsePage + 1, pages);
    ImGui::SameLine();
    pageButton("下一页", "dx-strings-next", panel.browsePage + 1);
}

bool drawBrowseRows(WorkspaceState& st, float height) {
    auto& panel = st.dxLocalization;
    if (!ImGui::BeginTable("##browse-rows", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                          ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0, height))) return false;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("字符串表", ImGuiTableColumnFlags_WidthStretch, 1.3f);
    ImGui::TableSetupColumn("词条 ID", ImGuiTableColumnFlags_WidthStretch, 1);
    ImGui::TableSetupColumn("内容", ImGuiTableColumnFlags_WidthStretch, 2.2f);
    ImGui::TableHeadersRow();
    if (panel.resetBrowseScroll) {
        ImGui::SetScrollY(0);
        panel.resetBrowseScroll = false;
    }
    bool confirm = false;
    const int first = panel.browsePage * browsePageSize;
    ImGuiListClipper clipper;
    clipper.Begin(std::min(browsePageSize, static_cast<int>(panel.browseRows.size()) - first));
    if (panel.scrollToSelection) clipper.IncludeItemByIndex(panel.selectedRow - first);
    while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const int index = first + i;
        const auto& row = panel.browseRows[index];
        const auto& [key, content] = *row.entry;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushID(index);
        const auto filename = row.table->c_str() + pr::kDxStringTablePrefix.size();
        if (ImGui::Selectable(filename, panel.selectedRow == index, ImGuiSelectableFlags_SpanAllColumns |
                    ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_NoAutoClosePopups)) {
            panel.selectedRow = index;
            panel.selectedTable = *row.table;
            panel.selectedId = key;
            panel.status.clear();
            confirm = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        }
        if (ImGui::IsItemVisible()) {
            recordUiControl(st, "dx-strings-row:" + key);
            recordUiControl(st, "dx-strings-row:" + *row.table + ":" + key);
        }
        if (panel.scrollToSelection && panel.selectedRow == index) {
            ImGui::SetScrollHereY(0.5f);
            panel.scrollToSelection = false;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", row.table->c_str(), content.c_str());
        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted(key.c_str());
        ImGui::TableSetColumnIndex(2);
        ImGui::TextUnformatted(content.data(), content.data() + std::min(content.size(), content.find('\n')));
        ImGui::PopID();
    }
    ImGui::EndTable();
    return confirm;
}

void drawRows(WorkspaceState& st, const Usage& used, float height) {
    auto& panel = st.dxLocalization;
    const bool usagePage = panel.page == Panel::Page::Used;
    const auto query = lower(panel.search);
    if (!ImGui::BeginTable("##dx-strings-rows", usagePage ? 3 : 2,
            ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
            ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2(0, height))) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    if (usagePage) ImGui::TableSetupColumn("字符串表", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn(usagePage ? "引用数" : "内容", ImGuiTableColumnFlags_WidthStretch, usagePage ? 0.45f : 2.2f);
    ImGui::TableHeadersRow();
    if (usagePage) {
        for (const auto& [ref, count] : used) {
            const auto& [table, key] = ref;
            if (!matches(table, query) && !matches(key, query)) continue;
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(table.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(key.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::Text("%zu", count);
            recordUiControl(st, "dx-strings-used:" + table + ":" + key + ":" + std::to_string(count));
        }
    } else if (const auto& entries = panel.entries) {
        using Entry = decltype(pr::DxStringTable::entries)::value_type;
        std::vector<const Entry*> rows;
        for (const auto& entry : entries->entries)
            if (matches(entry.first, query) || matches(entry.second, query)) rows.push_back(&entry);
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()));
        while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& [key, value] = *rows[i];
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            ImGui::PushID(i);
            if (ImGui::Selectable(key.c_str(), panel.selected == key, ImGuiSelectableFlags_SpanAllColumns))
                panel.selected = key;
            recordUiControl(st, "dx-strings-row:" + key);
            if (ImGui::IsItemHovered() && !value.empty()) ImGui::SetTooltip("%s", value.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(value.data(), value.data() + std::min(value.size(), value.find('\n')));
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
}

void fill(std::vector<char>& buffer, const std::string& value) {
    buffer.assign(value.begin(), value.end());
    buffer.resize(buffer.size() + 128, '\0');
}

int resizeInput(ImGuiInputTextCallbackData* data) {
    auto& buffer = *static_cast<std::vector<char>*>(data->UserData);
    buffer.resize(data->BufSize);
    data->Buf = buffer.data();
    return 0;
}

void beginEdit(Panel& panel, Panel::Edit edit) {
    panel.edit = edit;
    panel.references.reset();
    panel.referenceScan = {};
    panel.status.clear();
    const auto key = edit == Panel::Edit::Add ? std::string{} : panel.selected;
    fill(panel.key, key);
    fill(panel.text, key.empty() ? std::string{} : panel.source->table.entries.at(key));
    ImGui::OpenPopup(editTitle);
}

void drawEdit(Application& app, WorkspaceState& st, const Usage& used) {
    auto& panel = st.dxLocalization;
    const float scale = app.theme.scale;
    ImGui::SetNextWindowSize(ImVec2(530 * scale, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(editTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    const bool deleting = panel.edit == Panel::Edit::Delete;
    if (deleting) ImGui::TextWrapped("删除 %s 中的 %s？", panel.table.c_str(), panel.selected.c_str());
    else {
        ImGui::TextUnformatted("ID");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##key", panel.key.data(), panel.key.size(), ImGuiInputTextFlags_CallbackResize, resizeInput, &panel.key);
        recordUiControl(st, "dx-strings-key");
        ImGui::TextUnformatted("内容");
        ImGui::InputTextMultiline("##text", panel.text.data(), panel.text.size(), ImVec2(-1, 120 * scale),
                                  ImGuiInputTextFlags_CallbackResize, resizeInput, &panel.text);
        recordUiControl(st, "dx-strings-text");
    }
    const auto key = deleting ? std::string{} : inspector::dxbutton::trim(panel.key.data());
    const bool checkReferences = panel.locale.empty() &&
        (deleting || (panel.edit == Panel::Edit::Update && key != panel.selected));
    bool referencesReady = true;
    if (checkReferences) {
        const auto ref = used.find({panel.table, panel.selected});
        if (ref != used.end()) ImGui::TextWrapped("当前预制有 %zu 处使用原 ID。", ref->second);
        referencesReady = drawProjectReferences(app, st);
    }
    if (!panel.status.empty()) ImGui::TextWrapped("%s", panel.status.c_str());
    ImGui::BeginDisabled(!referencesReady);
    if (ImGui::Button(deleting ? "确认删除" : "保存词条")) {
        const auto edit = deleting ? pr::DxStringEdit::Delete :
            panel.edit == Panel::Edit::Add ? pr::DxStringEdit::Add : pr::DxStringEdit::Update;
        const std::string oldKey = panel.edit == Panel::Edit::Add ? "" : panel.selected;
        const auto value = deleting ? std::string{} : std::string(panel.text.data());
        if (auto updated = pr::editDxStringTableSource(*panel.source, edit, oldKey, key, value, panel.status)) {
            panel.source = std::move(updated);
            syncEntries(panel);
            startBrowseLoad(app, panel);
            panel.edit = Panel::Edit::None;
            panel.selected = key;
            panel.status = deleting ? "已删除词条" : "已保存词条";
            st.preview.previewInvalidated = true;
            ImGui::CloseCurrentPopup();
        }
    }
    recordUiControl(st, deleting ? "dx-strings-confirm-delete" : "dx-strings-apply");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("取消")) {
        panel.edit = Panel::Edit::None;
        panel.status.clear();
        ImGui::CloseCurrentPopup();
    }
    recordUiControl(st, "dx-strings-cancel-edit");
    ImGui::EndPopup();
}

} // namespace

void requestDxLocalization(WorkspaceState& st, int component) {
    auto& panel = st.dxLocalization;
    panel = {};
    panel.requested = true;
    panel.targetComponent = component;
    if (component < 0 || !st.editDocument->validObject(component)) return;
    panel.documentIdentity = st.editDocument->identity();
    panel.targetToken = st.editDocument->objectToken(component);
    const auto& object = st.editDocument->doc.arr[component];
    panel.selectedTable = pr::strOr(pr::member(object, "tablePath"), "");
    panel.selectedId = pr::strOr(pr::member(object, "key"), "");
}

void drawDxLocalization(Application& app, WorkspaceState& st) {
    auto& panel = st.dxLocalization;
    if (panel.requested) openPanel(app, st);
    const float scale = app.theme.scale;
    const auto work = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(std::min(work.x - 20, 1040 * scale), std::min(work.y - 20, 680 * scale)), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(panelTitle, nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
    pollBrowseLoad(panel);
    const auto pageButton = [&](Panel::Page page, const char* label, const char* id) {
        if (ImGui::RadioButton(label, panel.page == page) && panel.page != page) {
            panel.page = page;
            panel.status.clear();
            if (page == Panel::Page::Maintain) {
                if (!panel.tableFilter.empty()) panel.table = panel.tableFilter;
                loadTable(panel);
            }
        }
        recordUiControl(st, id);
    };
    pageButton(Panel::Page::Browse, "字符串词条", "dx-strings-browse"); ImGui::SameLine();
    pageButton(Panel::Page::Used, "本预制用表", "dx-strings-used"); ImGui::SameLine();
    pageButton(Panel::Page::Maintain, "维护词条", "dx-strings-maintain");

    drawFilters(app, st);
    const auto used = panel.page == Panel::Page::Used || panel.edit != Panel::Edit::None ? currentUsage(st) : Usage{};
    const auto rowsHeight = [&] { return std::max(40 * scale, ImGui::GetContentRegionAvail().y - 65 * scale); };
    if (panel.page == Panel::Page::Browse) {
        drawBrowsePager(st);
        const bool doubleClick = drawBrowseRows(st, rowsHeight());
        const bool canBind = panel.selectedRow >= 0 && canBindSelected(st) && !aiDocumentBusy(app, st);
        ImGui::BeginDisabled(!canBind);
        const bool bind = ImGui::Button("绑定到节点");
        recordUiControl(st, "dx-strings-bind");
        ImGui::EndDisabled();
        if (canBind && (bind || doubleClick)) {
            panel.status = bindSelected(st);
            if (panel.status.empty()) { st.preview.previewInvalidated = true; ImGui::CloseCurrentPopup(); }
        }
        ImGui::SameLine();
    } else {
        drawRows(st, used, rowsHeight());
    }
    if (panel.page == Panel::Page::Maintain) {
        const bool editable = panel.source && panel.source->editable;
        ImGui::BeginDisabled(!editable);
        if (ImGui::Button("新增")) beginEdit(panel, Panel::Edit::Add);
        recordUiControl(st, "dx-strings-add"); ImGui::SameLine();
        ImGui::BeginDisabled(!panel.entries || !panel.entries->entries.count(panel.selected));
        if (ImGui::Button("修改")) beginEdit(panel, Panel::Edit::Update);
        recordUiControl(st, "dx-strings-edit"); ImGui::SameLine();
        if (ImGui::Button("删除")) beginEdit(panel, Panel::Edit::Delete);
        recordUiControl(st, "dx-strings-delete");
        ImGui::EndDisabled(); ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("刷新")) {
            loadTable(panel);
            startBrowseLoad(app, panel);
        }
        recordUiControl(st, "dx-strings-refresh"); ImGui::SameLine();
        if (!editable && panel.status.empty())
            panel.status = panel.source ? panel.source->readOnlyReason : "当前语言没有可维护的源字符串表";
    }
    if (ImGui::Button("关闭")) ImGui::CloseCurrentPopup();
    recordUiControl(st, "dx-strings-close");
    if (panel.edit == Panel::Edit::None) {
        const auto& status = panel.page == Panel::Page::Browse && panel.status.empty() ? panel.browse.error : panel.status;
        if (!status.empty()) ImGui::TextWrapped("%s", status.c_str());
        else if (panel.page == Panel::Page::Browse && panel.targetComponent >= 0 && !targetComponentValid(st))
            ImGui::TextDisabled("绑定目标已失效，请重新打开字符串表");
    }
    drawEdit(app, st, used);
    ImGui::EndPopup();
}

} // namespace editor
