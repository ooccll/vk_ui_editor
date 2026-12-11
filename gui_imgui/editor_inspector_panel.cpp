#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_selection.h"
#include "editor_preview.h"
#include "editor_playback.h"
#include "editor_reference.h"
#include "editor_inspector_panel.h"
#include "editor_theme.h"
#include "editor_persistence.h"
#include "editor_edit_actions.h"
#include "editor_export.h"
#include "editor_test_driver.h"
#include "editor_layout.h"
#include "editor_ai_controller.h"
#include "editor_platform.h"
#include "dx_widget.h"
#include "layout_world.h"
#include <cmath>

namespace editor {

static void uploadInspectorPreview(Application& app, WorkspaceState& st, const pr::Image& image);
static void syncInspectorPreview(Application& app, WorkspaceState& st);

static std::string retargetDxWidget(WorkspaceState& st, inspector::EditDocument& document, int id,
                                   const std::string& path, const ordered_json& value) {
    const auto* tree = st.preview.previewTree.get();
    if (document.identity() != st.editDocument->identity() || !tree || st.preview.renderedRevision != st.editDocument->revision ||
        value.is_null() || document.value(id, path) == value) return document.set(id, path, value);
    const auto source = tree->byIdx.find(nodeOfComponent(document.doc.arr, id));
    const auto target = tree->byIdx.find(refId(value));
    if (source == tree->byIdx.end() || target == tree->byIdx.end()) return document.set(id, path, value);
    const auto& node = *source->second;
    for (const auto* ancestor = node.parent; ancestor; ancestor = ancestor->parent)
        if (ancestor == target->second) return document.set(id, path, value);

    const auto apply = [&](inspector::EditDocument& staged) -> std::string {
        if (auto error = staged.set(id, path, value); !error.empty()) return error;
        auto& widget = staged.doc.arr[id];
        if (widget.contains("_descendantBaseline")) {
            widget["_descendantBaseline"] = {{"x", node.posX}, {"y", node.posY},
                {"width", node.width}, {"height", node.height}};
        }
        pr::Bounds bounds;
        if (!pr::dxWidgetProjectedTargetBounds(node, *target->second, widget, bounds)) return {};
        const int flags = pr::widgetPositionAlignFlags(widget, true);
        const auto margin = [&](int bit, const char* field, const char* unit, double pixels, double span) {
            if (!(flags & bit)) return std::string{};
            const auto& absolute = pr::member(widget, unit);
            if (absolute.is_null() || pr::truthy(absolute)) return staged.set(id, std::string("/") + field, pixels);
            return span > 0 ? staged.set(id, std::string("/") + field, pixels / span) : std::string{};
        };
        const double width = node.width * std::fabs(node.scaleX);
        const double height = node.height * std::fabs(node.scaleY);
        const double left = node.posX - width * (node.scaleX < 0 ? 1 - node.anchorX : node.anchorX);
        const double bottom = node.posY - height * (node.scaleY < 0 ? 1 - node.anchorY : node.anchorY);
        for (const auto& error : {
            margin(8, "_left", "_isAbsLeft", left - bounds.left, bounds.width),
            margin(32, "_right", "_isAbsRight", bounds.left + bounds.width - left - width, bounds.width),
            margin(16, "_horizontalCenter", "_isAbsHorizontalCenter",
                   (left + width / 2) - (bounds.left + bounds.width / 2), bounds.width),
            margin(4, "_bottom", "_isAbsBottom", bottom - bounds.bottom, bounds.height),
            margin(1, "_top", "_isAbsTop", bounds.bottom + bounds.height - bottom - height, bounds.height),
            margin(2, "_verticalCenter", "_isAbsVerticalCenter",
                   (bottom + height / 2) - (bounds.bottom + bounds.height / 2), bounds.height)}) {
            if (!error.empty()) return error;
        }
        return {};
    };
    // A multi-selection already owns an isolated staging document.
    return &document == st.editDocument.get() ? document.applyAtomic(apply) : apply(document);
}

void releaseInspectorPreview(WorkspaceState& st) {
    if (st.preview.inspectorPreviewSrv) { st.preview.inspectorPreviewSrv->Release(); st.preview.inspectorPreviewSrv = nullptr; }
    if (st.preview.inspectorPreviewTex) { st.preview.inspectorPreviewTex->Release(); st.preview.inspectorPreviewTex = nullptr; }
}

static void uploadInspectorPreview(Application& app, WorkspaceState& st, const pr::Image& image) {
    releaseInspectorPreview(st);
    if (image.empty()) return;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(image.width); td.Height = static_cast<UINT>(image.height);
    td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{}; sd.pSysMem = image.pixels.data(); sd.SysMemPitch = static_cast<UINT>(image.width) * 4;
    if (FAILED(app.platform.device->CreateTexture2D(&td, &sd, &st.preview.inspectorPreviewTex))) return;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = td.Format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    if (FAILED(app.platform.device->CreateShaderResourceView(st.preview.inspectorPreviewTex, &sv, &st.preview.inspectorPreviewSrv)) ) releaseInspectorPreview(st);
}

static void syncInspectorPreview(Application& app, WorkspaceState& st) {
    pr::Image pssImage;
    auto& pssPicker = st.panels.inspectorUi.pssPicker();
    if (pssPicker.takeImage(pssImage)) uploadInspectorPreview(app, st,pssImage);
    if (pssPicker.isOpen()) {
        pssPicker.setTexture(reinterpret_cast<ImTextureID>(st.preview.inspectorPreviewSrv));
        return;
    }
    const auto info = st.panels.inspectorUi.previewInfo();
    if (info.serial != st.preview.inspectorPreviewSerial) {
        pr::Image image;
        uint64_t serial = st.preview.inspectorPreviewSerial;
        if (st.panels.inspectorUi.takePreviewImage(serial, image)) {
            uploadInspectorPreview(app, st, image);
            st.preview.inspectorPreviewSerial = serial;
        }
    }
    st.panels.inspectorUi.setPreviewTexture(reinterpret_cast<ImTextureID>(st.preview.inspectorPreviewSrv));
    const uint64_t generation = st.panels.inspectorUi.thumbnailGeneration();
    const auto keys = st.panels.inspectorUi.thumbnailKeys();
    const std::set<std::string> cached(keys.begin(), keys.end());
    for (auto it = st.preview.inspectorThumbnails.begin(); it != st.preview.inspectorThumbnails.end();) {
        if (generation != st.preview.inspectorThumbnailGeneration || !cached.count(it->first)) {
            it->second->Release(); it = st.preview.inspectorThumbnails.erase(it);
        } else ++it;
    }
    st.preview.inspectorThumbnailGeneration = generation;
    for (auto& item : st.panels.inspectorUi.takeThumbnailImages()) {
        if (item.generation != generation) continue;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = item.image.width; td.Height = item.image.height;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = item.image.pixels.data(); data.SysMemPitch = item.image.width * 4;
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* view = nullptr;
        if (SUCCEEDED(app.platform.device->CreateTexture2D(&td, &data, &texture))) {
            app.platform.device->CreateShaderResourceView(texture, nullptr, &view);
            texture->Release();
        }
        if (view) {
            auto& old = st.preview.inspectorThumbnails[item.uuid];
            if (old) old->Release();
            old = view;
        }
        st.panels.inspectorUi.setThumbnailTexture(item.uuid, generation, reinterpret_cast<ImTextureID>(view));
    }
}

// Capture the selected subtree in its laid-out world rectangle, then sample it in
// Button-local coordinates so rotation, mirrored scale and skew agree with hit testing.
static std::shared_ptr<void> captureButtonImage(Application& app, WorkspaceState& st, int id, ImVec2& size, std::string& error) {
    auto& preview = st.preview;
    if (!preview.previewTree || !preview.visualProbeIndex || !preview.visualProbeAtlas) { error="按钮预览尚未就绪"; return {}; }
    const auto found = preview.previewTree->byIdx.find(id);
    if (found == preview.previewTree->byIdx.end()) { error="找不到按钮节点"; return {}; }
    auto& n = *found->second;
    size = ImVec2(float(n.width),float(n.height));
    if (!(n.width>0 && n.height>0 && n.absWidth>0 && n.absHeight>0)) { error="按钮的显示尺寸为零"; return {}; }
    const double density=std::min(2.,1024./std::max(n.absWidth,n.absHeight));
    pr::Viewport view{density, -n.absLeft*density, -n.absBottom*density,
                      int(std::ceil(n.absWidth*density)), int(std::ceil(n.absHeight*density))};
    auto options=preview.previewRenderOptions;
    options.showBackground=false; options.dynamicOverlay=false; options.clip={};
    pr::RenderStats stats; pr::Image world;
    if (!pr::renderPreview(&n,*preview.visualProbeIndex,*preview.visualProbeAtlas,options,world,stats,error,&view)) return {};
    const double scale=std::min(2.,1024./std::max(n.width,n.height));
    pr::Image local(std::max(1,int(std::ceil(n.width*scale))),std::max(1,int(std::ceil(n.height*scale))));
    for (int y=0;y<local.height;++y) for (int x=0;x<local.width;++x) {
        const double lx=((x+0.5)/local.width-n.anchorX)*n.width, ly=(1-(y+0.5)/local.height-n.anchorY)*n.height;
        const double wx=n.worldAnchorX + n.linA*lx + n.linC*ly, wy=n.worldAnchorY + n.linB*lx + n.linD*ly;
        const int sx=int(std::floor(wx*density+view.offsetX)), sy=int(std::floor(view.imgH-wy*density-view.offsetY));
        if (sx>=0 && sx<world.width && sy>=0 && sy<world.height) std::copy_n(world.at(sx,sy),4,local.at(x,y));
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=local.width; desc.Height=local.height; desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.ArraySize=1; desc.MipLevels=1; desc.SampleDesc.Count=1; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{}; data.pSysMem=local.pixels.data(); data.SysMemPitch=local.width*4;
    ID3D11Texture2D* texture=nullptr; ID3D11ShaderResourceView* srv=nullptr;
    if (SUCCEEDED(app.platform.device->CreateTexture2D(&desc,&data,&texture))) {
        app.platform.device->CreateShaderResourceView(texture,nullptr,&srv); texture->Release();
    }
    if (!srv) { error="无法建立按钮底图"; return {}; }
    return std::shared_ptr<void>(srv,[](void* v){static_cast<ID3D11ShaderResourceView*>(v)->Release();});
}

void drawInspectorContents(Application& app, WorkspaceState& st) {
    if (st.hdProject && (!st.loading.previewPath.empty() ||
        (st.editDocument->hasDocument() && !st.preview.visualProbeIndex))) {
        ImGui::TextDisabled("预览就绪后显示节点属性");
        return;
    }
    syncInspectorPreview(app, st);
    if (st.panels.restoreInspectorScroll) {
        ImGui::SetNextWindowScroll(ImVec2(0, st.panels.inspectorScrollY));
        st.panels.restoreInspectorScroll = false;
    }
    ImGui::BeginChild("##inspector", ImVec2(0, 0));
    if (st.automation.inspectorScrollRequest >= 0) {
        ImGui::SetScrollY(st.automation.inspectorScrollRequest); st.automation.inspectorScrollRequest = -1;
    }
    if (TempReferenceNode* temp = tempReference(st, st.selection.selectedNodeId)) {
        const int id = temp->id;
        const std::string documentPath = st.reference.tempReferencePath;
        const auto* document = st.editDocument.get();
        const ordered_json values = {{"x", temp->x}, {"y", temp->y},
            {"width", temp->width}, {"height", temp->height},
            {"opacity", temp->opacity * 100.0f}};
        ImGui::BeginDisabled(bool(st.canvas.moveDrag) || aiDocumentBusy(app, st));
        st.panels.inspectorUi.drawReferenceProperties(documentPath + ":" + std::to_string(id), values, app.theme.scale,
            [&st, id, documentPath, document](const std::string& field, double value) -> std::string {
                auto* node = tempReference(st, id);
                if (!node || st.reference.tempReferencePath != documentPath || st.editDocument.get() != document)
                    return "临时参考图已失效";
                if (field == "x") node->x = float(value);
                else if (field == "y") node->y = float(value);
                else if (field == "width") node->width = float(value);
                else if (field == "height") node->height = float(value);
                else if (field == "opacity") node->opacity = float(value / 100.0);
                else return "未知参考图属性";
                st.preview.previewInvalidated = true;
                return {};
            });
        ImGui::TextWrapped("%s", temp->path.c_str());
        recordUiControl(st, "reference:path");
        if (ImGui::Button("删除临时参考图")) removeTempReference(st, id);
        recordUiControl(st, "reference:delete");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("此节点是临时节点，用来显示参考图，不会保存到prefab中");
        ImGui::EndDisabled();
        st.panels.inspectorScrollY = ImGui::GetScrollY();
        ImGui::EndChild();
        recordUiControl(st, "inspector-content");
        return;
    }
    // SFX 预览面板状态注入：仅在选中带 cc.SFX 的节点时提供播放/时间控件
    inspector::SfxPanelState sfxState;
    const auto selectedNode = selectedPreviewNode(st);
    if (selectedNode && selectedNode->getComponent("cc.SFX")) {
        sfxState.clientRoot = st.playback.sfxRoot.empty() ? resolveSfxRoot(app, st) : normalizeSfxRoot(st.playback.sfxRoot);
        if (app.session.sfxBackgroundStarted) sfxState.service = sessionSfxEngine(app, sfxState.clientRoot);
    }
    sfxState.workspace = st.workspaceId;
    sfxState.pickerOpened = [&st] {
        st.playback.sfxPlaying = false;
        // Closing the picker without changing the path must resume an interrupted prepare.
        st.playback.sfxPreparePending = !st.playback.sfxPrepared && st.playback.sfxBackendError.empty() &&
            !st.playback.sfxCandidate.pssPath.empty();
        if (st.playback.sfxPreparePending)
            st.playback.sfxRequested = st.playback.sfxWasRequested = false;
        if(st.playback.sfxService) st.playback.sfxService->cancel(st.workspaceId,++st.playback.sfxGeneration);
    };
    sfxState.pickerApplied = [&st] {
        invalidateSfxPreview(st);st.playback.sfxPlaying=st.playback.sfxRequested=st.playback.sfxWasRequested=false;
        st.playback.sfxNodeTimes[st.playback.sfxSelectedId]=0;st.playback.sfxIdentityKey.clear();st.playback.sfxReferenceBounds.clear();
        st.preview.previewInvalidated=true;
    };
    sfxState.selectedIsSfx = st.playback.sfxSelectedId >= 0;
    sfxState.nodeId = st.playback.sfxSelectedId;
    sfxState.rootReady = !st.playback.sfxRoot.empty();
    sfxState.prepared = st.playback.sfxPrepared;
    sfxState.failed = !st.playback.sfxBackendError.empty();
    sfxState.retryPreparation = [&st] { retrySfxPreparation(st); };
    sfxState.duration = std::max(0.1f, st.playback.sfxDuration);
    sfxState.warnings = &st.playback.sfxWarnings;
    sfxState.requested = &st.playback.sfxRequested;
    sfxState.retry = &st.playback.sfxRetry;
    sfxState.status = !st.playback.sfxService ? "未启动" : st.playback.sfxService->statusText();
    if (st.playback.sfxService && st.playback.sfxService->state() == pr::SfxPreviewState::ready)
        sfxState.status = st.playback.sfxPrepared ? "素材就绪" : "引擎就绪";
    if (sfxState.selectedIsSfx) {
        sfxState.playing = &st.playback.sfxPlaying;
        sfxState.time = &st.playback.sfxNodeTimes[st.playback.sfxSelectedId];
        sfxState.invalidated = &st.playback.sfxRequestDirty;
    }
    st.panels.inspectorUi.setSfxState(sfxState);
    std::vector<inspector::AnimationClipRow> animationRows;
    animationRows.reserve(st.playback.animationClips.size());
    for (const auto& entry : st.playback.animationClips) {
        animationRows.push_back({entry.ref, entry.name, entry.error, entry.available});
    }
    inspector::AnimationPanelState animationState;
    animationState.nodeId = st.playback.animationNode;
    animationState.selectedIsAnimation = st.playback.animationNode == st.selection.selectedNodeId;
    animationState.clips = &animationRows;
    animationState.activeRef = st.playback.animationRef;
    animationState.playing = st.playback.animationPlaying;
    animationState.playClip = [&st](const std::string& ref) { playAnimationClip(st, ref); };
    animationState.stopClip = [&st](const std::string& ref) { stopAnimationClip(st, ref); };
    st.panels.inspectorUi.setAnimationState(animationState);
    st.panels.inspectorUi.effectiveContentSize = [&st](int node) -> ordered_json {
        const auto& preview = st.preview;
        if (!preview.previewTree || preview.previewInvalidated || preview.renderedRevision != st.editDocument->revision)
            return nullptr;
        const auto found = preview.previewTree->byIdx.find(node);
        if (found == preview.previewTree->byIdx.end()) return nullptr;
        const auto& target = *found->second;
        if (!std::isfinite(target.width) || !std::isfinite(target.height)) return nullptr;
        return {{"__type__", "cc.Size"}, {"width", target.width}, {"height", target.height}};
    };
    st.panels.inspectorUi.captureButtonImage = [&app,&st](int id, ImVec2& size, std::string& error) {
        return captureButtonImage(app,st,id,size,error);
    };
    st.panels.inspectorUi.pickButtonMask = [&app](const std::string& initial) {
        return pickImageFile(app.platform.window,initial,true);
    };
    st.panels.inspectorUi.assetApplied = [&app, &st] {
        invalidateResourcePreviews(app, st, true);
    };
    st.panels.inspectorUi.nodeDragValid = [&app, &st](const NodeDragPayload& source) {
        return !isTempReference(st, source.node) && !aiDocumentBusy(app, st) && !st.canvas.moveDrag && validNodeDrag(st, source);
    };
    st.panels.inspectorUi.retargetDxWidget = [&st](inspector::EditDocument& document, int id,
                                                const std::string& path, const ordered_json& value) {
        return retargetDxWidget(st, document, id, path, value);
    };
    st.panels.inspectorUi.dxTogglePreviewOption = [&st](int id) {
        const auto& preview = st.preview;
        return preview.togglePreviewDocument.lock() == st.editDocument && preview.togglePreviewComponent == id &&
            preview.togglePreviewToken == st.editDocument->objectToken(id) ? preview.togglePreviewOption : -1;
    };
    st.panels.inspectorUi.setDxTogglePreviewOption = [&st](int id, int option) {
        auto& preview = st.preview;
        preview.togglePreviewDocument = st.editDocument;
        preview.togglePreviewComponent = id;
        preview.togglePreviewToken = st.editDocument->objectToken(id);
        preview.togglePreviewOption = option;
        preview.hoverFrames = {};
        preview.previewInvalidated = true;
    };
    st.panels.inspectorUi.revealNodeReference = [&st](inspector::EditDocument& document, int node, uint64_t token) {
        if (&document != st.editDocument.get() || !token || document.objectToken(node) != token) return;
        auto& reveal = st.panels.referenceReveal;
        reveal = {};
        reveal.document = st.editDocument;
        reveal.node = node; reveal.token = token; reveal.requested = true;
    };
    st.panels.inspectorUi.openDxStringPicker = [&st](int component) {
        requestDxLocalization(st, component);
    };
    st.panels.inspectorUi.openDxFontSchemePicker = [&app, &st](int component, const std::string& path, int current) {
        requestDxFontSchemePicker(app, st, component, path, current);
    };
    st.panels.inspectorUi.openDxNamedColorPicker = [&app, &st](int component, const std::string& path, const std::string& current) {
        requestDxNamedColorPicker(app, st, component, path, current);
    };
    st.panels.inspectorUi.dxSchemeInputImeBlocked = [&app] { return aiImeEnterBlocked(app); };
    ImGui::BeginDisabled(bool(st.canvas.moveDrag) || aiDocumentBusy(app, st));
    st.panels.inspectorUi.draw(*st.editDocument, st.selection.selectedNodeId, documentContextPath(st), app.theme.scale,
        app.session.componentClipboard, st.preview.visualProbeIndex, selectedNodeIds(st, st.selection.selectedNodeId));
    ImGui::EndDisabled();
    st.panels.inspectorScrollY = ImGui::GetScrollY();
    ImGui::EndChild();
    recordUiControl(st, "inspector-content");
}

void drawInspectorHeader(Application& app, WorkspaceState& st) {
    const auto& style = ImGui::GetStyle();
    const float gap = style.ItemSpacing.x;
    const bool hasEdits = st.editDocument->dirty() || st.panels.inspectorUi.hasDrafts();
    const float actionsWidth = ImGui::CalcTextSize("中").x + ImGui::CalcTextSize("英").x +
        style.FramePadding.x * 4 + gap + (hasEdits ? ImGui::CalcTextSize("保存").x + style.FramePadding.x * 2 + gap : 0);
    const float available = ImGui::GetContentRegionAvail().x;
    const float startX = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImColor(palette::kTextDim), "节点属性");
    recordUiControl(st, "inspector-title");
    if (available >= ImGui::CalcTextSize("节点属性").x + gap + actionsWidth)
        ImGui::SameLine(startX + available - actionsWidth);
    if (hasEdits) {
        ImGui::BeginDisabled(ccreatorExportBusy(app));
        if (ImGui::Button("保存")) st.editing.saveRequested = true;
        recordUiControl(st, "save");
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    auto languageButton = [&](const char* caption, const char* key, inspector::InspectorLanguage language) {
        const bool selected = app.session.inspectorLanguage == language;
        if (selected) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.36f, 0.69f, 1));
        ImGui::PushID(key);
        const bool clicked = ImGui::Button(caption);
        ImGui::PopID();
        recordUiControl(st, key);
        if (selected) ImGui::PopStyleColor();
        if (clicked && !selected) {
            app.session.inspectorLanguage = language;
            saveGuiState(app, st);
        }
    };
    languageButton("中", "inspector-language-zh", inspector::InspectorLanguage::Chinese);
    ImGui::SameLine();
    languageButton("英", "inspector-language-en", inspector::InspectorLanguage::English);
    st.panels.inspectorUi.setLanguage(app.session.inspectorLanguage);
    ImGui::Separator();
}

void drawLegacyInspectorPanel(Application& app, WorkspaceState& st, float height) {
    // 收起态不再单独画窄条：展开按钮移进预览工具条行（钉在窗口最右），左列由此可以一直铺到窗口右缘。
    if (st.panels.nodePanelCollapsed) {
        st.panels.inspectorUi.flush(*st.editDocument);
        return;
    }

    drawPanelSplitter(app, st, WidthPanel::Node, height);
    recordUiControl(st, "node-panel-splitter");
    ImGui::BeginChild("##nodepanel", ImVec2(st.panels.nodeLayoutW, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (st.panels.focusInspectorPending) {
        ImGui::SetWindowFocus();
        st.panels.focusInspectorPending = false;
    }
    st.panels.inspectorFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    if (st.panels.inspectorFocused) st.panels.focusPanel = 3;
    bool returnToTree = st.panels.showInspector &&
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_NoPopupHierarchy |
                               ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    if (returnToTree && st.panels.inspectorConflictClick) returnToTree = false;
    const bool hasEdits = st.editDocument->dirty() || st.panels.inspectorUi.hasDrafts();
    const auto& style = ImGui::GetStyle();
    const ImVec2 headerOrigin = ImGui::GetCursorPos();
    const float headerWidth = ImGui::GetContentRegionAvail().x;
    const float frame = ImGui::GetFrameHeight(), gap = style.ItemSpacing.x;
    const float toggleX = headerOrigin.x + headerWidth - frame;
    auto buttonWidth = [&](const char* caption) { return ImGui::CalcTextSize(caption).x + style.FramePadding.x * 2; };
    const float saveWidth = buttonWidth("保存"), backWidth = buttonWidth("返回");
    const float zhWidth = buttonWidth("中"), enWidth = buttonWidth("英");
    const float languageWidth = st.panels.showInspector ? zhWidth + enWidth + 2 * gap : 0;
    const float actionsWidth = frame + languageWidth + (hasEdits ? saveWidth + gap : 0);
    const bool wrapActions = st.panels.showInspector && headerWidth < backWidth + gap + actionsWidth;
    auto drawBack = [&] {
        if (ImGui::Button("返回")) returnToTree = true;
        recordUiControl(st, "back");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("返回节点树（Backspace，或在节点属性面板内单击鼠标右键；输入框编辑时优先删除文字）");
    };
    auto drawSave = [&] {
        ImGui::BeginDisabled(ccreatorExportBusy(app));
        if (ImGui::Button("保存")) st.editing.saveRequested = true;
        recordUiControl(st, "save");
        ImGui::EndDisabled();
    };
    if (st.panels.showInspector && !wrapActions) {
        drawBack();
        if (headerWidth >= backWidth + ImGui::CalcTextSize("节点属性").x + 2 * gap + actionsWidth) {
            ImGui::SameLine(); ImGui::TextColored(ImColor(palette::kTextDim), "节点属性");
            recordUiControl(st, "panel-title");
        }
    } else if (!st.panels.showInspector) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImColor(palette::kTextDim), "节点树");
        recordUiControl(st, "panel-title");
    }
    if (hasEdits && !wrapActions) {
        ImGui::SetCursorPos(ImVec2(toggleX - languageWidth - gap - saveWidth, headerOrigin.y));
        drawSave();
    }
    if (st.panels.showInspector) {
        auto languageButton = [&](const char* caption, const char* key, inspector::InspectorLanguage language, float x) {
            ImGui::SetCursorPos(ImVec2(x, headerOrigin.y));
            const bool selected = app.session.inspectorLanguage == language;
            if (selected) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.36f, 0.69f, 1));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.46f, 0.82f, 1));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.11f, 0.27f, 0.55f, 1));
            }
            ImGui::PushID(key);
            const bool clicked = ImGui::Button(caption);
            ImGui::PopID();
            recordUiControl(st, key);
            if (selected) ImGui::PopStyleColor(3);
            if (clicked && !selected) {
                app.session.inspectorLanguage = language;
                saveGuiState(app, st);
            }
        };
        languageButton("中", "inspector-language-zh", inspector::InspectorLanguage::Chinese, toggleX - languageWidth);
        languageButton("英", "inspector-language-en", inspector::InspectorLanguage::English, toggleX - enWidth - gap);
        st.panels.inspectorUi.setLanguage(app.session.inspectorLanguage);
    }
    ImGui::SetCursorPos(ImVec2(toggleX, headerOrigin.y));
    const bool collapse = ImGui::ArrowButton("##toggle-nodepanel", ImGuiDir_Right);
    recordUiControl(st, "node-panel-toggle");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("收起节点面板");
    if (wrapActions) {
        const float rowY = headerOrigin.y + frame + style.ItemSpacing.y;
        ImGui::SetCursorPos(ImVec2(headerOrigin.x, rowY));
        drawBack();
        if (hasEdits) {
            ImGui::SetCursorPos(ImVec2(headerOrigin.x + headerWidth - saveWidth, rowY));
            drawSave();
        }
    }
    ImGui::Separator();
    drawInspectorContents(app, st);
    st.panels.inspectorUi.flush(*st.editDocument);
    if (st.panels.inspectorUi.takePickerSearchHistoryDirty()) saveGuiState(app, st);
    if (returnToTree) returnToNodeTree(app, st);
    if (collapse) setNodePanelVisible(app, st, false);
    ImGui::EndChild();
    recordUiControl(st, "node-panel");
}
}
