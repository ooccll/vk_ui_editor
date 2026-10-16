#include "editor_context.h"
#include "editor_log.h"
#include "editor_search.h"
#include "editor_test_driver.h"
#include "editor_search_panel.h"

namespace editor {

static void applySearchKeywordSelection(Application& app, WorkspaceState& st, bool structure, const std::string& value);
static void drawSearchOptionGrid(Application& app, WorkspaceState& st, const char* tableId, const char* title,
                          const KeywordOption* options, size_t count, bool structure);
static void drawSearchOptionsPopup(Application& app, WorkspaceState& st);
static bool drawSearchOptionsButton(Application& app, WorkspaceState& st, const ImVec2& size, ImVec2& minOut, ImVec2& maxOut);

// 搜索筛选弹窗的交互状态是即时提交的：结构与功能选项共享一个全局单选组。
// CLI / selftest 仍可同时传入两个关键词；这里只约束交互式 UI 的点击路径。

static void applySearchKeywordSelection(Application& app, WorkspaceState& st, bool structure, const std::string& value) {
    if (structure) {
        st.search.selStructure = value;
        st.search.selFunction.clear();
    } else {
        st.search.selFunction = value;
        st.search.selStructure.clear();
    }

    if (composeSearchQuery(st).empty()) {
        logLine(st, "结构/功能关键词已清空，回到全部预制");
        refreshList(st);
    } else {
        runSearch(app, st);
    }
}

static void drawSearchOptionGrid(Application& app, WorkspaceState& st, const char* tableId, const char* title,
                          const KeywordOption* options, size_t count, bool structure) {
    ImGui::TextColored(ImColor(palette::kTextDim), "%s", title);
    float cellWidth = 0.0f;
    for (size_t i = 0; i < count; ++i)
        cellWidth = std::max(cellWidth, ImGui::CalcTextSize(options[i].value).x);
    cellWidth += ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
                 ImGui::GetStyle().CellPadding.x * 2.0f;
    const int columns = std::max(1, std::min(4, static_cast<int>(ImGui::GetContentRegionAvail().x / cellWidth)));
    if (!ImGui::BeginTable(tableId, columns, ImGuiTableFlags_SizingStretchSame)) return;
    const size_t total = count + (structure ? 1 : 0);
    for (size_t i = 0; i < total; ++i) {
        if (i % columns == 0) ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(static_cast<int>(i % columns));
        const bool none = structure && i == 0;
        const KeywordOption* option = none ? nullptr : &options[i - (structure ? 1 : 0)];
        const bool selected = none ? st.search.selStructure.empty() && st.search.selFunction.empty() :
            (structure ? st.search.selStructure == option->value : st.search.selFunction == option->value);
        if (ImGui::RadioButton(none ? "不限" : option->value, selected)) {
            applySearchKeywordSelection(app, st, structure, none ? "" : option->value);
            ImGui::CloseCurrentPopup();
        }
        recordUiControl(st, none ? "search-options-none" :
            std::string(structure ? "search-options-structure:" : "search-options-function:") + option->value);
        if (option && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", option->label);
    }
    ImGui::EndTable();
}

static void drawSearchOptionsPopup(Application& app, WorkspaceState& st) {
    if (!ImGui::BeginPopup("##search-options-popup", ImGuiWindowFlags_NoSavedSettings)) return;

    ImGui::TextColored(ImColor(palette::kTextStrong), "搜索筛选与相似");
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetFrameHeight() -
                    ImGui::GetStyle().WindowPadding.x);
    if (ImGui::SmallButton("×")) ImGui::CloseCurrentPopup();
    recordUiControl(st, "search-options-close");
    ImGui::Separator();
    drawSearchOptionGrid(app, st, "##search-options-structure-table", "结构",
                         kStructureKeywordOptions,
                         sizeof(kStructureKeywordOptions) / sizeof(kStructureKeywordOptions[0]), true);
    ImGui::Spacing();
    drawSearchOptionGrid(app, st, "##search-options-function-table", "功能",
                         kFunctionKeywordOptions,
                         sizeof(kFunctionKeywordOptions) / sizeof(kFunctionKeywordOptions[0]), false);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(ImColor(palette::kTextDim), "当前预制");
    ImGui::SameLine();
    if (st.currentName.empty()) {
        ImGui::TextDisabled("请先加载一个 prefab");
    } else {
        ImGui::TextUnformatted(st.currentName.c_str());
    }
    const bool similarEnabled = !st.currentAbs.empty();
    const float similarWidth = ImGui::CalcTextSize("找当前相似").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::BeginDisabled(!similarEnabled);
    if (ImGui::Button("找当前相似", ImVec2(similarWidth, 0))) {
        runFindSimilar(app, st);
        ImGui::CloseCurrentPopup();
    }
    recordUiControl(st, "search-options-similar");
    ImGui::EndDisabled();
    if (!similarEnabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("请先加载一个 prefab");
    }
    ImGui::EndPopup();
}

static bool drawSearchOptionsButton(Application& app, WorkspaceState& st, const ImVec2& size, ImVec2& minOut, ImVec2& maxOut) {
    const bool active = !st.search.selStructure.empty() || !st.search.selFunction.empty();
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, palette::kAccent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette::kAccentHover);
    }
    const bool clicked = ImGui::Button("##search-options-button", size);
    if (active) ImGui::PopStyleColor(2);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    minOut = min;
    maxOut = max;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 icon = hovered ? palette::kTextStrong : palette::kText;
    const float x0 = min.x + size.x * 0.25f;
    const float x1 = max.x - size.x * 0.25f;
    const float y0 = min.y + size.y * 0.28f;
    const float y1 = min.y + size.y * 0.50f;
    const float cx = (min.x + max.x) * 0.5f;
    const ImVec2 funnel[6] = {
        ImVec2(x0, y0), ImVec2(x1, y0), ImVec2(cx + size.x * 0.08f, y1),
        ImVec2(cx + size.x * 0.08f, max.y - size.y * 0.24f),
        ImVec2(cx - size.x * 0.08f, max.y - size.y * 0.24f), ImVec2(cx - size.x * 0.08f, y1),
    };
    dl->AddPolyline(funnel, 6, icon, ImDrawFlags_Closed, 1.5f * app.theme.scale);
    if (active) dl->AddCircleFilled(ImVec2(max.x - size.x * 0.18f, min.y + size.y * 0.18f),
                                    size.x * 0.075f, palette::kTextStrong);
    recordUiControl(st, "search-options-button");
    if (hovered && !ImGui::IsPopupOpen("##search-options-popup")) ImGui::SetTooltip("搜索筛选与相似");
    return clicked;
}

// 两处搜索框共用内置清空按钮，保持尺寸、命中区域和悬停样式一致。
bool drawSearchClearButton(Application& app, WorkspaceState& st, const char* id, const char* control,
                           ImVec2 qMin, ImVec2 qMax, const char* tooltip) {
    const float clearInset = 4.0f * app.theme.scale;
    const float clearSize = std::max(16.0f * app.theme.scale, ImGui::GetFrameHeight() - clearInset * 2.0f);
    const ImVec2 btnMin(qMax.x - clearSize - clearInset, qMin.y + clearInset);
    const ImVec2 btnMax(btnMin.x + clearSize, btnMin.y + clearSize);
    const ImVec2 cursorAfterRow = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(btnMin);
    const bool clearClicked = ImGui::InvisibleButton(id, ImVec2(clearSize, clearSize));
    recordUiControl(st, control);
    const bool clearHovered = ImGui::IsItemHovered();
    ImDrawList* clearDl = ImGui::GetWindowDrawList();
    if (clearHovered) clearDl->AddRectFilled(btnMin, btnMax, palette::kButtonHover, 3.0f);
    const ImVec2 crossSize = ImGui::CalcTextSize("×");
    clearDl->AddText(ImVec2((btnMin.x + btnMax.x - crossSize.x) * 0.5f,
                            (btnMin.y + btnMax.y - crossSize.y) * 0.5f),
                     clearHovered ? palette::kTextStrong : palette::kTextFaint, "×");
    if (clearHovered) ImGui::SetTooltip(tooltip);
    ImGui::SetCursorScreenPos(cursorAfterRow);
    return clearClicked;
}

void drawSearchBar(Application& app, WorkspaceState& st) {
    // 列表顶部固定一行：输入框吃满剩余宽度，漏斗和搜索按钮保持紧凑。
    const float rowRightX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const float fieldX = ImGui::GetCursorPosX();
    const float optionsBtnW = ImGui::GetFrameHeight();
    const float searchBtnW = ImGui::CalcTextSize("搜索").x + ImGui::GetStyle().FramePadding.x * 2;
    const float rightBlockW = optionsBtnW + searchBtnW + ImGui::GetStyle().ItemSpacing.x * 2.0f;
    ImGui::SetNextItemWidth(std::max(1.0f, rowRightX - fieldX - rightBlockW));
    // 允许行末的「×」清除按钮叠在输入框右端取点击
    ImGui::SetNextItemAllowOverlap();
    if (ImGui::InputTextWithHint("##q", "搜文件名、所含文字或图片资源", st.search.searchBuf, sizeof(st.search.searchBuf),
                                 ImGuiInputTextFlags_EnterReturnsTrue)) {
        runSearch(app, st);
    }
    st.search.searchInputId = ImGui::GetItemID();
    if (ImGui::IsItemActive()) st.search.listFocusTarget = 0;
    recordUiControl(st, "search-query");
    const ImVec2 qMin = ImGui::GetItemRectMin();   // 输入框矩形：行末据此画「×」
    const ImVec2 qMax = ImGui::GetItemRectMax();

    ImGui::SameLine();
    ImVec2 optionsMin, optionsMax;
    if (drawSearchOptionsButton(app, st, ImVec2(optionsBtnW, ImGui::GetFrameHeight()), optionsMin,
                                optionsMax)) {
        ImGui::OpenPopup("##search-options-popup");
    }
    if (ImGui::IsPopupOpen("##search-options-popup")) {
        const ImGuiViewport* popupVp = ImGui::GetMainViewport();
        const float margin = 8.0f * app.theme.scale;
        const float popupW = std::min(560.0f * app.theme.scale, popupVp->WorkSize.x - margin * 2);
        const float popupH = popupVp->WorkSize.y - margin * 2;
        ImVec2 popupPos(optionsMin.x, optionsMax.y + ImGui::GetStyle().ItemSpacing.y);
        popupPos.x = std::min(popupPos.x, popupVp->WorkPos.x + popupVp->WorkSize.x - popupW - margin);
        popupPos.x = std::max(popupPos.x, popupVp->WorkPos.x + margin);
        ImGui::SetNextWindowPos(popupPos, ImGuiCond_Appearing);
        ImGui::SetNextWindowSizeConstraints(ImVec2(popupW, 0.0f), ImVec2(popupW, popupH));
    }
    drawSearchOptionsPopup(app, st);

    ImGui::SameLine();
    // 「搜索」是这一行的主要动作，用强调色（同表头选中色）与右侧灰色按钮区分开
    // 注意直接传 ImU32：ImColor 同时可转 ImU32/ImVec4，会让 PushStyleColor 的两个重载歧义
    ImGui::PushStyleColor(ImGuiCol_Button, palette::kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette::kAccentHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccentHover);
    const bool searchClicked = ImGui::Button("搜索", ImVec2(searchBtnW, 0));
    recordUiControl(st, "search-button");
    ImGui::PopStyleColor(3);
    if (searchClicked) runSearch(app, st);

    // 输入框内右端的「×」：清除搜索状态（关键词 + 结构/功能选择）并回到全部预制列表。
    // 叠在输入框上画，所以先用 InvisibleButton 占位再自己画底与字——用 Button("×") 会因内边距
    // 把字撑出小方框。画之前先存光标、画完还原，否则这一行之后的结果表位置会被带偏。
    const bool hasSearchState = st.search.searchBuf[0] != '\0' || !st.search.selStructure.empty() ||
                               !st.search.selFunction.empty() || st.search.resultMode != "directory";
    if (hasSearchState) {
        const bool clearClicked = drawSearchClearButton(app, st, "##clearsearch", "search-clear",
            qMin, qMax, "清除搜索，回到全部预制");
        if (clearClicked) {
            st.search.searchBuf[0] = '\0';
            st.search.selStructure.clear();
            st.search.selFunction.clear();
            logLine(st, "已清除搜索，回到全部预制");
            refreshList(st);   // 回到目录列表（该根下全部 prefab）
        }
    }
}
}
