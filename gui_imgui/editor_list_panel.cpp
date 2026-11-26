#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_log.h"
#include "editor_selection.h"
#include "editor_search.h"
#include "editor_theme.h"
#include "editor_persistence.h"
#include "editor_edit_actions.h"
#include "editor_list_panel.h"
#include "editor_test_driver.h"
#include "editor_search_panel.h"
#include "editor_layout.h"
#include "editor_ai_panel.h"
#include "editor_ai_controller.h"
#include "editor_reference.h"
#include "editor_file_actions.h"

namespace editor {

static std::string resultCopyName(const WorkspaceState& st);
static void drawRowTip(Application& app, const ImVec2& listTopRight, const std::string& text);
static DirectoryResultNode buildDirectoryResultTree(const WorkspaceState& st);
static const char* listTypingTargetName(void* userData, int index);
static void appendDirectoryTargets(const WorkspaceState& st, const DirectoryResultNode& node,
                            std::vector<ListTypingTarget>& targets, bool includeCollapsed);
static int nextDirectoryResult(const WorkspaceState& st, int currentResult, int step);
static void focusListTypingTarget(WorkspaceState& st, const ListTypingTarget& target);
static bool drawListViewButton(Application& app, WorkspaceState& st, const char* id, const char* controlName,
                        bool active, bool directoryIcon, const char* tooltip);
static void ensureResultRowVisible(WorkspaceState& st, int index);
static void drawDirectoryResultLeaf(Application& app, WorkspaceState& st, int index, std::string& rowTip, float& rowTipY, bool& showRowTip,
                             DirectoryRevealTarget& reveal);
static void drawDirectoryResultNode(Application& app, WorkspaceState& st, const DirectoryResultNode& node,
                             std::string& rowTip, float& rowTipY, bool& showRowTip, DirectoryRevealTarget& reveal);
static void drawDirectoryResults(Application& app, WorkspaceState& st, float resultsH, std::string& rowTip, float& rowTipY,
                             bool& showRowTip);
static void setDirectoryView(WorkspaceState& st, bool directory);
static bool drawLeftPanelTab(Application& app, WorkspaceState& st, const char* controlName, const char* label,
                      bool selected, float width, bool roundLeft, bool roundRight);

// 选中动态 Widget 行：联动选中其宿主节点（对应 _select_dynamic_widget → _select_dynamic_widget_host_node）
void selectDynamicRow(WorkspaceState& st, int i) {
    if (i < 0 || i >= static_cast<int>(st.search.dynRows.size())) return;
    st.search.selDyn = i;
    const DynamicRow& r = st.search.dynRows[i];
    st.logging.status = "动态 Widget：" + r.name + "（宿主 " + r.host + "）";
    if (r.hostItemIndex < 0) return;
    std::vector<int> p{0};
    if (!findPathByItemIndex(st.preview.skeleton, p, r.hostItemIndex)) {
        logLine(st, "动态 Widget 宿主节点未在当前骨架中找到：" + r.host);
        return;
    }
    selectByPath(st, p);
    if (st.selection.selPath != p) st.selection.selPath = p;   // 宿主被隐藏时仍高亮树节点
}

// 动态 Widget 右键菜单（对应 _show_dynamic_widget_context_menu）
void dynamicContextMenu(Application& app, WorkspaceState& st) {
    if (st.search.dynCtxRequest >= 0) {
        st.search.dynCtxIndex = st.search.dynCtxRequest;
        st.search.dynCtxRequest = -1;
        ImGui::OpenPopup("##dyn_ctx");
    }
    if (!ImGui::BeginPopup("##dyn_ctx")) return;
    if (st.search.dynCtxIndex >= 0 && st.search.dynCtxIndex < static_cast<int>(st.search.dynRows.size())) {
        const DynamicRow& r = st.search.dynRows[st.search.dynCtxIndex];
        ImGui::TextColored(ImColor(palette::kTextFaint), "%s", r.name.c_str());
        ImGui::Separator();
        // 文案与顺序同原版 _show_dynamic_widget_context_menu：「打开」在前，「复制名称」在后
        if (ImGui::MenuItem("打开")) {
            const std::string target = r.path.empty() ? r.luaPath : r.path;
            std::error_code ec;
            if (target.empty()
                || !std::filesystem::is_regular_file(
                       std::filesystem::path(u8path(target).wstring()), ec)) {
                st.logging.status = "动态 Widget 文件不存在: " + r.name;
                logLine(st, "[DynamicWidget][WARN] file not found: " + target);
            } else {
                try {
                    requestWorkspace(app, "new", st.workspaceId, target);
                    st.logging.status = "已在新分页打开动态 Widget: " + r.name;
                    logLine(st, st.logging.status);
                } catch (const std::exception& e) {
                    st.logging.status = "打开动态 Widget 失败: " + r.name;
                    logLine(st, std::string("[DynamicWidget][WARN] launch failed: ") + e.what());
                }
            }
        }
        recordUiControl(st, "dynamic-open");
        if (ImGui::MenuItem("复制名称")) ImGui::SetClipboardText(r.name.c_str());
    }
    ImGui::EndPopup();
}

// ---- 快捷键（对应 gui.py._bind_shortcuts / _move_search_result_selection）----
// 结果行的「复制文件名」口径同 _copy_selected_result_filename：prefab 文件名去掉扩展名

static std::string resultCopyName(const WorkspaceState& st) {
    if (st.search.selResult < 0 || st.search.selResult >= static_cast<int>(st.search.results.size())) return "";
    const ResultRow& r = st.search.results[st.search.selResult];
    const std::string filename =
        r.path.empty() ? r.name : std::filesystem::path(u8path(r.path)).filename().u8string();
    return std::filesystem::path(u8path(filename)).stem().u8string();
}

void copySelected(Application& app, WorkspaceState& st) {
    // 结果/动态控件列表：动态控件名优先，其次结果文件名
    if (st.panels.focusPanel == 1) {
        if (st.search.selDyn >= 0 && st.search.selDyn < static_cast<int>(st.search.dynRows.size())) {
            const std::string n = st.search.dynRows[st.search.selDyn].name;
            ImGui::SetClipboardText(n.c_str());
            st.logging.status = "已复制动态 Widget 名称: " + n;
            logLine(st, st.logging.status);
            return;
        }
        const std::string n = resultCopyName(st);
        if (n.empty()) return;
        ImGui::SetClipboardText(n.c_str());
        st.logging.status = "已复制文件名";
        st.search.resultInfo = "已复制到剪贴板：" + n;
        logLine(st, "[Clipboard] copied prefab filename: " + n);
        return;
    }
    // 画布 / 节点树：优先选中节点，其次选中动态控件
    if (st.editDocument->validObject(st.selection.selectedNodeId)) {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.preview.skeleton, path, st.selection.selectedNodeId)) copyNodeToCocos(app, st, path);
        return;
    }
    if (st.search.selDyn >= 0 && st.search.selDyn < static_cast<int>(st.search.dynRows.size())) {
        const std::string n = st.search.dynRows[st.search.selDyn].name;
        ImGui::SetClipboardText(n.c_str());
        st.logging.status = "已复制动态 Widget 名称: " + n;
        logLine(st, st.logging.status);
    }
}

void moveResultSelection(Application& app, WorkspaceState& st, int step) {
    const int n = static_cast<int>(st.search.results.size());
    if (n <= 0) return;
    int cur = st.search.selResult;
    if (st.search.keyboardSelectionAnchor >= 0 && st.search.keyboardSelectionAnchor < n) {
        cur = st.search.keyboardSelectionAnchor;
        st.search.selResult = cur;
        st.search.keyboardSelectionAnchor = -1;
    } else if (st.search.keyboardSelectionAnchor != -1) {
        st.search.keyboardSelectionAnchor = -1;
    }
    if (cur < 0 || cur >= n) cur = (step >= 0) ? -1 : n;
    const int next = st.search.directoryView ? nextDirectoryResult(st, cur, step)
                                     : std::max(0, std::min(n - 1, cur + step));
    if (next < 0 || next == st.search.selResult) return;
    selectResult(app, st, next);
    if (st.search.selResult == next || (st.editing.pendingAction && samePrefabPath(st.editing.pendingOpenPath, st.search.results[next].path))) {
        st.search.scrollResults = st.search.scrollResultsToTop = false;
        st.search.directoryRevealFrames = 0;
        st.search.ensureResultVisibleIndex = next;
        st.search.ensureResultVisibleFrames = 2;
    }
}

// 结果列表最小高度
// 文件行的悬停提示：框的 X 锚点固定在列表右侧，Y 对齐当前悬停文件行顶部，向右展开。
// 它不跟随鼠标横向移动，也不会压在列表文字上。
// 用工具提示窗口绘制：ImGui 对 Tooltip 窗口尊重显式给的 SetNextWindowPos（不会再挪到鼠标处），
// 且它不吃输入、始终最上层、不受列表子窗口裁剪。

static void drawRowTip(Application& app, const ImVec2& listTopRight, const std::string& text) {
    if (text.empty()) return;
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float margin = 8.0f * app.theme.scale;
    // 单行最长宽度：整体上限 420，且不超过右侧剩余空间——超了会被工作区顶回左侧、盖住列表
    const float rightSpace = vp->WorkPos.x + vp->WorkSize.x - margin - listTopRight.x;
    const float wrapW = std::max(160.0f * app.theme.scale,
                                 std::min(420.0f * app.theme.scale,
                                          rightSpace - style.WindowPadding.x * 2.0f));
    const ImVec2 textSize = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrapW);
    const ImVec2 winSize(textSize.x + style.WindowPadding.x * 2.0f,
                         textSize.y + style.WindowPadding.y * 2.0f);
    // 左上角落在列表右上角：向右展开、顶边与列表顶平齐
    ImVec2 pos(listTopRight.x, listTopRight.y);
    // 夹进工作区（提示不可交互，压住画布无妨，但别跑到屏幕外）
    pos.x = std::min(pos.x, vp->WorkPos.x + vp->WorkSize.x - winSize.x - margin);
    pos.y = std::min(pos.y, vp->WorkPos.y + vp->WorkSize.y - winSize.y - margin);
    pos.x = std::max(pos.x, vp->WorkPos.x + margin);
    pos.y = std::max(pos.y, vp->WorkPos.y + margin);
    ImGui::SetNextWindowPos(pos);
    if (ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrapW);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

static DirectoryResultNode buildDirectoryResultTree(const WorkspaceState& st) {
    DirectoryResultNode root;
    if (st.search.resultMode == "directory") for (const auto& absolute : st.search.directories) {
        const auto rel = u8path(absolute).lexically_relative(u8path(st.prefabRoot));
        if (rel.empty() || *rel.begin() == "..") continue;
        auto* node = &root;
        for (const auto& component : rel) {
            const auto part = component.u8string();
            auto& child = node->directories[part];
            child.name = part; child.path = node->path.empty() ? part : node->path + "/" + part;
            child.absoluteDirectory = (u8path(st.prefabRoot) / u8path(child.path)).u8string();
            node = &child;
        }
    }
    for (int i = 0; i < static_cast<int>(st.search.results.size()); i++) {
        const ResultRow& row = st.search.results[i];
        const std::string rel = resultRelativePath(row);
        DirectoryResultNode* node = &root;
        size_t begin = 0;
        for (;;) {
            const size_t slash = rel.find('/', begin);
            if (slash == std::string::npos) {
                node->files.push_back(i);
                break;
            }
            const std::string part = rel.substr(begin, slash - begin);
            if (part.empty()) { begin = slash + 1; continue; }
            auto& child = node->directories[part];
            if (child.name.empty()) {
                child.name = part;
                child.path = node->path.empty() ? part : node->path + "/" + part;
                if (!row.path.empty()) {
                    auto directory = u8path(row.path);
                    for (const auto& component : u8path(rel.substr(slash + 1))) {
                        (void)component;
                        directory = directory.parent_path();
                    }
                    child.absoluteDirectory = directory.lexically_normal().u8string();
                }
            }
            node = &child;
            begin = slash + 1;
        }
    }
    // 目录模式按文件名前缀分组，避免搜索分数让 Widget 排在 Panel 前面。
    const auto filePriority = [&](int index) {
        const std::string name = pr::asciiLower(st.search.results[index].fileName);
        if (name.rfind("panel", 0) == 0) return 0;
        if (name.rfind("widget", 0) == 0) return 1;
        return 2;
    };
    const auto sortFiles = [&](auto&& self, DirectoryResultNode& node) -> void {
        std::stable_sort(node.files.begin(), node.files.end(), [&](int a, int b) {
            return filePriority(a) < filePriority(b);
        });
        for (auto& entry : node.directories) self(self, entry.second);
    };
    sortFiles(sortFiles, root);
    return root;
}

static const char* listTypingTargetName(void* userData, int index) {
    const auto* targets = static_cast<const std::vector<ListTypingTarget>*>(userData);
    return (*targets)[index].name.c_str();
}

// 输入名称只匹配展开项目；方向键沿同一树顺序遍历，包含折叠目录的文件。

static void appendDirectoryTargets(const WorkspaceState& st, const DirectoryResultNode& node,
                            std::vector<ListTypingTarget>& targets, bool includeCollapsed) {
    for (const auto& entry : node.directories) {
        const DirectoryResultNode& child = entry.second;
        targets.push_back({child.name, child.path, -1});
        if (includeCollapsed || st.search.expandedDirectories.count(child.path) != 0)
            appendDirectoryTargets(st, child, targets, includeCollapsed);
    }
    for (const int index : node.files) {
        targets.push_back({st.search.results[index].fileName, "", index});
    }
}

static int nextDirectoryResult(const WorkspaceState& st, int currentResult, int step) {
    std::vector<ListTypingTarget> targets;
    appendDirectoryTargets(st, buildDirectoryResultTree(st), targets, true);
    const int count = static_cast<int>(targets.size());
    const int direction = step >= 0 ? 1 : -1;
    int current = direction > 0 ? -1 : count;
    for (int i = 0; i < count; ++i) {
        const auto& target = targets[i];
        const bool selected = st.search.selDirectory.empty()
            ? target.resultIndex >= 0 && target.resultIndex == currentResult
            : target.resultIndex < 0 && target.directoryPath == st.search.selDirectory;
        if (selected) { current = i; break; }
    }
    for (int i = current + direction; i >= 0 && i < count; i += direction)
        if (targets[i].resultIndex >= 0) return targets[i].resultIndex;
    return -1;
}

static void focusListTypingTarget(WorkspaceState& st, const ListTypingTarget& target) {
    st.search.ensureResultVisibleFrames = 0;
    st.search.scrollResultsToTop = false;
    st.search.directoryRevealFrames = 0;
    if (target.resultIndex >= 0 && target.resultIndex < static_cast<int>(st.search.results.size())) {
        st.search.selResult = target.resultIndex;
        st.search.keyboardSelectionAnchor = target.resultIndex;
        st.search.selDirectory.clear();
        st.search.selectedDirectoryAbs.clear();
        st.search.scrollDirectoryTarget.clear();
        st.search.scrollResults = true;
        return;
    }
    if (target.directoryPath.empty()) return;
    st.search.selResult = -1;
    st.search.keyboardSelectionAnchor = -1;
    st.search.selDirectory = target.directoryPath;
    const auto tree = buildDirectoryResultTree(st);
    const DirectoryResultNode* node = &tree;
    for (const auto& part : u8path(target.directoryPath)) {
        auto it = node->directories.find(part.u8string());
        if (it == node->directories.end()) { node = nullptr; break; }
        node = &it->second;
    }
    st.search.selectedDirectoryAbs = node ? node->absoluteDirectory : std::string();
    st.search.scrollDirectoryTarget = target.directoryPath;
    st.search.scrollResults = false;
}

void handleListTyping(WorkspaceState& st) {
    ImGuiIO& io = ImGui::GetIO();
    const bool listFocusLost = !st.search.resultListFocused || st.search.listFocusTarget != 1 ||
                               st.panels.focusPanel != 1 || st.panels.listPanelCollapsed;
    const bool arrowPressed = ImGui::IsKeyPressed(ImGuiKey_UpArrow, false) ||
                              ImGui::IsKeyPressed(ImGuiKey_DownArrow, false);
    if (listFocusLost) st.search.keyboardSelectionAnchor = -1;
    if (listFocusLost || !st.search.fileAction.kind.empty() || io.WantTextInput ||
        ImGui::IsAnyItemActive() || io.KeyCtrl || io.KeyAlt || io.KeySuper ||
        ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
        arrowPressed ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        ImGui::GetCurrentContext()->TypingSelectState.Clear();
        return;
    }

    ImGuiTypingSelectRequest* request =
        ImGui::GetTypingSelectRequest(ImGuiTypingSelectFlags_AllowSingleCharMode);
    if (request == nullptr || !request->SelectRequest) return;

    std::vector<ListTypingTarget> targets;
    if (st.search.directoryView) {
        const DirectoryResultNode root = buildDirectoryResultTree(st);
        appendDirectoryTargets(st, root, targets, false);
    } else {
        for (int i = 0; i < static_cast<int>(st.search.results.size()); i++)
            targets.push_back({st.search.results[i].fileName, "", i});
    }

    int current = -1;
    if (!st.search.selDirectory.empty()) {
        for (int i = 0; i < static_cast<int>(targets.size()); i++) {
            if (targets[i].resultIndex < 0 && targets[i].directoryPath == st.search.selDirectory) {
                current = i;
                break;
            }
        }
    } else if (st.search.selResult >= 0) {
        for (int i = 0; i < static_cast<int>(targets.size()); i++) {
            if (targets[i].resultIndex == st.search.selResult) {
                current = i;
                break;
            }
        }
    }
    const int match = ImGui::TypingSelectFindMatch(
        request, static_cast<int>(targets.size()), listTypingTargetName,
        &targets, current);
    // ImGui 也返回最长的部分匹配；列表定位只接受完整前缀，无匹配时保持原选择。
    const int prefixBytes = request->SingleCharMode ? request->SingleCharSize : request->SearchBufferLen;
    if (match >= 0 &&
        pr::asciiLower(targets[match].name).compare(0, prefixBytes,
            pr::asciiLower(std::string(request->SearchBuffer, prefixBytes))) == 0)
        focusListTypingTarget(st, targets[match]);
}

static bool drawListViewButton(Application& app, WorkspaceState& st, const char* id, const char* controlName,
                        bool active, bool directoryIcon, const char* tooltip) {
    const float size = ImGui::GetFrameHeight();
    ImGui::PushStyleColor(ImGuiCol_Button, active ? palette::kAccent : palette::kButton);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? palette::kAccentHover : palette::kButtonHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccentHover);
    const bool clicked = ImGui::Button(id, ImVec2(size, size));
    ImGui::PopStyleColor(3);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const ImU32 icon = hovered || active ? palette::kTextStrong : palette::kText;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (directoryIcon) {
        const float x = min.x + size * 0.27f;
        const float y0 = min.y + size * 0.25f;
        const float row = size * 0.24f;
        dl->AddLine(ImVec2(x + size * 0.05f, y0), ImVec2(x + size * 0.05f, y0 + row * 2.0f), icon,
                    std::max(1.0f, app.theme.scale));
        for (int i = 0; i < 3; i++) {
            const float y = y0 + row * i;
            dl->AddCircleFilled(ImVec2(x, y), size * 0.055f, icon);
            dl->AddLine(ImVec2(x + size * 0.16f, y), ImVec2(max.x - size * 0.22f, y), icon,
                        std::max(1.0f, app.theme.scale));
        }
    } else {
        const float cell = size * 0.18f;
        const float gap = size * 0.12f;
        const float x = min.x + size * 0.26f;
        const float y = min.y + size * 0.26f;
        for (int row = 0; row < 2; row++) for (int col = 0; col < 2; col++) {
            const ImVec2 p(x + col * (cell + gap), y + row * (cell + gap));
            dl->AddRectFilled(p, ImVec2(p.x + cell, p.y + cell), icon, size * 0.025f);
        }
    }
    recordUiControl(st, controlName);
    if (hovered) ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

static void ensureResultRowVisible(WorkspaceState& st, int index) {
    if (index != st.search.ensureResultVisibleIndex || st.search.ensureResultVisibleFrames <= 0) return;
    auto* window = ImGui::GetCurrentWindow();
    // ScrollToRect 自动扣除表格固定表头；X 使用可视区中心，避免横向或父窗口滚动。
    const float x = window->InnerRect.GetCenter().x;
    const ImRect row(ImVec2(x, ImGui::GetItemRectMin().y), ImVec2(x, ImGui::GetItemRectMax().y));
    ImGui::ScrollToRect(window, row, ImGuiScrollFlags_KeepVisibleEdgeY | ImGuiScrollFlags_NoScrollParent);
    --st.search.ensureResultVisibleFrames;
    if (st.search.ensureResultVisibleFrames == 0) st.search.scrollResults = false;
}

static constexpr double kPrefabDropFlashPeriod = 0.6;
static constexpr double kPrefabDropFlashDuration = 3 * kPrefabDropFlashPeriod;

static void drawPrefabDropFlash(WorkspaceState& st, const ResultRow& row) {
    auto& flash = st.search.prefabDropFlash;
    if (flash.path.empty() || row.path != flash.rowPath) return;
    auto* window = ImGui::GetCurrentWindow();
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const auto& clip = window->InnerClipRect;
    if (flash.started < 0) {
        // ScrollToRect is applied on the next frame. Start only once the full
        // row is visible and the two-frame layout/scroll adjustment has ended.
        if (st.search.ensureResultVisibleFrames > 0 || min.y < clip.Min.y || max.y > clip.Max.y) return;
        flash.started = ImGui::GetTime();
    }
    const double elapsed = ImGui::GetTime() - flash.started;
    // Three gentle pulses, with a transparent beginning/end so text stays readable.
    const float wave = float(std::sin(elapsed * (3.141592653589793 / kPrefabDropFlashPeriod)));
    flash.alpha = 0.30f * wave * wave;
    window->DrawList->AddRectFilled(ImVec2(clip.Min.x, min.y), ImVec2(clip.Max.x, max.y),
        ImGui::GetColorU32(ImVec4(1.0f, 0.72f, 0.20f, flash.alpha)), 3.0f);
}

// 目标范围覆盖整行（含缩进），并裁到可视区。无效行同样占据落点，不能穿透为根目录。
static void nodePrefabDropTarget(Application& app, WorkspaceState& st, ImRect rect, ImGuiID id,
                                 const std::string& directory, const std::string& expandPath = {}) {
    if (st.hdProject) return;
    const auto* payload = ImGui::GetDragDropPayload();
    if (!payload || !payload->IsDataType(kNodeDragType)) return;
    rect.ClipWith(ImGui::GetCurrentWindow()->InnerClipRect);
    if (!ImGui::IsMouseHoveringRect(rect.Min, rect.Max) ||
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) return;
    st.search.nodeDropRowHovered = true;
    if (!ImGui::BeginDragDropTargetCustom(rect, id)) return;
    std::error_code ec;
    const bool valid = payload->DataSize == sizeof(NodeDragPayload) &&
        validNodeDrag(st, *static_cast<const NodeDragPayload*>(payload->Data)) &&
        !isTempReference(st, static_cast<const NodeDragPayload*>(payload->Data)->node) &&
        !aiDocumentBusy(app, st) && !directory.empty() && fs::is_directory(u8path(directory), ec);
    if (valid) {
        st.search.nodeDropDirectory = directory;
        const auto* accepted = ImGui::AcceptDragDropPayload(kNodeDragType,
            ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
        ImGui::GetWindowDrawList()->AddRect(rect.Min, rect.Max, ImGui::GetColorU32(ImGuiCol_DragDropTarget),
                                          0, 0, 2 * app.theme.scale);
        if (!expandPath.empty()) {
            st.search.nodeDropHoverSeen = true;
            if (st.search.nodeDropHoverId != id) {
                st.search.nodeDropHoverId = id;
                st.search.nodeDropHoverStarted = ImGui::GetTime();
            } else if (ImGui::GetTime() - st.search.nodeDropHoverStarted >= 0.5)
                st.search.expandedDirectories.insert(expandPath);
        }
        if (accepted && accepted->IsDelivery()) {
            st.editing.nodeSaveSource = *static_cast<const NodeDragPayload*>(accepted->Data);
            st.editing.nodeSaveDirectory = directory;
        }
    } else ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
    ImGui::EndDragDropTarget();
}

static void nodePrefabRowDropTarget(Application& app, WorkspaceState& st, const std::string& directory,
                                    const std::string& expandPath = {}) {
    const auto* window = ImGui::GetCurrentWindow();
    nodePrefabDropTarget(app, st,
        ImRect(ImVec2(window->InnerRect.Min.x, ImGui::GetItemRectMin().y),
               ImVec2(window->InnerRect.Max.x, ImGui::GetItemRectMax().y)),
        ImGui::GetID("##node-prefab-drop"), directory, expandPath);
}

static void drawDirectoryResultLeaf(Application& app, WorkspaceState& st, int index, std::string& rowTip, float& rowTipY, bool& showRowTip,
                             DirectoryRevealTarget& reveal) {
    const ResultRow& r = st.search.results[index];
    // Files may move to another row during an automatic refresh. Keep any
    // pending mouse interaction/context menu bound to the same file.
    ImGui::PushID(r.path.c_str());
    const bool sel = index == st.search.selResult;
    ImVec2 textPos = ImGui::GetCursorScreenPos();
    // 与同层目录名称对齐，为目录展开箭头保留同样的文字前距。
    textPos.x += ImGui::GetTreeNodeToLabelSpacing();
    const float rowHeight = ImGui::GetTextLineHeight();
    if (ImGui::Selectable("##tree-row", sel,
                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, ImVec2(0, rowHeight))) {
        st.search.listFocusTarget = 1;
        if (ImGui::GetIO().KeyCtrl) requestWorkspace(app, "new", st.workspaceId, r.path);
        else if (st.search.fileAction.kind != "rename") { st.search.selDirectory.clear(); st.search.selectedDirectoryAbs.clear(); st.canvas.fitPending = true; selectResult(app, st, index); }
    }
    recordUiControl(st, "result:" + r.fileName);
#ifdef EDITOR_ENABLE_GUI_TESTS
    recordUiControl(st, "result-path:" + workspacePathKey(r.path));
#endif
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        st.search.selResult = index; st.search.selDirectory.clear(); st.search.selectedDirectoryAbs.clear();
        st.search.listFocusTarget = st.panels.focusPanel = 1;
    }
    if (index == st.search.currentPrefabResultIndex && ImGui::IsItemVisible())
        st.search.currentPrefabVisible = true;
    nodePrefabRowDropTarget(app, st, u8path(r.path).parent_path().u8string());
    ensureResultRowVisible(st, index);
    drawPrefabDropFlash(st, r);
    const bool revealTarget = !st.search.prefabRevealScrollPath.empty() &&
        workspacePathKey(r.path) == st.search.prefabRevealScrollPath;
    if (revealTarget || (st.search.prefabRevealScrollPath.empty() && index == st.search.selResult)) {
        reveal.fileSeen = true;
        reveal.fileTop = ImGui::GetItemRectMin().y;
        reveal.fileBottom = ImGui::GetItemRectMax().y;
    }
    // Selectable 已占据这一行；只在其上绘制文字，避免 TextUnformatted 再占一行。
    // 文字不提交新控件，右键、悬停与中键始终命中同一个文件行。
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 rowMax = ImGui::GetItemRectMax();
    const float right = std::min(rowMax.x, dl->GetClipRectMax().x);
    const ImVec2 nameSize = ImGui::CalcTextSize(r.fileName.c_str());
    dl->PushClipRect(textPos, ImVec2(right, textPos.y + rowHeight), true);
    const bool renaming = st.search.fileAction.kind == "rename" && st.search.fileAction.path == r.path;
    if (!renaming) dl->AddText(textPos, ImGui::GetColorU32(ImGuiCol_Text), r.fileName.c_str());
    st.automation.testControls["result-text:" + r.fileName] =
        ImVec4(textPos.x, textPos.y, std::min(right, textPos.x + nameSize.x), textPos.y + rowHeight);
    if (!renaming && !r.desc.empty()) {
        const ImVec2 descPos(textPos.x + nameSize.x + ImGui::GetStyle().ItemSpacing.x, textPos.y);
        dl->AddText(descPos, palette::kTextDim, r.desc.c_str());
        if (descPos.x < right)
            st.automation.testControls["result-desc:" + r.fileName] = ImVec4(descPos.x, descPos.y,
                std::min(right, descPos.x + ImGui::CalcTextSize(r.desc.c_str()).x), descPos.y + rowHeight);
    }
    dl->PopClipRect();
    if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Middle))
        requestWorkspace(app, "new", st.workspaceId, r.path);
    if (ImGui::BeginPopupContextItem("##tree-row-ctx")) {
        if (ImGui::MenuItem("在新分页打开")) requestWorkspace(app, "new", st.workspaceId, r.path);
        recordUiControl(st, "result-menu-open-new-tab");
        if (ImGui::MenuItem("复制文件名")) {
            ImGui::SetClipboardText(r.fileName.c_str());
            st.logging.status = "已复制文件名";
            logLine(st, st.logging.status + ": " + r.fileName);
        }
        recordUiControl(st, "result-menu-copy-name");
        if (ImGui::MenuItem("复制绝对路径")) {
            ImGui::SetClipboardText(r.path.c_str());
            st.logging.status = "已复制绝对路径";
            logLine(st, st.logging.status + ": " + r.path);
        }
        recordUiControl(st, "result-menu-copy-path");
        if (ImGui::MenuItem("打开预制所在目录")) openPrefabDirectory(st, u8path(r.path));
        recordUiControl(st, "result-menu-open-directory");
        drawListFileMenu(st, r.path, false, true);
        ImGui::EndPopup();
    }
    if (!renaming && ImGui::IsItemHovered() && !ImGui::GetDragDropPayload()) {
        std::string tip = r.relPath;
        if (!r.desc.empty()) {
            if (!tip.empty()) tip += "\n";
            tip += r.desc;
        }
        if (!tip.empty()) {
            rowTip = std::move(tip);
            rowTipY = ImGui::GetItemRectMin().y;
            showRowTip = true;
        }
    }
    if (st.search.directoryRevealFrames == 0) {
        if (st.search.scrollResultsToTop && index == 0) ImGui::SetScrollY(0.0f);
        if (st.search.scrollResults && index == st.search.selResult) ImGui::SetScrollHereY(0.5f);
    }
    drawListFileRename(st, r.path, textPos, right - textPos.x);
    ImGui::PopID();
}

static void drawDirectoryResultNode(Application& app, WorkspaceState& st, const DirectoryResultNode& node,
                             std::string& rowTip, float& rowTipY, bool& showRowTip, DirectoryRevealTarget& reveal) {
    for (const auto& entry : node.directories) {
        const DirectoryResultNode& child = entry.second;
        const bool expanded = st.search.expandedDirectories.count(child.path) != 0;
        const bool selected = child.path == st.search.selDirectory;
        const bool renaming = st.search.fileAction.kind == "rename" && st.search.fileAction.path == child.absoluteDirectory;
        ImGui::PushID(child.path.c_str());
        ImGui::SetNextItemOpen(expanded, ImGuiCond_Always);
        const ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth |
                                         ImGuiTreeNodeFlags_AllowOverlap |
                                         ImGuiTreeNodeFlags_OpenOnArrow |
                                         ImGuiTreeNodeFlags_OpenOnDoubleClick |
                                         (selected ? ImGuiTreeNodeFlags_Selected : 0);
        const bool open = ImGui::TreeNodeEx("##directory", flags,
                                            "%s", renaming ? "" : child.name.c_str());
        if (!renaming && ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            st.search.ensureResultVisibleFrames = 0;
            if (expanded) st.search.expandedDirectories.erase(child.path);
            else st.search.expandedDirectories.insert(child.path);
            st.search.selDirectory = child.path;
            st.search.selectedDirectoryAbs = child.absoluteDirectory;
            st.search.selResult = -1;
            st.search.scrollDirectoryTarget.clear();
            st.search.keyboardSelectionAnchor = -1;
            st.search.listFocusTarget = 1;
        }
        recordUiControl(st, "result-dir:" + child.path);
        const ImVec2 dirMin = ImGui::GetItemRectMin();
        const ImVec2 dirMax = ImGui::GetItemRectMax();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            st.search.selDirectory = child.path; st.search.selectedDirectoryAbs = child.absoluteDirectory;
            st.search.selResult = st.search.keyboardSelectionAnchor = -1;
            st.search.listFocusTarget = st.panels.focusPanel = 1;
        }
        if (ImGui::BeginPopupContextItem("##directory-ctx")) {
            if (ImGui::MenuItem("打开所在目录", nullptr, false, !child.absoluteDirectory.empty())) {
                const bool opened = openDirNative(child.absoluteDirectory);
                st.logging.status = (opened ? "已打开目录：" : "打开目录失败：") + child.absoluteDirectory;
                logLine(st, st.logging.status);
            }
            recordUiControl(st, "result-menu-open-directory");
            drawListFileMenu(st, child.absoluteDirectory, true, true);
            ImGui::EndPopup();
        }
        nodePrefabRowDropTarget(app, st, child.absoluteDirectory, child.path);
        if (st.search.scrollDirectoryTarget == child.path) {
            ImGui::SetScrollHereY(0.5f);
            st.search.scrollDirectoryTarget.clear();
        }
        if (child.path == reveal.folder) {
            reveal.folderSeen = true;
            reveal.folderY = dirMin.y;
        }
        const float labelX = dirMin.x + ImGui::GetTreeNodeToLabelSpacing();
        st.automation.testControls["result-dir-text:" + child.path] = ImVec4(labelX, dirMin.y,
            std::min(dirMax.x, labelX + ImGui::CalcTextSize(child.name.c_str()).x), dirMax.y);
        drawListFileRename(st, child.absoluteDirectory, ImVec2(labelX, dirMin.y), dirMax.x - labelX);
        if (open) {
            drawDirectoryResultNode(app, st, child, rowTip, rowTipY, showRowTip, reveal);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    for (int index : node.files) drawDirectoryResultLeaf(app, st, index, rowTip, rowTipY, showRowTip, reveal);
}

static void drawDirectoryResults(Application& app, WorkspaceState& st, float resultsH, std::string& rowTip, float& rowTipY,
                             bool& showRowTip) {
    initializeDirectoryExpansion(st);
    if (st.search.directoryRevealFrames > 0 && st.search.selResult < 0)
        ImGui::SetNextWindowScroll(ImVec2(0, 0));
    else if (st.search.directoryRevealFrames == 0 && (st.search.restoreResultsScroll || st.search.scrollResultsToTop))
        ImGui::SetNextWindowScroll(ImVec2(0, st.search.scrollResultsToTop ? 0.0f : st.search.resultsScrollY));
    if (st.search.restoreResultsContent)
        ImGui::SetNextWindowContentSize(ImVec2(0, st.search.resultsContentHeight));
    if (!ImGui::BeginChild("##results-tree", ImVec2(0, resultsH), ImGuiChildFlags_None)) {
        ImGui::EndChild();
        recordUiControl(st, "results-tree");
        return;
    }
    if (ImGui::IsWindowFocused()) { st.search.resultListFocused = true; st.search.listFocusTarget = 1; st.panels.focusPanel = 1; }
    const auto& viewport = ImGui::GetCurrentWindow()->InnerClipRect;
    st.automation.testControls["results-viewport"] = ImVec4(viewport.Min.x, viewport.Min.y, viewport.Max.x, viewport.Max.y);
    DirectoryRevealTarget reveal;
    const int revealIndex = [&] {
        if (!st.search.prefabRevealScrollPath.empty())
            for (int i = 0; i < static_cast<int>(st.search.results.size()); ++i)
                if (workspacePathKey(st.search.results[i].path) == st.search.prefabRevealScrollPath) return i;
        return st.search.selResult;
    }();
    if (revealIndex >= 0 && revealIndex < static_cast<int>(st.search.results.size())) {
        const std::string rel = resultRelativePath(st.search.results[revealIndex]);
        const size_t slash = rel.rfind('/');
        if (slash != std::string::npos) reveal.folder = rel.substr(0, slash);
    }
    const DirectoryResultNode root = buildDirectoryResultTree(st);
    drawDirectoryResultNode(app, st, root, rowTip, rowTipY, showRowTip, reveal);
    if (ImGui::BeginPopupContextWindow("##directory-empty-ctx", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
        if (ImGui::MenuItem("新建文件夹", nullptr, false, !st.hdProject)) requestListFileAction(st, "create", st.prefabRoot);
        recordUiControl(st, "result-menu-new-folder");
        ImGui::EndPopup();
    }
    auto* window = ImGui::GetCurrentWindow();
    if (!st.search.nodeDropRowHovered)
        nodePrefabDropTarget(app, st, window->InnerRect, ImGui::GetID("##node-prefab-root-drop"), st.prefabRoot);
    if (!st.search.nodeDropHoverSeen) st.search.nodeDropHoverId = 0;
    const auto* payload = ImGui::GetDragDropPayload();
    if (payload && payload->IsDataType(kNodeDragType) && ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
        const float edge = 24 * app.theme.scale;
        const float y = ImGui::GetIO().MousePos.y;
        const float direction = y < window->InnerRect.Min.y + edge ? -1.0f :
                                y > window->InnerRect.Max.y - edge ? 1.0f : 0.0f;
        if (direction) ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + direction * 360 * app.theme.scale *
            ImGui::GetIO().DeltaTime, 0.0f, ImGui::GetScrollMaxY()));
    }
    if (st.search.directoryRevealFrames > 0) {
        if (reveal.fileSeen) {
            const ImGuiWindow* window = ImGui::GetCurrentWindow();
            const float visibleHeight = window->InnerRect.GetHeight() - window->WindowPadding.y * 2;
            if (reveal.folderSeen && reveal.fileBottom - reveal.folderY <= visibleHeight)
                ImGui::SetScrollFromPosY(reveal.folderY - window->Pos.y - window->WindowPadding.y, 0.0f);
            else
                ImGui::SetScrollFromPosY((reveal.fileTop + reveal.fileBottom) * 0.5f - window->Pos.y, 0.5f);
        } else ImGui::SetScrollY(0);
        --st.search.directoryRevealFrames;
        if (st.search.directoryRevealFrames == 0) st.search.prefabRevealScrollPath.clear();
    }
    st.search.resultsScrollY = ImGui::GetScrollY();
    st.search.resultsContentHeight = ImGui::GetCurrentWindow()->ContentSize.y;
    st.search.restoreResultsContent = false;
    st.search.restoreResultsScroll = false;
    st.search.scrollResults = st.search.scrollResultsToTop = false;
    ImGui::EndChild();
    recordUiControl(st, "results-tree");
}

static void setDirectoryView(WorkspaceState& st, bool directory) {
    if (st.search.directoryView == directory) return;
    st.search.ensureResultVisibleFrames = 0;
    ImGui::GetCurrentContext()->TypingSelectState.Clear();
    st.search.selDirectory.clear();
    st.search.scrollDirectoryTarget.clear();
    st.search.keyboardSelectionAnchor = -1;
    st.search.directoryView = directory;
    if (directory) {
        st.search.directoryExpansionInitialized = false;
        initializeDirectoryExpansion(st);
    } else {
        st.search.directoryRevealFrames = 0;
    }
    st.search.restoreResultsScroll = true;
}

// 保证两种视图按钮、搜索输入和行末操作在最窄左栏中也能完整并排。
float minListPanelWidth(Application& app) {
    const auto& style = ImGui::GetStyle();
    const float searchButton = ImGui::CalcTextSize("搜索").x + style.FramePadding.x * 2;
    return style.WindowPadding.x * 2 + ImGui::GetFrameHeight() * 3 +
        searchButton + style.ItemSpacing.x * 4 + 80.0f * app.theme.scale;
}

// 左侧分页使用自绘分段控件：保留 InvisibleButton 的键鼠语义和控件矩形，
// 由绘制层负责圆角、选中态与悬停态，避免全局 Button 样式影响其他面板。

static bool drawLeftPanelTab(Application& app, WorkspaceState& st, const char* controlName, const char* label,
                      bool selected, float width, bool roundLeft, bool roundRight) {
    const float height = ImGui::GetFrameHeight();
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(controlName, ImVec2(width, height));
    const ImVec2 max = ImGui::GetItemRectMax();
    const bool hovered = ImGui::IsItemHovered();
    const float rounding = std::max(3.0f * app.theme.scale, std::min(7.0f * app.theme.scale, height * 0.32f));
    ImDrawFlags roundingFlags = ImDrawFlags_RoundCornersNone;
    if (roundLeft) roundingFlags |= ImDrawFlags_RoundCornersLeft;
    if (roundRight) roundingFlags |= ImDrawFlags_RoundCornersRight;
    const ImU32 fill = selected ? palette::kAccent :
        (hovered ? palette::kButtonHover : palette::kPanelBg);
    const ImU32 text = selected || hovered ? palette::kTextStrong : palette::kTextDim;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, max, fill, rounding, roundingFlags);
    const ImVec2 textSize = ImGui::CalcTextSize(label);
    draw->AddText(ImVec2(min.x + (width - textSize.x) * 0.5f,
                         min.y + (height - textSize.y) * 0.5f), text, label);
    recordUiControl(st, controlName);
    return clicked;
}

void drawListPanel(Application& app, WorkspaceState& st, float height) {
    st.search.resultListFocused = false;
    st.search.searchInputId = 0;
    // 列表后台刷新在本帧轮询后才完成；这里重新计算，保证工具栏看到的是最新结果集。
    st.search.currentPrefabResultIndex = currentPrefabResult(st);
    // 收起态不再单独画窄条：展开按钮移进预览工具条行（钉在窗口最左），左列由此可以贴到窗口左缘。
    if (st.panels.listPanelCollapsed) return;

    // 左：结果列表（目录浏览 / 关键词 / 精灵名 / 相似度 共用；列头 预制/描述）
    // 各面板都不画外框（用户要求）：区域靠底色与 6px 分隔条区分，表/树内部线条保留
    // 文件行的悬停提示：位置固定在列表右侧，顶边跟随当前悬停文件行的顶部（见 drawRowTip）。
    // 不跟随鼠标横向移动，也不会压在列表文字上。
    std::string rowTip;
    bool showRowTip = false;
    ImGui::BeginChild("##list", ImVec2(st.panels.listLayoutW, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const float frame = ImGui::GetFrameHeight();
    const float toggleX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - frame;
    const bool aiWasSelected = st.panels.aiPanelSelected;
    const float tabPadding = 7.0f * app.theme.scale;
    const float tabGap = std::max(1.0f, app.theme.scale);
    const float prefabTabWidth = ImGui::CalcTextSize("预制列表").x + tabPadding * 2.0f;
    const float aiTabWidth = ImGui::CalcTextSize("AI编辑").x + tabPadding * 2.0f;
    const ImVec2 tabGroupMin = ImGui::GetCursorScreenPos();
    const float tabGroupWidth = prefabTabWidth + tabGap + aiTabWidth;
    ImGui::GetWindowDrawList()->AddRectFilled(
        tabGroupMin,
        ImVec2(tabGroupMin.x + tabGroupWidth, tabGroupMin.y + frame),
        palette::kFieldBg,
        std::max(3.0f * app.theme.scale, std::min(7.0f * app.theme.scale, frame * 0.32f)));
    if (drawLeftPanelTab(app, st, "left-tab-prefabs", "预制列表", !st.panels.aiPanelSelected,
                         prefabTabWidth, true, false)) st.panels.aiPanelSelected = false;
    ImGui::SameLine(0.0f, tabGap);
    if (drawLeftPanelTab(app, st, "left-tab-ai", "AI编辑", st.panels.aiPanelSelected,
                         aiTabWidth, false, true)) st.panels.aiPanelSelected = true;
    ImGui::SameLine(toggleX);
    const bool collapse = ImGui::ArrowButton("##toggle-listpanel", ImGuiDir_Left);
    recordUiControl(st, "list-panel-toggle");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("收起左侧面板");
    if (aiWasSelected != st.panels.aiPanelSelected) { st.search.restoreResultsScroll = st.search.restoreDynamicScroll = true; saveGuiState(app, st); }
    ImGui::Separator();
    if (st.panels.aiPanelSelected) {
        drawAiPanel(app, st);
        ImGui::EndChild(); recordUiControl(st, "list-panel");
        drawPanelSplitter(app, st, WidthPanel::List, height);
        recordUiControl(st, "list-splitter");
        if (collapse) setListPanelVisible(app, st, false);
        return;
    }
    const bool listFocused = ImGui::IsWindowFocused();
    if (listFocused) { st.search.resultListFocused = true; st.panels.focusPanel = 1; }
    if (listFocused && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) st.search.listFocusTarget = 1;
    if (drawListViewButton(app, st, "##list-view-flat", "list-view-flat", !st.search.directoryView, false,
                           "平铺显示全部预制")) {
        st.search.listFocusTarget = 1;
        setDirectoryView(st, false);
    }
    ImGui::SameLine();
    if (drawListViewButton(app, st, "##list-view-directory", "list-view-directory", st.search.directoryView, true,
                           "按目录结构显示预制")) {
        st.search.listFocusTarget = 1;
        setDirectoryView(st, true);
    }
    ImGui::SameLine();
    drawSearchBar(app, st);   // 结果表单独滚动，搜索栏留在列表顶部；其高度已从剩余空间中扣除。
    float rowTipY = ImGui::GetCursorScreenPos().y;
    // 动态 Widget 面板只在有控件时显示（同原版 pack/pack_forget），预留其高度给结果表
    const float dynPanelH = st.search.dynRows.empty() ? 0.0f : kDynPanelBaseH * app.theme.scale;
    const float resultsH =
        std::max(kResultsMinBaseH * app.theme.scale, ImGui::GetContentRegionAvail().y - dynPanelH);
    // Expire even if the row is collapsed, offscreen, or no longer in the results.
    auto& flash = st.search.prefabDropFlash;
    if (!flash.path.empty() && ((flash.started >= 0 && ImGui::GetTime() - flash.started >= kPrefabDropFlashDuration) ||
        std::none_of(st.search.results.begin(), st.search.results.end(), [&](const ResultRow& row) {
            return row.path == flash.rowPath;
        }))) flash = {};
    if (st.search.directoryView) {
        drawDirectoryResults(app, st, resultsH, rowTip, rowTipY, showRowTip);
    } else {
        // 只画内部线（BordersInner）：保留表头下划线与行/列分隔线，不画表格自带的那圈外框
        // 表格的滚动子窗口在隐藏后重新出现时显式恢复；搜索回顶部优先于旧位置。
        if (st.search.restoreResultsScroll || st.search.scrollResultsToTop)
            ImGui::SetNextWindowScroll(ImVec2(0, st.search.scrollResultsToTop ? 0.0f : st.search.resultsScrollY));
        if (st.search.restoreResultsContent)
            ImGui::SetNextWindowContentSize(ImVec2(0, st.search.resultsContentHeight));
        if (ImGui::BeginTable("##results", 2,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInner |
                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                          ImVec2(0, resultsH))) {
        if (ImGui::IsWindowFocused()) { st.search.resultListFocused = true; st.search.listFocusTarget = 1; st.panels.focusPanel = 1; }
        st.search.restoreResultsScroll = false;
        ImGui::TableSetupScrollFreeze(0, 1);
        // 两列都按比例伸缩：固定宽会在左栏偏窄时把「描述」挤到 0 宽而完全看不到文本
        ImGui::TableSetupColumn("预制", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("描述", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        recordUiControl(st, "results-header");
        for (int i = 0; i < static_cast<int>(st.search.results.size()); i++) {
            const ResultRow& r = st.search.results[i];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(r.path.c_str());
            const bool sel = (i == st.search.selResult);
            // 透明行选择器（跨列）：整行可点选；文本另在各自列内绘制，避免长路径串到描述列
            if (ImGui::Selectable("##row", sel,
                                  ImGuiSelectableFlags_SpanAllColumns |
                                      ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0, 0))) {
                st.search.listFocusTarget = 1;
                if (ImGui::GetIO().KeyCtrl) requestWorkspace(app, "new", st.workspaceId, r.path);
                else if (st.search.fileAction.kind != "rename") { st.search.selDirectory.clear(); st.search.selectedDirectoryAbs.clear(); st.canvas.fitPending = true; selectResult(app, st, i); }
            }
            recordUiControl(st, "result:" + r.fileName);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                st.search.selResult = i; st.search.selDirectory.clear(); st.search.selectedDirectoryAbs.clear();
                st.search.listFocusTarget = st.panels.focusPanel = 1;
            }
            if (i == st.search.currentPrefabResultIndex && ImGui::IsItemVisible())
                st.search.currentPrefabVisible = true;
            ensureResultRowVisible(st, i);
            drawPrefabDropFlash(st, r);
            if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Middle))
                requestWorkspace(app, "new", st.workspaceId, r.path);
            // 右键菜单始终使用点击行的预制路径。
            if (ImGui::BeginPopupContextItem("##row_ctx")) {
                if (ImGui::MenuItem("在新分页打开")) requestWorkspace(app, "new", st.workspaceId, r.path);
                if (ImGui::MenuItem("复制文件名")) {
                    ImGui::SetClipboardText(r.fileName.c_str());
                    st.logging.status = "已复制文件名";
                    logLine(st, st.logging.status + ": " + r.fileName);
                }
                if (ImGui::MenuItem("复制绝对路径")) {
                    ImGui::SetClipboardText(r.path.c_str());
                    st.logging.status = "已复制绝对路径";
                    logLine(st, st.logging.status + ": " + r.path);
                }
                if (ImGui::MenuItem("打开预制所在目录")) openPrefabDirectory(st, u8path(r.path));
                recordUiControl(st, "result-menu-open-directory");
                drawListFileMenu(st, r.path, false, true);
                ImGui::EndPopup();
            }
            // 悬停提示：完整相对路径 + 换行 + 描述（列表里只显示文件名，目录名靠这里看）。
            // 这里只收集文本和当前文件行顶部 Y，提示框横向落点固定在列表右侧（见 drawRowTip）。
            if (ImGui::IsItemHovered() && !(st.search.fileAction.kind == "rename" && st.search.fileAction.path == r.path)) {
                std::string tip = r.relPath;
                if (!r.desc.empty()) {
                    if (!tip.empty()) tip += "\n";
                    tip += r.desc;
                }
                if (!tip.empty()) {
                    rowTip = std::move(tip);
                    rowTipY = ImGui::GetItemRectMin().y;
                    showRowTip = true;
                }
            }
            // 搜索/相似搜索刚填完列表时先回到顶部（选中第一条时 SetScrollHereY 也会贴顶，
            // 这里显式兜住「结果为空」与列表停在旧滚动位置两种情况）
            if (st.search.scrollResultsToTop && i == 0) ImGui::SetScrollY(0.0f);
            if (st.search.scrollResults && st.search.ensureResultVisibleFrames <= 0 && i == st.search.selResult)
                ImGui::SetScrollHereY(0.5f);
            // 文本在各自列内绘制（受列宽裁剪），避免长路径串到描述列。
            // 先切到列 1、再切回列 0：TableSetColumnIndex 仅在列号变化时才把光标重设回行首
            // （imgui_tables.cpp 的 CurrentColumn != column_n 分支），否则路径会掉到下一行。
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(r.desc.c_str());
            ImGui::TableSetColumnIndex(0);
            if (st.search.fileAction.kind == "rename" && st.search.fileAction.path == r.path) {
                const auto position = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeight()));
                drawListFileRename(st, r.path, position, ImGui::GetContentRegionAvail().x);
            } else ImGui::TextUnformatted(r.fileName.c_str());
            ImGui::PopID();
        }
        st.search.resultsScrollY = ImGui::GetScrollY();
        st.search.resultsContentHeight = ImGui::GetCurrentWindow()->ContentSize.y;
        st.search.restoreResultsContent = false;
        st.search.scrollResults = st.search.scrollResultsToTop = false;
        ImGui::EndTable();
        recordUiControl(st, "results-table");
        }
    }

    // 动态 Widget 列表（对应 gui.py 左栏结果列表下方的 _dynamic_widget_tree）
    if (!st.search.dynRows.empty()) {
        ImGui::Separator();
        ImGui::TextColored(ImColor(palette::kTextDim), "%s", st.search.dynTitle.c_str());
        if (st.search.restoreDynamicScroll)
            ImGui::SetNextWindowScroll(ImVec2(0, st.search.dynamicScrollY));
        if (ImGui::BeginTable("##dyn", 2,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInner |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                              ImVec2(0, 0))) {
            st.search.restoreDynamicScroll = false;
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("动态 Widget", ImGuiTableColumnFlags_WidthFixed, 190.0f);
            ImGui::TableSetupColumn("宿主", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            for (int i = 0; i < static_cast<int>(st.search.dynRows.size()); i++) {
                const DynamicRow& r = st.search.dynRows[i];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(i);
                const bool sel = (i == st.search.selDyn);
                if (ImGui::Selectable(r.text.c_str(), sel,
                                      ImGuiSelectableFlags_SpanAllColumns |
                                          ImGuiSelectableFlags_AllowOverlap,
                                      ImVec2(0, 0))) {
                    st.search.listFocusTarget = 2;
                    selectDynamicRow(st, i);
                }
                recordUiControl(st, "dynamic:" + std::to_string(i));
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    st.search.listFocusTarget = 2;
                    st.search.dynCtxRequest = i;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", r.id.c_str());
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(r.host.c_str());
                ImGui::PopID();
            }
            st.search.dynamicScrollY = ImGui::GetScrollY();
            ImGui::EndTable();
            recordUiControl(st, "dynamic-table");
        }
        dynamicContextMenu(app, st);   // 动态 Widget 右键菜单
    }
    ImGui::EndChild();
    recordUiControl(st, "list-panel");
    // 列表列｜画布列之间的分隔条：它的左缘就是列表的视觉右边界。子窗口自身的 item 矩形不含
    // 右侧滚动条，右缘会少算一截（实测少 13px，提示框会缩在列表里），所以用分隔条来定位。
    drawPanelSplitter(app, st, WidthPanel::List, height);
    recordUiControl(st, "list-splitter");
    const float listRightX = ImGui::GetItemRectMin().x;
    // 提示框在列表外绘制：工具提示窗口不受子窗口裁剪，位置也不会被表/子窗口改写。
    // 起点取列表右侧、当前悬停文件行顶部（内容向列表右侧展开）。
    if (showRowTip) drawRowTip(app, ImVec2(listRightX, rowTipY), rowTip);

    // 完成本帧列表和分隔条绘制，下帧再切换布局，避免点击穿透。
    if (collapse) setListPanelVisible(app, st, false);
}
}
