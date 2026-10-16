#include "editor_context.h"
#include "editor_log_panel.h"
#include "editor_log.h"
#include "editor_theme.h"
#include "editor_export.h"
#include "editor_persistence.h"
#include "editor_test_driver.h"

namespace editor {
LogPanelLayout calculateLogPanelLayout(Application& app, WorkspaceState& st, bool leftCollapsed) {
    const auto& style = ImGui::GetStyle();
    const bool sliceExportRunning = sliceExportState(app).running.load();
    const float logSplitterH = 6.0f * app.theme.scale;
    const float requestedMinFooterH = logSplitterH + style.ItemSpacing.y * 2.0f +
        style.WindowPadding.y * 2.0f + ImGui::GetTextLineHeight() +
        (sliceExportRunning ? ImGui::GetTextLineHeightWithSpacing() : 0.0f);
    // 上方至少容纳工具条与可滚动内容；动态列表展开时保留它原有的预留空间。
    const float canvasMinH = ImGui::GetFrameHeight() * 2.0f + style.ItemSpacing.y * 3.0f +
        style.WindowPadding.y * 2.0f + kResultsMinBaseH * app.theme.scale;
    const float listMinH = style.WindowPadding.y * 2.0f + ImGui::GetFrameHeight() * 2.0f +
        style.ItemSpacing.y * 4.0f + style.SeparatorSize + kResultsMinBaseH * app.theme.scale +
        (st.search.dynRows.empty() ? 0.0f : kDynPanelBaseH * app.theme.scale);
    const float mainMinH = leftCollapsed ? canvasMinH : std::max(canvasMinH, listMinH);
    const float contentH = std::max(2.0f, ImGui::GetContentRegionAvail().y);
    // 极小窗口时两部分都留正高度，避免 BeginChild 把负尺寸解释为贴边偏移。
    const float maxFooterH = std::max(1.0f, contentH - std::min(mainMinH, contentH * 0.5f));
    const float minFooterH = std::min(requestedMinFooterH, maxFooterH);
    float footerH = st.panels.logVisible ? std::clamp(st.panels.logHeightBase * app.theme.scale, minFooterH, maxFooterH) : 0.0f;
    st.panels.logLayoutH = footerH;
    const float availH = contentH - footerH;
    return {sliceExportRunning, logSplitterH, minFooterH, maxFooterH, footerH, availH};
}

void drawLogPanel(Application& app, WorkspaceState& st, LogPanelLayout& layout) {
    auto& [sliceExportRunning, logSplitterH, minFooterH, maxFooterH, footerH, availH] = layout;
    if (st.panels.logVisible) {
        // 底部：日志（自身滚动）
        // 复制名称/导出节点PNG 走节点右键菜单，整图/切图导出及打开输出目录走顶部「导出」菜单。
        // 拖动条留在父窗口，不随日志滚动；向上拖增高底部，下一帧统一更新上方布局。
        if (horizontalSplitterBar("##splitLog", &footerH, minFooterH, maxFooterH,
                                  ImGui::GetContentRegionAvail().x, logSplitterH)) {
            st.panels.logHeightBase = footerH / app.theme.scale;
        }
        recordUiControl(st, "log-splitter");
        if (ImGui::IsItemDeactivated()) saveGuiState(app, st);
        // 全窗口共用切图任务；提示使用底部区域中的一行。
        if (sliceExportRunning) {
            ImGui::TextColored(ImColor(0xe0, 0xb0, 0x60, 0xff), "导出中…");
            recordUiControl(st, "slice-export-status");
        }
        // 日志：整块交给**只读多行输入框**渲染——文字可鼠标拖选/双击选词、Ctrl+A 全选、Ctrl+C 复制
        // （原来是每行一个 TextWrapped，只能看不能选）。随之而来的两点差异：
        //   * 滚动归输入框自己的内层子窗口管，所以「滚到最新行」是用 SetNextWindowScroll 设在那一层上
        //     （目标值允许超出，应用时会被夹到 ScrollMax；< 0 的轴不动），而且要连请求两帧（见下）。
        //   * 输入框激活时占住键盘，此时全局快捷键（handleShortcuts 的 Ctrl+C / 上下键 / 界面缩放）让位给
        //     输入框，于是 Ctrl+C 走输入框自己的「复制选中」——正是要的效果；点一下别处即恢复。
        //     注意让位不能只看 io.WantTextInput：只读输入框不置该标志（ImGui 1.92 的 ime_data 赋值带
        //     `!is_readonly`），handleShortcuts 因此额外按 InputTextState 判定「InputText 正持有键盘」。
        //     只读输入框没有右键菜单，下面补了一个「复制全部日志」。
        ImGui::BeginChild("##log", ImVec2(0, 0), ImGuiChildFlags_None);
        if (st.logging.logTextDirty) buildLogText(st);
        // 来了新日志就贴底：平时不动滚动位置，往上翻看历史不会被一直拽回来。
        // 连请求两帧再停：SetNextWindowScroll 设的是**下一帧** Begin 用的滚动目标，且那一刻可用的
        // ScrollMax 还是**上一帧**量出来的内容高度——第一帧（或日志控件刚出现那帧）它还是 0，目标会被
        // 夹成 0；第二帧 ScrollMax 已经含新内容，这才真贴到底。（原来 SetScrollHereY 也是延后一帧，
        // 但它设在行尾、以行高登记的内容高度为准，所以一帧就够。）目标值用 1e9 而非 FLT_MAX：后者是
        // 「无目标」的哨兵值，且 ImGui 取滚动值时会把 float 转成 int64，超大值会溢出。
        if (st.logging.logScrollToEnd > 0) {
            ImGui::SetNextWindowScroll(ImVec2(-1.0f, 1e9f));
            st.logging.logScrollToEnd--;
        }
        // 内边距清零：文字落在 ##log 的内容原点（与逐行 TextWrapped 时的位置一致）；输入框自己铺的
        // FrameBg 底色也透明掉，保持各面板「不画外框」的统一外观（内层子窗口的边框取 FrameBorderSize=0）
        // 尺寸**必须显式给满宽高**：`ImVec2(0, ...)` 不是「铺满」，而是「用 CalcItemWidth()」，而 ImGui 给
        // **子窗口**的默认项宽是「窗口宽度 × 0.65」（`DC.ItemWidthDefault = ImTrunc(window->Size.x * 0.65f)`），
        // 于是日志只在日志区里占右边 65% 就折行（本地实测 1956×0.65 = 1271，与出图一致）。
        const ImVec2 logAvail = ImGui::GetContentRegionAvail();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::InputTextMultiline("##logtext", st.logging.logText.data(), st.logging.logText.size(),
                                  ImVec2(logAvail.x, logAvail.y),
                                  ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap,
                                  logTextResizeCb, &st.logging.logText);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        // 登记日志框矩形：脚本化测试要点进日志框才能复现「选中文字 Ctrl+C」（见 tests/gui_log_copy.py）。
        recordUiControl(st, "log-text");
        // 只读输入框自带 Ctrl+A/Ctrl+C，但没有右键菜单：在日志区上右键补一个「复制全部日志」。
        // 不能用 BeginPopupContextItem：鼠标悬停的是输入框的**内层子窗口**，外层 ##log 里的那个 item
        // 不算 hovered，菜单永远弹不出来；IsWindowHovered(ChildWindows) 才把内层子窗口算进来。
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
            ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
            ImGui::OpenPopup("##logcopy");
        }
        if (ImGui::BeginPopup("##logcopy")) {
            if (ImGui::MenuItem("复制全部日志")) ImGui::SetClipboardText(st.logging.logText.c_str());
            ImGui::EndPopup();
        }
        ImGui::EndChild();   // ##log
        recordUiControl(st, "log-panel");
    }
}

}
