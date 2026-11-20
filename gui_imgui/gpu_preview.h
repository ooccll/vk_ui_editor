#pragma once

#include "render_node.h"
#include <d3d11.h>
#include <memory>
#include <functional>

// UI-thread-only renderer. Resources are owned here; returned views are borrowed.
class GpuPreview {
public:
    struct View {
        double x=0,y=0,width=0,height=0,pixelScale=1;
        // Editor display views can extend beyond the logical canvas in any direction.
        // Export tiles and document pixel queries use the bounded default.
        bool allowOutsideCanvas=false;
        bool operator==(const View& other) const {
            return x==other.x&&y==other.y&&width==other.width&&height==other.height&&
                pixelScale==other.pixelScale&&allowOutsideCanvas==other.allowOutsideCanvas;
        }
    };
    static bool needsViewport(const pr::RenderOptions& options);
    GpuPreview(ID3D11Device* device, ID3D11DeviceContext* context);
    ~GpuPreview();
    GpuPreview(const GpuPreview&) = delete;
    GpuPreview& operator=(const GpuPreview&) = delete;
    bool render(pr::Node* root, const pr::AssetIndex& index, pr::AtlasCache& atlas,
                const pr::RenderOptions& options, pr::RenderStats& stats, std::string& error,
                const View* view = nullptr);
    View viewRect() const;
    // CPU-only recording: caller owns the tree, atlas and text backend while this
    // runs. The index identity must remain valid through publication/render.
    struct PreparedFrame;
    static std::shared_ptr<const PreparedFrame> prepare(
        pr::Node* root, const pr::AssetIndex& index, pr::AtlasCache& atlas,
        const pr::RenderOptions& options, pr::RenderStats& stats, std::string& error,
        size_t byteBudget = size_t(-1), bool* budgetExceeded = nullptr, const View* view = nullptr);
    static size_t preparedBytes(const PreparedFrame& frame);
    struct PreparationTimings { double totalMs=0, spriteDecodeMs=0, textRasterMs=0; };
    static PreparationTimings preparationTimings(const PreparedFrame& frame);
    enum class PrepareStep { Pending, Complete, Failed };
    // UI thread only. The previous complete image stays visible until Complete.
    bool beginPrepared(std::shared_ptr<const PreparedFrame> frame, std::string& error);
    PrepareStep stepPrepared(std::string& error, double budgetMs = 4.0);
    void cancelPrepared();
    bool preparedPending() const;
    // Default returns accumulated RGB, matching the CPU comparison buffer.
    // PNG export requests straight alpha; presentation uses ONE/INV_SRC_ALPHA.
    bool readback(pr::Image& image, std::string& error, bool straightAlpha = false);
    bool readbackRegion(int x,int y,int width,int height,pr::Image& image,std::string& error,bool straightAlpha=false);
    // Independent render target and caches on the same device, for off-screen document regions.
    std::unique_ptr<GpuPreview> createOffscreenRenderer() const;
    // Full-resolution document pixels, independent of the current display view.
    // Bounded to 256 MiB; larger exports use the streaming PNG path.
    bool renderImage(pr::Node* root, const pr::AssetIndex& index, pr::AtlasCache& atlas,
                     const pr::RenderOptions& options, pr::Image& image, std::string& error,
                     bool straightAlpha = false);
    bool writePng(pr::Node* root, const pr::AssetIndex& index, pr::AtlasCache& atlas,
                  const pr::RenderOptions& options, const std::string& path, std::string& error,
                  const std::function<bool(int,int)>& progress = {});
    void invalidate();
    ID3D11ShaderResourceView* view() const;
    ID3D11Texture2D* texture() const;
    ID3D11BlendState* presentationBlend() const;
    void bindPresentationBlend() const;
    size_t cacheBytes() const;
    double gpuMilliseconds() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
