#pragma once

#include "render_node.h"
#include <d3d11.h>
#include <memory>

// UI-thread-only renderer. Resources are owned here; returned views are borrowed.
class GpuPreview {
public:
    GpuPreview(ID3D11Device* device, ID3D11DeviceContext* context);
    ~GpuPreview();
    GpuPreview(const GpuPreview&) = delete;
    GpuPreview& operator=(const GpuPreview&) = delete;
    bool render(pr::Node* root, const pr::AssetIndex& index, pr::AtlasCache& atlas,
                const pr::RenderOptions& options, pr::RenderStats& stats, std::string& error);
    // Default returns accumulated RGB, matching the CPU comparison buffer.
    // PNG export requests straight alpha; presentation uses ONE/INV_SRC_ALPHA.
    bool readback(pr::Image& image, std::string& error, bool straightAlpha = false);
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
