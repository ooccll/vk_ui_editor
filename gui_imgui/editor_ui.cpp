#include "editor_ai_panel.h"
#include "editor_context.h"
#include "editor_ui.h"
#include "editor_canvas.h"
#include "editor_menu.h"
#include "editor_log_panel.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_log.h"
#include "editor_reference.h"
#include "editor_index_jobs.h"
#include "editor_export.h"
#include "editor_persistence.h"
#include "editor_edit_actions.h"
#include "editor_list_panel.h"
#include "editor_search.h"
#include "editor_tree_panel.h"
#include "editor_shortcuts.h"
#include "editor_test_driver.h"
#include "editor_layout.h"

namespace editor {

static atlas::Texture uploadAtlasTexture(Application& app, const pr::Image& image) {
    if (image.empty() || !app.platform.device) return nullptr;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(image.width); td.Height = static_cast<UINT>(image.height);
    td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = image.pixels.data(); data.SysMemPitch = image.width * 4;
    ID3D11Texture2D* texture = nullptr; ID3D11ShaderResourceView* view = nullptr;
    if (FAILED(app.platform.device->CreateTexture2D(&td, &data, &texture))) return nullptr;
    const HRESULT result = app.platform.device->CreateShaderResourceView(texture, nullptr, &view);
    texture->Release(); return SUCCEEDED(result) ? reinterpret_cast<atlas::Texture>(view) : nullptr;
}
static void releaseAtlasTexture(atlas::Texture texture) {
    if (texture) reinterpret_cast<ID3D11ShaderResourceView*>(texture)->Release();
}
namespace {
void prepareUiFrame(Application& app, WorkspaceState& st, bool& wantQuit) {
    processDocumentAction(app, st, wantQuit);
    processReferenceDrops(app, st);
    if (st.panels.renameNodeId >= 0 && !nodeRenameTargetValid(st)) cancelNodeRename(st);
    st.panels.treeFocused = false;
    st.panels.canvasFocused = st.panels.inspectorFocused = false;
    // 输入控件绘制前记录，避免本帧提交/失焦后同一个按键又触发导航。
    const auto& inputContext = *ImGui::GetCurrentContext();
    st.panels.navigationTextInputBlocked = aiHistoryTextFocused(app, st) || ImGui::GetIO().WantTextInput ||
        (inputContext.ActiveId != 0 && inputContext.InputTextState.ID == inputContext.ActiveId);
    st.panels.treeVisiblePaths.clear();
    cancelInvalidNodeDrag(st);
    st.search.nodeDropDirectory.clear();
    st.search.currentPrefabVisible = st.panels.listPanelCollapsed &&
        !st.search.currentPrefabVisiblePathWhileCollapsed.empty() &&
        workspacePathKey(st.currentAbs) == st.search.currentPrefabVisiblePathWhileCollapsed;
    if (!st.search.nodeDropHoverSeen) st.search.nodeDropHoverId = 0;
    st.search.nodeDropRowHovered = st.search.nodeDropHoverSeen = false;
    st.editing.deferOpen = true;
    st.automation.testControls.clear();
    st.selection.treeHoverPath.clear();   // 每帧重建；节点树稍后悬停时再填
    st.panels.inspectorConflictClick = st.panels.inspectorUi.conflictAt(ImGui::GetIO().MousePos);
    st.panels.inspectorUi.controlRects.clear();
    // DPI 变化（拖到另一块屏）时，面板宽度按比例跟随，保持视觉比例不突变
    if (st.panels.appliedUiScale <= 0.0f) {
        st.panels.appliedUiScale = app.theme.scale;
    } else if (app.theme.scale != st.panels.appliedUiScale) {
        const float k = app.theme.scale / st.panels.appliedUiScale;
        st.panels.leftW = std::max(160.0f * app.theme.scale, st.panels.leftW * k);
        st.panels.rightW = std::max(160.0f * app.theme.scale, st.panels.rightW * k);
        st.panels.appliedUiScale = app.theme.scale;
    }
    st.panels.leftW = std::max(st.panels.leftW, minListPanelWidth(app));
}

void beginMainWindow() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("##main", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_MenuBar);
}

struct UiLayout {
    float colH;
    bool leftCollapsed;
    bool flushX;
    ImVec2 full;
    float leftColW, colLeft, colRight;
    bool rightCollapsed;
};

UiLayout beginWorkspaceColumns(Application& app, WorkspaceState& st) {
    // 菜单栏下左右分屏：左列 =「搜索/索引 + 目录列表 + 预览图 + 日志」一个整体块，
    // 右列展开时为节点树和可选的并排属性栏；收起的一侧不再留窄条（展开按钮移进预览工具条行），
    // 左列于是在该侧一直铺到窗口边缘。
    const ImVec2 full = ImGui::GetContentRegionAvail();
    const float colH = full.y;
    const auto& style = ImGui::GetStyle();
    const bool leftCollapsed = st.panels.listPanelCollapsed;
    const bool rightCollapsed = st.panels.nodePanelCollapsed;
    const float padX = style.WindowPadding.x;
    // 窗口局部坐标下左列的水平范围：左收起时从窗口最左起（SetCursorPosX(0)），
    // 右收起时一直铺到窗口右边；否则按旧口径给右侧面板留位。
    const float colLeft = leftCollapsed ? 0.0f : padX;
    const float splitSpace = 6.0f + style.ItemSpacing.x * 2.0f;
    const float leftMinimum = (leftCollapsed ? 0.0f : st.panels.leftW + splitSpace + 2 * padX) + 260.0f * app.theme.scale;
    const float rightBudget = std::max(2.0f, full.x - std::min(leftMinimum, full.x * 0.55f) -
        splitSpace * (st.panels.inspectorDocked ? 2 : 1));
    st.panels.rightPanelBudget = rightBudget;
    st.panels.nodeLayoutW = rightCollapsed ? 0.0f : std::min(st.panels.rightW, rightBudget);
    st.panels.inspectorLayoutW = 0.0f;
    if (!rightCollapsed && st.panels.inspectorDocked) {
        const float inspectorMin = std::min(240.0f * app.theme.scale, rightBudget * 0.55f);
        st.panels.nodeLayoutW = std::min(st.panels.rightW, rightBudget - inspectorMin);
        st.panels.inspectorLayoutW = std::min(st.panels.inspectorWidthBase * app.theme.scale, rightBudget - st.panels.nodeLayoutW);
    }
    const float colRight = rightCollapsed
        ? full.x + padX * 2.0f
        : padX + full.x - st.panels.nodeLayoutW - splitSpace -
            (st.panels.inspectorDocked ? st.panels.inspectorLayoutW + splitSpace : 0.0f);
    const float leftColW = std::max(1.0f, colRight - colLeft);
    // 任一侧收起时，容器左右内边距清零，工具条与预览区才能真正贴到窗口边缘（纵向内边距保持不变）。
    const bool flushX = leftCollapsed || rightCollapsed;
    if (leftCollapsed) ImGui::SetCursorPosX(colLeft);
    if (leftCollapsed) ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, style.WindowPadding.y));
    ImGui::BeginChild("##leftcol", ImVec2(leftColW, colH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    return {colH, leftCollapsed, flushX, full, leftColW, colLeft, colRight, rightCollapsed};
}

void reportWorkspaceLayout(Application& app, const WorkspaceState& st, const UiLayout& layout) {
    const auto& [colH, leftCollapsed, flushX, full, leftColW, colLeft, colRight, rightCollapsed] = layout;
    if (std::getenv("LAYOUT_PROBE") != nullptr) {
        std::fprintf(stderr,
                     "[layout] 窗口内容宽=%.0f 左列=%.0f 左缘=%.0f 右缘=%.0f 节点树=%.0f  (uiScale=%.2f)\n",
                     full.x, leftColW, colLeft, colRight,
                     rightCollapsed ? 0.0f : st.panels.rightW, app.theme.scale);
    }
}

void pollUiTasks(Application& app, WorkspaceState& st) {
    pollRebuild(app, st);
    {
        // 后台字体名预热完成情况（线程只累加计数，日志由界面线程写）
        const int warmedFonts = (*app.jobs.fontWarmQueried).exchange(0);
        if (warmedFonts > 0) {
            logLine(st, "后台预热字体显示名：" + std::to_string(warmedFonts) + " 个（后续打开不再等待查询）");
        }
    }
    pollSliceExport(app, st);
}

void applyUiActions(Application& app, WorkspaceState& st) {
    unsavedDocumentPopup(app, st);
    drawNodePastePopup(app, st);
    handleListTyping(st);
    handleShortcuts(app, st);   // 焦点面板与当前帧编辑已更新，菜单和快捷键共用历史入口。
    if (st.panels.inspectorOpenRequested) {
        st.panels.inspectorOpenRequested = false;
        // 替换树窗口时把它的键盘焦点交给属性页；从画布打开则保留画布焦点。
        if (!st.panels.inspectorDocked && st.panels.treeFocused) st.panels.focusInspectorPending = true;
        setNodePanelVisible(app, st, true);
        setInspectorVisible(app, st, true);
    }
    if (st.editing.saveRequested) { st.editing.saveRequested = false; saveEditedPrefab(app, st); }
    if (st.editing.ccreatorRequested) { st.editing.ccreatorRequested = false; saveAndGenerateCcreator(app, st); }
    if (st.editing.nodeMoveRequest.source.token) performNodeMove(app, st);
    if (st.editing.nodeSaveSource.token) performNodeSaveDrop(app, st);
    if (st.editing.historyRequested) {
        const bool redo = st.editing.historyRequested > 0; st.editing.historyRequested = 0;
        performHistoryAction(app, st, redo);
    }
    drawSaveErrorPopup(app, st);
}

} // namespace

void drawUi(Application& app, WorkspaceState& st, bool& wantQuit) {
    if (workspaceLoading(st)) {
        processDocumentAction(app, st, wantQuit);
        st.automation.testControls.clear();
        beginMainWindow();
        ImGui::BeginDisabled(); drawMainMenu(app, st); ImGui::EndDisabled();
        drawWorkspaceTabs(app, st);
        ImGui::PushID(static_cast<int>(st.workspaceId));
        drawWorkspaceLoading(app, st);
        unsavedDocumentPopup(app, st);
        drawSaveErrorPopup(app, st);
        ImGui::PopID(); drawAiAttachmentPreview(app, st); ImGui::End();
        return;
    }
    CanvasOverlayState overlay;
    TreeHover treeHover;
    prepareUiFrame(app, st, wantQuit);
    beginMainWindow();
    drawMainMenu(app, st);
    drawWorkspaceTabs(app, st);
    ImGui::PushID(static_cast<int>(st.workspaceId));
    const auto layout = beginWorkspaceColumns(app, st);
    pollUiTasks(app, st);
    auto footer = calculateLogPanelLayout(app, st, layout.leftCollapsed);
    reportWorkspaceLayout(app, st, layout);
    drawListPanel(app, st, footer.availH);
    drawCanvasPanel(app, st, footer.availH, layout.flushX, overlay);
    drawLogPanel(app, st, footer);
    ImGui::EndChild(); // ##leftcol
    if (layout.leftCollapsed) ImGui::PopStyleVar();
    drawNodePanel(app, st, layout.colH, treeHover);
    st.selection.treeHoverPath = treeHover.path;
    drawCanvasTreeHover(app, st, treeHover, overlay);
    applyUiActions(app, st);
    ImGui::PopID();
    atlas::draw(app.platform.window, app.theme.scale, [&](const char* name) { recordUiControl(st, name); },
        [&](const std::string& line) { logLine(st, line); }, [&] { saveGuiState(app, st); },
        [&] { invalidateResourcePreviews(app, st); },
        [&](const pr::Image& image) { return uploadAtlasTexture(app, image); },
        releaseAtlasTexture);
    drawAiAttachmentPreview(app, st);
    ImGui::End();
}

}
