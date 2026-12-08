#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_playback.h"
#include "editor_log.h"
#include "editor_reference.h"
#include "editor_selection.h"
#include "editor_search.h"
#include "editor_index_jobs.h"
#include "background_blur.h"
#include "dx_button.h"
#include "text_label.h"
#include "text_prepare.h"

namespace editor {

static bool forceFullPreview();
static NodeScreenRect subtreeScreenBounds(const pr::Node& node, const pr::Viewport& vp, const pr::AssetIndex& index);
static bool subtreeHasInvertedMask(pr::Node& node);

static std::optional<pr::DxTogglePreview> activeDxTogglePreview(const WorkspaceState& st) {
    const auto& preview = st.preview;
    const int id = preview.togglePreviewComponent;
    if (!st.hdProject || preview.togglePreviewOption < 0 || preview.togglePreviewOption > 7 ||
        preview.togglePreviewDocument.lock() != st.editDocument || !st.editDocument->validObject(id) ||
        preview.togglePreviewToken != st.editDocument->objectToken(id)) return std::nullopt;
    return pr::DxTogglePreview{nodeOfComponent(st.editDocument->doc.arr, id), preview.togglePreviewOption >= 4,
        static_cast<pr::DxToggleInteraction>(preview.togglePreviewOption % 4)};
}

void invalidateViewResourcePreview(WorkspaceState& view, bool keepPicker) {
    if (!keepPicker) view.panels.inspectorUi.invalidateAssets(true);
    view.preview.previewTextRaster.reset();
    view.preview.visualProbeAtlas.reset();
    view.preview.visualProbeIndex.reset();
    invalidateViewTexturePreview(view);
}

void invalidateViewTexturePreview(WorkspaceState& view) {
    if (view.preview.gpuPreview) view.preview.gpuPreview->invalidate();
    // A changed texture has no document dirty nodes to drive incremental rendering.
    view.preview.lastImage = pr::Image();
    view.preview.lastNodeRects.clear();
    view.preview.previewInvalidated = true;
}

void invalidateResourcePreviews(Application& app, WorkspaceState& fallback, bool keepActivePicker) {
    app.startupAssets = {};
    pr::AssetIndex::invalidateAll();
    invalidateWorkspaceSearchCatalog();
    if (app.sessionReady && !app.session.workspaces.empty()) {
        for (auto& view : app.session.workspaces)
            invalidateViewResourcePreview(*view, keepActivePicker && view.get() == &fallback);
    } else invalidateViewResourcePreview(fallback, keepActivePicker);
}

void releaseTexture(WorkspaceState& st) {
    if (st.preview.srv) { st.preview.srv->Release(); st.preview.srv = nullptr; }
    if (st.preview.tex) { st.preview.tex->Release(); st.preview.tex = nullptr; }
    st.preview.hasImage = false;
    st.preview.gpuFrame = false;
    st.preview.cpuView = {};
    st.preview.previewPixelsStale = false;
}

bool ensurePreviewPixels(WorkspaceState& st) {
    if (!st.preview.previewPixelsStale) return true;
    std::string error;
    const bool read=st.preview.gpuPreview && (!displaysFullCanvas(st.preview)
        ? st.preview.previewTree && st.preview.visualProbeIndex && st.preview.visualProbeAtlas &&
          st.preview.gpuPreview->renderImage(st.preview.previewTree->root,*st.preview.visualProbeIndex,*st.preview.visualProbeAtlas,
              st.preview.previewRenderOptions,st.preview.lastImage,error)
        : st.preview.gpuPreview->readback(st.preview.lastImage,error));
    if (!read) {
        st.preview.lastImage={};
        logLine(st,"[GPU] 读取画面失败："+error); return false;
    }
    st.preview.previewPixelsStale=false;
    return true;
}

bool cpuPreviewSizeSupported(const pr::RenderOptions& options) {
    const double width=options.canvasWidth*options.scale,height=options.canvasHeight*options.scale;
    return std::isfinite(width)&&std::isfinite(height)&&width>0&&height>0&&width<=16384&&height<=16384&&width*height<=64.*1024*1024;
}

void previewPremultipliedBlend(const ImDrawList*, const ImDrawCmd* cmd) {
    auto* renderer=static_cast<GpuPreview*>(cmd->UserCallbackData);
    renderer->bindPresentationBlend();
}

static bool uploadImage(Application& app, WorkspaceState& st, const pr::Image& image, const NodeScreenRect* dirty = nullptr) {
    if (image.empty()) return false;
    D3D11_TEXTURE2D_DESC existing{};
    if (st.preview.tex && !st.preview.gpuFrame) st.preview.tex->GetDesc(&existing);
    const bool sameSize = existing.Width == image.width && existing.Height == image.height;
    // 增量：尺寸未变且已有纹理时，只把脏区写回 GPU，避免重建整张纹理并整幅上传。
    if (dirty && sameSize && st.preview.cpuView.width == 0) {
        const int x0 = std::max(0, std::min(dirty->x0, image.width));
        const int x1 = std::max(0, std::min(dirty->x1, image.width));
        const int y0 = std::max(0, std::min(dirty->y0, image.height));
        const int y1 = std::max(0, std::min(dirty->y1, image.height));
        if (x1 <= x0 || y1 <= y0) return true;
        D3D11_BOX box{};
        box.left = static_cast<UINT>(x0);
        box.top = static_cast<UINT>(y0);
        box.front = 0;
        box.right = static_cast<UINT>(x1);
        box.bottom = static_cast<UINT>(y1);
        box.back = 1;
        const uint8_t* src = image.pixels.data() +
                             (static_cast<size_t>(y0) * image.width + x0) * 4;
        app.platform.context->UpdateSubresource(st.preview.tex, 0, &box, src, static_cast<UINT>(image.width) * 4, 0);
        return true;
    }
    // 尺寸未变且已有纹理时，沿用旧纹理整幅覆盖，避免重复 CreateTexture2D/创建 SRV
    // （同一会话内连续打开不同文件通常尺寸不变，几乎总能命中）。
    if (sameSize) {
        app.platform.context->UpdateSubresource(st.preview.tex, 0, nullptr, image.pixels.data(),
                                 static_cast<UINT>(image.width) * 4, 0);
        return true;
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(image.width);
    td.Height = static_cast<UINT>(image.height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{};
    sd.pSysMem = image.pixels.data();
    sd.SysMemPitch = static_cast<UINT>(image.width) * 4;
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(app.platform.device->CreateTexture2D(&td, &sd, &texture))) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = td.Format;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    ID3D11ShaderResourceView* srv = nullptr;
    if (FAILED(app.platform.device->CreateShaderResourceView(texture, &sv, &srv))) {
        texture->Release();
        return false;
    }
    if (st.preview.tex) st.preview.tex->Release();
    if (st.preview.srv) st.preview.srv->Release();
    st.preview.tex = texture;
    st.preview.srv = srv;
    return true;
}

GpuPreview::View displayedPreviewRect(const PreviewState& p) {
    if (p.gpuFrame) return p.gpuPreview->viewRect();
    if (p.cpuView.width > 0) return p.cpuView;
    return {0, 0, double(p.imgW), double(p.imgH), 1};
}

static bool isFullCanvas(const PreviewState& p, const GpuPreview::View& view) {
    return view.x == 0 && view.y == 0 && view.width == p.imgW && view.height == p.imgH && view.pixelScale == 1;
}

bool displaysFullCanvas(const PreviewState& p) {
    return isFullCanvas(p, displayedPreviewRect(p));
}

static bool drawPreviewView(Application& app, WorkspaceState& st, const GpuPreview::View& view, std::string& error) {
    auto& p = st.preview;
    pr::RenderStats stats;
    if (p.gpuFrame) {
        if (!p.gpuPreview->render(p.previewTree->root, *p.visualProbeIndex, *p.visualProbeAtlas,
                                  p.previewRenderOptions, stats, error, &view)) return false;
        if (p.tex != p.gpuPreview->texture()) {
            p.tex->Release();
            p.srv->Release();
            p.tex = p.gpuPreview->texture();
            p.srv = p.gpuPreview->view();
            p.tex->AddRef();
            p.srv->AddRef();
        }
        return true;
    }
    const bool full = isFullCanvas(p, view);
    pr::Image pixels;
    if (!full) {
        pr::Viewport vp;
        vp.imgW = int(std::round(view.width * view.pixelScale));
        vp.imgH = int(std::round(view.height * view.pixelScale));
        vp.scale = p.previewRenderOptions.scale * view.pixelScale;
        vp.offsetX = -view.x * view.pixelScale;
        vp.offsetY = vp.imgH + (view.y - p.imgH) * view.pixelScale;
        if (!pr::renderPreview(p.previewTree->root, *p.visualProbeIndex, *p.visualProbeAtlas,
                               p.previewRenderOptions, pixels, stats, error, &vp)) return false;
    }
    if (!uploadImage(app, st, full ? p.lastImage : pixels)) {
        error = "预览纹理上传失败";
        return false;
    }
    p.cpuView = full ? GpuPreview::View{} : view;
    return true;
}

bool setPreviewView(Application& app, WorkspaceState& st, const GpuPreview::View& view, std::string& error) {
    return view == displayedPreviewRect(st.preview) || drawPreviewView(app, st, view, error);
}

// 诊断开关（不改默认行为）：置 PREFAB_FORCE_FULL_PREVIEW=1 时属性编辑也走全量重绘，
// 用于对拍「增量局部重绘」与「全量重绘」的显示结果是否逐字节一致。

static bool forceFullPreview() {
    static const bool on = [] {
        const char* env = std::getenv("PREFAB_FORCE_FULL_PREVIEW");
        return env != nullptr && env[0] == '1';
    }();
    return on;
}

// ---------------- 增量重绘：脏区计算 ----------------
// 节点子树（含自身）屏幕包围盒的并集

static NodeScreenRect subtreeScreenBounds(const pr::Node& node, const pr::Viewport& vp, const pr::AssetIndex& index) {
    NodeScreenRect r;
    pr::nodeScreenBounds(node, vp, r.x0, r.y0, r.x1, r.y1, &index);
    for (const pr::Node* child : node.children) {
        const NodeScreenRect c = subtreeScreenBounds(*child, vp, index);
        r.x0 = std::min(r.x0, c.x0); r.y0 = std::min(r.y0, c.y0);
        r.x1 = std::max(r.x1, c.x1); r.y1 = std::max(r.y1, c.y1);
    }
    return r;
}

// 是否含启用的反相 cc.Mask：反相遮罩覆盖整个视口，脏区无法界定，只能整图重绘。

static bool subtreeHasInvertedMask(pr::Node& node) {
    pr::Comp* mask = node.getEnabledComponent("cc.Mask");
    if (mask != nullptr) {
        const ordered_json& data = mask->json();
        const ordered_json& inv = pr::member(data, "_N$inverted");
        if (inv.is_null() ? pr::truthy(pr::member(data, "_inverted")) : pr::truthy(inv)) return true;
    }
    for (const pr::Node* child : node.children)
        if (subtreeHasInvertedMask(*const_cast<pr::Node*>(child))) return true;
    return false;
}

// 收集主树每个节点的屏幕包围盒（Node::idx → 盒），供下一帧做几何 diff。
// 只记录 byIdx 中确有同一指针的节点，避免与注入子树（另一个 PrefabTree）的 idx 撞号。

void collectPreviewRects(const pr::Node& node, const pr::Viewport& vp, const std::map<int, pr::Node*>& byIdx,
                         const pr::AssetIndex& index, std::map<int, NodeScreenRect>& nodes,
                         NodeScreenRect& bounds, bool dynamicRoot) {
    NodeScreenRect r;
    pr::nodeScreenBounds(node, vp, r.x0, r.y0, r.x1, r.y1, &index);
    // 空容器参与选取和几何差异检测，但其尺寸无需扩展渲染纹理。动态根自身可绘制填充/边框。
    if (dynamicRoot || node.externalImage || std::any_of(node.comps.begin(), node.comps.end(), [](const pr::Comp& c) {
            return c.type == "cc.Sprite" || c.type == "cc.Label" || c.type == "cc.RichText" || c.type == "cc.SFX";
        })) {
        bounds.x0 = std::min(bounds.x0, r.x0); bounds.x1 = std::max(bounds.x1, r.x1);
        bounds.y0 = std::min(bounds.y0, r.y0); bounds.y1 = std::max(bounds.y1, r.y1);
    }
    const auto it = byIdx.find(node.idx);
    if (it != byIdx.end() && it->second == &node) nodes[node.idx] = r;
    for (const auto* child : node.children) collectPreviewRects(*child, vp, byIdx, index, nodes, bounds);
    for (const auto& child : node.dynamicChildren)
        if (child.node) collectPreviewRects(*child.node, vp, byIdx, index, nodes, bounds, true);
}

namespace {

NodeScreenRect intersectRect(const NodeScreenRect& a, const NodeScreenRect& b) {
    return {std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)};
}

void includeRect(std::optional<NodeScreenRect>& bounds, const NodeScreenRect& r) {
    if (!bounds) { bounds = r; return; }
    bounds->x0 = std::min(bounds->x0, r.x0); bounds->y0 = std::min(bounds->y0, r.y0);
    bounds->x1 = std::max(bounds->x1, r.x1); bounds->y1 = std::max(bounds->y1, r.y1);
}

struct FitBoundsCollector {
    const PreviewState& preview;
    const pr::Viewport& viewport;
    const NodeScreenRect canvas;
    static constexpr NodeScreenRect unbounded{INT_MIN, INT_MIN, INT_MAX, INT_MAX};
    std::optional<NodeScreenRect> bounds;
    std::vector<NodeScreenRect> items;

    void include(const NodeScreenRect& r) {
        if (r.x0 > r.x1 || r.y0 > r.y1) return;
        includeRect(bounds, r);
        items.push_back(r);
    }

    NodeScreenRect geometry(const pr::Node& node) const {
        const double l = node.absLeft * viewport.scale;
        const double t = viewport.imgH - (node.absBottom + node.absHeight) * viewport.scale;
        return {int(std::floor(l)), int(std::floor(t)),
                int(std::ceil(l + node.absWidth * viewport.scale)) - 1,
                int(std::ceil(t + node.absHeight * viewport.scale)) - 1};
    }

    void visit(pr::Node& node, NodeScreenRect clip, double inheritedOpacity) {
        const auto& options = preview.previewRenderOptions;
        if ((node.externalImage && !options.showReferenceImages) || options.hiddenNodes.count(node.idx) ||
            (!node.active && !options.forcedVisibleNodes.count(node.idx))) return;
        const double opacity = inheritedOpacity * (std::clamp(node.opacity, 0., 255.) / 255.);
        if (opacity <= .5) return;
        const auto box = geometry(node);
        if (const auto* mask = node.getEnabledComponent("cc.Mask")) {
            if (!pr::truthy(pr::firstNonNull(mask->json(), "_N$inverted", "_inverted")))
                clip = intersectRect(clip, box);
        }
        bool image = node.externalImage && !node.externalImage->empty();
        if (const auto* sprite = options.sprites ? node.sprite() : nullptr) {
            const auto& data = sprite->json();
            const auto uuid = pr::strOr(pr::member(pr::member(data, "_spriteFrame"), "__uuid__"), "");
            const bool emptyFill = pr::intOr(pr::member(data, "_type"), 0) == 3 &&
                pr::numOr(pr::member(data, "_fillRange"), 1.) == 0.;
            image |= !emptyFill && preview.visualProbeIndex && preview.visualProbeIndex->resolveSpriteFrame(uuid);
        }
        if (image && node.width > 0 && node.height > 0) include(intersectRect(box, clip));
        if (options.showText) {
            auto hasText = [](const pr::Comp* component) {
                return component && pr::truthy(pr::firstNonNull(component->json(), "_N$string", "_string"));
            };
            if (hasText(node.label()) || hasText(node.richText())) {
                NodeScreenRect text;
                pr::nodeScreenBounds(node, viewport, text.x0, text.y0, text.x1, text.y1,
                                     preview.visualProbeIndex.get());
                include(intersectRect(text, clip));
            }
        }
        // SFX 输出为文档画布空间的独立帧，粒子可越过节点几何与遮罩。
        if (options.sfxEnabled && !options.sfxRoot.empty() && (options.sfxAllNodes || options.sfxNodeId == node.idx) &&
            (!options.sfxExternalFrame || (options.sfxFrame && !options.sfxFrame->empty()))) {
            const auto* sfx = node.getEnabledComponent("cc.SFX");
            if (sfx && pr::truthy(pr::member(sfx->json(), "pssPath"))) include(canvas);
        }
        for (auto* child : node.children) visit(*child, clip, opacity);
        if (options.lua) for (const auto& child : node.dynamicChildren) {
            if (!child.node) continue;
            // 动态根及其调试边框在渲染时脱离宿主遮罩。
            if (options.dynamicOverlay) include(geometry(*child.node));
            visit(*child.node, unbounded, opacity);
        }
    }
};

std::vector<NodeScreenRect> fitSampleRegions(const FitBoundsCollector& scene) {
    const auto& bounds = *scene.bounds;
    const int64_t width = int64_t(bounds.x1) - bounds.x0 + 1;
    const int64_t height = int64_t(bounds.y1) - bounds.y0 + 1;
    if (width <= 8192 && height <= 8192 && width * height <= 4 * 1024 * 1024) return {bounds};

    // 跳过绘制项之间的大片空白，每个块只测量该块内有内容的矩形。
    constexpr int side = 2048;
    constexpr size_t maxRegions = 64;
    const auto tile = [](int pixel) { return int(std::floor(double(pixel) / side)); };
    std::map<std::pair<int, int>, std::optional<NodeScreenRect>> occupied;
    for (const auto& item : scene.items) {
        for (int y = tile(item.y0); y <= tile(item.y1); ++y) {
            for (int x = tile(item.x0); x <= tile(item.x1); ++x) {
                const NodeScreenRect cell{x * side, y * side, x * side + (side - 1), y * side + (side - 1)};
                includeRect(occupied[{x, y}], intersectRect(cell, item));
                if (occupied.size() > maxRegions) return {};
            }
        }
    }
    std::vector<NodeScreenRect> regions;
    int64_t pixels = 0;
    for (const auto& entry : occupied) {
        const auto& r = *entry.second;
        pixels += int64_t(r.x1 - r.x0 + 1) * (r.y1 - r.y0 + 1);
        if (pixels > 16 * 1024 * 1024) return {};
        regions.push_back(r);
    }
    return regions;
}

void tightenToVisiblePixels(FitBoundsCollector& scene) {
    const auto& preview = scene.preview;
    if (!scene.bounds || !preview.visualProbeIndex || !preview.visualProbeAtlas) return;
    auto options = preview.previewRenderOptions;
    if (options.sfxEnabled && !options.sfxExternalFrame) return;
    const auto regions = fitSampleRegions(scene);
    // 超过总预算时沿用几何范围，避免降采样漏掉远处细线或小图。
    if (regions.empty()) return;
    options.showBackground = false;
    options.sfxWarnings = nullptr;
    auto gpu = preview.gpuFrame ? preview.gpuPreview->createOffscreenRenderer() : nullptr;
    auto* root = preview.previewTree->root;
    std::optional<NodeScreenRect> visible;
    for (const auto& r : regions) {
        const int width = r.x1 - r.x0 + 1, height = r.y1 - r.y0 + 1;
        const double x = r.x0, y = r.y0;
        pr::Image image;
        pr::RenderStats stats;
        std::string error;
        if (gpu) {
            const GpuPreview::View region{x, y, double(width), double(height), 1, true};
            if (!gpu->render(root, *preview.visualProbeIndex, *preview.visualProbeAtlas, options, stats, error, &region) ||
                !gpu->readback(image, error)) return;
        } else {
            const pr::Viewport vp{options.scale, -x, height + y - preview.imgH, width, height};
            options.clip = {true, 0, 0, width, height};
            if (!pr::renderPreview(root, *preview.visualProbeIndex, *preview.visualProbeAtlas, options,
                                   image, stats, error, &vp) || !error.empty()) return;
        }
        NodeScreenRect pixels;
        if (pr::alphaBounds(image, 1, pixels.x0, pixels.y0, pixels.x1, pixels.y1))
            includeRect(visible, {r.x0 + pixels.x0, r.y0 + pixels.y0, r.x0 + pixels.x1, r.y0 + pixels.y1});
    }
    scene.bounds = visible;
}

} // namespace

NodeScreenRect previewFitBounds(const PreviewState& preview, bool includeOverflow) {
    const NodeScreenRect canvas{0, 0, preview.imgW - 1, preview.imgH - 1};
    if (!includeOverflow || !preview.previewTree || !preview.previewTree->root) return canvas;

    auto& cached = preview.fitBounds;
    if (cached.frameSerial == preview.frameSerial) return cached.bounds;

    const pr::Viewport vp{preview.previewRenderOptions.scale, 0, 0, preview.imgW, preview.imgH};
    FitBoundsCollector scene{preview, vp, canvas};
    scene.visit(*preview.previewTree->root, FitBoundsCollector::unbounded, 255.);
    // 只有几何范围超出画布时，才需要测量透明边缘以确定实际越界的像素。
    if (scene.bounds && intersectRect(*scene.bounds, canvas) != *scene.bounds) {
        try {
            tightenToVisiblePixels(scene);
        } catch (const std::bad_alloc&) {
            // 保留几何结果，适配操作仍可完成。
        }
    }
    includeRect(scene.bounds, canvas);
    cached = {preview.frameSerial, *scene.bounds};
    return cached.bounds;
}

namespace {

struct PreviewRenderFrame {
    bool untitled = false;
    std::string abs;
    bool captureMovePlacement = false, keepMoveAnchor = false;
    double moveRootX = 0, moveRootY = 0;
    ULONGLONG t0 = 0;
    std::chrono::steady_clock::time_point cpuStart;
    bool animationOnlyFrame = false;
    bool collectLayoutSources = false;
    prefab_ai::StaticLayoutSources layoutSources;
    pr::PrefabTree* tree = nullptr;
    std::string err;
    bool sameDocument = false;
    std::shared_ptr<inspector::EditDocument> next;
    ordered_json renderDocument, layoutDocument;
    pr::AnimationApplyReport animationReport;
    bool animationOverridesReady = false;
    uint64_t inputRevision = 0;
    float keepZoom = 0;
    bool keepFitPending = false;
    ImVec2 keepPan{};
    int keepSelectionId = -1;
    std::map<int, uint64_t> keepNodeSelection;
    int keepAnchor = -1;
    uint64_t keepAnchorToken = 0;
    int keepPendingClick = -1;
    uint64_t keepPendingToken = 0;
    int keepTreeVisibleFrames = 0;
    pr::PipelineOptions po;
    pr::Bounds widgetCanvas;
    std::vector<pr::Diagnostic> layoutDiagnostics;
    std::vector<pr::DxLocalizationDependency> dxLocalizationDependencies;
    std::shared_ptr<const pr::AssetIndex> indexRef;
    pr::AtlasCache* atlas = nullptr;
    pr::RenderOptions ro;
    int sfxSelId = -1;
    pr::Viewport vp;
    std::map<int, NodeScreenRect> nodeRects;
    bool incremental = false;
    NodeScreenRect dirty;
    pr::Image fresh;
    pr::RenderStats stats;
    bool gpuRendered = false;
};

bool preparePreviewDocument(Application& app, WorkspaceState& st, PreviewRenderFrame& frame, const std::string& requestedPath, bool pinMovePlacement) {
    frame.untitled = requestedPath.empty() && st.editDocument->isUntitled();
    if (requestedPath.empty() && !frame.untitled) return false;
    frame.abs = frame.untitled ? documentContextPath(st) : requestedPath;
    switchTempReferenceDocument(st, frame.abs);
    const bool keepMovePlacement = frame.untitled || samePrefabPath(frame.abs, st.currentAbs);
    const bool sameMoveDocument = samePrefabPath(frame.abs, st.canvas.movePlacementPath);
    frame.captureMovePlacement = (st.canvas.moveToolEnabled || pinMovePlacement) &&
        (!sameMoveDocument || !st.canvas.movePlacementReady);
    frame.keepMoveAnchor = frame.captureMovePlacement && keepMovePlacement && st.preview.previewTree && st.preview.previewTree->root;
    frame.moveRootX = frame.keepMoveAnchor ? st.preview.previewTree->root->worldAnchorX : 0;
    frame.moveRootY = frame.keepMoveAnchor ? st.preview.previewTree->root->worldAnchorY : 0;
    if (!keepMovePlacement) finishMoveDrag(st);
    if (!sameMoveDocument) st.canvas.movePlacementReady = false;
    frame.t0 = GetTickCount64();
    frame.cpuStart = std::chrono::steady_clock::now();
    frame.animationOnlyFrame = st.playback.animationEnabled && st.playback.animationNodeTimes[st.playback.animationNode] > 0
        && st.preview.renderedRevision == st.editDocument->revision;
    // 预览树常驻 WorkspaceState：测距的视觉边界按需探测，缓存要能跨帧复用，而探测需要
    // Node*（经 tree.byIdx 取），故树不能随本函数返回而销毁。每次渲染重建一棵新树。
    st.preview.previewTree = std::make_unique<pr::PrefabTree>();
    st.preview.visualBounds.clear();   // 树重建 → 旧的像素边界全部失效
    st.preview.layoutSources=prefab_ai::StaticLayoutSources{};
    frame.tree = &(*st.preview.previewTree);
    frame.err = std::string{};
    frame.sameDocument = frame.untitled || (samePrefabPath(frame.abs, st.currentAbs) && st.editDocument->hasDocument());
    frame.next = frame.sameDocument ? st.editDocument : acquireDocument(app, frame.abs, frame.err);
    if (!frame.next) { logLine(st, "[错误] " + frame.err); return false; }
    // 动画只作用于本帧的内存副本。这样 Inspector 的属性编辑、撤销/重做和保存
    // 仍然针对原始文档，预览不会把采样后的关键帧写回 Prefab。
    frame.renderDocument = frame.next->doc.arr;
    frame.layoutDocument = frame.next->doc.arr;
    frame.animationReport = pr::AnimationApplyReport{};
    frame.animationOverridesReady = false;
    return true;
}

void preparePreviewAnimation(WorkspaceState& st, PreviewRenderFrame& frame) {
    const int selectedAnimationNode = st.selection.selectedNodeId;
    const auto selectedAnimationRefs = animationClipRefs(frame.renderDocument, selectedAnimationNode, st.hdProject);
    const std::string selectedAnimationListKey = animationClipListKey(selectedAnimationRefs);
    if (selectedAnimationNode != st.playback.animationNode || selectedAnimationListKey != st.playback.animationClipListKey) {
        st.playback.animationNode = selectedAnimationNode;
        st.playback.animationClipListKey = selectedAnimationListKey;
        st.playback.animationClips.clear();
        st.playback.animationPlaying = false;
        st.playback.animationEnabled = false;
        st.playback.animationRef.clear();
        st.playback.animationPath.clear();
        st.playback.animationError.clear();
        st.playback.animationClip = ordered_json();
        st.playback.animationInfo = pr::AnimationClipInfo{};
        st.playback.animationNodeTimes[selectedAnimationNode] = 0.0f;
        rebuildAnimationClipList(st, frame.abs, selectedAnimationRefs);
    }
    AnimationClipEntry* activeAnimation = findAnimationClip(st, st.playback.animationRef);
    if (activeAnimation == nullptr || !activeAnimation->available) {
        st.playback.animationPlaying = false;
        st.playback.animationEnabled = false;
        st.playback.animationRef.clear();
        st.playback.animationClip = ordered_json();
        st.playback.animationInfo = pr::AnimationClipInfo{};
        st.playback.animationError.clear();
    } else {
        st.playback.animationEnabled = true;
        st.playback.animationClip = activeAnimation->clip;
        st.playback.animationInfo = activeAnimation->info;
        st.playback.animationPath = activeAnimation->path;
        st.playback.animationError = activeAnimation->error;
    }
    const float animationTime = st.playback.animationNodeTimes[st.playback.animationNode];
    // 进入带动画节点时保留静态编辑画面。只有点击播放，或已经在时间轴上
    // 定位/暂停到非零时间，才把 AnimationClip 采样结果叠加到预览树；
    // 这样开场关键帧为空的动画不会遮住节点原本的编辑画面。
    const bool applyAnimation = st.playback.animationEnabled &&
        (st.playback.animationPlaying || animationTime > 0.000001f);
    if (applyAnimation) {
        const float time = animationTime;
        std::string animationError;
        if (!pr::applyAnimationClip(frame.renderDocument, st.playback.animationClip, time,
                                    st.playback.animationInfo, frame.animationReport, animationError,
                                    selectedAnimationNode)) {
            st.playback.animationError = animationError;
        } else {
            frame.animationOverridesReady = true;
            if (st.playback.animationError.empty() && !frame.animationReport.warnings.empty()) {
                st.playback.animationError = frame.animationReport.warnings.front();
            }
        }
    }
}

bool preparePreviewLayout(Application& app, WorkspaceState& st, PreviewRenderFrame& frame) {
    const auto& document = frame.animationOverridesReady ? frame.layoutDocument : frame.renderDocument;
    frame.inputRevision = frame.next->revision;
    frame.keepZoom = st.canvas.zoom;
    frame.keepFitPending = st.canvas.fitPending;
    frame.keepPan = st.canvas.pan;
    frame.keepSelectionId = frame.sameDocument ? st.selection.selectedNodeId : -1;
    frame.keepNodeSelection = st.selection.selectedNodes;
    frame.keepAnchor = st.selection.selectionAnchor;
    frame.keepAnchorToken = st.selection.selectionAnchorToken;
    frame.keepPendingClick = st.selection.pendingSelectionClick;
    frame.keepPendingToken = st.selection.pendingSelectionToken;
    frame.keepTreeVisibleFrames = st.panels.ensureTreeSelectionVisibleFrames;
    if (true) {
    pr::ProfScope _p("gui.loadPrefabTree");
    if (!pr::parsePrefabTreeData(document, (*frame.tree), frame.err)) {
        logLine(st, "[错误] " + frame.err);
        return false;
    }
    if (!frame.sameDocument && st.editDocument->hasDocument()) {
        st.selection.hiddenNodes.clear(); st.selection.forcedVisibleNodes.clear();
    }
    broadcastDocumentChanges(app);
    }
    frame.po = pr::PipelineOptions{};
    frame.po.dxLocale = st.preview.dxLocale;
    frame.po.dxFontSizeOffset = st.preview.dxFontSizeOffset;
    if (frame.next == st.editDocument) frame.po.dxTogglePreview = activeDxTogglePreview(st);
    frame.po.dxLocalizationDependencies = &frame.dxLocalizationDependencies;
    if (st.hdProject) frame.po.diagnostics = &frame.layoutDiagnostics;
    if (st.hdProject && frame.animationOverridesReady) frame.po.widgetCanvas = &frame.widgetCanvas;
    frame.po.hiddenPreviewNodes = st.selection.hiddenNodes;
    frame.po.forcedVisiblePreviewNodes = st.selection.forcedVisibleNodes;
    if (!resolveGameFont(app.gameFont, frame.abs, frame.po.previewFont, frame.err)) {
        app.gameFontError = frame.err;
        logLine(st, "[字体] " + frame.err);
        return false;
    }
    frame.indexRef = pr::AssetIndex::forPrefab(frame.abs);
    // Keep the atlas alive across redraws, including bitmap-font page lookups during layout.
    if (st.preview.visualProbeIndex != frame.indexRef || !st.preview.visualProbeAtlas) {
        st.preview.visualProbeIndex = frame.indexRef;
        st.preview.visualProbeAtlas = std::make_unique<pr::AtlasCache>(*frame.indexRef);
    }
    frame.atlas = st.preview.visualProbeAtlas.get();
    if (st.hdProject) frame.po.textureDependencies = frame.atlas;
    frame.po.canvasW = static_cast<double>(st.canvas.previewCanvasWidth);
    frame.po.canvasH = static_cast<double>(st.canvas.previewCanvasHeight);
    frame.po.dxDesignViewport = st.hdProject;
    frame.po.cocosCanvas = st.preview.cocosCanvas;             // 与 render 子命令同口径（本版默认 false，见 WorkspaceState 注释）
    // 预览专用：按整棵树的内容包围盒居中。根锚点不是 (0.5,0.5) 的 prefab（如列表 cell）按参考
    // 口径会有一半伸出画布被裁掉；根节点自带 cc.Widget(left/right/top/bottom) 时，根节点的贴边
    // 摆放还会压掉按根节点自身包围盒居中的结果（例：WidgetPartnerListCell 被钉在画布右下角）。
    // 两种情形都由「全布局结束后按整棵树的联合包围盒整体平移」解决。
    // CLI 与对拍路径不受影响。
    frame.po.centerContentByBounds = st.preview.centerContentByBounds;
    auto finalLayout=[&] {
        if(frame.collectLayoutSources)prefab_ai::captureLayoutDeclarations(frame.layoutSources,*frame.tree,*frame.next);
        pr::ScopedLayoutTrace trace(frame.collectLayoutSources?&frame.layoutSources.trace:nullptr);
        pr::preparePrefabLayout(*frame.tree,frame.abs,frame.po);
        if(frame.collectLayoutSources) {
            prefab_ai::captureStaticLayoutResult(frame.layoutSources,*frame.tree);
            frame.layoutSources.resourceGeneration=pr::AssetIndex::cacheGeneration();
        }
    };
    {
        pr::ProfScope _p("gui.prepareLayout");
        if (frame.captureMovePlacement) {
            if (!frame.keepMoveAnchor) {
                {pr::ScopedLayoutTrace quiet(nullptr);pr::preparePrefabLayout((*frame.tree), frame.abs, frame.po);}
                frame.moveRootX = frame.tree->root->worldAnchorX; frame.moveRootY = frame.tree->root->worldAnchorY;
                if (!pr::parsePrefabTreeData(document, (*frame.tree), frame.err)) { logLine(st, "[错误] " + frame.err); return false; }
            }
            st.canvas.movePlacement = pr::PreviewPlacement{};
            frame.po.previewPlacement = &st.canvas.movePlacement;
            finalLayout();
            st.canvas.movePlacement.x = frame.moveRootX - frame.tree->root->worldAnchorX;
            st.canvas.movePlacement.y = frame.moveRootY - frame.tree->root->worldAnchorY;
            pr::translateTree(frame.tree->root, st.canvas.movePlacement.x, st.canvas.movePlacement.y);
            frame.widgetCanvas.left += st.canvas.movePlacement.x;
            frame.widgetCanvas.bottom += st.canvas.movePlacement.y;
            st.canvas.movePlacementReady = true;
            st.canvas.movePlacementPath = frame.abs;
        } else {
            if (st.canvas.movePlacementReady) frame.po.previewPlacement = &st.canvas.movePlacement;
            finalLayout();
        }
    }
    if (frame.animationOverridesReady) {
        if(frame.collectLayoutSources)for(const auto& o:frame.animationReport.overrides)frame.layoutSources.animation.push_back({
            {"kind","animation"},{"tracked",false},{"nodeId",o.nodeId},{"componentId",o.componentId},
            {"property",o.property},{"clip",st.playback.animationRef},{"time",st.playback.animationNodeTimes[st.playback.animationNode]}});
        std::string animationError;
        if (!pr::applyAnimationOverrides((*frame.tree), frame.animationReport, animationError,
                                         frame.po.widgetCanvas)) {
            st.playback.animationError = animationError;
            logLine(st, "[AnimationClip] " + animationError);
            return false;
        }
        pr::TextRefresh refresh;
        refresh.diagnostics = frame.po.diagnostics;
        refresh.atlas = frame.atlas;
        pr::refreshDxLabelEllipsis(frame.tree->root, *frame.indexRef, refresh);
    }
    auto& scroll = st.preview.scroll;
    if (scroll.enabled) {
        if (!st.hdProject || scroll.document.lock() != frame.next) {
            scroll = {};
        } else {
            if (scroll.revision != frame.next->revision) {
                scroll.offsets.clear();
                scroll.drag = -1;
                scroll.revision = frame.next->revision;
            }
            applyDxScrollPreview(scroll, *frame.tree);
        }
    }
    return true;
}

void preparePreviewResources(Application& app, WorkspaceState& st, PreviewRenderFrame& frame) {
    // Lua 动态：注入动态子控件后再渲染，并收集列表记录（对应 gui.py 的 no_lua=False 路径；
    // 与 CLI `render --lua` / `dynamic` 同一调用顺序：布局 → 注入 → 渲染）
    if (st.preview.injectLua) {
        pr::ProfScope _p("gui.injectLua");
        pr::InjectOptions inject;
        inject.previewFont = frame.po.previewFont;
        inject.dxLocale = frame.po.dxLocale;
        inject.dxFontSizeOffset = frame.po.dxFontSizeOffset;
        inject.dxLocalizationDependencies = frame.po.dxLocalizationDependencies;
        inject.showConditional = true;
        inject.hiddenPreviewNodes = st.selection.hiddenNodes;
        inject.forcedVisiblePreviewNodes = st.selection.forcedVisibleNodes;
        pr::injectDynamicWidgetsRecursive(frame.tree->root, (*frame.tree), frame.abs, inject);
        buildDynamicRows(st, pr::collectDynamicWidgetRecords(frame.tree->root), frame.abs);
        // 传当前隐藏集合：宿主不可见时其动态控件不出几何，画布上的名称标签/悬停框/选中框/命中
        // 随之一起消失（与底图渲染口径一致；左侧列表仍完整，对应 Python 的列表口径）
        buildDynamicGeometry(st, pr::collectDynamicWidgetGeometry(frame.tree->root, st.selection.hiddenNodes,
                                                                  st.selection.forcedVisibleNodes),
                             frame.po.canvasH);
    } else {
        st.search.dynRows.clear();
        st.search.selDyn = -1;
        st.search.dynTitle.clear();
        st.canvas.dynGeom.clear();
        st.canvas.dynHoverCands.clear();
        st.canvas.dynHoverIdx = 0;
    }

    if (frame.indexRef != app.startupAssets.index) warmFontNamesInBackground(app, frame.indexRef);
    frame.ro = pr::RenderOptions{};
    const bool fullscreen = st.hdProject && pr::usesDxFullscreen(frame.tree->root);
    frame.ro.canvasWidth = fullscreen ? pr::dxDesignWidth : st.canvas.previewCanvasWidth;
    frame.ro.canvasHeight = fullscreen ? pr::dxDesignHeight : st.canvas.previewCanvasHeight;
    frame.ro.scale = 1.0;
    frame.ro.showBackground = st.preview.showBackground;
    frame.ro.showText = !st.preview.noText;
    frame.ro.sprites = st.preview.sprites;
    frame.ro.lua = st.preview.injectLua;
    frame.ro.dynamicOverlay = st.preview.dynamicOverlay;
    frame.ro.textRasterBackend = app.platform.previewTextBackend;
    // 复用常驻文本后端（UI 线程独占）：省掉每次渲染重开 FreeType 库与字体句柄。
    if (!st.preview.previewTextRaster) {
        std::string rasterErr;
        st.preview.previewTextRaster = pr::createTextRaster(frame.ro.textRasterBackend, rasterErr);
    }
    frame.ro.textRaster = st.preview.previewTextRaster.get();
    frame.ro.hiddenNodes = st.selection.hiddenNodes;
    frame.ro.forcedVisibleNodes = st.selection.forcedVisibleNodes;
    frame.vp = pr::Viewport{};
    frame.vp.imgW = static_cast<int>(frame.ro.canvasWidth * frame.ro.scale);
    frame.vp.imgH = static_cast<int>(frame.ro.canvasHeight * frame.ro.scale);
    frame.vp.scale = frame.ro.scale;
}

void configureSfxRenderOptions(WorkspaceState& st, pr::RenderOptions& options, int selectedId) {
    auto& playback = st.playback;
    options.sfxEnabled = playback.sfxEnabled && !playback.sfxRoot.empty() && (playback.sfxRequested || playback.sfxDevForceAll);
    options.sfxRoot = playback.sfxRoot;
    options.sfxNodeId = selectedId;
    options.sfxAllNodes = playback.sfxDevForceAll;
    options.sfxExternalFrame = !options.sfxAllNodes;
    options.sfxFrame = options.sfxExternalFrame && options.sfxEnabled ? &playback.sfxFrame : nullptr;
    options.sfxWarnings = &playback.sfxWarnings;
    const auto time = playback.sfxNodeTimes.find(selectedId);
    options.sfxTime = time == playback.sfxNodeTimes.end() ? 0 : time->second;
    if (playback.sfxDevForceAll) options.sfxTime = playback.sfxDevTime;
    options.forcedVisibleNodes = st.selection.forcedVisibleNodes;
    // 特效节点多为 active=false，播放时临时显示，停止后恢复用户的显隐状态。
    if (options.sfxEnabled) {
        if (options.sfxAllNodes) options.forcedVisibleNodes.insert(playback.sfxForcedNodes.begin(), playback.sfxForcedNodes.end());
        else if (selectedId >= 0) options.forcedVisibleNodes.insert(selectedId);
    }
}

void preparePreviewSfx(Application& app, WorkspaceState& st, PreviewRenderFrame& frame) {
    // 选中 cc.SFX 时预热当前资源。--sfx 保留开发导出入口。
    frame.sfxSelId = -1;
    {
        const auto sit = frame.tree->byIdx.find(st.selection.selectedNodeId);
        if (sit != frame.tree->byIdx.end() && sit->second != nullptr
            && sit->second->getEnabledComponent("cc.SFX") != nullptr) {
            frame.sfxSelId = sit->second->idx;
        }
    }
    st.playback.sfxEnabled = st.playback.sfxDevForceAll || frame.sfxSelId >= 0;
    st.playback.sfxSelectedId = st.playback.sfxDevForceAll ? -1 : frame.sfxSelId;
    if (st.playback.sfxOwnerDocument != frame.abs || st.playback.sfxOwnerNode != frame.sfxSelId) {
        invalidateSfxPreview(st);
        st.playback.sfxRequested = false; st.playback.sfxWasRequested = false; st.playback.sfxRetry = false;
        st.playback.sfxRequestKey.clear(); st.playback.sfxBackendError.clear(); st.playback.sfxBackendWarnings.clear();
        st.playback.sfxIdentityKey.clear();
        st.playback.sfxPlaying = false;
        st.playback.sfxDuration = 1.0f;
        st.playback.sfxOwnerDocument = frame.abs; st.playback.sfxOwnerNode = frame.sfxSelId;
    }
    st.playback.sfxLoop = true;
    if (st.playback.sfxSelectedId < 0) st.playback.sfxPlaying = false;   // 选中非特效节点则停止播放
    // 特效数据根从 prefab 自动推导（显式 --sfx-root 覆盖时不再推导）
    if (st.playback.sfxEnabled && !st.playback.sfxRootOverride && st.playback.sfxRootAbs != frame.abs) {
        const std::string derived = resolveSfxRoot(app, st);
        st.playback.sfxRootAbs = frame.abs;
        if (derived != st.playback.sfxRoot) {
            st.playback.sfxRoot = derived;
            pr::clearSfxCache();
            st.playback.sfxLoggedWarnings.clear();
        }
    }
    st.playback.sfxWarnings.clear();
    if (st.playback.sfxDevForceAll && !st.playback.sfxRoot.empty() && st.playback.sfxForcedAbs != frame.abs) {
        st.playback.sfxForcedAbs = frame.abs;
        st.playback.sfxForcedNodes.clear();
        pr::collectSfxNodeIds(frame.tree->root, st.playback.sfxForcedNodes);
    }
    // 当前选中特效的时长（供 inspector 的播放/滑块使用）
    if (!st.playback.sfxDevForceAll && frame.sfxSelId >= 0 && !st.playback.sfxRoot.empty()) {
        const auto sit = frame.tree->byIdx.find(frame.sfxSelId);
        pr::Comp* c = sit != frame.tree->byIdx.end() && sit->second != nullptr
            ? sit->second->getEnabledComponent("cc.SFX") : nullptr;
        if (c != nullptr) {
            const auto& sfxJson = c->json();
            st.playback.sfxLoop = pr::member(sfxJson, "loop").is_null()
                ? true : pr::truthy(pr::member(sfxJson, "loop"));
        }
    }
}

void preparePreviewSfxFrame(Application& app, WorkspaceState& st, PreviewRenderFrame& frame) {
    if (!st.playback.sfxDevForceAll) {
        if (frame.sfxSelId >= 0 && !st.playback.sfxRoot.empty()) {
            pr::Node* node = frame.tree->byIdx.at(frame.sfxSelId);
            const auto& data = node->getEnabledComponent("cc.SFX")->json();
            pr::SfxFrameRequest request;
            request.clientRoot = st.playback.sfxRoot;
            request.pssPath = pr::strOr(pr::member(data, "pssPath"), "");
            request.width = frame.vp.imgW; request.height = frame.vp.imgH;
            std::tie(request.anchorX, request.anchorY) = pr::sfxWorldOrigin(*node);
            request.scaleX = node->worldScaleX; request.scaleY = node->worldScaleY;
            request.rotation = node->worldRotationZ;
            request.opacity = node->opacity;
            for (pr::Node* ancestor = node->parent; ancestor != nullptr; ancestor = ancestor->parent)
                request.opacity *= ancestor->opacity / 255.0;
            request.red = node->colorR; request.green = node->colorG; request.blue = node->colorB;
            request.z = pr::numOr(pr::member(data, "z"), 0.5);
            request.perspective = pr::truthy(pr::member(data, "isPerspective"));
            request.loop = st.playback.sfxLoop;
            request.clientRoot = normalizeSfxRoot(st.playback.sfxRoot);
            request.workspace = st.workspaceId; request.node = frame.sfxSelId;
            auto identity = pr::sfxRequestJson(request);
            identity.erase("time"); identity.erase("generation");
            const std::string identityKey = identity.dump();
            if (identityKey != st.playback.sfxIdentityKey) {
                invalidateSfxPreview(st);
                st.playback.sfxBackendError.clear(); st.playback.sfxBackendWarnings.clear();
                st.playback.sfxIdentityKey = identityKey;
                st.playback.sfxPreparePending = !request.pssPath.empty();
                st.playback.sfxPrepareAt = GetTickCount64() + 150;
            }
            if (app.session.sfxBackgroundStarted) st.playback.sfxService = sessionSfxEngine(app, request.clientRoot);
            st.playback.sfxCandidate = std::move(request);
        }
        updateSfxPlaybackRequest(st);
        st.playback.sfxWarnings = st.playback.sfxBackendWarnings;
        if (!st.playback.sfxBackendError.empty()) st.playback.sfxWarnings.push_back(st.playback.sfxBackendError);
    }
    configureSfxRenderOptions(st, frame.ro, frame.sfxSelId);
}

void calculatePreviewDirtyRegion(Application& app, WorkspaceState& st, PreviewRenderFrame& frame, bool allowIncremental) {
    frame.nodeRects = std::map<int, NodeScreenRect>{};
    st.preview.contentBounds = {};
    collectPreviewRects(*frame.tree->root, frame.vp, frame.tree->byIdx, *frame.indexRef,
                        frame.nodeRects, st.preview.contentBounds);

    // 增量重绘判定：仅属性编辑（allowIncremental）且各项前提成立时走局部重绘。
    frame.incremental = false;
    frame.dirty = NodeScreenRect{};
    if (!app.platform.gpuPreviewEnabled && !st.preview.gpuFrame && allowIncremental && !st.preview.previewInvalidated &&
        !forceFullPreview() && frame.sameDocument && st.preview.hasImage && !st.preview.lastImage.empty() &&
        // 缺失尚未恢复时检查整幅，避免脏区外缺失被裁掉后误报恢复。
        !st.preview.openSummaryPending && st.preview.loggedMissingSpriteFrames == 0 &&
        !frame.next->dirtyAll && !st.preview.injectLua && st.reference.references.nodes.empty() &&
        std::none_of(st.preview.lastNodeRects.begin(), st.preview.lastNodeRects.end(), [](const auto& entry) { return entry.first < -1; }) &&  // Lua 动态子树几何随宿主联动，脏区难以界定，整图重绘
        st.preview.lastImage.width == frame.vp.imgW && st.preview.lastImage.height == frame.vp.imgH &&
        !subtreeHasInvertedMask(*frame.tree->root) &&
        // SFX 预览的粒子随时间变化，脏区无法界定，强制整图重绘
        !(st.playback.sfxEnabled && !st.playback.sfxRoot.empty())) {
        bool any = false;
        auto expand = [&](const NodeScreenRect& r) {
            if (!any) { frame.dirty = r; any = true; return; }
            frame.dirty.x0 = std::min(frame.dirty.x0, r.x0); frame.dirty.y0 = std::min(frame.dirty.y0, r.y0);
            frame.dirty.x1 = std::max(frame.dirty.x1, r.x1); frame.dirty.y1 = std::max(frame.dirty.y1, r.y1);
        };
        // 内容脏节点（文档记录）：取其子树包围盒（含几何未变但内容/颜色的改动）
        for (int id : frame.next->dirtyNodeIds) {
            const auto it = frame.tree->byIdx.find(id);
            if (it != frame.tree->byIdx.end()) expand(subtreeScreenBounds(*it->second, frame.vp, *frame.indexRef));
        }
        // 几何 diff：包围盒发生变化（含新增节点）的，取旧盒 ∪ 新盒；
        // 页面整体居中平移（centerContentByBounds）会让所有节点同时移动，这里会被全部覆盖到。
        for (const auto& kv : frame.nodeRects) {
            const auto it = st.preview.lastNodeRects.find(kv.first);
            if (it == st.preview.lastNodeRects.end() || it->second != kv.second) {
                expand(kv.second);
                if (it != st.preview.lastNodeRects.end()) expand(it->second);
            }
        }
        if (any) {
            const int pad = 4;
            frame.dirty.x0 = std::max(0, frame.dirty.x0 - pad);
            frame.dirty.y0 = std::max(0, frame.dirty.y0 - pad);
            frame.dirty.x1 = std::min(frame.vp.imgW, frame.dirty.x1 + pad);
            frame.dirty.y1 = std::min(frame.vp.imgH, frame.dirty.y1 + pad);
            const long long area = static_cast<long long>(std::max(0, frame.dirty.x1 - frame.dirty.x0)) *
                                   std::max(0, frame.dirty.y1 - frame.dirty.y0);
            const long long canvas = static_cast<long long>(frame.vp.imgW) * frame.vp.imgH;
            // 脏区接近整幅时增量无收益，直接全量（阈值 90%）。
            if (frame.dirty.x1 > frame.dirty.x0 && frame.dirty.y1 > frame.dirty.y0 && area * 10 < canvas * 9) {
                frame.ro.clip.active = true;
                frame.ro.clip.x0 = frame.dirty.x0; frame.ro.clip.y0 = frame.dirty.y0;
                frame.ro.clip.x1 = frame.dirty.x1; frame.ro.clip.y1 = frame.dirty.y1;
                frame.ro.reuseTarget = true;
                frame.incremental = true;
            }
        }
    }
}

bool renderPreviewFrame(Application& app, WorkspaceState& st, PreviewRenderFrame& frame) {
    frame.fresh = pr::Image{};
    frame.stats = pr::RenderStats{};
    frame.gpuRendered = false;
    if (app.platform.gpuPreviewEnabled) {
        pr::ProfScope timer("gui.renderPreview(gpu)");
        if (!st.preview.gpuPreview) st.preview.gpuPreview = std::make_unique<GpuPreview>(app.platform.device,app.platform.context);
        std::string gpuError;
        const auto view=st.preview.gpuPreview->viewRect();
        const bool keepView=frame.sameDocument&&st.preview.gpuFrame&&
            st.preview.imgW==frame.vp.imgW&&st.preview.imgH==frame.vp.imgH&&view.width>0&&view.height>0&&
            (GpuPreview::needsViewport(frame.ro) || !isFullCanvas(st.preview, view));
        frame.gpuRendered = st.preview.gpuPreview->render(frame.tree->root,(*frame.indexRef),(*frame.atlas),frame.ro,frame.stats,gpuError,
            keepView?&view:nullptr);
        if (frame.gpuRendered) {
            if (st.preview.tex != st.preview.gpuPreview->texture()) {
                releaseTexture(st);
                st.preview.tex=st.preview.gpuPreview->texture(); st.preview.tex->AddRef();
                st.preview.srv=st.preview.gpuPreview->view(); st.preview.srv->AddRef();
            }
            st.preview.imgW=frame.vp.imgW; st.preview.imgH=frame.vp.imgH; st.preview.hasImage=true;
            st.preview.gpuFrame=true; st.preview.previewPixelsStale=true;
            st.preview.gpuFallbackReason.clear();
            st.canvas.fitPending=!frame.sameDocument;
        } else {
            if (st.preview.gpuFallbackReason!=gpuError) logLine(st,"[GPU] 回退 CPU："+gpuError);
            st.preview.gpuFallbackReason=gpuError;
            frame.stats=pr::RenderStats{};
        }
    }
    if (!frame.gpuRendered) {
        if(!cpuPreviewSizeSupported(frame.ro)) {
            frame.err=app.platform.gpuPreviewEnabled?"大画布 GPU 渲染失败: "+st.preview.gpuFallbackReason:
                "CPU 模式不支持此大画布，请使用 GPU 预览";
            logLine(st,"[错误] "+frame.err);return false;
        }
        pr::Image* target = frame.incremental ? &st.preview.lastImage : &frame.fresh;
        pr::ProfScope timer(frame.incremental ? "gui.renderPreview(incr)" : "gui.renderPreview");
        if (!pr::renderPreview(frame.tree->root,(*frame.indexRef),(*frame.atlas),frame.ro,*target,frame.stats,frame.err)) {
            if (frame.incremental) st.preview.lastImage=pr::Image();
            logLine(st,"[错误] 渲染失败："+frame.err); return false;
        }
        if (st.preview.gpuFrame) releaseTexture(st);
        if (!uploadImage(app, st, *target, frame.incremental ? &frame.dirty : nullptr)) {
            frame.err = "预览纹理上传失败"; logLine(st, frame.err); return false;
        }
        st.preview.cpuView = {};
        st.preview.imgW = target->width; st.preview.imgH = target->height;
        st.preview.hasImage = true; st.canvas.fitPending = !frame.sameDocument;
        st.preview.gpuFrame=false; st.preview.previewPixelsStale=false;
    }
    return true;
}

bool publishPreviewFrame(Application& app, WorkspaceState& st, PreviewRenderFrame& frame) {
    if (frame.sameDocument) { st.canvas.zoom=frame.keepZoom;st.canvas.pan=frame.keepPan;st.canvas.fitPending=frame.keepFitPending; }
    // SFX 提示去重写入日志（缺资源 / 含不可还原模块等）
    for (const std::string& w : st.playback.sfxWarnings) {
        if (st.playback.sfxLoggedWarnings.insert(w).second) logLine(st, "[特效] " + w);
    }
    {
        pr::ProfScope _p("gui.collectSliceSkeleton");
        // 传真实 index：骨架才会带 sprite/text 字段（线框填充与节点名的判定需要）
        st.preview.skeleton = pr::collectSliceSkeleton(frame.tree->root,
            static_cast<double>(frame.vp.imgH), &(*frame.indexRef));
    }
    // 视觉边界不再在打开时全量预计算：每个带精灵/文字的节点都要跑一次全画布渲染
    // （当前画布尺寸各加一圈余量的帧缓冲 + 全图像素扫描），上千节点的面板会因此卡住数秒到数十秒。
    // 改为由 lookupVisualBounds 在真正要显示测距时按需探测并缓存（见 WorkspaceState::visualBounds）。
    if (!frame.gpuRendered && !frame.incremental) st.preview.lastImage = std::move(frame.fresh);   // 增量时已就地改写 st.lastImage
    // 本帧整图已与本次布局一致：刷新增量基准并清空脏标记（下一帧才可继续增量）。
    // 全量渲染（含刚打开的文档）同样是合法基准，故无条件清脏。
    st.preview.lastNodeRects = std::move(frame.nodeRects);
    frame.next->clearDirty();
    st.selection.hits.clear();
    {
        pr::ProfScope _p("gui.collectHits");
        std::vector<int> path{0};
        int order = 0;
        collectHits(st.preview.skeleton, path, order, st.selection.hits, st, true);
    }
    st.selection.selHit = -1;
    st.selection.selPath.clear();
    st.selection.selectedNodeId = -1;
    st.selection.hoverCands.clear();
    st.selection.hoverIdx = 0;
    if (frame.sameDocument && st.selection.nodeSelectionAfterRemoval >= 0) {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.preview.skeleton, path, st.selection.nodeSelectionAfterRemoval)) selectByPath(st, path, true, false);
    } else if (frame.keepSelectionId >= 0 || isTempReference(st, frame.keepSelectionId)) {
        std::vector<int> path{0};
        if (findPathByItemIndex(st.preview.skeleton, path, frame.keepSelectionId)) {
            // 重绘后重新绑定选择并非用户切换节点，不应结束仍有焦点的文字编辑。
            selectByPath(st, path, st.panels.revealTreeSelection, false);
            if (st.panels.revealTreeSelection) st.panels.scrollTreeSelection = true;
        }
    }
    // 选中特效引发的重绘会重新绑定同一选择，保留尚未消费的可见性请求。
    st.panels.ensureTreeSelectionVisibleFrames = st.selection.selectedNodeId != -1 && st.selection.selectedNodeId == frame.keepSelectionId
        ? frame.keepTreeVisibleFrames : 0;
    st.panels.revealTreeSelection = false;
    st.selection.nodeSelectionAfterRemoval = -1;
    if (frame.sameDocument) {
        st.selection.selectedNodes = frame.keepNodeSelection;
        st.selection.selectionAnchor = frame.keepAnchor; st.selection.selectionAnchorToken = frame.keepAnchorToken;
        st.selection.pendingSelectionClick = frame.keepPendingClick; st.selection.pendingSelectionToken = frame.keepPendingToken;
        repairNodeSelection(st);
    } else singleNodeSelection(st, -1);
    if (!frame.sameDocument) {
        finishGuideDrag(app, st);
        bindPrefabGuides(app, st, frame.abs);
        st.editDocument = frame.next;
        if (ImGui::GetActiveID() == st.panels.nodeSearchInputId) ImGui::ClearActiveID();
        st.panels.nodeSearchBuf[0] = '\0';
        st.panels.nodeSearchVisible.clear();
        st.panels.inspectorUi.reset();
        if (!st.panels.inspectorDocked) st.panels.showInspector = false;
        st.automation.treeScrollX = st.panels.treeScrollY = 0; st.panels.restoreTreeScroll = true;
    }
    st.preview.dxLocalizationDependencies = std::move(frame.dxLocalizationDependencies);
    st.preview.dxLocalizationCheckAfter = GetTickCount64() + 1000;
    st.preview.renderedRevision = frame.inputRevision;
    ++st.preview.frameSerial;
    if(frame.collectLayoutSources) {
        frame.layoutSources.frameSerial=st.preview.frameSerial;
        st.preview.layoutSources=std::move(frame.layoutSources);
    }
    st.preview.previewInvalidated = false;
    st.playback.sfxPixelsDirty = false;
    st.currentAbs = frame.untitled ? std::string() : frame.abs;
    if (!frame.untitled) st.currentName = std::filesystem::path(u8path(frame.abs)).stem().u8string();
    {
        std::error_code rec;
        const auto rel = std::filesystem::relative(u8path(frame.abs), u8path(st.prefabRoot), rec);
        st.currentRel = frame.untitled || rec ? std::string() : rel.u8string();
    }

    updatePreviewLog(st, frame.stats, GetTickCount64() - frame.t0, frame.animationOnlyFrame, frame.layoutDiagnostics);
    st.preview.previewCpuMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-frame.cpuStart).count();
    return true;
}

} // namespace

static bool redrawPreparedPreview(Application& app, WorkspaceState& st, const GpuPreview::View& view,
                                  std::string& error) {
    auto& preview = st.preview;
    const auto started = std::chrono::steady_clock::now();
    pr::Image previous;
    if (!preview.gpuFrame) {
        // CPU 模式的缩放视口和整图导出共用同一棵树，lastImage 始终保留完整设计画布。
        pr::RenderStats stats;
        pr::Image fresh;
        if (!pr::renderPreview(preview.previewTree->root, *preview.visualProbeIndex, *preview.visualProbeAtlas,
                               preview.previewRenderOptions, fresh, stats, error)) return false;
        previous = std::move(preview.lastImage);
        preview.lastImage = std::move(fresh);
    }
    if (!drawPreviewView(app, st, view, error)) {
        if (!preview.gpuFrame) preview.lastImage = std::move(previous);
        return false;
    }
    preview.previewPixelsStale = preview.gpuFrame;
    // 这一帧只换了像素，已采集的布局声明和来源仍适用。
    if (preview.layoutSources.captured && preview.layoutSources.frameSerial == preview.frameSerial)
        ++preview.layoutSources.frameSerial;
    ++preview.frameSerial;
    preview.previewCpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    return true;
}

static void checkDxStringTables(PreviewState& preview) {
    if (!preview.visualProbeIndex || preview.dxLocalizationDependencies.empty()) return;
    const auto now = GetTickCount64();
    if (now < preview.dxLocalizationCheckAfter) return;
    preview.dxLocalizationCheckAfter = now + 1000;
    const auto root = u8path(preview.visualProbeIndex->paths().productUiRoot);
    for (const auto& dependency : preview.dxLocalizationDependencies) {
        std::string error;
        const auto table = pr::dxStringTableFor(root, dependency.tablePath, dependency.locale, error);
        if (table != dependency.table || error != dependency.error) {
            preview.previewInvalidated = true;
            return;
        }
    }
}

static bool refreshPreparedPreview(Application& app, WorkspaceState& st) {
    auto& preview = st.preview;
    if (preview.previewInvalidated || st.editDocument->revision != preview.renderedRevision ||
        !preview.hasImage || !preview.previewTree || !preview.previewTree->root) return false;
    checkDxStringTables(preview);
    if (preview.previewInvalidated) return false;
    if (st.playback.sfxRequestDirty) updateSfxPlaybackRequest(st);
    if (!st.playback.sfxPixelsDirty) return true;
    if (st.playback.sfxDevForceAll || !preview.visualProbeIndex || !preview.visualProbeAtlas) return false;
    pr::ProfScope timer("gui.redrawSfxPixels");
    configureSfxRenderOptions(st, preview.previewRenderOptions, st.playback.sfxSelectedId);
    std::string error;
    if (!redrawPreparedPreview(app, st, displayedPreviewRect(preview), error)) return false;
    st.playback.sfxPixelsDirty = false;
    return true;
}

static void collectHoverFrameControls(HoverFramePlayback& playback, pr::PrefabTree& tree, const pr::AssetIndex& index) {
    using namespace inspector::dxbutton;
    std::map<std::string, std::vector<pr::AtlasAnimationGroup>> atlases;
    const auto hasSpriteFrame = [](pr::Node* node) {
        const auto* sprite = node->sprite();
        return sprite && !pr::strOr(pr::member(pr::member(sprite->json(), "_spriteFrame"), "__uuid__"), "").empty();
    };
    const auto visit = [&](const auto& visit, pr::Node& node) -> void {
        for (const auto& component : node.comps) {
            if (!hasHoverAnimation(component.type) || !component.enabled()) continue;
            const auto& data = component.json();
            if (pr::member(data, hoverAnimationEnabled) != true ||
                pr::firstNonNull(data, "_N$interactable", "interactable") == false) continue;
            const auto uuid = pr::strOr(pr::member(pr::member(data, hoverAnimationAtlas), "__uuid__"), "");
            const auto name = pr::strOr(pr::member(data, hoverAnimationGroup), "");
            if (uuid.empty() || name.empty()) continue;
            auto [atlas, added] = atlases.try_emplace(uuid);
            if (added) atlas->second = index.atlasAnimationGroups(uuid);
            const auto& groups = atlas->second;
            const auto group = std::find_if(groups.begin(), groups.end(), [&](const auto& entry) {
                return entry.name == name && !entry.duplicateIndices;
            });
            if (group == groups.end()) continue;

            HoverFramePlayback::Control control;
            control.owner = node.idx;
            const auto target = tree.byIdx.find(::refId(pr::firstNonNull(data, "_N$target", "target")));
            control.target = target != tree.byIdx.end() && target->second->sprite() &&
                (component.type == "cc.Toggle" || !hasSpriteFrame(&node)) ? target->first : node.idx;
            const auto& count = pr::member(data, hoverAnimationCount);
            if (!count.is_null()) {
                if (!count.is_number()) continue;
                const auto repeats = count.get<double>();
                if (repeats < INT32_MIN || repeats > INT32_MAX || std::trunc(repeats) != repeats) continue;
                control.playCount = static_cast<int>(repeats);
            }
            const auto& speedValue = pr::member(data, hoverAnimationSpeed);
            if (!speedValue.is_null() && !speedValue.is_number()) continue;
            const double speed = pr::numOr(speedValue, 1);
            if (speed < std::numeric_limits<float>::denorm_min() || speed > std::numeric_limits<float>::max()) continue;
            control.speed = static_cast<float>(speed);
            control.frames = group->frames;

            if (pr::firstNonNull(data, "_N$transition", "transition") == 2) {
                const bool checked = component.type == "cc.Toggle" &&
                    pr::firstNonNull(data, "_N$enableCheckedSprites", "enableCheckedSprites") == true &&
                    pr::firstNonNull(data, "_N$isChecked", "isChecked") != false;
                const auto& sprite = checked ? pr::firstNonNull(data, "_N$checkedHoverSprite", "checkedHoverSprite")
                                             : pr::firstNonNull(data, "_N$hoverSprite", "hoverSprite");
                auto hover = pr::strOr(pr::member(sprite, "__uuid__"), "");
                if (index.resolveSpriteFrame(hover)) control.hoverSprite = std::move(hover);
            }
            if (component.type == "cc.Button" && pr::member(data, "buttonHitPolygonEnabled") == true) {
                try {
                    control.hitPolygon = inspector::polygon::read(pr::strOr(pr::member(data, "buttonHitPolygon"), ""));
                } catch (const std::exception&) {
                    // A missing or invalid polygon leaves the normal rectangular hit area.
                }
            }
            playback.controls.push_back(std::move(control));
        }
        for (auto* child : node.children) visit(visit, *child);
    };
    visit(visit, *tree.root);
}

static bool nodeHoverUv(const pr::Node& node, double x, double y, double& u, double& v) {
    const double det = node.linA * node.linD - node.linB * node.linC;
    if (std::abs(det) < 1e-12 || node.width <= 0 || node.height <= 0) return false;
    x -= node.worldAnchorX;
    y -= node.worldAnchorY;
    u = (node.linD * x - node.linC * y) / det / node.width + node.anchorX;
    v = (node.linA * y - node.linB * x) / det / node.height + node.anchorY;
    return true;
}

static bool hitsHoverFrameControl(const pr::Node& node, const pr::RenderOptions& options,
                                 const inspector::polygon::Outline& outline, double x, double y) {
    for (auto* n = &node; n; n = n->parent) {
        if (options.hiddenNodes.count(n->idx) || (!n->active && !options.forcedVisibleNodes.count(n->idx)) ||
            n->opacity <= 0) return false;
    }
    double u, v;
    if (!nodeHoverUv(node, x, y, u, v)) return false;
    if (outline.empty()) return u >= 0 && u <= 1 && v >= 0 && v <= 1;
    const inspector::polygon::Point point{u, v};
    bool inside = false;
    for (size_t i = 0, j = outline.size() - 1; i < outline.size(); j = i++) {
        const auto a = outline[j], b = outline[i];
        if (inspector::polygon::turn(a, b, point) == 0 &&
            u >= std::min(a.x, b.x) && u <= std::max(a.x, b.x) &&
            v >= std::min(a.y, b.y) && v <= std::max(a.y, b.y)) return true;
        if ((a.y > v) != (b.y > v) && u < a.x + (b.x - a.x) * (v - a.y) / (b.y - a.y)) inside = !inside;
    }
    return inside;
}

static bool insideTipMasks(const PreviewState& preview, pr::Node& node, double x, double y) {
    for (auto* ancestor = &node; ancestor; ancestor = ancestor->parent) {
        const auto* mask = ancestor->getEnabledComponent("cc.Mask");
        if (!mask) continue;
        const auto& data = mask->json();
        const int kind = pr::intOr(pr::member(data, "_type"), 0);
        double u, v;
        bool inside = nodeHoverUv(*ancestor, x, y, u, v) && u >= 0 && u <= 1 && v >= 0 && v <= 1;
        if (inside && kind == 1) inside = std::hypot(u - 0.5, v - 0.5) <= 0.5;
        if (inside && kind == 2) {
            const auto uuid = pr::strOr(pr::member(pr::member(data, "_spriteFrame"), "__uuid__"), "");
            const auto* sprite = preview.visualProbeIndex && preview.previewRenderOptions.sprites && !uuid.empty()
                ? preview.visualProbeIndex->resolveSpriteFrame(uuid) : nullptr;
            pr::Image image;
            inside = sprite && preview.visualProbeAtlas &&
                preview.visualProbeAtlas->getSpriteImage(*sprite, image) && !image.empty();
            if (inside) {
                const int px = std::min(int(u * image.width), image.width - 1);
                const int py = std::min(int((1.0 - v) * image.height), image.height - 1);
                const double threshold = pr::numOr(pr::firstNonNull(data, "_N$alphaThreshold", "_alphaThreshold"), 0.1);
                inside = image.at(px, py)[3] >= threshold * 255.0;
            }
        }
        if (inside == pr::truthy(pr::firstNonNull(data, "_N$inverted", "_inverted"))) return false;
    }
    return true;
}

bool hitsPreviewControl(const PreviewState& preview, pr::Node& node, double x, double y) {
    return hitsHoverFrameControl(node, preview.previewRenderOptions, {}, x, y) &&
           insideTipMasks(preview, node, x, y);
}

const std::string* labelFullTextTipAt(const WorkspaceState& st, int nodeId, float docX, float docY) {
    const auto& preview = st.preview;
    if (!preview.previewTree || preview.previewInvalidated || preview.renderedRevision != st.editDocument->revision ||
        !preview.previewRenderOptions.showText || preview.previewRenderOptions.scale <= 0) return nullptr;
    const auto node = preview.previewTree->byIdx.find(nodeId);
    if (node == preview.previewTree->byIdx.end() || node->second->colorA <= 0) return nullptr;
    const auto* text = pr::dxLabelFullTextTip(*node->second);
    if (!text) return nullptr;
    const double scale = preview.previewRenderOptions.scale;
    const double x = docX / scale, y = (preview.imgH - docY) / scale;
    if (!hitsHoverFrameControl(*node->second, preview.previewRenderOptions, {}, x, y) ||
        !insideTipMasks(preview, *node->second, x, y)) return nullptr;
    return text;
}

std::optional<DxButtonHoverTip> dxButtonHoverTipAt(const WorkspaceState& st, int nodeId, float docX, float docY) {
    const auto& preview = st.preview;
    const double scale = preview.previewRenderOptions.scale;
    if (!st.hdProject || !preview.previewTree || preview.previewInvalidated ||
        preview.renderedRevision != st.editDocument->revision || !preview.visualProbeIndex || scale <= 0) return std::nullopt;
    const auto hit = preview.previewTree->byIdx.find(nodeId);
    if (hit == preview.previewTree->byIdx.end()) return std::nullopt;
    const double x = docX / scale, y = (preview.imgH - docY) / scale;
    if (!insideTipMasks(preview, *hit->second, x, y)) return std::nullopt;
    for (auto* node = hit->second; node; node = node->parent) {
        const auto* component = node->getEnabledComponent("cc.Toggle");
        if (!component) component = node->getEnabledComponent("cc.Button");
        if (!component) continue;
        const auto& data = component->json();
        if (pr::member(data, "buttonTipsEnabled") != true ||
            pr::firstNonNull(data, "_N$interactable", "interactable") == false ||
            !hitsHoverFrameControl(*node, preview.previewRenderOptions, {}, x, y)) continue;
        DxButtonHoverTip tip;
        tip.text = pr::strOr(pr::member(data, "buttonTipsText"), "");
        const auto table = pr::strOr(pr::member(data, "buttonTipsTable"), "");
        const auto key = pr::strOr(pr::member(data, "buttonTipsKey"), "");
        if (!table.empty() && !key.empty()) {
            std::string error;
            const auto root = u8path(preview.visualProbeIndex->paths().productUiRoot);
            if (auto text = pr::resolveDxString(root, table, key, preview.dxLocale, error)) tip.text = std::move(*text);
        }
        if (tip.text.empty()) continue;
        using Position = pr::DxHoverTipPosition;
        using Direction = pr::DxHoverTipAlignment;
        const int position = pr::intOr(pr::member(data, "buttonTipsPosition"), int(Position::MouseSide));
        if (position >= int(Position::ByDirection) && position <= int(Position::Fixed))
            tip.position = static_cast<Position>(position);
        if (tip.position == Position::ByDirection) {
            const int direction = pr::normalizeDxHoverTipAlignment(
                pr::intOr(pr::member(data, "buttonTipsAlignment"), int(Direction::Auto)));
            if (direction >= int(Direction::Auto) && direction <= int(Direction::Middle))
                tip.direction = static_cast<Direction>(direction);
            const auto offset = [&](const char* name) {
                const auto value = float(pr::numOr(pr::member(data, name), 0));
                return std::isfinite(value) ? value : 0.0f;
            };
            tip.offset = ImVec2(offset("buttonTipsOffsetX"), -offset("buttonTipsOffsetY"));
        }
        tip.sourceMin = ImVec2(float(node->absLeft * scale),
            float(preview.imgH - (node->absBottom + node->absHeight) * scale));
        tip.sourceMax = ImVec2(float((node->absLeft + node->absWidth) * scale),
            float(preview.imgH - node->absBottom * scale));
        return tip;
    }
    return std::nullopt;
}

void updateHoverFrameAnimation(Application& app, WorkspaceState& st, const ImVec2* mouse,
                               const GpuPreview::View& view) {
    auto& preview = st.preview;
    if (!st.hdProject || preview.previewInvalidated || preview.renderedRevision != st.editDocument->revision ||
        !preview.previewTree || !preview.previewTree->root || !preview.visualProbeIndex || !preview.visualProbeAtlas)
        return;

    auto& playback = preview.hoverFrames;
    auto& tree = *preview.previewTree;
    auto& options = preview.previewRenderOptions;
    int hovered = -1;
    if (mouse && options.sprites) {
        if (playback.document.lock() != st.editDocument || playback.revision != st.editDocument->revision ||
            playback.index.lock() != preview.visualProbeIndex) {
            playback = {};
            playback.document = st.editDocument;
            playback.index = preview.visualProbeIndex;
            playback.revision = st.editDocument->revision;
            collectHoverFrameControls(playback, tree, *preview.visualProbeIndex);
        }
        const auto forced = activeDxTogglePreview(st);
        for (int i = int(playback.controls.size()) - 1; i >= 0; --i) {
            const auto& control = playback.controls[i];
            if (forced && control.owner == forced->nodeId) continue;
            const auto node = tree.byIdx.find(control.owner);
            if (node != tree.byIdx.end() && hitsHoverFrameControl(*node->second, options, control.hitPolygon,
                    mouse->x / options.scale, (preview.imgH - mouse->y) / options.scale)) {
                hovered = i;
                break;
            }
        }
    }
    const double now = ImGui::GetTime();
    if (hovered != playback.hovered) {
        playback.hovered = hovered;
        playback.started = now;
    }

    pr::RenderOptions::SpriteFrameOverride next;
    if (hovered >= 0) {
        const auto& control = playback.controls[hovered];
        const double frame = std::floor((now - playback.started) * 30 * control.speed);
        const double frames = double(control.frames.size());
        const auto& uuid = control.playCount > 0 && frame >= frames * control.playCount ? control.hoverSprite
            : control.frames[size_t(std::fmod(frame, frames))];
        const auto target = tree.byIdx.find(control.target);
        if (target != tree.byIdx.end() && !uuid.empty()) next = {target->second, uuid};
    }

    auto& current = options.previewSpriteFrame;
    if (next.node == current.node && next.uuid == current.uuid) return;
    auto previous = std::exchange(current, std::move(next));
    std::string error;
    const auto region = view.width > 0 ? view : displayedPreviewRect(preview);
    if (!redrawPreparedPreview(app, st, region, error)) {
        current = std::move(previous);
        return;
    }
    preview.visualBounds.clear();
    preview.hasBackgroundBlur = pr::backgroundBlurCount(*tree.root, options) > 0;
}

bool refreshCurrentPreview(Application& app, WorkspaceState& st) {
    if (refreshPreparedPreview(app, st)) return true;
    pr::AssetIndex::PreviewScope assets(app.startupAssets.index);
    return renderPrefab(app, st, st.currentAbs, true);
}

bool refreshPreviewForFacts(Application& app, WorkspaceState& st, bool requireLayoutSources) {
    const auto& sources=st.preview.layoutSources;
    const bool traced=sources.captured&&sources.documentId==st.editDocument->identity()&&sources.revision==st.editDocument->revision&&
        sources.frameSerial==st.preview.frameSerial&&sources.resourceGeneration==pr::AssetIndex::cacheGeneration();
    if ((!requireLayoutSources || traced) && refreshPreparedPreview(app, st)) return true;
    std::vector<int> hovered;int primary=-1;
    for(int i=0;i<int(st.selection.hoverCands.size());++i) {
        const int hit=st.selection.hoverCands[i];if(hit<0||hit>=int(st.selection.hits.size()))continue;
        hovered.push_back(st.selection.hits[hit].itemIndex);
        if(i==st.selection.hoverIdx)primary=hovered.back();
    }
    if(!renderPrefab(app,st,st.currentAbs,true,requireLayoutSources))return false;
    for(int id:hovered)for(int i=0;i<int(st.selection.hits.size());++i)if(st.selection.hits[i].itemIndex==id) {
        if(id==primary)st.selection.hoverIdx=int(st.selection.hoverCands.size());
        st.selection.hoverCands.push_back(i);break;
    }
    return true;
}

bool renderPrefab(Application& app, WorkspaceState& st, const std::string& requestedPath, bool allowIncremental, bool collectLayoutSources, bool pinMovePlacement) {
    ++st.loading.synchronousRenders;
    // 采集可主动刷新本来有效的帧；失败时不能把半成品树继续当作旧帧几何。
    st.preview.previewInvalidated=true;
    PreviewRenderFrame frame;
    frame.collectLayoutSources=collectLayoutSources;
    if (!preparePreviewDocument(app, st, frame, requestedPath, pinMovePlacement)) return false;
    preparePreviewAnimation(st, frame);
    if (!preparePreviewLayout(app, st, frame)) return false;
    preparePreviewResources(app, st, frame);
    if (!st.hdProject) {
        preparePreviewSfx(app, st, frame);
        preparePreviewSfxFrame(app, st, frame);
    }
    st.reference.references.inject(*frame.tree, *frame.next);
    if (!st.reference.references.nodes.empty()) st.reference.references.owner = frame.next;
    const bool hasBlur = st.hdProject && pr::backgroundBlurCount(*frame.tree->root, frame.ro);
    // A lower-layer edit can change glass pixels outside the edited node's dirty rectangle.
    if (st.preview.hasBackgroundBlur || hasBlur || st.preview.previewRenderOptions.previewSpriteFrame.node)
        allowIncremental = false;
    st.preview.previewRenderOptions = frame.ro;
    calculatePreviewDirtyRegion(app, st, frame, allowIncremental);
    if (!renderPreviewFrame(app, st, frame)) return false;
    st.preview.hasBackgroundBlur = hasBlur;
    return publishPreviewFrame(app, st, frame);
}
}
