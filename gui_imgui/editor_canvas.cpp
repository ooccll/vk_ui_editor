#include "editor_context.h"
#include "editor_canvas.h"
#include "editor_workspace.h"
#include "editor_workspace_load.h"
#include "editor_preview.h"
#include "editor_playback.h"
#include "editor_selection.h"
#include "editor_measurement.h"
#include "editor_persistence.h"
#include "editor_edit_actions.h"
#include "editor_list_panel.h"
#include "editor_overlay.h"
#include "editor_layout.h"
#include "editor_canvas_gizmo.h"
#include "editor_test_driver.h"
#include "editor_search.h"
#include "editor_log.h"
#include "dx_localization.h"

namespace editor {
namespace {
float minimumCanvasZoom(const WorkspaceState& st) {
    double width = st.canvas.previewCanvasWidth, height = st.canvas.previewCanvasHeight;
    if (!st.canvas.clipToCanvas && st.preview.hasImage) {
        const auto& r = st.preview.contentBounds;
        width = std::max(width, double(r.x1) - r.x0 + 1);
        height = std::max(height, double(r.y1) - r.y0 + 1);
    }
    const bool largeCanvas = width > 4096 || height > 4096 || width * height > 16.0 * 1024 * 1024;
    // 越界内容即使在普通画布上也可能需要小于 5% 的适配比例。
    return largeCanvas || st.canvas.zoom < 0.05f ? kMinZoom : 0.05f;
}
struct CanvasZoomRequest {
    float zoom = 0.0f;
    bool fitContent = false;
};

struct CanvasFrame {
    ImVec2 canvasPos, canvasSize;
    float rulerSize;
    ImVec2 viewPos, viewSize, viewMax, viewCenter;
    bool hovered;
    ImVec2 mouse;
    bool inTopRuler, inLeftRuler, inRulerCorner;
    ImVec2 imgOrg{};
    bool moveInteraction = false, guideInteraction = false;
};

CanvasZoomRequest drawCanvasToolbar(Application& app, WorkspaceState& st, bool previewControlsDisabled) {
    // 预览选项（对应原版 chk_*；任一改变即重渲染，与原版勾选框即时生效一致）
    // 全部收进「显示选项」下拉；缩放控件与它组成右对齐的一行，导出操作集中在菜单栏。
    auto drawCheckbox = [&](const char* label, bool* value) {
        ImGui::PushStyleColor(ImGuiCol_FrameBg, palette::kCheckboxBg);
        const bool changed = ui::checkbox(label, value, app.theme.scale);
        ImGui::PopStyleColor();
        return changed;
    };
    auto optCheckbox = [&](const char* label, bool* value, bool resetPlacement = false) {
        if (!drawCheckbox(label, value)) return;
        if (resetPlacement) st.canvas.movePlacementReady = false;
        if (st.editDocument->hasDocument()) renderPrefab(app, st, st.currentAbs);
    };
    // 预览文字固定为「显示选项」；宽度按字号算（文字 + 箭头 + 内边距），否则会退回 ImGui 默认的整宽
    const float displayOptsWidth = ImGui::CalcTextSize("显示选项").x + ImGui::GetFrameHeight() * 1.6f;
    const bool showLocale = st.hdProject && st.editDocument->hasDocument();
    const std::string localeLabel = "预览语言 " +
        (st.preview.dxLocale.empty() ? std::string("基础语言") : st.preview.dxLocale);
    const float localeWidth = ImGui::CalcTextSize(localeLabel.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const bool customCanvasSize = st.canvas.previewCanvasWidth != kDefaultPreviewCanvasWidth ||
        st.canvas.previewCanvasHeight != kDefaultPreviewCanvasHeight;
    const std::string canvasSizeLabel = customCanvasSize
        ? std::to_string(st.canvas.previewCanvasWidth) + "×" + std::to_string(st.canvas.previewCanvasHeight)
        : "画布大小";
    const float canvasSizeButtonWidth = ImGui::CalcTextSize(canvasSizeLabel.c_str()).x +
        ImGui::GetStyle().FramePadding.x * 2.0f;
    const float itemSpacing = ImGui::GetStyle().ItemSpacing.x;
    const float toolbarLeft = ImGui::GetCursorPosX();
    const float toolbarAvailableWidth = ImGui::GetContentRegionAvail().x;
    const float toolbarRight = toolbarLeft + toolbarAvailableWidth;
    // 收起态的展开按钮就落在本行：左侧的钉在窗口最左，右侧的放在缩放控件右边、钉在窗口最右。
    const bool leftExpand = st.panels.listPanelCollapsed;
    const bool rightExpand = st.panels.nodePanelCollapsed;
    const float expandBtnW = ImGui::GetFrameHeight();
    const bool showChooseFile = st.search.currentPrefabResultIndex >= 0 && !st.search.currentPrefabVisible;
    const float chooseFileWidth = ImGui::CalcTextSize("选择文件").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const float leftReserve = (leftExpand ? expandBtnW + itemSpacing : 0.0f) +
        (showChooseFile ? chooseFileWidth + itemSpacing : 0.0f);
    const float rightReserve = rightExpand ? expandBtnW + itemSpacing : 0.0f;
    // 右对齐组（显示选项 + 画布尺寸 + 缩放）可用宽度要在扣掉左右两个展开按钮之后
    const float toolbarGroupAvail = std::max(1.0f, toolbarAvailableWidth - leftReserve - rightReserve);
    const float resetZoomWidth = ImGui::GetFrameHeight();
    const float zoomSliderMaxWidth = 130.0f * app.theme.scale;
    const float zoomFixedWidth = resetZoomWidth + itemSpacing;
    const float minZoomSliderWidth = 70.0f * app.theme.scale;
    const float preZoomWidth = canvasSizeButtonWidth + itemSpacing + displayOptsWidth + itemSpacing +
        (showLocale ? localeWidth + itemSpacing : 0.0f);
    const bool wrapZoomControls = toolbarGroupAvail < preZoomWidth + zoomFixedWidth + minZoomSliderWidth;
    const float zoomControlsWidth = std::min(zoomSliderMaxWidth + zoomFixedWidth,
        toolbarGroupAvail - (wrapZoomControls ? 0.0f : preZoomWidth));
    const float toolbarGroupWidth = wrapZoomControls ? preZoomWidth : preZoomWidth + zoomControlsWidth;
    // 左收起：展开按钮钉在工具条行最左（收起态下也用它代表整个列表面板，供测试读取）
    if (leftExpand) {
        if (ImGui::ArrowButton("##toggle-listpanel", ImGuiDir_Right)) {
            setListPanelVisible(app, st, true);
        }
        recordUiControl(st, "list-panel-toggle");
        recordUiControl(st, "list-panel");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("展开左侧面板");
        ImGui::SameLine();
    }
    if (showChooseFile) {
        if (ImGui::Button("选择文件", ImVec2(chooseFileWidth, 0))) {
            const bool wasAiPanelSelected = st.panels.aiPanelSelected;
            st.panels.aiPanelSelected = false;
            if (st.panels.listPanelCollapsed) setListPanelVisible(app, st, true);
            requestCurrentPrefabReveal(st);
            if (wasAiPanelSelected) saveGuiState(app, st);
        }
        recordUiControl(st, "choose-file");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("在预制列表中定位当前打开的 prefab");
        ImGui::SameLine();
    }
    // 缩放请求等画布尺寸更新后再应用，避免工具条换行时被尺寸适配再次乘上比例。
    CanvasZoomRequest request;
    auto drawZoomControls = [&](float width) {
        ImGui::BeginDisabled(!st.preview.hasImage);
        ImGui::SetNextItemWidth(std::max(1.0f, std::min(zoomSliderMaxWidth, width - zoomFixedWidth)));
        float percent = st.canvas.zoom * 100.0f;
        const float minimum=minimumCanvasZoom(st);
        if (ImGui::SliderFloat("##previewzoom", &percent, minimum * 100.0f, kMaxZoom * 100.0f,
                               percent<1?"%.2f%%":"%.0f%%", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp |
                                   ImGuiSliderFlags_NoRoundToFormat)) {
            request.zoom = std::clamp(percent / 100.0f, minimum, kMaxZoom);
        }
        recordUiControl(st, "preview-zoom");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("缩放预览图片（%.2f%%–2000%%）；Ctrl+单击可输入百分比。\n"
                              "在预览图上按住鼠标右键可以拖动图片",minimum*100);
        ImGui::SameLine();
        if (!st.panels.navigationTextInputBlocked && st.panels.renameNodeId < 0 &&
            !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) &&
            !ImGui::GetDragDropPayload() && !st.canvas.moveDrag && st.canvas.guideDragAxis == 0) {
            ImGui::SetNextItemShortcut(ImGuiMod_Shift | ImGuiKey_1, ImGuiInputFlags_RouteGlobal);
        }
        const bool resetClicked = ImGui::InvisibleButton("##preview-zoom-reset-icon",
                                                         ImVec2(resetZoomWidth, ImGui::GetFrameHeight()));
        const ImVec2 resetMin = ImGui::GetItemRectMin();
        const ImVec2 resetMax = ImGui::GetItemRectMax();
        const bool resetHovered = ImGui::IsItemHovered();
        ImDrawList* resetDrawList = ImGui::GetWindowDrawList();
        resetDrawList->AddRectFilled(resetMin, resetMax,
                                     ImGui::GetColorU32(resetHovered ? ImGuiCol_ButtonHovered
                                                                     : ImGuiCol_Button),
                                     ImGui::GetStyle().FrameRounding);
        const ImVec2 resetCenter((resetMin.x + resetMax.x) * 0.5f,
                                 (resetMin.y + resetMax.y) * 0.5f);
        const float resetRadius = std::max(4.0f * app.theme.scale, resetZoomWidth * 0.25f);
        const float arrowStart = 0.35f;
        const float arrowEnd = 5.35f;
        ImVec2 resetArc[20];
        for (int i = 0; i < 20; ++i) {
            const float angle = arrowStart + (arrowEnd - arrowStart) *
                static_cast<float>(i) / 19.0f;
            resetArc[i] = ImVec2(resetCenter.x + std::cos(angle) * resetRadius,
                                 resetCenter.y + std::sin(angle) * resetRadius);
        }
        const ImU32 resetIconColor = ImGui::GetColorU32(ImGuiCol_Text);
        resetDrawList->AddPolyline(resetArc, 20, resetIconColor, 0, 1.6f * app.theme.scale);
        const ImVec2 arrowEndPoint = resetArc[19];
        const float arrowAngle = arrowEnd + 1.5707963f;
        const ImVec2 arrowDir(std::cos(arrowAngle), std::sin(arrowAngle));
        const ImVec2 arrowNormal(-arrowDir.y, arrowDir.x);
        const ImVec2 arrowTip(arrowEndPoint.x + arrowDir.x * 3.0f * app.theme.scale,
                              arrowEndPoint.y + arrowDir.y * 3.0f * app.theme.scale);
        const ImVec2 arrowBase(arrowEndPoint.x - arrowDir.x * 2.5f * app.theme.scale,
                               arrowEndPoint.y - arrowDir.y * 2.5f * app.theme.scale);
        resetDrawList->AddTriangleFilled(
            arrowTip,
            ImVec2(arrowBase.x + arrowNormal.x * 3.0f * app.theme.scale,
                   arrowBase.y + arrowNormal.y * 3.0f * app.theme.scale),
            ImVec2(arrowBase.x - arrowNormal.x * 3.0f * app.theme.scale,
                   arrowBase.y - arrowNormal.y * 3.0f * app.theme.scale),
            resetIconColor);
        recordUiControl(st, "preview-zoom-reset");
        request.fitContent = resetClicked;
        if (resetHovered) ImGui::SetTooltip("默认缩放（Shift+1）\n完整显示画布和可见的越界内容，按整体范围居中");
        ImGui::EndDisabled();
    };
    // 预览设置会同步重绘。加载期间仍可展开文件列表和节点栏。
    ImGui::BeginDisabled(previewControlsDisabled);
    ImGui::SetCursorPosX(std::max(toolbarLeft + leftReserve, toolbarRight - rightReserve - toolbarGroupWidth));
    ImGui::SetNextItemWidth(displayOptsWidth);
    if (ImGui::BeginCombo("##displayopts", "显示选项")) {
        if (st.hdProject && st.editDocument->hasDocument()) {
            if (drawCheckbox("滚动交互预览", &st.preview.scroll.enabled)) {
                auto& scroll = st.preview.scroll;
                if (scroll.enabled) {
                    scroll.document = st.editDocument;
                    scroll.revision = st.editDocument->revision;
                } else scroll = {};
                renderPrefab(app, st, st.currentAbs);
            }
            recordUiControl(st, "dx-scroll-preview");
        }
        // 「Lua 动态Widget」一个开关同时管两件事：注入动态子控件 + 画它们的填充/边框
        // （原独立的「动态控件填充/边框」已并入此开关，用户要求）
        if (drawCheckbox("Lua 动态Widget", &st.preview.injectLua)) {
            st.preview.dynamicOverlay = st.preview.injectLua;
            if (st.editDocument->hasDocument()) renderPrefab(app, st, st.currentAbs);
        }
        recordUiControl(st, "preview-lua-widgets");
        if (drawCheckbox("超出画布裁剪", &st.canvas.clipToCanvas)) saveGuiState(app, st);
        recordUiControl(st, "display-clip-to-canvas");
        // 线框/名称是画布叠加（不重渲染，勾选即时生效）
        drawCheckbox("显示线框", &st.canvas.showWireframe);
        recordUiControl(st, "preview-wireframe");
        drawCheckbox("显示节点名", &st.canvas.showNames);
        const bool pickModeChanged = drawCheckbox("优先选可见渲染节点", &st.selection.preferVisibleRenderable);
        recordUiControl(st, "preview-prefer-visible-renderable");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("勾选：沿用渲染组件优先、绘制顺序优先的选取规则。\n"
                              "不勾选：优先选包围盒更小、层级更深的节点，包括空白容器。\n"
                              "只改变画布选取，不改变图片渲染。");
        if (pickModeChanged) {
            st.selection.hoverCands.clear(); st.selection.hoverIdx = 0; st.automation.lastHoverName.clear();
            saveGuiState(app, st);
        }
        bool showText = !st.preview.noText;
        if (drawCheckbox("显示文字", &showText)) {
            st.preview.noText = !showText;
            if (st.editDocument->hasDocument()) renderPrefab(app, st, st.currentAbs);
        }
        optCheckbox("显示背景图", &st.preview.showBackground);
        optCheckbox("渲染精灵", &st.preview.sprites);
        if (st.canvas.moveToolEnabled) {
            bool effectiveRootPosition = true;
            ImGui::BeginDisabled();
            drawCheckbox("根节点坐标生效", &effectiveRootPosition);
            ImGui::EndDisabled();
        } else optCheckbox("根节点坐标生效", &st.preview.cocosCanvas, true);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("勾选：采用 prefab 里根节点自身的 x/y（Cocos / CLI render 口径）。\n"
                              "不勾选：根节点坐标视为 (0,0)，内容摆到画布正中。\n"
                              "要与 Cocos 里的位置完全一致，还需取消下方的「内容包围盒居中」。\n"
                              "移动变换工具开启期间，根节点坐标自动生效。\n");
        ImGui::BeginDisabled(st.canvas.moveToolEnabled);
        optCheckbox("内容包围盒居中", &st.preview.centerContentByBounds, true);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("把整棵树的内容包围盒摆到画布正中（预览专用）。\n"
                              "关掉则回到 Cocos / CLI 的「锚点居中」口径，位置与 Cocos 完全一致。\n"
                              "开启时会覆盖根节点 cc.Widget 的贴边摆放。\n"
                              "移动变换工具开启期间，保持当前布局平移，避免拖动时重新居中。");
        ImGui::EndCombo();
    }
    recordUiControl(st, "preview-display-options");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("预览显示开关：Lua 动态Widget / 超出画布裁剪 / 显示线框 / 显示节点名 /\n"
                          "优先选可见渲染节点 / 显示文字 / 显示背景图 / 渲染精灵 / 根节点坐标生效 / 内容包围盒居中");
    ImGui::SameLine();
    if (showLocale) {
        if (ImGui::Button(localeLabel.c_str(), ImVec2(localeWidth, 0))) ImGui::OpenPopup("##preview-locale");
        recordUiControl(st, "preview-language-menu");
        ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y), ImGuiCond_Appearing);
        if (ImGui::BeginPopup("##preview-locale")) {
            std::string error;
            const auto root = st.preview.visualProbeIndex
                ? st.preview.visualProbeIndex->paths().productUiRoot
                : pr::hdProductUiRoot(pr::hdProjectRoot(st.currentAbs));
            const auto locales = pr::dxStringLocales(u8path(root), error);
            auto selectLocale = [&](const std::string& locale, const char* label) {
                if (ImGui::Selectable(label, st.preview.dxLocale == locale) && st.preview.dxLocale != locale) {
                    auto previous = std::exchange(st.preview.dxLocale, locale);
                    if (renderPrefab(app, st, st.currentAbs)) saveGuiState(app, st);
                    else st.preview.dxLocale = std::move(previous);
                }
                recordUiControl(st, "preview-locale:" + (locale.empty() ? std::string("base") : locale));
            };
            selectLocale("", "基础语言");
            for (const auto& locale : locales) selectLocale(locale, locale.c_str());
            if (!error.empty()) ImGui::TextDisabled("%s", error.c_str());
            ImGui::EndPopup();
        }
        ImGui::SameLine();
    }
    auto drawCanvasSizeControl = [&]() {
    if (customCanvasSize) {
        ImGui::PushStyleColor(ImGuiCol_Button, palette::kAccent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette::kAccentHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccentHover);
    }
    if (ImGui::Button(canvasSizeLabel.c_str(), ImVec2(canvasSizeButtonWidth, 0))) {
        st.canvas.previewCanvasWidthDraft = st.canvas.previewCanvasWidth;
        st.canvas.previewCanvasHeightDraft = st.canvas.previewCanvasHeight;
        st.canvas.previewCanvasSizeError.clear();
        ImGui::OpenPopup("##preview-canvas-size");
    }
    if (customCanvasSize) ImGui::PopStyleColor(3);
    recordUiControl(st, "preview-canvas-size");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("设置当前分页的预览画布分辨率：%d×%d（不写入会话状态）",
                                                   st.canvas.previewCanvasWidth, st.canvas.previewCanvasHeight);
    if (ImGui::BeginPopup("##preview-canvas-size", ImGuiWindowFlags_NoSavedSettings)) {
        // 即时修改已经生效；Esc 只关闭弹窗，不让 InputScalar 撤回进入编辑时的数值。
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::ClearActiveID();
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        ImGui::TextUnformatted("预览画布尺寸");
        bool canvasSizeEdited = false;
        struct CanvasSizePreset {
            const char* label;
            int width, height;
            const char* control;
        };
        const CanvasSizePreset presets[] = {
            {"默认（1600×900）", kDefaultPreviewCanvasWidth, kDefaultPreviewCanvasHeight, "preview-canvas-preset-default"},
            {"16:9（1920×1080）", 1920, 1080, "preview-canvas-preset-16-9"},
            {"16:10（1920×1200）", 1920, 1200, "preview-canvas-preset-16-10"},
            {"21:9（2560×1080）", 2560, 1080, "preview-canvas-preset-21-9"},
            {"4:3（1600×1200）", 1600, 1200, "preview-canvas-preset-4-3"},
            {"5:4（1280×1024）", 1280, 1024, "preview-canvas-preset-5-4"},
        };
        const auto& popupStyle = ImGui::GetStyle();
        float presetWidth = 0.0f;
        for (const auto& preset : presets)
            presetWidth = std::max(presetWidth, ImGui::CalcTextSize(preset.label).x + popupStyle.FramePadding.x * 2.0f);
        for (int i = 0; i < 6; ++i) {
            if (i % 3 != 0) ImGui::SameLine();
            const auto& preset = presets[i];
            const bool selected = st.canvas.previewCanvasWidthDraft == preset.width &&
                st.canvas.previewCanvasHeightDraft == preset.height;
            if (selected) {
                ImGui::PushStyleColor(ImGuiCol_Button, palette::kAccent);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette::kAccentHover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccentHover);
            }
            if (ImGui::Button(preset.label, ImVec2(presetWidth, 0))) {
                st.canvas.previewCanvasWidthDraft = preset.width;
                st.canvas.previewCanvasHeightDraft = preset.height;
                st.canvas.previewCanvasSizeError.clear();
                canvasSizeEdited = true;
            }
            if (selected) ImGui::PopStyleColor(3);
            recordUiControl(st, preset.control);
        }
        ImGui::Separator();
        const float inputsWidth = (presetWidth * 3.0f - popupStyle.ItemSpacing.x -
            ImGui::CalcTextSize("宽").x - ImGui::CalcTextSize("高").x) * 0.5f;
        // 标签固定在左侧；InputInt 会强制附带 -/+ 按钮，这里改用 InputScalar 的无步进模式。
        // 输入框正在编辑且鼠标悬停其上时，滚轮可调整数值（Shift 加速）。
        auto canvasSizeInput = [&](const char* label, const char* id, int& value, const char* control) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(inputsWidth);
            // 草稿在打字时同步；空输入按 0 校验，不改变已经生效的画布。
            ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputScalar, true);
            canvasSizeEdited |= ImGui::InputScalar(id, ImGuiDataType_S32, &value, nullptr, nullptr, "%d",
                                                  ImGuiInputTextFlags_ParseEmptyRefVal);
            ImGui::PopItemFlag();
            recordUiControl(st, control);
            if (ImGui::IsItemActive() && ImGui::IsItemHovered()) {
                const int ticks = static_cast<int>(ImGui::GetIO().MouseWheel);
                if (ticks != 0) {
                    const int step = ImGui::GetIO().KeyShift ? 10 : 1;
                    value = std::clamp(value + ticks * step,
                                       kMinPreviewCanvasDimension, kMaxPreviewCanvasDimension);
                    // 编辑态下 ImGui 使用内部文本缓冲，需显式重载，否则失焦时旧文本会写回。
                    if (auto* state = ImGui::GetInputTextState(ImGui::GetItemID()))
                        state->ReloadUserBufAndKeepSelection();
                    ImGui::MarkItemEdited(ImGui::GetItemID());
                    canvasSizeEdited = true;
                }
            }
        };
        canvasSizeInput("宽", "##preview-canvas-width", st.canvas.previewCanvasWidthDraft, "preview-canvas-width");
        ImGui::SameLine();
        canvasSizeInput("高", "##preview-canvas-height", st.canvas.previewCanvasHeightDraft, "preview-canvas-height");
        const bool canApply = st.canvas.previewCanvasWidthDraft >= kMinPreviewCanvasDimension &&
            st.canvas.previewCanvasWidthDraft <= kMaxPreviewCanvasDimension &&
            st.canvas.previewCanvasHeightDraft >= kMinPreviewCanvasDimension &&
            st.canvas.previewCanvasHeightDraft <= kMaxPreviewCanvasDimension;
        if (!canApply) {
            st.canvas.previewCanvasSizeError = "宽高必须是 1 到 100000 之间的整数";
        } else if (canvasSizeEdited && !previewControlsDisabled) {
            st.canvas.previewCanvasSizeError.clear();
            if (st.canvas.previewCanvasWidth != st.canvas.previewCanvasWidthDraft ||
                st.canvas.previewCanvasHeight != st.canvas.previewCanvasHeightDraft) {
                st.canvas.previewCanvasWidth = st.canvas.previewCanvasWidthDraft;
                st.canvas.previewCanvasHeight = st.canvas.previewCanvasHeightDraft;
                st.preview.lastImage = pr::Image();
                st.preview.lastNodeRects.clear();
                st.preview.visualBounds.clear();
                // 本帧的宽高修改合并为一次同步重绘，不设置失效标志，避免失败后逐帧重试。
                if (st.editDocument->hasDocument() && !renderPrefab(app, st, st.currentAbs, false)) {
                    st.canvas.previewCanvasSizeError = "重新渲染预览失败";
                } else {
                    st.canvas.fitPending = true;
                }
            }
        }
        if (!st.canvas.previewCanvasSizeError.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
            ImGui::TextWrapped("%s", st.canvas.previewCanvasSizeError.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::EndPopup();
    }
    };
    drawCanvasSizeControl();
    if (wrapZoomControls) ImGui::SetCursorPosX(std::max(toolbarLeft + leftReserve, toolbarRight - rightReserve - zoomControlsWidth));
    else ImGui::SameLine();
    drawZoomControls(zoomControlsWidth);
    ImGui::EndDisabled();
    // 右收起：展开按钮放在缩放控件右侧、钉在工具条行最右（收起态下也用它代表整个节点面板，供测试读取）
    if (rightExpand) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(toolbarRight - expandBtnW);
        if (ImGui::ArrowButton("##toggle-nodepanel", ImGuiDir_Left)) {
            setNodePanelVisible(app, st, true);
        }
        recordUiControl(st, "node-panel-toggle");
        recordUiControl(st, "node-panel");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("展开节点面板");
    }
    return request;
}

CanvasFrame prepareCanvasFrame(Application& app, WorkspaceState& st, ImVec2 canvasPos, ImVec2 canvasSize,
                               bool interactive = true) {
    const float rulerSize = st.canvas.showRuler ? kRulerThickness * app.theme.scale : 0.0f;
    const ImVec2 viewPos(canvasPos.x + rulerSize, canvasPos.y + rulerSize);
    const ImVec2 viewSize(std::max(1.0f, canvasSize.x - rulerSize),
                          std::max(1.0f, canvasSize.y - rulerSize));
    const ImVec2 viewMax(viewPos.x + viewSize.x, viewPos.y + viewSize.y);
    // 图像变换以「标尺内侧的视图区」为基准，而不是整块画布：标尺只占它自己那条带，
    // 图像在剩余区域里居中/适配，因此不会被标尺压住。
    const ImVec2 viewCenter(viewPos.x + viewSize.x * 0.5f, viewPos.y + viewSize.y * 0.5f);
    if (!interactive) return {canvasPos, canvasSize, rulerSize, viewPos, viewSize, viewMax, viewCenter};
    ImGui::InvisibleButton("##canvasbtn", canvasSize,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle |
                               ImGuiButtonFlags_MouseButtonRight);
    recordUiControl(st, "preview-canvas");
    // 图像变换以标尺内侧的视图区为基准（见上），这里另记一份该视图区矩形：
    // preview-canvas 覆盖含标尺的整块画布，用它换算图像坐标会差 rulerSize/2。
    st.automation.testControls["preview-view"] = ImVec4(viewPos.x, viewPos.y, viewMax.x, viewMax.y);
    app.referenceDropSurface = {ImVec4(viewPos.x, viewPos.y, viewMax.x, viewMax.y), st.workspaceId, st.editDocument};
    if (st.canvas.showRuler) {
        st.automation.testControls["guide-top-ruler"] = ImVec4(viewPos.x, canvasPos.y, viewMax.x, viewPos.y);
        st.automation.testControls["guide-left-ruler"] = ImVec4(canvasPos.x, viewPos.y, viewPos.x, viewMax.y);
        st.automation.testControls["guide-corner"] = ImVec4(canvasPos.x, canvasPos.y, viewPos.x, viewPos.y);
    }
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool inTopRuler = st.canvas.showRuler && mouse.x >= viewPos.x && mouse.x <= viewMax.x &&
                            mouse.y >= canvasPos.y && mouse.y < viewPos.y;
    const bool inLeftRuler = st.canvas.showRuler && mouse.x >= canvasPos.x && mouse.x < viewPos.x &&
                             mouse.y >= viewPos.y && mouse.y <= viewMax.y;
    const bool inRulerCorner = st.canvas.showRuler && mouse.x >= canvasPos.x && mouse.x < viewPos.x &&
                               mouse.y >= canvasPos.y && mouse.y < viewPos.y;
    if (!hovered || inTopRuler || inLeftRuler || inRulerCorner) {
        // 鼠标不在预览图上：清掉悬停态，否则标签/虚线框会留在上一帧的候选上「常驻」
        // （对应原版 _on_preview_canvas_leave → _clear_preview_hover）
        st.selection.hoverCands.clear();
        st.canvas.dynHoverCands.clear();
        st.selection.hoverIdx = 0;
        st.canvas.dynHoverIdx = 0;
        st.automation.lastHoverName.clear();
    }
    return {canvasPos, canvasSize, rulerSize, viewPos, viewSize, viewMax, viewCenter,
            hovered, mouse, inTopRuler, inLeftRuler, inRulerCorner};
}

void updateCanvasZoom(WorkspaceState& st, CanvasFrame& frame, CanvasZoomRequest request) {
    auto& canvasPos = frame.canvasPos;
    auto& canvasSize = frame.canvasSize;
    auto& viewSize = frame.viewSize;
    auto& viewCenter = frame.viewCenter;
    auto& imgOrg = frame.imgOrg;
    // 画布尺寸变了（缩放窗口、拖动分隔条、DPI 变化）时让预览跟着等比缩放，
    // 否则图会保持原来的像素大小、在放大后的窗口里显得越来越小（或反过来溢出）。
    // 系数取「适配比例」的新旧之比：处于适配状态的图依旧正好适配；手动缩放过的也保持
    // 同样的相对大小。不是每帧重算适配，所以不会把用户的缩放/平移覆盖掉。
    // 退化尺寸（窗口最小化）不参与：不缩放、也不更新基准，这样恢复后仍按最小化前的
    // 尺寸算比例（最小化前后窗口一样大时比例≈1，预览保持原样）。
    const bool zoomableCanvas =
        viewSize.x > kMinCanvasSideForZoom && viewSize.y > kMinCanvasSideForZoom;
    if (!st.canvas.preserveViewOnResize && st.preview.hasImage && zoomableCanvas && st.canvas.lastCanvasSize.x > kMinCanvasSideForZoom &&
        st.canvas.lastCanvasSize.y > kMinCanvasSideForZoom &&
        (st.canvas.lastCanvasSize.x != viewSize.x || st.canvas.lastCanvasSize.y != viewSize.y)) {
        const float aspect = st.canvas.contentFitAspect > 0.0f ? st.canvas.contentFitAspect
            : float(st.preview.imgW) / st.preview.imgH;
        const auto fitHeight = [aspect](ImVec2 size) { return std::min(size.x / aspect, size.y); };
        const float k = fitHeight(viewSize) / fitHeight(st.canvas.lastCanvasSize);
        if (k > 0.1f && k < 10.0f) {
            const float zoom = std::clamp(st.canvas.zoom * k, minimumCanvasZoom(st), kMaxZoom);
            st.canvas.pan.x *= zoom / st.canvas.zoom;
            st.canvas.pan.y *= zoom / st.canvas.zoom;
            st.canvas.zoom = zoom;
        } else {
            if (!st.canvas.fitPending && st.canvas.contentFitAspect > 0.0f) request.fitContent = true;
            st.canvas.fitPending = true;   // 尺寸剧变（跨屏/DPI 等）→ 按新尺寸重新适配
        }
    }
    if (zoomableCanvas) {
        st.canvas.lastCanvasSize = viewSize;
        st.canvas.preserveViewOnResize = false;
    }
    if (request.zoom > 0.0f && st.preview.hasImage) {
        // 画布中心下的图像源坐标保持不变：平移随缩放倍率同步变化。
        const float k = request.zoom / st.canvas.zoom;
        st.canvas.pan.x *= k;
        st.canvas.pan.y *= k;
        st.canvas.zoom = request.zoom;
        st.canvas.fitPending = false;
    }
    if ((request.fitContent || st.canvas.fitPending) && st.preview.hasImage && zoomableCanvas) {
        const bool includeOverflow = request.fitContent && !st.canvas.clipToCanvas;
        const NodeScreenRect bounds = previewFitBounds(st.preview, includeOverflow);
        const double width = double(bounds.x1) - bounds.x0 + 1;
        const double height = double(bounds.y1) - bounds.y0 + 1;
        st.canvas.contentFitAspect = request.fitContent ? float(width / height) : 0.0f;
        const float fit = float(std::min(viewSize.x / width, viewSize.y / height) * 0.98);
        st.canvas.zoom = std::clamp(fit, request.fitContent ? kMinZoom : minimumCanvasZoom(st), 4.0f);
        // pan 表示设计画布中心的屏幕偏移。让整个取景范围的中心落到视区中心。
        st.canvas.pan = ImVec2(float((st.preview.imgW * 0.5 - bounds.x0 - width * 0.5) * st.canvas.zoom),
                               float((st.preview.imgH * 0.5 - bounds.y0 - height * 0.5) * st.canvas.zoom));
        st.canvas.fitPending = false;
    }
    if (std::getenv("LAYOUT_PROBE") != nullptr) {
        std::fprintf(stderr,
                     "[layout] 画布区=%.0fx%.0f 画布原点=(%.0f,%.0f) 目标=%.0fx%.0f 窗口客户区=%.0fx%.0f zoom=%.4f\n",
                     canvasSize.x, canvasSize.y, canvasPos.x, canvasPos.y,
                     kPreviewCanvasW, kPreviewCanvasH,
                     ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y, st.canvas.zoom);
    }
    imgOrg = ImVec2(viewCenter.x + st.canvas.pan.x - st.preview.imgW * st.canvas.zoom * 0.5f,
                  viewCenter.y + st.canvas.pan.y - st.preview.imgH * st.canvas.zoom * 0.5f);
}

void updateCanvasGuides(Application& app, WorkspaceState& st, CanvasFrame& frame) {
    auto& viewPos = frame.viewPos;
    auto& viewMax = frame.viewMax;
    auto& hovered = frame.hovered;
    auto& mouse = frame.mouse;
    auto& inTopRuler = frame.inTopRuler;
    auto& inLeftRuler = frame.inLeftRuler;
    auto& inRulerCorner = frame.inRulerCorner;
    auto& imgOrg = frame.imgOrg;
    auto& moveInteraction = frame.moveInteraction;
    auto& guideInteraction = frame.guideInteraction;
    const ImVec2 canvasEnd(imgOrg.x + st.preview.imgW * st.canvas.zoom, imgOrg.y + st.preview.imgH * st.canvas.zoom);
    moveInteraction = updateMoveGizmo(app, st, imgOrg,
        st.canvas.clipToCanvas ? ImMax(viewPos, imgOrg) : viewPos,
        st.canvas.clipToCanvas ? ImMin(viewMax, canvasEnd) : viewMax, hovered);
    guideInteraction = moveInteraction;
    if (st.canvas.showRuler && !moveInteraction) {
        // 辅助线命中检测：基准为图像原点 imgOrg（与标尺刻度、图像绘制一致）。
        // 以 imgOrg 而非视图角 viewPos 为原点，缩放/平移后辅助线才始终贴在预览图的同一位置。
        auto hitTestGuide = [&](const ImVec2& m, int& axis, int& index) {
            axis = 0;
            index = -1;
            const float tolerance = std::max(5.0f * app.theme.scale, 5.0f);
            float bestDistance = tolerance;
            for (int i = 0; i < static_cast<int>(st.canvas.guides->horizontal.size()); i++) {
                const float distance = std::fabs(imgOrg.y + st.canvas.guides->horizontal[i] * st.canvas.zoom - m.y);
                if (distance < bestDistance) { bestDistance = distance; axis = 1; index = i; }
            }
            for (int i = 0; i < static_cast<int>(st.canvas.guides->vertical.size()); i++) {
                const float distance = std::fabs(imgOrg.x + st.canvas.guides->vertical[i] * st.canvas.zoom - m.x);
                if (distance < bestDistance) { bestDistance = distance; axis = 2; index = i; }
            }
        };
        const bool inView = hovered && mouse.x >= viewPos.x && mouse.x <= viewMax.x &&
                            mouse.y >= viewPos.y && mouse.y <= viewMax.y;
        // 悬停态仅用于线条高亮与光标形状，不显示任何文字提示；拖动中的线自身已高亮，不再计入悬停。
        st.canvas.guideHoverAxis = 0;
        st.canvas.guideHoverIndex = -1;
        if (st.canvas.guideDragAxis == 0 && st.canvas.guides->visible && st.preview.hasImage && inView)
            hitTestGuide(mouse, st.canvas.guideHoverAxis, st.canvas.guideHoverIndex);
        if (inRulerCorner && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            (!st.canvas.guides->horizontal.empty() || !st.canvas.guides->vertical.empty())) {
            st.canvas.guides->visible = !st.canvas.guides->visible;
            saveGuiState(app, st);
            guideInteraction = true;
        }
        if (st.canvas.guideDragAxis == 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && st.preview.hasImage) {
            if (inTopRuler || inLeftRuler) {
                // 从标尺拖出一条新辅助线。隐藏状态下顺手恢复显示：新线是这轮操作的主角，
                // 藏着不画的话既看不见、也拿不住，等于白拖一次。
                std::vector<float>& guides = inTopRuler ? st.canvas.guides->horizontal : st.canvas.guides->vertical;
                guides.push_back(0.0f);
                st.canvas.guideDragAxis = inTopRuler ? 1 : 2;
                st.canvas.guideDragIndex = static_cast<int>(guides.size()) - 1;
                st.canvas.guideDragPosition = 0.0f;
                if (!st.canvas.guides->visible) {
                    st.canvas.guides->visible = true;
                    saveGuiState(app, st);
                }
                guideInteraction = true;
            } else if (st.canvas.guides->visible && inView) {
                int bestAxis = 0, bestIndex = -1;
                hitTestGuide(mouse, bestAxis, bestIndex);
                if (bestAxis != 0) {
                    st.canvas.guideDragAxis = bestAxis;
                    st.canvas.guideDragIndex = bestIndex;
                    st.canvas.guideDragPosition = bestAxis == 1 ? st.canvas.guides->horizontal[bestIndex]
                                                         : st.canvas.guides->vertical[bestIndex];
                    guideInteraction = true;
                }
            }
        }
        if (st.canvas.guideDragAxis != 0) {
            guideInteraction = true;
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                st.canvas.guideDragPosition = st.canvas.guideDragAxis == 1
                    ? (mouse.y - imgOrg.y) / std::max(st.canvas.zoom, 1e-4f)
                    : (mouse.x - imgOrg.x) / std::max(st.canvas.zoom, 1e-4f);
                if (st.canvas.guideDragAxis == 1) st.canvas.guides->horizontal[st.canvas.guideDragIndex] = st.canvas.guideDragPosition;
                else st.canvas.guides->vertical[st.canvas.guideDragIndex] = st.canvas.guideDragPosition;
            }
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                const bool deleteGuide = st.canvas.guideDragAxis == 1 ? inTopRuler : inLeftRuler;
                auto& guides = st.canvas.guideDragAxis == 1 ? st.canvas.guides->horizontal : st.canvas.guides->vertical;
                if (deleteGuide && st.canvas.guideDragIndex >= 0 && st.canvas.guideDragIndex < static_cast<int>(guides.size()))
                    guides.erase(guides.begin() + st.canvas.guideDragIndex);
                st.canvas.guideDragAxis = 0;
                st.canvas.guideDragIndex = -1;
                st.canvas.guideDragPosition = 0.0f;
                saveGuiState(app, st);
            }
        } else if (st.canvas.guideHoverAxis == 1) {
            // 光标提示该线可拖动（按住即可移动）
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        } else if (st.canvas.guideHoverAxis == 2) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        }
        // hovered 会排除被弹窗遮挡的情形（例如模态的打包图集弹窗）。少了它，鼠标在弹窗
        // 内的位置只要恰好落在这条标尺的屏幕矩形上，就会在弹窗的上一层调用 OpenPopup，
        // ImGui 会按 BeginPopup 层级把整个模态弹窗从堆栈里裁掉，表现为弹窗整体消失。
        if (hovered && (inTopRuler || inLeftRuler) && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            ImGui::OpenPopup("##ruler_ctx");
            guideInteraction = true;
        }
    }
}

void updateCanvasSelection(WorkspaceState& st, CanvasFrame& frame) {
    auto& viewCenter = frame.viewCenter;
    auto& hovered = frame.hovered;
    auto& mouse = frame.mouse;
    auto& inTopRuler = frame.inTopRuler;
    auto& inLeftRuler = frame.inLeftRuler;
    auto& inRulerCorner = frame.inRulerCorner;
    auto& imgOrg = frame.imgOrg;
    auto& guideInteraction = frame.guideInteraction;
    if (hovered && st.preview.hasImage && !guideInteraction && !inTopRuler && !inLeftRuler && !inRulerCorner) {
        const float wheel = ImGui::GetIO().MouseWheel;
        const bool ctrl = ImGui::GetIO().KeyCtrl;
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        if (wheel != 0.0f && ctrl) {
            // Ctrl+滚轮：以光标为锚缩放（与原版一致）
            const ImVec2 center(viewCenter.x + st.canvas.pan.x, viewCenter.y + st.canvas.pan.y);
            const float oldZoom = st.canvas.zoom;
            st.canvas.zoom = std::max(minimumCanvasZoom(st), std::min(kMaxZoom, st.canvas.zoom * std::pow(1.15f, wheel)));
            const float k = st.canvas.zoom / oldZoom;
            // 保持鼠标下的图像源坐标不变：C++ 用图像中心 + pan 表示视图，
            // 与 Python 的「由鼠标点反推新左上角」等价的更新是 (1 - k)。
            st.canvas.pan.x += (mouse.x - center.x) * (1.0f - k);
            st.canvas.pan.y += (mouse.y - center.y) * (1.0f - k);
            imgOrg = ImVec2(viewCenter.x + st.canvas.pan.x - st.preview.imgW * st.canvas.zoom * 0.5f,
                            viewCenter.y + st.canvas.pan.y - st.preview.imgH * st.canvas.zoom * 0.5f);
        }
        // 缩放可能刚刚改变了 zoom/pan；后续命中测试和叠加绘制必须使用新的图像原点。
        // 命中测试（文档坐标）。动态控件优先于节点（对应原版 _on_preview_canvas_motion：
        // 命中动态控件时清空节点悬停候选）
        const float dx = (mouse.x - imgOrg.x) / st.canvas.zoom;
        const float dy = (mouse.y - imgOrg.y) / st.canvas.zoom;
        const bool pickVisible = !st.canvas.clipToCanvas || (dx >= 0 && dy >= 0 && dx < st.preview.imgW && dy < st.preview.imgH);
        st.canvas.dynHoverCands.clear();
        for (int i = static_cast<int>(st.canvas.dynGeom.size()) - 1; pickVisible && i >= 0; i--) {
            const DynGeom& g = st.canvas.dynGeom[i];
            if (g.r <= g.l || g.b <= g.t) continue;
            if (dx < g.l || dx > g.r || dy < g.t || dy > g.b) continue;
            bool dup = false;
            for (int c : st.canvas.dynHoverCands) {
                if (st.canvas.dynGeom[c].id == g.id) { dup = true; break; }
            }
            if (!dup) st.canvas.dynHoverCands.push_back(i);   // 晚者优先 + 按 id 去重
        }
        if (st.canvas.dynHoverIdx >= static_cast<int>(st.canvas.dynHoverCands.size())) st.canvas.dynHoverIdx = 0;
        const bool dynHovered = !st.canvas.dynHoverCands.empty();
        st.automation.lastHoverName = dynHovered
            ? st.search.dynRows[st.canvas.dynGeom[st.canvas.dynHoverCands[st.canvas.dynHoverIdx]].rowIndex].name
            : std::string();
        st.automation.lastHoverDocX = dx;
        st.automation.lastHoverDocY = dy;
        if (!dynHovered) {
            std::vector<int> cands;
            int preferred = -1;
            if (pickVisible) collectHitsAt(st, dx, dy, cands, preferred);
            // 候选列表变化才把悬停索引重置到「默认项」（原版语义）
            bool changed = (cands.size() != st.selection.hoverCands.size());
            for (size_t k = 0; !changed && k < cands.size(); k++) {
                if (cands[k] != st.selection.hoverCands[k]) changed = true;
            }
            (void)preferred;
            const int newIdx = pickHoverIndex(st, cands, changed);
            st.selection.hoverCands.swap(cands);
            st.selection.hoverIdx = (newIdx < 0) ? 0 : newIdx;
            if (!st.selection.hoverCands.empty()) {
                st.automation.lastHoverName = st.selection.hits[st.selection.hoverCands[st.selection.hoverIdx]].name;
            }
        } else {
            st.selection.hoverCands.clear();
        }
        // 「只命中根节点且它没有可渲染内容」按空白处理：不画悬停框，左键也不选中（见 isBlankCanvasHit）
        if (!dynHovered && isBlankCanvasHit(st)) {
            st.selection.hoverCands.clear();
            st.automation.lastHoverName.clear();
        }
        if (wheel != 0.0f && !ctrl) {
            if (dynHovered && st.canvas.dynHoverCands.size() > 1) {
                const int n = static_cast<int>(st.canvas.dynHoverCands.size());
                st.canvas.dynHoverIdx = ((st.canvas.dynHoverIdx + (wheel > 0.0f ? 1 : -1)) % n + n) % n;
            } else if (!dynHovered && st.selection.hoverCands.size() > 1) {
                // 滚轮：在重叠候选间轮换（与原版一致）
                const int n = static_cast<int>(st.selection.hoverCands.size());
                st.selection.hoverIdx = ((st.selection.hoverIdx + (wheel > 0.0f ? 1 : -1)) % n + n) % n;
            }
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f) ||
            ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f)) {
            st.canvas.pan.x += ImGui::GetIO().MouseDelta.x;
            st.canvas.pan.y += ImGui::GetIO().MouseDelta.y;
        }
        const int dynRow = dynHovered ? st.canvas.dynGeom[st.canvas.dynHoverCands[st.canvas.dynHoverIdx]].rowIndex : -1;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (dynHovered) selectDynamicRow(st, dynRow);
            // 节点树收起时不从预览图选节点，也不清空已有选中：保留选中状态，展开后再重新高亮。
            else if (!st.panels.nodePanelCollapsed) {
                if (!st.selection.hoverCands.empty()) {
                    selectHit(st, st.selection.hoverCands[st.selection.hoverIdx]);
                    st.panels.ensureTreeSelectionVisibleFrames = 2;
                }
                else clearSelection(st);   // 空白区域：取消选中
            }
        }
        // 右键「点击」（拖动距离很小）：命中动态控件→动态控件菜单，否则→节点菜单；拖动仍是平移
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
            ImGui::GetIO().MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] < 25.0f) {
            if (dynHovered) {
                selectDynamicRow(st, dynRow);
                st.search.dynCtxRequest = dynRow;
            } else if (!st.panels.nodePanelCollapsed && !st.selection.hoverCands.empty()) {
                selectHit(st, st.selection.hoverCands[st.selection.hoverIdx]);
                st.panels.ensureTreeSelectionVisibleFrames = 2;
                st.editing.ctxRequest = st.selection.hits[st.selection.hoverCands[st.selection.hoverIdx]].path;
            }
        }
    }
}

void reportCanvasHoverBatch(WorkspaceState& st, CanvasFrame& frame) {
    auto& imgOrg = frame.imgOrg;
    // 测试用：--hover-batch 给一批屏幕点，按当前视图换算成文档坐标后
    // 用与界面完全相同的规则算出默认悬停项并打印（供与 Python 复算比对）
    if (!st.automation.hoverBatch.empty() && !st.automation.hoverBatchDone) {
        st.automation.hoverBatchDone = true;
        size_t pos = 0;
        while (pos <= st.automation.hoverBatch.size()) {
            const size_t sep = st.automation.hoverBatch.find(';', pos);
            const std::string item = st.automation.hoverBatch.substr(
                pos, sep == std::string::npos ? std::string::npos : sep - pos);
            pos = (sep == std::string::npos) ? st.automation.hoverBatch.size() + 1 : sep + 1;
            const size_t comma = item.find(',');
            if (comma == std::string::npos) continue;
            const float sxp = static_cast<float>(std::atof(item.substr(0, comma).c_str()));
            const float syp = static_cast<float>(std::atof(item.substr(comma + 1).c_str()));
            const float ddx = (sxp - imgOrg.x) / st.canvas.zoom;
            const float ddy = (syp - imgOrg.y) / st.canvas.zoom;
            std::vector<int> bc;
            int bpref = -1;
            collectHitsAt(st, ddx, ddy, bc, bpref);
            std::printf("hover-batch screen=%.0f,%.0f doc=%.1f,%.1f cands=%d preferred=%s\n",
                        static_cast<double>(sxp), static_cast<double>(syp),
                        static_cast<double>(ddx), static_cast<double>(ddy),
                        static_cast<int>(bc.size()),
                        bpref < 0 ? "(none)" : st.selection.hits[bpref].name.c_str());
        }
        std::fflush(stdout);
    }
}

ImVec2 dxHoverTipPosition(const DxButtonHoverTip& tip, ImVec2 sourceMin, ImVec2 sourceMax,
                         ImVec2 safeMin, ImVec2 safeMax, ImVec2 size, float scale) {
    using Direction = pr::DxHoverTipAlignment;
    const float margin = 10.0f * scale;
    const ImVec2 min(safeMin.x + margin, safeMin.y + margin);
    const ImVec2 max(std::max(min.x, safeMax.x - margin - size.x),
                     std::max(min.y, safeMax.y - margin - size.y));
    const auto clamped = [&](double x, double y) {
        return ImVec2(float(std::clamp(x, double(min.x), double(max.x))),
                      float(std::clamp(y, double(min.y), double(max.y))));
    };
    if (tip.position == pr::DxHoverTipPosition::Fixed) {
        const auto overlaps = [&](ImVec2 at) {
            return at.x < sourceMax.x && at.x + size.x > sourceMin.x &&
                   at.y < sourceMax.y && at.y + size.y > sourceMin.y;
        };
        const auto fixed = clamped(safeMax.x - 52.0f * scale - size.x, safeMax.y - 90.0f * scale - size.y);
        if (!overlaps(fixed)) return fixed;
        const ImVec2 alternatives[] = {{fixed.x, sourceMin.y - size.y}, {fixed.x, sourceMax.y},
            {sourceMin.x - size.x, fixed.y}, {sourceMax.x, fixed.y}};
        for (const auto& candidate : alternatives) {
            const auto at = clamped(candidate.x, candidate.y);
            if (!overlaps(at)) return at;
        }
        return fixed;
    }

    constexpr int axes[][2] = {{-1,-1}, {0,-1}, {1,-1}, {-1,0}, {1,0}, {-1,1}, {0,1}, {1,1}, {0,0}};
    constexpr Direction autoDirections[] = {Direction::BottomRight, Direction::TopRight, Direction::BottomLeft,
        Direction::TopLeft, Direction::RightCenter, Direction::LeftCenter, Direction::BottomCenter, Direction::TopCenter};
    const float gap = 12.0f * scale;
    const auto coordinate = [&](int axis, float sourceStart, float sourceEnd, float length, float offset) {
        const double at = axis < 0 ? sourceStart - length - gap : axis > 0 ? sourceEnd + gap
            : (sourceStart + sourceEnd - length) * 0.5f;
        return at + double(offset) * scale;
    };
    ImVec2 best;
    double bestOverflow = std::numeric_limits<double>::infinity();
    const auto testDirection = [&](Direction direction) {
        const auto& axis = axes[int(direction) - int(Direction::TopLeft)];
        const double x = coordinate(axis[0], sourceMin.x, sourceMax.x, size.x, tip.offset.x);
        const double y = coordinate(axis[1], sourceMin.y, sourceMax.y, size.y, tip.offset.y);
        const double overflow = std::max(double(min.x) - x, 0.0) + std::max(x - max.x, 0.0) +
            std::max(double(min.y) - y, 0.0) + std::max(y - max.y, 0.0);
        if (overflow < bestOverflow) {
            bestOverflow = overflow;
            best = clamped(x, y);
        }
        return overflow == 0;
    };
    if (tip.direction != Direction::Auto && testDirection(tip.direction)) return best;
    for (auto direction : autoDirections) {
        if (testDirection(direction)) break;
    }
    return best;
}

bool drawCanvasContentTip(Application& app, WorkspaceState& st, const CanvasFrame& frame) {
    if (!st.hdProject || !frame.hovered || frame.inTopRuler || frame.inLeftRuler || frame.inRulerCorner ||
        frame.moveInteraction || frame.guideInteraction || st.canvas.moveDrag || st.canvas.guideDragAxis ||
        ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Right) ||
        st.selection.hoverCands.empty()) return false;

    const auto& hit = st.selection.hits[st.selection.hoverCands[st.selection.hoverIdx]];
    const auto hoverTip = dxButtonHoverTipAt(st, hit.itemIndex, st.automation.lastHoverDocX, st.automation.lastHoverDocY);
    const auto* fullText = hoverTip ? &hoverTip->text :
        labelFullTextTipAt(st, hit.itemIndex, st.automation.lastHoverDocX, st.automation.lastHoverDocY);
    if (!fullText) return false;
    const auto* end = fullText->data() + fullText->size();
    float wrapWidth = 360.0f * app.theme.scale;
    if (hoverTip) {
        const auto toScreen = [&](ImVec2 p) {
            return ImVec2(frame.imgOrg.x + p.x * st.canvas.zoom, frame.imgOrg.y + p.y * st.canvas.zoom);
        };
        const auto canvasEnd = toScreen(ImVec2(float(st.preview.imgW), float(st.preview.imgH)));
        ImVec2 safeMin(std::max(frame.viewPos.x, frame.imgOrg.x), std::max(frame.viewPos.y, frame.imgOrg.y));
        ImVec2 safeMax(std::min(frame.viewMax.x, canvasEnd.x), std::min(frame.viewMax.y, canvasEnd.y));
        if (safeMin.x >= safeMax.x || safeMin.y >= safeMax.y) {
            safeMin = frame.viewPos;
            safeMax = frame.viewMax;
        }
        const auto padding = ImGui::GetStyle().WindowPadding;
        const float scale = float(st.preview.previewRenderOptions.scale) * st.canvas.zoom;
        const ImVec2 available(std::max(1.0f, safeMax.x - safeMin.x - 20.0f * scale),
                               std::max(1.0f, safeMax.y - safeMin.y - 20.0f * scale));
        wrapWidth = std::clamp(available.x - 2.0f * padding.x, 1.0f, 400.0f * app.theme.scale);
        const auto textSize = ImGui::CalcTextSize(fullText->data(), end, false, wrapWidth);
        const ImVec2 size(std::min(available.x, textSize.x + 2.0f * padding.x),
                          std::min(available.y, textSize.y + 2.0f * padding.y));
        const bool followMouse = hoverTip->position == pr::DxHoverTipPosition::FollowMouse;
        const auto sourceMin = followMouse ? frame.mouse : toScreen(hoverTip->sourceMin);
        const auto sourceMax = followMouse ? frame.mouse : toScreen(hoverTip->sourceMax);
#ifdef EDITOR_ENABLE_GUI_TESTS
        st.automation.testControls["button-hover-tip-source"] = ImVec4(sourceMin.x, sourceMin.y, sourceMax.x, sourceMax.y);
#endif
        ImGui::SetNextWindowPos(dxHoverTipPosition(*hoverTip, sourceMin, sourceMax, safeMin, safeMax, size, scale),
                                ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), available);
    }

    if (ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(hoverTip ? ImGui::GetCursorPosX() + wrapWidth : wrapWidth);
        ImGui::TextUnformatted(fullText->data(), end);
        ImGui::PopTextWrapPos();
#ifdef EDITOR_ENABLE_GUI_TESTS
        if (hoverTip) {
            st.automation.buttonHoverTip = *fullText;
            const auto p = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
            st.automation.testControls["button-hover-tip"] = ImVec4(p.x, p.y, p.x + size.x, p.y + size.y);
        } else st.automation.labelFullTextTip = *fullText;
#endif
        ImGui::EndTooltip();
    }
    return true;
}

void drawCanvasOverlays(Application& app, WorkspaceState& st, CanvasFrame& frame, ImDrawList* dl, CanvasOverlayState& overlay) {
    auto& canvasPos = frame.canvasPos;
    auto& canvasSize = frame.canvasSize;
    auto& viewPos = frame.viewPos;
    auto& viewMax = frame.viewMax;
    auto& mouse = frame.mouse;
    auto& imgOrg = frame.imgOrg;
    auto& moveInteraction = frame.moveInteraction;
    auto& previewSelectionPath = overlay.previewSelectionPath;
    // 线框/名称叠加（近似；不影响渲染图与导出），画在高亮框之下
    if (st.canvas.clipToCanvas) dl->PushClipRect(overlay.previewClipMin, overlay.previewClipMax, true);

    if (st.canvas.showWireframe || st.canvas.showNames || st.preview.injectLua) {
        OverlayStats overlayStats;
        drawOverlayNode(st.preview.skeleton, 0, st, dl, imgOrg, st.canvas.zoom, overlayStats);
        drawDynamicLabels(st, dl, imgOrg, st.canvas.zoom, overlayStats.names);
    }
    // 悬停/选中高亮（文档坐标 → 屏幕）。配色/线型同原版：
    //   悬停 = HOVER_OUTLINE_COLOR "#ffffff"、width=2、dash=(4,2)，且**悬停项就是选中项时不画**
    //   选中 = SELECTION_OUTLINE_COLOR "#0099ff"、width=2（实线）
    const ImU32 kHoverColor = IM_COL32(0xff, 0xff, 0xff, 0xff);
    const ImU32 kSelectColor = IM_COL32(0x00, 0x99, 0xff, 0xff);
    auto toScreenRect = [&](float l, float t, float r, float b) {
        return std::pair<ImVec2, ImVec2>(ImVec2(imgOrg.x + l * st.canvas.zoom, imgOrg.y + t * st.canvas.zoom),
                                         ImVec2(imgOrg.x + r * st.canvas.zoom, imgOrg.y + b * st.canvas.zoom));
    };
    // 悬停标签：贴鼠标 (mouse+12)，深底 + 白边（对应 _draw_hover_label）
    auto hoverLabel = [&](const std::string& text) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
        float lx = std::min(std::max(viewPos.x + 4.0f, mouse.x + 12.0f),
                            viewMax.x - ts.x - 14.0f);
        float ly = std::min(std::max(viewPos.y + 4.0f, mouse.y + 12.0f),
                            viewMax.y - ts.y - 10.0f);
        const ImVec2 p(lx, ly);
        dl->AddRectFilled(p, ImVec2(p.x + ts.x + 8.0f, p.y + ts.y + 4.0f),
                          IM_COL32(0x11, 0x18, 0x20, 0xff));
        dl->AddRect(p, ImVec2(p.x + ts.x + 8.0f, p.y + ts.y + 4.0f), kHoverColor);
        dl->AddText(ImVec2(p.x + 4.0f, p.y + 2.0f), kHoverColor, text.c_str());
    };
    // 正在悬停或拖动辅助线时，光标旁的位置读数由辅助线占用（两者都贴光标，
    // 同时画会完全叠住）；节点/动态控件的悬停框照旧，只是不再写字。
    const bool guideLabelActive =
        st.canvas.showRuler && (st.canvas.guideHoverAxis != 0 || st.canvas.guideDragAxis != 0);
    const bool fullTextTip = drawCanvasContentTip(app, st, frame);
    if (!st.canvas.dynHoverCands.empty()) {
        // 动态控件悬停/选中（对应 _draw_dynamic_widget_hover_overlay / _draw_selected_dynamic_widget）
        const DynGeom& hg = st.canvas.dynGeom[st.canvas.dynHoverCands[st.canvas.dynHoverIdx]];
        const auto rect = toScreenRect(hg.l, hg.t, hg.r, hg.b);
        if (hg.rowIndex != st.search.selDyn) addDashedRect(dl, rect.first, rect.second, kHoverColor, 2.0f);
        const int n = static_cast<int>(st.canvas.dynHoverCands.size());
        std::string label = st.search.dynRows[hg.rowIndex].name;
        if (n > 1) label += " " + std::to_string(st.canvas.dynHoverIdx + 1) + "/" + std::to_string(n);
        if (!guideLabelActive) hoverLabel(label);
    } else if (!st.panels.nodePanelCollapsed && !st.selection.hoverCands.empty()) {
        const SelectionState::HitNode& hn = st.selection.hits[st.selection.hoverCands[st.selection.hoverIdx]];
        const bool hoverIsSelected =
            (!st.selection.selPath.empty() && st.selection.selPath == hn.path)
            || (st.selection.selHit >= 0 && st.selection.selHit < static_cast<int>(st.selection.hits.size())
                && st.selection.hits[st.selection.selHit].path == hn.path);
        if (!hoverIsSelected) {
            const auto rect = toScreenRect(hn.l, hn.t, hn.r, hn.b);
            std::printf("  hoverrect doc=%.1f,%.1f,%.1f,%.1f scr=%.1f,%.1f,%.1f,%.1f clip=%.0f,%.0f,%.0f,%.0f\n", static_cast<double>(hn.l), static_cast<double>(hn.t), static_cast<double>(hn.r), static_cast<double>(hn.b), static_cast<double>(rect.first.x), static_cast<double>(rect.first.y), static_cast<double>(rect.second.x), static_cast<double>(rect.second.y), static_cast<double>(canvasPos.x), static_cast<double>(canvasPos.y), static_cast<double>(canvasPos.x + canvasSize.x), static_cast<double>(canvasPos.y + canvasSize.y));
            addDashedRect(dl, rect.first, rect.second, kHoverColor, 2.0f);
        }
        const int n = static_cast<int>(st.selection.hoverCands.size());
        std::string label = hn.name;
        if (n > 1) label += " " + std::to_string(st.selection.hoverIdx + 1) + "/" + std::to_string(n);
        if (!guideLabelActive && !fullTextTip) hoverLabel(label);
    }
    // 已选中的动态控件框（蓝 #0099ff）
    for (const DynGeom& g : st.canvas.dynGeom) {
        if (g.rowIndex != st.search.selDyn) continue;
        const auto rect = toScreenRect(g.l, g.t, g.r, g.b);
        dl->AddRect(rect.first, rect.second, kSelectColor, 0.0f, 0, 2.0f);
        break;
    }
    // 节点树收起时不画选中框（选中状态保留，展开后重新显示）
    ImVec4 sfxRect;
    if (!st.panels.nodePanelCollapsed && selectedSfxReferenceRect(st, sfxRect)) {
        previewSelectionPath = st.selection.selPath;
        const auto rect = toScreenRect(sfxRect.x, sfxRect.y, sfxRect.z, sfxRect.w);
        dl->AddRect(rect.first, rect.second, kSelectColor, 0.0f, 0, 2.0f);
        char label[96];
        std::snprintf(label, sizeof(label), "特效参考范围 %.0f × %.0f", sfxRect.z-sfxRect.x, sfxRect.w-sfxRect.y);
        const ImVec2 size = ImGui::CalcTextSize(label);
        const ImVec2 textPos(std::clamp(rect.first.x, viewPos.x+4, std::max(viewPos.x+4,viewMax.x-size.x-4)),
            std::clamp(rect.first.y-size.y-4, viewPos.y+4, std::max(viewPos.y+4,viewMax.y-size.y-4)));
        dl->AddRectFilled(textPos, ImVec2(textPos.x+size.x,textPos.y+size.y), IM_COL32(25,25,30,220));
        dl->AddText(textPos, kSelectColor, label);
    } else if (!st.panels.nodePanelCollapsed && !(st.playback.sfxPlaying && st.playback.sfxSelectedId == st.selection.selectedNodeId)
               && st.selection.selHit >= 0 && st.selection.selHit < static_cast<int>(st.selection.hits.size())) {
        const SelectionState::HitNode& n = st.selection.hits[st.selection.selHit];
        previewSelectionPath = n.path;
        const auto rect = toScreenRect(n.l, n.t, n.r, n.b);
        dl->AddRect(rect.first, rect.second, kSelectColor, 0.0f, 0, 2.0f);
    }
    // 选中节点与当前悬停节点之间的控件/视觉测距，叠加在高亮框之上。
    if (!moveInteraction) drawMeasurementOverlay(app, st, dl, imgOrg, st.canvas.zoom);
    if (st.canvas.clipToCanvas) dl->PopClipRect();
    if (st.canvas.guides->visible) {
        const ImU32 guideColor = IM_COL32(0x38, 0xb8, 0xff, 0xff);
        const ImU32 guideHoverColor = IM_COL32(0x7f, 0xe0, 0xff, 0xff);
        const ImU32 guideDragColor = IM_COL32(0xff, 0xd0, 0x58, 0xff);
        // 位置以图像原点 imgOrg 为基准：缩放/平移后辅助线跟随图像，保持在预览图同一位置。
        // 悬停的线用更亮的颜色与更粗的线宽，表示此时按住可以拖动。
        for (int i = 0; i < static_cast<int>(st.canvas.guides->horizontal.size()); i++) {
            const float sy = imgOrg.y + st.canvas.guides->horizontal[i] * st.canvas.zoom;
            const bool hot = st.canvas.guideHoverAxis == 1 && st.canvas.guideHoverIndex == i;
            dl->AddLine(ImVec2(viewPos.x, sy), ImVec2(viewMax.x, sy),
                        hot ? guideHoverColor : guideColor, std::max(hot ? 2.0f : 1.0f, app.theme.scale));
        }
        for (int i = 0; i < static_cast<int>(st.canvas.guides->vertical.size()); i++) {
            const float sx = imgOrg.x + st.canvas.guides->vertical[i] * st.canvas.zoom;
            const bool hot = st.canvas.guideHoverAxis == 2 && st.canvas.guideHoverIndex == i;
            dl->AddLine(ImVec2(sx, viewPos.y), ImVec2(sx, viewMax.y),
                        hot ? guideHoverColor : guideColor, std::max(hot ? 2.0f : 1.0f, app.theme.scale));
        }
        if (st.canvas.guideDragAxis == 1) {
            const float sy = imgOrg.y + st.canvas.guideDragPosition * st.canvas.zoom;
            dl->AddLine(ImVec2(viewPos.x, sy), ImVec2(viewMax.x, sy), guideDragColor,
                        std::max(2.0f, app.theme.scale));
        } else if (st.canvas.guideDragAxis == 2) {
            const float sx = imgOrg.x + st.canvas.guideDragPosition * st.canvas.zoom;
            dl->AddLine(ImVec2(sx, viewPos.y), ImVec2(sx, viewMax.y), guideDragColor,
                        std::max(2.0f, app.theme.scale));
        }
        // 悬停或拖动时，在光标旁显示这条线所在的图像像素坐标（拖动中用实时位置，
        // 悬停用该线已保存的位置）。坐标口径与标尺刻度一致：图像左上角为原点。
        int guideBadgeAxis = 0;
        float guideBadgeValue = 0.0f;
        if (st.canvas.guideDragAxis != 0) {
            guideBadgeAxis = st.canvas.guideDragAxis;
            guideBadgeValue = st.canvas.guideDragPosition;
        } else if (st.canvas.guideHoverAxis == 1 &&
                   st.canvas.guideHoverIndex >= 0 &&
                   st.canvas.guideHoverIndex < static_cast<int>(st.canvas.guides->horizontal.size())) {
            guideBadgeAxis = 1;
            guideBadgeValue = st.canvas.guides->horizontal[st.canvas.guideHoverIndex];
        } else if (st.canvas.guideHoverAxis == 2 &&
                   st.canvas.guideHoverIndex >= 0 &&
                   st.canvas.guideHoverIndex < static_cast<int>(st.canvas.guides->vertical.size())) {
            guideBadgeAxis = 2;
            guideBadgeValue = st.canvas.guides->vertical[st.canvas.guideHoverIndex];
        }
        if (guideBadgeAxis != 0) {
            char badge[32];
            std::snprintf(badge, sizeof(badge), "%c %.0f", guideBadgeAxis == 1 ? 'Y' : 'X',
                          std::round(guideBadgeValue));
            hoverLabel(badge);
        }
    }
    if (st.canvas.clipToCanvas) dl->PushClipRect(overlay.previewClipMin, overlay.previewClipMax, true);
    drawMoveGizmo(app, st, dl, imgOrg);
    if (st.canvas.clipToCanvas) dl->PopClipRect();
}

void drawCanvasRulers(Application& app, WorkspaceState& st, CanvasFrame& frame, ImDrawList* dl) {
    auto& canvasPos = frame.canvasPos;
    auto& rulerSize = frame.rulerSize;
    auto& viewPos = frame.viewPos;
    auto& viewMax = frame.viewMax;
    auto& inRulerCorner = frame.inRulerCorner;
    auto& imgOrg = frame.imgOrg;
    if (st.canvas.showRuler) {
        const ImU32 rulerBg = IM_COL32(0x2a, 0x2a, 0x34, 0xff);
        const ImU32 rulerBorder = IM_COL32(0x56, 0x5c, 0x68, 0xff);
        const ImU32 rulerText = IM_COL32(0xb8, 0xc2, 0xd0, 0xff);
        dl->AddRectFilled(ImVec2(canvasPos.x, canvasPos.y), ImVec2(viewMax.x, viewPos.y), rulerBg);
        dl->AddRectFilled(ImVec2(canvasPos.x, viewPos.y), ImVec2(viewPos.x, viewMax.y), rulerBg);
        dl->AddLine(ImVec2(viewPos.x, viewPos.y), ImVec2(viewMax.x, viewPos.y), rulerBorder);
        dl->AddLine(ImVec2(viewPos.x, viewPos.y), ImVec2(viewPos.x, viewMax.y), rulerBorder);
        // 刻度数字步长：取 1/2/5×10ⁿ 中使 step×zoom ≥ kRulerLabelSpacingPx 的最小者，
        // 数字间距因此稳定在 80–200px（典型 ~100px）。小刻度取数字步长的 1/5，保留长短刻度交替。
        auto rulerStep = [](float pixelsPerUnit, float targetPx) {
            const float desired = targetPx / std::max(pixelsPerUnit, 1e-4f);
            const float power = std::pow(10.0f, std::floor(std::log10(std::max(desired, 1e-4f))));
            const float normalized = desired / power;
            return (normalized <= 1.0f ? 1.0f : normalized <= 2.0f ? 2.0f : normalized <= 5.0f ? 5.0f : 10.0f) * power;
        };
        auto rulerLabel = [](float value) {
            char text[32];
            std::snprintf(text, sizeof(text), "%.0f", std::round(value));
            return std::string(text);
        };
        // 数字用固定小字号绘制（不受界面其他字体影响），薄标尺带也放得下。
        ImFont* rulerFont = ImGui::GetFont();
        const float labelFontPx = kRulerLabelPx * app.theme.scale;
        const float xStep = rulerStep(st.canvas.zoom, kRulerLabelSpacingPx) / 5.0f;
        const float yStep = rulerStep(st.canvas.zoom, kRulerLabelSpacingPx) / 5.0f;
        const float xMin = (0.0f - imgOrg.x) / std::max(st.canvas.zoom, 1e-4f);
        const float xMax = (viewMax.x - imgOrg.x) / std::max(st.canvas.zoom, 1e-4f);
        const float yMin = (0.0f - imgOrg.y) / std::max(st.canvas.zoom, 1e-4f);
        const float yMax = (viewMax.y - imgOrg.y) / std::max(st.canvas.zoom, 1e-4f);
        const float topLabelY = canvasPos.y + std::max(0.0f, (rulerSize - labelFontPx) * 0.5f);
        dl->PushClipRect(ImVec2(viewPos.x, canvasPos.y), ImVec2(viewMax.x, viewPos.y), true);
        int xIndex = static_cast<int>(std::floor(xMin / xStep));
        for (float value = xIndex * xStep; value <= xMax + xStep * 0.5f; value += xStep, ++xIndex) {
            const float x = imgOrg.x + value * st.canvas.zoom;
            const bool major = xIndex % 5 == 0;
            const float tick = major ? rulerSize * 0.55f : rulerSize * 0.30f;
            dl->AddLine(ImVec2(x, viewPos.y), ImVec2(x, viewPos.y - tick), rulerText);
            if (major) dl->AddText(rulerFont, labelFontPx, ImVec2(x + 2.0f, topLabelY), rulerText,
                                   rulerLabel(value).c_str());
        }
        dl->PopClipRect();
        dl->PushClipRect(ImVec2(canvasPos.x, viewPos.y), ImVec2(viewPos.x, viewMax.y), true);
        int yIndex = static_cast<int>(std::floor(yMin / yStep));
        for (float value = yIndex * yStep; value <= yMax + yStep * 0.5f; value += yStep, ++yIndex) {
            const float y = imgOrg.y + value * st.canvas.zoom;
            const bool major = yIndex % 5 == 0;
            const float tick = major ? rulerSize * 0.55f : rulerSize * 0.30f;
            dl->AddLine(ImVec2(viewPos.x, y), ImVec2(viewPos.x - tick, y), rulerText);
            if (major) dl->AddText(rulerFont, labelFontPx, ImVec2(canvasPos.x + 2.0f, y - labelFontPx * 0.5f),
                                   rulerText, rulerLabel(value).c_str());
        }
        dl->PopClipRect();
        if (!st.canvas.guides->horizontal.empty() || !st.canvas.guides->vertical.empty()) {
            const ImVec2 cornerMax(viewPos.x, viewPos.y);
            dl->AddRectFilled(canvasPos, cornerMax, rulerBg);
            dl->AddRect(canvasPos, cornerMax, rulerBorder);
            const ImVec2 checkMin(canvasPos.x + rulerSize * 0.27f, canvasPos.y + rulerSize * 0.27f);
            const ImVec2 checkMax(canvasPos.x + rulerSize * 0.73f, canvasPos.y + rulerSize * 0.73f);
            dl->AddRect(checkMin, checkMax, rulerText, 2.0f, 0, std::max(1.0f, app.theme.scale));
            if (st.canvas.guides->visible) {
                dl->AddLine(ImVec2(checkMin.x + rulerSize * 0.08f, checkMin.y + rulerSize * 0.23f),
                            ImVec2(checkMin.x + rulerSize * 0.22f, checkMin.y + rulerSize * 0.38f), rulerText,
                            std::max(1.0f, app.theme.scale));
                dl->AddLine(ImVec2(checkMin.x + rulerSize * 0.22f, checkMin.y + rulerSize * 0.38f),
                            ImVec2(checkMin.x + rulerSize * 0.40f, checkMin.y + rulerSize * 0.13f), rulerText,
                            std::max(1.0f, app.theme.scale));
            }
            st.automation.testControls["guide-toggle"] = ImVec4(canvasPos.x, canvasPos.y, viewPos.x, viewPos.y);
            if (inRulerCorner) ImGui::SetTooltip("显示或隐藏辅助线（Ctrl+H）");
        }
    }
}

GpuPreview::View visiblePreviewRegion(const WorkspaceState& st, const CanvasFrame& frame, ImVec2 origin) {
    const auto& p = st.preview;
    const double zoom = st.canvas.zoom;
    const GpuPreview::View full{0, 0, double(p.imgW), double(p.imgH), 1};
    const bool large = p.gpuFrame && GpuPreview::needsViewport(p.previewRenderOptions);
    if (st.canvas.clipToCanvas && !large) return full;

    const auto& bounds = p.contentBounds;
    const double left = st.canvas.clipToCanvas ? 0 : std::min(0, bounds.x0);
    const double top = st.canvas.clipToCanvas ? 0 : std::min(0, bounds.y0);
    const double right = st.canvas.clipToCanvas ? p.imgW : std::max(double(p.imgW), double(bounds.x1) + 1);
    const double bottom = st.canvas.clipToCanvas ? p.imgH : std::max(double(p.imgH), double(bounds.y1) + 1);
    const double x = std::max(left, std::floor((frame.viewPos.x - origin.x) / zoom));
    const double y = std::max(top, std::floor((frame.viewPos.y - origin.y) / zoom));
    const double endX = std::min(right, std::ceil((frame.viewMax.x - origin.x) / zoom));
    const double endY = std::min(bottom, std::ceil((frame.viewMax.y - origin.y) / zoom));
    if (endX <= x || endY <= y) return {};
    const bool outside = x < 0 || y < 0 || endX > p.imgW || endY > p.imgH;
    if (!outside && !large) return full;

    GpuPreview::View view{x, y, endX - x, endY - y, 1, outside};
    // 普通预览沿用文档原始像素精度。远处节点或大画布只按屏幕需要的分辨率取样。
    if (large || view.width > 4096 || view.height > 4096) view.pixelScale = std::min(1., zoom);
    if (!p.gpuFrame && view.pixelScale < 1) {
        view.width = std::ceil(view.width * view.pixelScale) / view.pixelScale;
        view.height = std::ceil(view.height * view.pixelScale) / view.pixelScale;
    }
    return view;
}

void drawCanvasContent(Application& app, WorkspaceState& st, CanvasFrame& frame, CanvasOverlayState& overlay,
                       bool interactive = true) {
    auto& canvasPos = frame.canvasPos;
    auto& canvasSize = frame.canvasSize;
    auto& viewPos = frame.viewPos;
    auto& viewMax = frame.viewMax;
    auto& viewCenter = frame.viewCenter;
    auto& previewDrawList = overlay.previewDrawList;
    auto& previewOrigin = overlay.previewOrigin;
    auto& previewClipMin = overlay.previewClipMin;
    auto& previewClipMax = overlay.previewClipMax;
    auto& previewZoom = overlay.previewZoom;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y), true);
    // 棋盘底，示意透明区域
    dl->AddRectFilled(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y),
                      IM_COL32(0x14, 0x14, 0x18, 0xff));
    if (st.preview.hasImage && st.preview.srv != nullptr) {
        dl->PushClipRect(viewPos, viewMax, true);
        const float w = st.preview.imgW * st.canvas.zoom;
        const float h = st.preview.imgH * st.canvas.zoom;
        const ImVec2 p0(viewCenter.x + st.canvas.pan.x - w * 0.5f,
                        viewCenter.y + st.canvas.pan.y - h * 0.5f);
        const auto wanted = visiblePreviewRegion(st, frame, p0);
        if (interactive && st.hdProject) {
            const ImVec2 mouse((frame.mouse.x - p0.x) / st.canvas.zoom, (frame.mouse.y - p0.y) / st.canvas.zoom);
            const bool inCanvas = mouse.x >= 0 && mouse.x < st.preview.imgW && mouse.y >= 0 && mouse.y < st.preview.imgH;
            const bool dragging = st.canvas.moveDrag || st.canvas.guideDragAxis ||
                ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Right);
            const bool hovering = frame.hovered && !dragging && !frame.inTopRuler && !frame.inLeftRuler &&
                !frame.inRulerCorner && (!st.canvas.clipToCanvas || inCanvas);
            updateHoverFrameAnimation(app, st, hovering ? &mouse : nullptr, wanted);
        }
        if (interactive && wanted.width > 0 && !st.preview.previewInvalidated && st.preview.previewTree &&
            st.preview.visualProbeIndex && st.preview.visualProbeAtlas) {
            std::string error;
            if (setPreviewView(app, st, wanted, error)) st.preview.gpuViewError.clear();
            else if (error != st.preview.gpuViewError) {
                st.preview.gpuViewError = error;
                logLine(st, "可见区域绘制失败：" + error);
            }
        }
        if (st.canvas.clipToCanvas) dl->PushClipRect(p0, ImVec2(p0.x + w, p0.y + h), true);
        if (wanted.width > 0) {
            const auto region = displayedPreviewRect(st.preview);
            const ImVec2 from(p0.x + float(region.x * st.canvas.zoom), p0.y + float(region.y * st.canvas.zoom));
            const ImVec2 to(from.x + float(region.width * st.canvas.zoom), from.y + float(region.height * st.canvas.zoom));
            const bool premultiplied = st.preview.gpuFrame || st.preview.hasBackgroundBlur;
            if (premultiplied) {
                if (!st.preview.gpuPreview)
                    st.preview.gpuPreview = std::make_unique<GpuPreview>(app.platform.device, app.platform.context);
                dl->AddCallback(previewPremultipliedBlend, st.preview.gpuPreview.get());
            }
            dl->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(st.preview.srv)), from, to);
#ifdef EDITOR_ENABLE_GUI_TESTS
            if (!interactive && st.loading.keepDisplayedFrame)
                st.automation.testControls["retained-preview-image"] = ImVec4(from.x, from.y, to.x, to.y);
#endif
            if (premultiplied) dl->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
        }
        if (interactive) {
            // 树在画布之后处理输入，留住实际图像变换和裁剪区，供当帧补画悬停框。
            previewDrawList = dl;
            previewOrigin = p0;
            previewZoom = st.canvas.zoom;
            previewClipMin = dl->GetClipRectMin();
            previewClipMax = dl->GetClipRectMax();
        }
        if (st.canvas.clipToCanvas) dl->PopClipRect();
        frame.imgOrg = p0;
        if (interactive) {
            reportCanvasHoverBatch(st, frame);
            drawCanvasOverlays(app, st, frame, dl, overlay);
        }
        dl->PopClipRect();
        // Cocos 风格的画布边界：越界内容保持可见时，用紫色线框标出设计画布的实际范围。
        // 线框放在内容和叠加层之上，避免越界节点把边界线盖住。
        const ImU32 canvasBorder = IM_COL32(134, 12, 141, 255);
        dl->AddRect(p0, ImVec2(p0.x + w, p0.y + h), canvasBorder, 0.0f, 0,
                    std::max(1.0f, app.theme.scale));
    }
    drawCanvasRulers(app, st, frame, dl);
    dl->PopClipRect();
}

} // namespace

void drawPreviewLoadProgress(WorkspaceState& st) {
    const char* phase = "预览已排队…";
    switch (st.loading.phase) {
    case WorkspaceLoadPhase::Queued: break;
    case WorkspaceLoadPhase::Document: phase = "正在读取预制…"; break;
    case WorkspaceLoadPhase::Directory: phase = "正在读取预制目录…"; break;
    case WorkspaceLoadPhase::AssetIndex: phase = "正在准备资源索引…"; break;
    case WorkspaceLoadPhase::Layout: phase = "正在计算预制布局…"; break;
    case WorkspaceLoadPhase::Resources: phase = "正在准备预览资源…"; break;
    case WorkspaceLoadPhase::Pixels: phase = "正在绘制预览…"; break;
    case WorkspaceLoadPhase::Uploading: phase = "正在显示预览…"; break;
    }
    const float availableWidth = ImGui::GetContentRegionAvail().x;
    if (availableWidth <= 0.0f) return;
    const float width = std::min(availableWidth, ImGui::GetFontSize() * 22.0f);
    const float inset = (availableWidth - width) * 0.5f;
    if (inset > 0.0f) ImGui::Indent(inset);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    ImGui::TextUnformatted(phase);
    const auto& path = st.loading.previewPath.empty() ? st.pendingRestore : st.loading.previewPath;
    if (!path.empty()) ImGui::TextWrapped("%s", u8path(path).filename().u8string().c_str());
    ImGui::PopTextWrapPos();
    // 索引等待没有可用的总工作量，负数让 ImGui 绘制不定进度动画。
    ImGui::ProgressBar(-static_cast<float>(ImGui::GetTime() + 0.01), ImVec2(width, 0.0f));
    recordUiControl(st, "prefab-load-progress");
    if (inset > 0.0f) ImGui::Unindent(inset);
}

void drawCanvasPanel(Application& app, WorkspaceState& st, float availH, bool flushX, CanvasOverlayState& overlay) {
#ifdef EDITOR_ENABLE_GUI_TESTS
    st.automation.labelFullTextTip.clear();
    st.automation.buttonHoverTip.clear();
#endif
    const auto& style = ImGui::GetStyle();
    // 中：画布 + 工具条（宽度 0 = 吃满左列剩余宽度；节点树及属性栏已在左列宽度里扣除）
    // 同左列：本列是固定高度的容器，内容（工具条 + 吃满的画布）不需要滚动。不给这两个标志时，
    // 工具条那几行比列宽时内容会溢出，Shift+滚轮就变成横向滚动本列——预览图会跟着跳一下。
    // 有任一侧收起时：本列横向内边距清零，工具条行与预览区才能贴到窗口边缘。
    // 宽度仍传 0（吃满父内容区）——左列/本列的内边距已在收起侧清零，右缘正好落在窗口右边。
    if (flushX) ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, style.WindowPadding.y));
    ImGui::BeginChild("##canvascol", ImVec2(0.0f, availH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const bool previewPending = !st.loading.previewPath.empty();
    const auto zoomRequest = drawCanvasToolbar(app, st, previewPending ||
        (st.hdProject && st.editDocument->hasDocument() && !st.preview.visualProbeIndex));
    if (flushX) ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, style.WindowPadding.y));
    ImGui::BeginChild("##canvas", ImVec2(0, 0), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (previewPending) {
        st.panels.canvasFocused = false;
        app.referenceDropSurface = {};
        const ImVec2 canvasSize = ImGui::GetContentRegionAvail();
        if (!st.loading.keepDisplayedFrame && workspaceLoadProgressVisible(st)) {
            const float centerInset = std::max(0.0f,
                (canvasSize.y - ImGui::GetTextLineHeightWithSpacing() * 3.0f) * 0.5f);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + centerInset);
            drawPreviewLoadProgress(st);
        } else if (canvasSize.x > 1.0f && canvasSize.y > 1.0f) {
            // Keep presenting the last frame without hitting the resource cache or accepting input.
            auto frame = prepareCanvasFrame(app, st, ImGui::GetCursorScreenPos(), canvasSize, false);
            drawCanvasContent(app, st, frame, overlay, false);
        }
    } else {
        if (st.panels.focusCanvasPending) { ImGui::SetWindowFocus(); st.panels.focusCanvasPending = false; }
        st.panels.canvasFocused = ImGui::IsWindowFocused();
        if (st.panels.canvasFocused) st.panels.focusPanel = 2;
        st.panels.canvasKeyOwner = ImGui::GetCurrentWindow()->ID;
        if (st.panels.canvasFocused && !st.panels.navigationTextInputBlocked && st.panels.renameNodeId < 0 &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && !ImGui::GetDragDropPayload()) {
            for (ImGuiKey key : {ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_UpArrow, ImGuiKey_DownArrow})
                ImGui::SetKeyOwner(key, st.panels.canvasKeyOwner, ImGuiInputFlags_LockThisFrame);
        }
        const ImVec2 canvasPos = ImGui::GetCursorScreenPos();
        const ImVec2 canvasSize = ImGui::GetContentRegionAvail();
        if (canvasSize.x > 1.0f && canvasSize.y > 1.0f) {
            auto frame = prepareCanvasFrame(app, st, canvasPos, canvasSize);
            updateCanvasZoom(st, frame, zoomRequest);
            bool consumed = false;
            if (st.hdProject && st.preview.scroll.enabled && st.preview.hasImage) {
                const double x = (frame.mouse.x - frame.imgOrg.x) / st.canvas.zoom;
                const double y = st.preview.imgH - (frame.mouse.y - frame.imgOrg.y) / st.canvas.zoom;
                const bool inside = !st.canvas.clipToCanvas || (x >= 0 && y >= 0 && x <= st.preview.imgW && y <= st.preview.imgH);
                consumed = updateDxScrollPreview(app, st, inside && frame.hovered && !frame.inTopRuler &&
                    !frame.inLeftRuler && !frame.inRulerCorner, x, y);
            }
            if (consumed) frame.guideInteraction = true;
            else updateCanvasGuides(app, st, frame);
            updateCanvasSelection(st, frame);
            drawCanvasContent(app, st, frame, overlay);
        }
        if (ImGui::BeginPopup("##ruler_ctx")) {
            const bool hasGuides = !st.canvas.guides->horizontal.empty() || !st.canvas.guides->vertical.empty();
            if (ImGui::MenuItem("清除所有辅助线", nullptr, false, hasGuides)) {
                st.canvas.guides->horizontal.clear();
                st.canvas.guides->vertical.clear();
                finishGuideDrag(app, st, false);
                saveGuiState(app, st);
            }
            recordUiControl(st, "guide-clear");
            ImGui::EndPopup();
        }
        nodeContextMenu(app, st);      // 画布右键菜单（与节点树同一份）
        dynamicContextMenu(app, st);   // 画布右键命中动态控件时的菜单
    }
    ImGui::EndChild();   // ##canvas
    if (flushX) ImGui::PopStyleVar();
    ImGui::EndChild();   // ##canvascol
    if (flushX) ImGui::PopStyleVar();
}

void drawCanvasTreeHover(Application& app, WorkspaceState& st, const TreeHover& treeHover, const CanvasOverlayState& overlay) {
    auto& previewDrawList = overlay.previewDrawList;
    auto& previewOrigin = overlay.previewOrigin;
    auto& previewClipMin = overlay.previewClipMin;
    auto& previewClipMax = overlay.previewClipMax;
    auto& previewZoom = overlay.previewZoom;
    auto& previewSelectionPath = overlay.previewSelectionPath;
    // 向画布自身的绘制列表追加，既立即响应树悬停，也保持弹窗的正常遮挡顺序。
    const ImVec4& bounds = treeHover.bounds;
    if (previewDrawList && !treeHover.path.empty() && !st.panels.nodePanelCollapsed && (!st.panels.showInspector || st.panels.inspectorDocked) &&
        std::isfinite(bounds.x) && std::isfinite(bounds.y) &&
        std::isfinite(bounds.z) && std::isfinite(bounds.w) && bounds.z > bounds.x && bounds.w > bounds.y) {
        const bool selected = treeHover.path == st.selection.selPath;
        previewDrawList->PushClipRect(previewClipMin, previewClipMax, false);
        // 已经画过的蓝框不重复叠加；隐藏的选中节点则用骨架区域补画蓝框。
        if (!selected || treeHover.path != previewSelectionPath) {
            const ImVec2 a(previewOrigin.x + bounds.x * previewZoom, previewOrigin.y + bounds.y * previewZoom);
            const ImVec2 b(previewOrigin.x + bounds.z * previewZoom, previewOrigin.y + bounds.w * previewZoom);
            if (selected) previewDrawList->AddRect(a, b, IM_COL32(0x00, 0x99, 0xff, 0xff), 0.0f, 0, 2.0f);
            else addDashedRect(previewDrawList, a, b, IM_COL32(0xff, 0xff, 0xff, 0xff), 2.0f);
        }
        // 树悬停节点与选中节点之间的控件/视觉测距（画布悬停时画在那条路径上，这里补树悬停的）。
        if (st.canvas.showSpacing) {
            MeasureTarget selTarget, hoverTarget;
            if (resolveMeasurement(st, selTarget, hoverTarget) == MeasureSource::Tree) {
                drawMeasurementPair(app, previewDrawList, previewOrigin, previewZoom, selTarget, hoverTarget);
            }
        }
        previewDrawList->PopClipRect();
    }
}

}
