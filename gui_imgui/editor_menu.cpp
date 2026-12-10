#include "editor_context.h"
#include "editor_menu.h"
#include "editor_canvas_gizmo.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_export.h"
#include "editor_persistence.h"
#include "editor_ai_controller.h"
#include "editor_layout.h"
#include "editor_test_driver.h"
#include "editor_update.h"
#include "app_version.h"
#include "editor_localization.h"
#include "editor_resource_audit.h"

namespace editor {

static void drawDxScanFilter(Application& app, WorkspaceState& st, bool requested) {
    constexpr char title[] = "DX 资源扫描过滤";
    auto& panel = app.resourceScan;
    if (requested) {
        const auto context = documentContextPath(st);
        panel.paths = pr::detectProjectPaths(context.empty() ? st.prefabRoot : context);
        panel.status = pr::dxResourceScanStatus(panel.paths);
        panel.message.clear();
        ImGui::OpenPopup(title);
    }
    ImGui::SetNextWindowSize(ImVec2(550 * app.theme.scale, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    const bool titleClose = ui::modalCloseButton();
    recordUiControl(st, "dx-scan-filter-title-close");
    if (titleClose) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    if (!panel.paths.projectRoot.empty()) ImGui::TextWrapped("%s", panel.paths.projectRoot.c_str());
    ImGui::TextUnformatted(panel.status.active ? "本次启动已应用扫描过滤" : "本次启动使用完整扫描");
    bool enabled = panel.status.configured;
    ImGui::BeginDisabled(!panel.paths.isHd);
    if (ImGui::Checkbox("使用 Cocos 资源忽略规则（下次启动生效）", &enabled)) {
        if (pr::setDxResourceScanPreference(panel.paths, enabled, panel.message)) {
            panel.status = pr::dxResourceScanStatus(panel.paths);
            panel.message = "设置已保存";
        }
    }
    recordUiControl(st, "dx-scan-filter-enabled");
    ImGui::EndDisabled();
    if (!panel.status.error.empty()) ImGui::TextWrapped("%s", panel.status.error.c_str());
    if (!panel.message.empty()) ImGui::TextWrapped("%s", panel.message.c_str());
    std::error_code error;
    const ui::DialogButton buttons[] = {
        {"打开规则文件", "dx-scan-filter-open-rules", nullptr, fs::is_regular_file(panel.status.ruleFile, error)},
        {"关闭", "dx-scan-filter-close"},
    };
    const int clicked = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons,
        {-1, ui::DialogEnterPolicy::Disabled, -1});
    if (clicked == 0) {
        const auto result = ShellExecuteW(app.platform.window, L"open", panel.status.ruleFile.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(result) <= 32) panel.message = "无法打开规则文件：" + panel.status.ruleFile.u8string();
    }
    if (clicked == 1) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

static void drawUpdateHistoryPopup(Application& app, WorkspaceState& st, bool requested) {
    const char* title = "更新历史###update-history-dialog";
    auto& updater = app.updater;
    if (requested) {
        ImGui::OpenPopup(title);
        if (!updater.latest) updater.check(true);
    }
    const auto display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize(ImVec2(std::min(640.0f * app.theme.scale, display.x - 40.0f),
                                  std::min(500.0f * app.theme.scale, display.y - 40.0f)));
    ui::centerNextModal(title);
    bool open = true;
    if (!ImGui::BeginPopupModal(title, &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize)) return;
    ui::updateModalCenterState(title);
    const bool appearing = ImGui::IsWindowAppearing();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("当前版本：%s", VK_EDITOR_VERSION);
    ImGui::SameLine();
    ImGui::BeginDisabled(!updater.enabled || updater.busy || updater.installPending);
    if (ImGui::Button("刷新###history-refresh")) updater.check(true);
    recordUiControl(st, "history-refresh");
    ImGui::EndDisabled();
    ImGui::Separator();
    const float footerHeight = ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("history-scroll", ImVec2(0, -footerHeight));
    if (appearing) ImGui::SetScrollY(0);
    ImGui::PushTextWrapPos(0);
    if (updater.busy && !updater.downloading) {
        ImGui::TextUnformatted("正在加载更新历史…");
        recordUiControl(st, "history-loading");
    } else if (!updater.lastCheckSucceeded && !updater.status.empty() && !updater.downloading && !updater.installPending) {
        ImGui::TextUnformatted(updater.status.c_str());
        if (updater.latest) ImGui::TextUnformatted("以下为上次成功获取的更新记录。");
        recordUiControl(st, "history-status");
    }
    if (updater.latest) {
        const auto notes = updater.latest->allNotes();
        ImGui::TextUnformatted(notes.c_str());
        recordUiControl(st, "history-content");
    } else if (!updater.busy) {
        ImGui::TextUnformatted(updater.enabled ? "暂无更新记录，请点击“刷新”重试。" : "此构建未启用在线更新，请使用发布版查看更新历史。");
        recordUiControl(st, "history-empty");
    }
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    recordUiControl(st, "history-scroll");
    const ui::DialogButton buttons[] = {{"关闭", "history-close", ui::kPrimaryButton}};
    if (ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons,
                          {0, ui::DialogEnterPolicy::RespectInput, 0}) == 0) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

static void drawAboutPopup(Application& app, WorkspaceState& st, bool requested) {
    const char* title = "关于###about-dialog";
    if (requested) {
        app.aboutUpdateChecked = false;
        ImGui::OpenPopup(title);
    }
    ImGui::SetNextWindowSize(ImVec2(360.0f * app.theme.scale, 0.0f), ImGuiCond_Appearing);
    ui::centerNextModal(title);
    bool open = true;
    if (!ImGui::BeginPopupModal(title, &open,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ui::updateModalCenterState(title);
    ImGui::TextUnformatted("反馈问题可找张育铭");
    recordUiControl(st, "about-feedback");
    ImGui::AlignTextToFramePadding();
    ImGui::Text("当前版本：%s", VK_EDITOR_VERSION);
    recordUiControl(st, "about-version");
    ImGui::SameLine();
    const float actionWidth = ImGui::CalcTextSize("检查更新").x + ImGui::GetStyle().FramePadding.x * 2;
    bool updateStarted = false;
    ImGui::BeginDisabled(!app.updater.enabled || app.updater.busy || app.updater.installPending);
    if (ImGui::Button("检查更新###about-update-action", ImVec2(actionWidth, 0))) {
        app.aboutUpdateChecked = true;
        app.updater.check(true);
    }
    recordUiControl(st, "about-check-update");
    ImGui::EndDisabled();
    ImGui::SameLine();
    const bool historyRequested = ImGui::Button("更新历史###about-history");
    recordUiControl(st, "about-history");
    ImGui::Text("窗口进程 ID：%lu", static_cast<unsigned long>(GetCurrentProcessId()));
    recordUiControl(st, "about-window-pid");
    ImGui::Spacing();
    ImGui::Separator();
    recordUiControl(st, "about-separator");
    bool closeClicked = false;
    const bool offerUpdate = app.aboutUpdateChecked && app.updater.lastCheckSucceeded && app.updater.available.has_value();
    const float closeWidth = ui::dialogButtonTextWidth("关闭") + ImGui::GetStyle().FramePadding.x * 2;
    const float buttonsWidth = offerUpdate ? closeWidth * 2 + ImGui::GetStyle().ItemSpacing.x : closeWidth;
    const float footerWidth = std::max(1.0f, 360.0f * app.theme.scale - ImGui::GetStyle().WindowPadding.x * 2);
    if (ImGui::BeginTable("##about-footer", 2, ImGuiTableFlags_SizingStretchProp |
                          ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_NoPadOuterX, ImVec2(footerWidth, 0))) {
        ImGui::TableSetupColumn("status", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("actions", ImGuiTableColumnFlags_WidthFixed, buttonsWidth);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        if (app.aboutUpdateChecked && !app.updater.status.empty()) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextWrapped("%s", app.updater.status.c_str());
            recordUiControl(st, "about-status");
        }
        ImGui::TableSetColumnIndex(1);
        const ui::DialogButton buttons[] = {
            {"更新", "about-install-update", ui::kPrimaryButton,
             app.updater.enabled && !app.updater.busy && !app.updater.installPending, closeWidth},
            {"关闭", "about-close", ui::kPrimaryButton, true, closeWidth}};
        const int clicked = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); },
                                             buttons + (offerUpdate ? 0 : 1), offerUpdate ? 2 : 1,
                                             {0, ui::DialogEnterPolicy::RespectInput, offerUpdate ? 1 : 0});
        if (offerUpdate && clicked == 0) {
            app.updater.download();
            updateStarted = app.updater.downloading;
        }
        closeClicked = clicked == (offerUpdate ? 1 : 0);
        ImGui::SetItemDefaultFocus();
        ImGui::EndTable();
        recordUiControl(st, "about-footer");
    }
    if (updateStarted || closeClicked) ImGui::CloseCurrentPopup();
    else drawUpdateHistoryPopup(app, st, historyRequested);
    ImGui::EndPopup();
}

static void drawDirectoryOpenError(Application& app, WorkspaceState& st) {
    auto& error = app.session.directoryOpenError;
    if (error.empty()) return;
    if (!ImGui::IsPopupOpen("无法打开目录")) ImGui::OpenPopup("无法打开目录");
    ImGui::SetNextWindowSize(ImVec2(500.0f * app.theme.scale, 0.0f), ImGuiCond_Appearing);
    ui::centerNextModal("无法打开目录");
    if (!ImGui::BeginPopupModal("无法打开目录", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ui::updateModalCenterState("无法打开目录");
    const bool titleClose = st.hdProject && ui::modalCloseButton();
    if (st.hdProject) recordUiControl(st, "directory-open-error-title-close");
    ImGui::TextWrapped("%s", error.c_str());
    ImGui::Separator();
    const ui::DialogButton buttons[] = {{"确定", "directory-open-error-ok", ui::kPrimaryButton}};
    const int clicked = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons,
        {0, ui::DialogEnterPolicy::RespectInput, 0});
    if (titleClose || clicked == 0) {
        error.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void drawMainMenu(Application& app, WorkspaceState& st) {
    bool pickDirectoryRequested = false;
    std::string recentDirectory;
    bool openAboutRequested = false;
    bool scanFilterRequested = false;
    if (ImGui::BeginMenuBar()) {
        const bool fileMenuOpen = ImGui::BeginMenu("文件");
        recordUiControl(st, "menu-file");
        if (fileMenuOpen) {
            pickDirectoryRequested = drawOpenDirectoryMenu(app, st, recentDirectory);
            ImGui::Separator();
            if (ImGui::MenuItem("新建预制文件", "Ctrl+N")) requestWorkspace(app, "new-prefab", st.workspaceId);
            recordUiControl(st, "menu-new-prefab");
            if (ImGui::MenuItem("保存", "Ctrl+S", false, st.editDocument->hasDocument() &&
                !aiDocumentBusy(app, st) && !ccreatorExportBusy(app)))
                st.editing.saveRequested = true;
            recordUiControl(st, "menu-save-prefab");
            ImGui::Separator();
            drawRecentModifiedMenu(app, st);
            ImGui::EndMenu();
        }
        const bool operationMenuOpen = ImGui::BeginMenu("操作");
        recordUiControl(st, "menu-operation");
        if (operationMenuOpen) {
            const bool canUndo = !aiDocumentBusy(app, st) && st.editDocument->hasDocument() && (st.editDocument->canUndo() || st.panels.inspectorUi.hasDrafts());
            if (ImGui::MenuItem("撤销", "Ctrl+Z", false, canUndo)) st.editing.historyRequested = -1;
            recordUiControl(st, "menu-undo");
            if (ImGui::MenuItem("重做", "Ctrl+Y", false, !aiDocumentBusy(app, st) && st.editDocument->canRedo())) st.editing.historyRequested = 1;
            recordUiControl(st, "menu-redo");
            ImGui::EndMenu();
        }
        const bool viewMenuOpen = ImGui::BeginMenu("查看");
        recordUiControl(st, "menu-view");
        if (viewMenuOpen) {
            if (ImGui::MenuItem("移动变换工具", "W", st.canvas.moveToolEnabled, st.loading.previewPath.empty())) toggleMoveTool(app, st);
            recordUiControl(st, "menu-move-tool");
            if (ImGui::MenuItem("标尺", nullptr, &st.canvas.showRuler)) saveGuiState(app, st);
            recordUiControl(st, "menu-show-ruler");
            if (ImGui::MenuItem("辅助线", "Ctrl+H", &st.canvas.guides->visible)) saveGuiState(app, st);
            recordUiControl(st, "menu-show-guides");
            if (ImGui::MenuItem("间距", "Alt+H", &st.canvas.showSpacing)) saveGuiState(app, st);
            recordUiControl(st, "menu-show-spacing");
            ImGui::Separator();
            recordUiControl(st, "menu-panel-separator");
            if (ImGui::MenuItem("日志", nullptr, st.panels.logVisible)) setLogVisible(app, st, !st.panels.logVisible);
            recordUiControl(st, "menu-log");
            ImGui::Separator();
            drawGameFontMenu(app, st);
            ImGui::EndMenu();
        }
        const bool exportMenuOpen = ImGui::BeginMenu("导出");
        recordUiControl(st, "menu-export");
        if (exportMenuOpen) {
            if (ImGui::MenuItem("导出界面截图", nullptr, false, st.preview.hasImage)) savePng(app, st);
            recordUiControl(st, "menu-export-png");
            const auto& exportState = sliceExportState(app);
            const bool canExportSlices = st.editDocument->hasDocument() &&
                !exportState.running.load() && !exportState.done.load();
            if (ImGui::MenuItem("导出全部切图", nullptr, false, canExportSlices)) startSliceExport(app, st);
            recordUiControl(st, "menu-export-slices");
            ImGui::Separator();
            if (ImGui::MenuItem("打开输出目录")) openOutputDir();
            recordUiControl(st, "menu-output-directory");
            ImGui::EndMenu();
        }
        const bool svnMenuOpen = ImGui::BeginMenu("SVN");
        recordUiControl(st, "menu-svn");
        if (svnMenuOpen) {
            if (ImGui::MenuItem("Update", nullptr, false, canRequestDirectorySvn(app))) requestSvnUpdate(app, st);
            recordUiControl(st, "menu-svn-update");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", st.hdProject ? "更新 DX 工程 project_hd、共用 engine 和 JX3Native/ui" :
                                  "与 CocosCreator 的 Update 功能一致，更新以下目录：\n"
                                  "/tools/CocosCreator/project\n"
                                  "/tools/CocosCreator/engine\n"
                                  "/client/mui\n"
                                  "/client/ui/Scheme\n"
                                  "/client/ui/Script/common");
            if (st.hdProject) {
                if (ImGui::MenuItem("Update All", nullptr, false, canRequestDirectorySvn(app))) requestSvnUpdate(app, st, true);
                recordUiControl(st, "menu-svn-update-all");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("更新整个 DX 客户端工作目录 JX3Client");
            }
            if (ImGui::MenuItem("Commit", nullptr, false, canRequestDirectorySvn(app))) requestSvnCommit(app, st);
            recordUiControl(st, "menu-svn-commit");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                const char* tip = st.hdProject ?
                    "提交 DX 工程 assets、已存在的 UIAtlas / UIAtlas2、packages、Tools、引擎 cocos2d、editor、modules.json 和 JX3Native/ui" :
                    "与 CocosCreator 的 Commit 功能一致，提交以下目录及文件：\n"
                                  "/tools/CocosCreator/project/assets\n"
                                  "/tools/CocosCreator/project/UIAtlas\n"
                                  "/tools/CocosCreator/project/UIAtlas2\n"
                                  "/tools/CocosCreator/project/packages\n"
                                  "/tools/CocosCreator/project/Tools\n"
                                  "/tools/CocosCreator/engine/cocos2d\n"
                                  "/tools/CocosCreator/engine/editor\n"
                                  "/tools/CocosCreator/engine/modules.json\n"
                                  "/client/mui\n"
                                  "/client/ui/Script/common\n"
                                  "/client/ui/Scheme";
                ImGui::BeginTooltip();
                ImGui::TextUnformatted(tip);
                recordUiControl(st, "menu-svn-commit-tooltip");
                ImGui::EndTooltip();
#ifdef EDITOR_ENABLE_GUI_TESTS
                app.svn.testCommitTooltip = tip;
#endif
            }
            ImGui::Separator();
            if (ImGui::MenuItem("提交当前预制", nullptr, false, canRequestSvn(app, st, false))) requestSvn(app, st, false);
            recordUiControl(st, "menu-svn-current");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("保存并生成预制，收集关联文件后打开 SVN 提交窗口。");
            if (ImGui::MenuItem("提交全部分页", nullptr, false, canRequestSvn(app, st, true))) requestSvn(app, st, true);
            recordUiControl(st, "menu-svn-all");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("保存并生成预制，收集关联文件后打开 SVN 提交窗口。");
            ImGui::EndMenu();
        }
        {
            const bool toolsOpen = ImGui::BeginMenu("工具");
            recordUiControl(st, "menu-tools");
            if (toolsOpen) {
                if (ImGui::MenuItem("按 Lua 或组件反查预制")) requestPrefabUsage(app, st);
                recordUiControl(st, "menu-prefab-usage");
            }
            if (toolsOpen && st.hdProject) {
                if (ImGui::MenuItem("多语言字符串表")) requestDxLocalization(st);
                recordUiControl(st, "dx-string-tables");
                if (ImGui::MenuItem("UI 资源审计")) requestDxResourceAudit(app, st);
                recordUiControl(st, "dx-ui-resource-audit");
                scanFilterRequested = ImGui::MenuItem("资源扫描过滤");
                recordUiControl(st, "dx-resource-scan-filter");
                if (ImGui::MenuItem("字体方案")) requestDxFontCatalog(app, st, false);
                recordUiControl(st, "dx-font-schemes");
                if (ImGui::MenuItem("公共颜色库")) requestDxFontCatalog(app, st, true);
                recordUiControl(st, "dx-font-colors");
            }
            if (toolsOpen) ImGui::EndMenu();
        }
        atlas::menu([&](const char* name) { recordUiControl(st, name); }, atlasProjectRoot(st));
        const bool runMenuOpen = ImGui::BeginMenu("运行");
        recordUiControl(st, "menu-run");
        if (runMenuOpen) {
            if (ImGui::MenuItem("运行游戏", "F5", false, !st.hdProject)) runGame(st);
            recordUiControl(st, "menu-run-game");
            ImGui::EndMenu();
        }
        const bool helpMenuOpen = ImGui::BeginMenu("帮助");
        recordUiControl(st, "menu-help");
        if (helpMenuOpen) {
            openAboutRequested = ImGui::MenuItem("关于");
            recordUiControl(st, "menu-about");
            ImGui::EndMenu();
        }
        drawUpdateMenu(app, st);
        ImGui::EndMenuBar();
    }
    drawAboutPopup(app, st, openAboutRequested);
    drawDxScanFilter(app, st, scanFilterRequested);
    if (pickDirectoryRequested) openDirPicked(app, st);
    else if (!recentDirectory.empty()) openRecentDirectory(app, st, recentDirectory);
    drawDirectoryOpenError(app, st);
}

}
