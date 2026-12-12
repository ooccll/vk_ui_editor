#include "gpu_preview.h"
#include "background_blur.h"
#include "dx_text_catalog.h"
#include "json_util.h"
#include "layout_world.h"
#include "prof.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <map>
#include <initguid.h>
#include <wincodec.h>

namespace {
template<class T> void release(T*& p) { if (p) p->Release(); p = nullptr; }
struct Texture {
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    int w = 0, h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    double left = 0, top = 0;
    uint64_t used = 0;
    size_t recordedId = size_t(-1);
    int tileX=0,tileY=0,contentWidth=0,contentHeight=0,uploadX=0,uploadY=0;
    std::vector<std::unique_ptr<Texture>> parts;
    Texture() = default;
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    ~Texture() { release(rtv); release(srv); release(tex); }
    size_t bytes() const {
        if(parts.empty())return size_t(w)*h*(format==DXGI_FORMAT_R8_UNORM?1:4);
        size_t total=parts.capacity()*sizeof(std::unique_ptr<Texture>);
        for(const auto& part:parts)total+=part->bytes()+sizeof(Texture);
        return total;
    }
};
struct Vertex { float x, y, u, v; };
struct CpuTimer {
    double* total;
    std::chrono::steady_clock::time_point started;
    explicit CpuTimer(double* destination):total(destination) {if(total)started=std::chrono::steady_clock::now();}
    ~CpuTimer() {if(total)*total+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();}
};
struct Parameters {
    float tint[4] = {1,1,1,1};
    float viewport[4] = {};
    float fill[4] = {-1,0,1,0};
    float center[4] = {.5f,.5f,0,0};
    float inv0[4] = {};
    float inv1[4] = {};
    float mask[4] = {}; // kind, inverted, threshold, has parent
    float flags[4] = {}; // has clip, missing image mask, degenerate mask
    float uvBounds[4] = {0,0,1,1};
    float tiled[4] = {}; // enabled, repeat X, repeat Y
    float sampleRect[4] = {0,0,1,1};
    float sampleOrigin[4] = {};
    float sourceBounds[4] = {0,0,1,1};
    float sourceMap[4] = {};
    float sourceSize[4] = {};
    float sourceInv0[4] = {};
    float sourceInv1[4] = {};
};
struct BlurParameters {
    float uvMap[4] = {};
    float uvClamp[4] = {};
    float details[4] = {};
};
constexpr uint64_t kMaskBudget=256ull*1024*1024;
enum class DrawPass { Sprite, Mask, BlurBackdrop, BlurSprite };
static constexpr const char* shader = R"HLSL(
cbuffer Parameters : register(b0) {
    float4 tint, viewport, fill, center, inv0, inv1, maskInfo, flags, uvBounds, tiled, sampleRect, sampleOrigin, sourceBounds, sourceMap, sourceSize, sourceInv0, sourceInv1;
};
cbuffer BlurParameters : register(b1) {
    float4 blurUVMap, blurUVClamp, blurDetails;
};
Texture2D source : register(t0);
Texture2D maskTexture : register(t1);
Texture2D blurredColor : register(t2);
Texture2D unfilteredColor : register(t3);
SamplerState linearClamp : register(s0);
struct V { float4 p : SV_POSITION; float2 uv : TEXCOORD0; };
V vs(float2 p : POSITION, float2 uv : TEXCOORD0) {
    V o; o.p = float4(p.x * viewport.z * 2, -p.y * viewport.w * 2, 0, 1);
    o.uv = uv; return o;
}
float2 sourceCoordinate(float2 uv,float2 position) {
    if(sourceMap.x>0) {
        float2 pixel=uv*sourceSize.xy;
        if(sourceInv0.w>.5)pixel=float2(dot(float3(position,1),sourceInv0.xyz),dot(float3(position,1),sourceInv1.xyz));
        pixel=clamp(pixel,uvBounds.xy*sourceSize.xy,uvBounds.zw*sourceSize.xy);
        if(any(pixel<sourceBounds.xy)||any(pixel>=sourceBounds.zw))discard;
        uv=(pixel-sourceMap.zw)*sourceMap.xy;
    }
    return uv;
}
float4 spritePixel(V v) {
    if (fill.x >= 0) {
        float start = fill.y, range = fill.z;
        if (fill.x < 1.5) {
            float f = fill.x < .5 ? v.uv.x : 1-v.uv.y;
            if (f < min(start,start+range) || f > max(start,start+range)) discard;
        } else if (abs(range) < 1) {
            float2 d = float2(v.uv.x-center.x, 1-v.uv.y-center.y);
            float a = atan2(d.y,d.x) / 6.28318530718;
            float delta = frac(range < 0 ? start-a : a-start);
            if (delta > abs(range)) discard;
        }
        if (abs(range) < 1e-7) discard;
    }
    float2 uv = v.uv;
    if (tiled.x > .5) {
        if (tiled.y > .5) uv.x = frac(uv.x);
        if (tiled.z > .5) uv.y = frac(uv.y);
        uv = lerp(sampleRect.xy, sampleRect.zw, uv);
    }
    return source.SampleLevel(linearClamp,sourceCoordinate(clamp(uv,uvBounds.xy,uvBounds.zw),v.p.xy+sampleOrigin.xy),0);
}
float4 ps(V v) : SV_TARGET {
    if (flags.x > .5 && maskTexture.Load(int3(v.p.xy, 0)).r < .5) discard;
    return spritePixel(v) * tint;
}
float4 blurCompositePS(V v) : SV_TARGET {
    const float clipCoverage = flags.x > .5 ? maskTexture.Load(int3(v.p.xy, 0)).r : 1;
    if (clipCoverage <= 0) discard;
    // KG3D_DualKawaseBlur.fx (PS_MainUV) samples color from the backdrop
    // and uses only the SpriteFrame alpha to define the glass shape.
    const float maskAlpha = spritePixel(v).a;
    if (maskAlpha < 0.01) discard;
    const float2 uv = clamp(v.p.xy * blurUVMap.xy + blurUVMap.zw, blurUVClamp.xy, blurUVClamp.zw);
    const float4 blurred = blurredColor.SampleLevel(linearClamp, uv, 0);
    const float4 unfiltered = unfilteredColor.Load(int3(v.p.xy - blurDetails.xy, 0));
    // Interpolate premultiplied RGBA so a preview without a scene stays transparent.
    return lerp(unfiltered, blurred, maskAlpha * clipCoverage);
}
float4 blurVS(uint id : SV_VERTEXID) : SV_POSITION {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
float4 blurTap(float2 uv) {
    return source.SampleLevel(linearClamp, clamp(uv, blurUVClamp.xy, blurUVClamp.zw), 0);
}
float4 kawasePS(float4 position : SV_POSITION) : SV_TARGET {
    const float2 uv = position.xy * blurUVMap.xy + blurUVMap.zw;
    const float2 offset = blurDetails.xy;
    const float2 opposite = float2(offset.x, -offset.y);
    float4 sum;
    if (blurDetails.z > .5) {
        const float2 horizontal = float2(2 * offset.x, 0);
        const float2 vertical = float2(0, 2 * offset.y);
        sum = blurTap(uv - horizontal);
        sum += blurTap(uv - opposite) * 2;
        sum += blurTap(uv + vertical);
        sum += blurTap(uv + offset) * 2;
        sum += blurTap(uv + horizontal);
        sum += blurTap(uv + opposite) * 2;
        sum += blurTap(uv - vertical);
        sum += blurTap(uv - offset) * 2;
        return float4(sum.rgb * 0.0833, sum.a / 12);
    }
    sum = blurTap(uv) * 4;
    sum += blurTap(uv - offset);
    sum += blurTap(uv + offset);
    sum += blurTap(uv - opposite);
    sum += blurTap(uv + opposite);
    return sum * 0.125;
}
float4 maskPS(V v) : SV_TARGET {
    // Constant coverage is used for clearing/copying a mask and for rasterized
    // polygon geometry. No per-pixel trigonometry is needed for ellipse masks.
    if (maskInfo.x > 2.5) {
        float coverage = maskInfo.y > .5 ? 0 : 1;
        if (maskInfo.w > .5) coverage = min(coverage,maskTexture.Load(int3(v.p.xy,0)).r);
        return coverage.xxxx;
    }
    float2 position=v.p.xy+sampleOrigin.xy;
    float2 uv = float2(dot(float3(position,1),inv0.xyz),dot(float3(position,1),inv1.xyz));
    const bool inside = all(uv >= 0) && all(uv < 1) && flags.z < .5;
    float coverage = inside ? 1 : 0;
    if (maskInfo.x > 1.5) {
        if(sourceMap.x>0&&!inside)discard;
        coverage = 0;
        if (inside && flags.y < .5) {
            const float alpha = source.SampleLevel(linearClamp,sourceCoordinate(uv,position),0).a;
            coverage = flags.w > .5 && maskInfo.z == 0 ? alpha : (alpha >= maskInfo.z ? 1 : 0);
        }
    }
    if (maskInfo.y > .5) coverage = 1 - coverage;
    if (maskInfo.w > .5) coverage *= maskTexture.Load(int3(v.p.xy,0)).r;
    return coverage.xxxx;
}
)HLSL";

// C++ local-static initialization serializes the one compilation per process.
// Each renderer still owns its device-specific shader objects.
struct ShaderBytecode {
    ID3DBlob *vertex=nullptr, *pixel=nullptr, *mask=nullptr;
    std::string error;
    bool compile(const char* entry,const char* profile,ID3DBlob** code) {
        ID3DBlob* details=nullptr;
        const HRESULT hr=D3DCompile(shader,std::strlen(shader),"gpu_preview",nullptr,nullptr,
            entry,profile,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code,&details);
        if (FAILED(hr)) {
            char status[64];std::snprintf(status,sizeof(status),"D3DCompile %s (0x%08lx)",entry,static_cast<unsigned long>(hr));
            error=status;
            if (details) error.append(": ").append(static_cast<const char*>(details->GetBufferPointer()),details->GetBufferSize());
        }
        release(details);return SUCCEEDED(hr);
    }
    explicit ShaderBytecode(bool blur = false) {
        pr::ProfScope timer("gpu.compileShaders");
        if (blur) {
            if (compile("blurVS","vs_4_0",&vertex) && compile("kawasePS","ps_4_0",&pixel))
                compile("blurCompositePS","ps_4_0",&mask);
        } else if (compile("vs","vs_4_0",&vertex) && compile("ps","ps_4_0",&pixel)) {
            compile("maskPS","ps_4_0",&mask);
        }
    }
    ~ShaderBytecode() {release(vertex);release(pixel);release(mask);}
};

int integer(const ordered_json& obj, const char* key, int fallback) {
    return static_cast<int>(pr::numOr(pr::member(obj,key), fallback));
}
bool jsonBool(const ordered_json& obj, const char* key, bool fallback) {
    const auto& v = pr::member(obj,key); return v.is_null() ? fallback : pr::truthy(v);
}
D3D11_BLEND blendFactor(int n) {
    switch (n) {
    case 0: return D3D11_BLEND_ZERO; case 1: return D3D11_BLEND_ONE;
    case 768: return D3D11_BLEND_SRC_COLOR; case 769: return D3D11_BLEND_INV_SRC_COLOR;
    case 770: return D3D11_BLEND_SRC_ALPHA; case 771: return D3D11_BLEND_INV_SRC_ALPHA;
    case 772: return D3D11_BLEND_DEST_ALPHA; case 773: return D3D11_BLEND_INV_DEST_ALPHA;
    case 774: return D3D11_BLEND_DEST_COLOR; case 775: return D3D11_BLEND_INV_DEST_COLOR;
    case 776: return D3D11_BLEND_SRC_ALPHA_SAT;
    default: return static_cast<D3D11_BLEND>(0);
    }
}
// Full world matrix, including skew and reflected parents. Coordinates are node
// top-left local pixels; D3D screen coordinates increase downwards.
struct Transform {
    double a,b,c,d,x,y;
    Vertex vertex(double px,double py,double u,double v) const {
        return {float(x+a*px+b*py),float(y+c*px+d*py),float(u),float(v)};
    }
};
Transform transform(const pr::Node& n, double scale, int height) {
    const double theta = n.worldRotationZ * 3.141592653589793 / 180;
    const double a = n.hasLinear ? n.linA : std::cos(theta)*n.worldScaleX;
    const double b = n.hasLinear ? n.linB : std::sin(theta)*n.worldScaleX;
    const double c = n.hasLinear ? n.linC : -std::sin(theta)*n.worldScaleY;
    const double d = n.hasLinear ? n.linD : std::cos(theta)*n.worldScaleY;
    const double ox=-n.anchorX*n.width, oy=(1-n.anchorY)*n.height;
    return {a*scale,-c*scale,-b*scale,d*scale,
        (n.worldAnchorX+a*ox+c*oy)*scale,
        height-(n.worldAnchorY+b*ox+d*oy)*scale};
}

struct ViewTransform {
    GpuPreview::View view;
    GpuPreview::View requestedView;
    pr::BackgroundBlurSize blurFull{};
    pr::BackgroundBlurRect blurRegion{}, crop{};
    int logicalWidth=0,logicalHeight=0,width=0,height=0,projectionWidth=0,projectionHeight=0;
    double scaleX=1,scaleY=1,cameraX=0,cameraY=0,originX=0,originY=0;
    bool insideCanvas() const {
        return view.x>=0 && view.y>=0 && view.x+view.width<=logicalWidth && view.y+view.height<=logicalHeight;
    }
};
bool configureView(const pr::RenderOptions& options,const GpuPreview::View* request,
                   ViewTransform& result,std::string& error, int blurCount=0) {
    const double width=options.canvasWidth*options.scale,height=options.canvasHeight*options.scale;
    if(!std::isfinite(width)||!std::isfinite(height)||width<1||height<1||width>INT_MAX||height>INT_MAX) {
        error="无效的 GPU 画布尺寸";return false;
    }
    result={};result.logicalWidth=int(width);result.logicalHeight=int(height);
    result.view=request?*request:GpuPreview::View{0,0,double(result.logicalWidth),double(result.logicalHeight),
        GpuPreview::needsViewport(options)?std::min(1.,2048./std::max(result.logicalWidth,result.logicalHeight)):1.};
    auto& view=result.view;
    const double right=view.x+view.width,bottom=view.y+view.height;
    if(!std::isfinite(view.x)||!std::isfinite(view.y)||!std::isfinite(right)||!std::isfinite(bottom)||
       right<=view.x||bottom<=view.y||!std::isfinite(view.pixelScale)||view.pixelScale<=0||view.pixelScale>1||
       (!view.allowOutsideCanvas&&!result.insideCanvas())) {
        error="无效的 GPU 可见区域";return false;
    }
    const double physicalWidth=std::ceil(view.width*view.pixelScale),physicalHeight=std::ceil(view.height*view.pixelScale);
    if(physicalWidth>8192||physicalHeight>8192||physicalWidth*physicalHeight>64.*1024*1024) {
        error="GPU 可见区域超过单次绘制预算";return false;
    }
    result.width=std::max(1,int(physicalWidth));result.height=std::max(1,int(physicalHeight));
    result.scaleX=result.width/view.width;result.scaleY=result.height/view.height;
    result.requestedView=view;
    result.crop={0,0,result.width,result.height};
    if (blurCount) {
        const auto grid=pr::backgroundBlurView(result.logicalWidth*result.scaleX,result.logicalHeight*result.scaleY,
            view.x*result.scaleX,view.y*result.scaleY,result.width,result.height,blurCount,view.allowOutsideCanvas);
        result.blurFull=grid.fullSize;
        result.blurRegion=grid.region;
        const int left=grid.requested.x0-grid.region.x0,top=grid.requested.y0-grid.region.y0;
        result.crop={left,top,left+result.width,top+result.height};
        result.width=grid.region.width();result.height=grid.region.height();
        if (result.width>16384 || result.height>16384 || int64_t(result.width)*result.height>64*1024*1024) {
            error="背景模糊采样范围超过 GPU 单次绘制预算";return false;
        }
        view.x-=left/result.scaleX;view.y-=top/result.scaleY;
        view.width=result.width/result.scaleX;view.height=result.height/result.scaleY;
    }
    if(result.scaleX==1&&result.scaleY==1&&result.insideCanvas()) {
        // Keep one projection across export tiles where possible. Integer
        // viewport offsets retain the original document's pixel grid.
        result.projectionWidth=std::max(result.width,std::min(result.logicalWidth,8192));
        result.projectionHeight=std::max(result.height,std::min(result.logicalHeight,8192));
        result.cameraX=std::floor(view.x/result.projectionWidth)*result.projectionWidth;
        result.cameraY=std::floor(view.y/result.projectionHeight)*result.projectionHeight;
        if(view.x+view.width>result.cameraX+result.projectionWidth)result.cameraX=view.x;
        if(view.y+view.height>result.cameraY+result.projectionHeight)result.cameraY=view.y;
    } else {
        // A display view may cross the document edges, including at 1:1. Its
        // entire target must fit in the projection or D3D clips the geometry.
        result.projectionWidth=result.width;result.projectionHeight=result.height;
        result.cameraX=view.x;result.cameraY=view.y;
    }
    result.originX=(view.x-result.cameraX)*result.scaleX;
    result.originY=(view.y-result.cameraY)*result.scaleY;
    return true;
}
}

struct GpuPreview::PreparedFrame {
    struct Resource {
        int width=0,height=0;
        DXGI_FORMAT format=DXGI_FORMAT_R8G8B8A8_UNORM;
        bool target=false;
        pr::Image pixels;
        std::string cacheKey;
        double left=0,top=0;
    };
    struct Command {
        std::array<Vertex,4> quad;
        Parameters parameters;
        size_t image=0,clip=size_t(-1),destination=0;
        int sourceBlend=770,destinationBlend=771;
        DrawPass pass=DrawPass::Sprite;
        std::vector<Vertex> geometry;
        pr::BackgroundBlurRect backdropBounds{};
    };
    const pr::AssetIndex* index=nullptr;
    std::vector<Resource> resources;
    std::vector<Command> commands;
    size_t target=0;
    PreparationTimings timings;
    float background[4]={};
    ViewTransform view;
};

struct GpuPreview::Impl {
    ID3D11Device* dev;
    ID3D11DeviceContext* ctx;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11PixelShader* maskPS = nullptr;
    ID3D11VertexShader* blurVS = nullptr;
    ID3D11PixelShader* kawasePS = nullptr;
    ID3D11PixelShader* blurCompositePS = nullptr;
    ID3D11Buffer* blurConstants = nullptr;
    std::array<std::unique_ptr<Texture>,3> blurLevels;
    std::unique_ptr<Texture> blurSnapshot;
    ID3D11InputLayout* layout = nullptr;
    ID3D11Buffer* vertices = nullptr;
    size_t vertexCapacity = 6;
    ID3D11Buffer* constants = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    ID3D11RasterizerState* raster = nullptr;
    ID3D11DepthStencilState* depth = nullptr;
    std::map<std::pair<int,int>,ID3D11BlendState*> blends;
    std::unique_ptr<Texture> target, stagingTarget, white;
    ViewTransform activeView;
    GpuPreview::View publishedView;
    std::vector<std::unique_ptr<Texture>> masks;
    std::vector<std::unique_ptr<Texture>> softMasks;
    struct MaskState {
        pr::Node& node;
        const Transform& transform;
        MaskState* parent;
        size_t level;
        bool hasSoftCoverage;
        Texture* hard;
        Texture* soft = nullptr;
    };
    std::map<std::string,std::unique_ptr<Texture>> cache;
    struct ExternalTexture {
        std::weak_ptr<const pr::Image> image;
        std::unique_ptr<Texture> texture;
    };
    std::map<const pr::Image*, ExternalTexture> externalTextures;
    std::set<const pr::Image*> externalUsed;
    size_t bytes = 0;
    static constexpr size_t budget = 256ull * 1024 * 1024;
    uint64_t frame = 0;
    const pr::AssetIndex* assetIndex = nullptr;
    const pr::RenderOptions* options = nullptr;
    pr::RenderStats* stats = nullptr;
    pr::AtlasCache* atlas = nullptr;
    std::string failure;
    bool initialized = false;
    std::string initializationError;
    struct Timer { ID3D11Query *disjoint=nullptr,*begin=nullptr,*end=nullptr; bool pending=false; };
    std::array<Timer,4> timers{};
    Timer* activeTimer = nullptr;
    double gpuMs = 0;
    PreparedFrame* recording=nullptr;
    size_t recordingResourceBytes=0,recordingGeometryBytes=0,recordingBudget=size_t(-1);
    bool recordingBudgetExceeded=false;
    std::shared_ptr<const PreparedFrame> prepared;
    std::vector<std::unique_ptr<Texture>> preparedOwned;
    std::vector<Texture*> preparedTextures;
    size_t uploadCursor=0,drawCursor=0;
    int uploadRow=0;
    bool preparedCleared=false;
    Texture* preparedTarget=nullptr;

    Impl(ID3D11Device* d,ID3D11DeviceContext* c):dev(d),ctx(c) { if(dev)dev->AddRef(); if(ctx)ctx->AddRef(); }
    ~Impl() {
        for (auto& t:timers) { release(t.disjoint); release(t.begin); release(t.end); }
        for (auto& kv:blends) release(kv.second);
        release(blurVS); release(kawasePS); release(blurCompositePS); release(blurConstants);
        release(vs); release(ps); release(maskPS); release(layout); release(vertices);
        release(constants); release(sampler); release(raster); release(depth);
        release(ctx); release(dev);
    }
    bool check(HRESULT hr,const char* operation) {
        if (SUCCEEDED(hr)) return true;
        char code[32]; std::snprintf(code,sizeof(code)," (0x%08lx)",static_cast<unsigned long>(hr));
        failure=std::string(operation)+code; return false;
    }
    bool checkRecordingBudget(size_t additional=0) {
        if (!recording) return true;
        const size_t bytes=sizeof(PreparedFrame)+recordingResourceBytes+recordingGeometryBytes+
            recording->resources.capacity()*sizeof(PreparedFrame::Resource)+
            recording->commands.capacity()*sizeof(PreparedFrame::Command);
        if (bytes<=recordingBudget && additional<=recordingBudget-bytes) return true;
        recordingBudgetExceeded=true;failure="GPU 预热资源超过缓存预算";return false;
    }
    std::unique_ptr<Texture> makeTexture(int w,int h,const pr::Image* pixels=nullptr,bool rt=false,bool singleChannel=false) {
        if (w<=0 || h<=0 || w>16384 || h>16384 || uint64_t(w)*h*(singleChannel?1:4)>budget) {
            failure="GPU 纹理尺寸或容量超出限制"; return {};
        }
        auto t=std::make_unique<Texture>(); t->w=w; t->h=h;
        t->format=singleChannel?DXGI_FORMAT_R8_UNORM:DXGI_FORMAT_R8G8B8A8_UNORM;
        if (recording) {
            if (!checkRecordingBudget(sizeof(PreparedFrame::Resource)+(pixels?pixels->pixels.size():0))) return {};
            PreparedFrame::Resource resource;resource.width=w;resource.height=h;resource.target=rt;resource.format=t->format;
            if (pixels) resource.pixels=*pixels;
            t->recordedId=recording->resources.size();
            recordingResourceBytes+=resource.pixels.pixels.capacity()+resource.cacheKey.capacity();
            recording->resources.push_back(std::move(resource));
            if (!checkRecordingBudget()) return {};
            return t;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=w; desc.Height=h; desc.MipLevels=desc.ArraySize=1;
        desc.Format=t->format; desc.SampleDesc.Count=1;
        desc.Usage=D3D11_USAGE_DEFAULT;
        desc.BindFlags=D3D11_BIND_SHADER_RESOURCE | (rt?D3D11_BIND_RENDER_TARGET:0);
        D3D11_SUBRESOURCE_DATA data{};
        if (pixels) { data.pSysMem=pixels->pixels.data(); data.SysMemPitch=w*4; }
        if (!check(dev->CreateTexture2D(&desc,pixels?&data:nullptr,&t->tex),"CreateTexture2D") ||
            !check(dev->CreateShaderResourceView(t->tex,nullptr,&t->srv),"CreateShaderResourceView") ||
            (rt && !check(dev->CreateRenderTargetView(t->tex,nullptr,&t->rtv),"CreateRenderTargetView"))) return {};
        return t;
    }
    ID3D11BlendState* blend(int src,int dst) {
        auto key=std::make_pair(src,dst); auto found=blends.find(key);
        if (found!=blends.end()) return found->second;
        if (!blendFactor(src) || !blendFactor(dst)) { failure="不支持的精灵混合因子"; return nullptr; }
        D3D11_BLEND_DESC desc{}; auto& r=desc.RenderTarget[0];
        r.BlendEnable=TRUE; r.SrcBlend=blendFactor(src); r.DestBlend=blendFactor(dst);
        r.BlendOp=r.BlendOpAlpha=D3D11_BLEND_OP_ADD;
        r.SrcBlendAlpha=D3D11_BLEND_ONE; r.DestBlendAlpha=D3D11_BLEND_INV_SRC_ALPHA;
        r.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
        ID3D11BlendState* state=nullptr;
        if (!check(dev->CreateBlendState(&desc,&state),"CreateBlendState")) return nullptr;
        blends.emplace(key,state); return state;
    }
    bool init() {
        static const ShaderBytecode code;
        if (!code.error.empty()) {failure=code.error;return false;}
        auto* vcode=code.vertex;auto* pcode=code.pixel;auto* mcode=code.mask;
        bool ok=true;
        if (ok) {
            D3D11_INPUT_ELEMENT_DESC elements[]={{"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,8,D3D11_INPUT_PER_VERTEX_DATA,0}};
            ok=check(dev->CreateVertexShader(vcode->GetBufferPointer(),vcode->GetBufferSize(),nullptr,&vs),"CreateVertexShader") &&
               check(dev->CreatePixelShader(pcode->GetBufferPointer(),pcode->GetBufferSize(),nullptr,&ps),"CreatePixelShader") &&
               check(dev->CreatePixelShader(mcode->GetBufferPointer(),mcode->GetBufferSize(),nullptr,&maskPS),"CreateMaskShader") &&
               check(dev->CreateInputLayout(elements,2,vcode->GetBufferPointer(),vcode->GetBufferSize(),&layout),"CreateInputLayout");
        }
        if (!ok) return false;
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth=sizeof(Vertex)*6; bd.Usage=D3D11_USAGE_DYNAMIC;
        bd.BindFlags=D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
        if (!check(dev->CreateBuffer(&bd,nullptr,&vertices),"CreateVertexBuffer")) return false;
        bd.ByteWidth=sizeof(Parameters); bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        if (!check(dev->CreateBuffer(&bd,nullptr,&constants),"CreateConstantBuffer")) return false;
        D3D11_SAMPLER_DESC sd{}; sd.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD=0;
        if (!check(dev->CreateSamplerState(&sd,&sampler),"CreateSamplerState")) return false;
        D3D11_RASTERIZER_DESC rd{}; rd.FillMode=D3D11_FILL_SOLID; rd.CullMode=D3D11_CULL_NONE; rd.DepthClipEnable=TRUE;
        if (!check(dev->CreateRasterizerState(&rd,&raster),"CreateRasterizerState")) return false;
        D3D11_DEPTH_STENCIL_DESC dd{};
        if (!check(dev->CreateDepthStencilState(&dd,&depth),"CreateDepthStencilState")) return false;
        pr::Image pixel(1,1,255,255,255,255); white=makeTexture(1,1,&pixel);
        if (!white || !blend(1,771)) return false;
        for (auto& t:timers) {
            D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
            if (FAILED(dev->CreateQuery(&q,&t.disjoint))) continue;
            q.Query=D3D11_QUERY_TIMESTAMP;
            if (FAILED(dev->CreateQuery(&q,&t.begin)) || FAILED(dev->CreateQuery(&q,&t.end))) {
                release(t.disjoint); release(t.begin); release(t.end);
            }
        }
        return true;
    }
    void evict() {
        while ((bytes>budget || cache.size()>4096) && !cache.empty()) {
            auto victim=std::min_element(cache.begin(),cache.end(),[](const auto& a,const auto& b){return a.second->used<b.second->used;});
            bytes-=victim->second->bytes()+victim->first.size()+sizeof(Texture); cache.erase(victim);
        }
    }
    Texture* find(const std::string& key) {
        auto it=cache.find(key); if (it==cache.end()) return nullptr;
        it->second->used=++frame; return it->second.get();
    }
    std::unique_ptr<Texture> makeSource(const pr::Image& image,const std::string& key={}) {
        if(image.empty())return std::make_unique<Texture>();
        if(image.width<=16384&&image.height<=16384)return makeTexture(image.width,image.height,&image);
        if(image.pixels.size()>budget){failure="分块源图超过 256 MiB 资源预算";return {};}
        auto root=std::make_unique<Texture>();root->w=image.width;root->h=image.height;
        size_t tileBytes=0;
        for(int y=0;y<image.height;y+=2048)for(int x=0;x<image.width;x+=2048) {
            const int width=std::min(2048,image.width-x),height=std::min(2048,image.height-y);
            const int left=std::max(0,x-1),top=std::max(0,y-1);
            const int right=std::min(image.width,x+width+1),bottom=std::min(image.height,y+height+1);
            const std::string partKey=key.empty()?std::string():"part:"+key+":"+std::to_string(x)+","+std::to_string(y);
            std::unique_ptr<Texture> part;
            if(!recording&&!partKey.empty()) {
                auto cached=cache.find(partKey);
                if(cached!=cache.end()) {
                    bytes-=cached->second->bytes()+cached->first.size()+sizeof(Texture);
                    part=std::move(cached->second);cache.erase(cached);
                }
            }
            if(!part) {
                auto pixels=pr::cropImage(image,left,top,right,bottom);
                part=makeTexture(pixels.width,pixels.height,&pixels);
            }
            if(!part)return {};
            part->tileX=x;part->tileY=y;part->contentWidth=width;part->contentHeight=height;part->uploadX=left;part->uploadY=top;
            if(recording&&!partKey.empty()) {
                auto& resource=recording->resources[part->recordedId];
                recordingResourceBytes-=resource.cacheKey.capacity();resource.cacheKey=partKey;
                recordingResourceBytes+=resource.cacheKey.capacity();
                if(!checkRecordingBudget())return {};
            }
            tileBytes+=part->bytes()+sizeof(Texture);
            root->parts.push_back(std::move(part));
            if(tileBytes+root->parts.capacity()*sizeof(std::unique_ptr<Texture>)>budget){failure="分块源图及过滤边界超过 256 MiB 资源预算";return {};}
        }
        return root;
    }
    Texture* put(const std::string& key,const pr::Image& image,double left=0,double top=0) {
        auto t=makeSource(image,key);
        if (!t) return nullptr;
        t->left=left; t->top=top; t->used=++frame; bytes+=t->bytes()+key.size()+sizeof(Texture);
        if (recording && t->recordedId!=size_t(-1)) {
            auto& resource=recording->resources[t->recordedId];
            recordingResourceBytes-=resource.cacheKey.capacity();
            resource.cacheKey=key;resource.left=left;resource.top=top;
            recordingResourceBytes+=resource.cacheKey.capacity();
            if (!checkRecordingBudget()) return nullptr;
        }
        auto* result=t.get(); cache.emplace(key,std::move(t)); return result;
    }
    Texture* sprite(const std::string& uuid,bool trimmed=true) {
        const std::string key="sprite:"+uuid+(trimmed?":trim":":raw");
        if (auto* t=find(key)) return t;
        CpuTimer timer(recording?&recording->timings.spriteDecodeMs:nullptr);
        const auto* info=assetIndex->resolveSpriteFrame(uuid);
        pr::Image image;
        if (!info || !atlas->getSpriteImage(*info,image)) {
            stats->missingSpriteFrames++;
            pr::Diagnostic d("warning","sprite-frame-unresolved","resource","[Resource] 缺失 SpriteFrame 或贴图: "+uuid);
            d.details=ordered_json{{"uuid",uuid}}; stats->diagnostics.push_back(std::move(d));
            return nullptr;
        }
        if (!trimmed) {
            const int w=std::max(1,int(info->rawWidth?info->rawWidth:image.width));
            const int h=std::max(1,int(info->rawHeight?info->rawHeight:image.height));
            if (int64_t(w)*h>64*1024*1024) { failure="原始精灵尺寸超出限制"; return nullptr; }
            pr::Image raw(w,h);
            const int x=int(std::nearbyint((w-image.width)/2.0+info->offsetX));
            const int y=int(std::nearbyint((h-image.height)/2.0-info->offsetY));
            for (int row=std::max(0,-y);row<std::min(image.height,h-y);++row) {
                const int l=std::max(0,-x),r=std::min(image.width,w-x);
                if (r>l) std::memcpy(raw.at(x+l,y+row),image.at(l,row),size_t(r-l)*4);
            }
            image=std::move(raw);
        }
        return put(key,image);
    }
    bool draw(const std::array<Vertex,4>& q,Texture* image,Texture* clip,Parameters p,
              int src=770,int dst=771,Texture* destination=nullptr,DrawPass pass=DrawPass::Sprite,
              const std::vector<Vertex>* geometry=nullptr) {
        const bool maskPass = pass == DrawPass::Mask;
        if(image&&!image->parts.empty()) {
            Parameters sourceParameters=p;
            sourceParameters.sourceSize[0]=float(image->w);sourceParameters.sourceSize[1]=float(image->h);
            if(maskPass) {
                for(int i=0;i<3;++i){sourceParameters.sourceInv0[i]=p.inv0[i]*image->w;sourceParameters.sourceInv1[i]=p.inv1[i]*image->h;}
                sourceParameters.sourceInv0[3]=1;
            } else if(p.tiled[0]<.5f) {
                const double ax=double(q[1].x)-q[0].x,ay=double(q[1].y)-q[0].y;
                const double bx=double(q[3].x)-q[0].x,by=double(q[3].y)-q[0].y,det=ax*by-ay*bx;
                if(std::abs(det)>1e-12) {
                    const double px=double(q[0].x)+activeView.projectionWidth*.5,py=double(q[0].y)+activeView.projectionHeight*.5;
                    auto inverse=[&](double first,double alongX,double alongY,float* output) {
                        const double a=(alongX*by-alongY*ay)/det,b=(-alongX*bx+alongY*ax)/det;
                        output[0]=float(a);output[1]=float(b);output[2]=float(first-a*px-b*py);
                    };
                    inverse(double(q[0].u)*image->w,(double(q[1].u)-q[0].u)*image->w,(double(q[3].u)-q[0].u)*image->w,sourceParameters.sourceInv0);
                    inverse(double(q[0].v)*image->h,(double(q[1].v)-q[0].v)*image->h,(double(q[3].v)-q[0].v)*image->h,sourceParameters.sourceInv1);
                    sourceParameters.sourceInv0[3]=1;
                }
            }
            double visibleLeft=0,visibleTop=0,visibleRight=image->w,visibleBottom=image->h;
            if(sourceParameters.sourceInv0[3]>.5f) {
                visibleLeft=visibleTop=DBL_MAX;visibleRight=visibleBottom=-DBL_MAX;
                for(double y:{activeView.originY,activeView.originY+activeView.height})for(double x:{activeView.originX,activeView.originX+activeView.width}) {
                    const double u=sourceParameters.sourceInv0[0]*x+sourceParameters.sourceInv0[1]*y+sourceParameters.sourceInv0[2];
                    const double v=sourceParameters.sourceInv1[0]*x+sourceParameters.sourceInv1[1]*y+sourceParameters.sourceInv1[2];
                    visibleLeft=std::min(visibleLeft,u);visibleRight=std::max(visibleRight,u);
                    visibleTop=std::min(visibleTop,v);visibleBottom=std::max(visibleBottom,v);
                }
            }
            for(const auto& part:image->parts) {
                if(visibleRight+16<part->tileX||visibleBottom+16<part->tileY||visibleLeft-16>part->tileX+part->contentWidth||visibleTop-16>part->tileY+part->contentHeight)continue;
                Parameters parameters=sourceParameters;
                parameters.sourceBounds[0]=float(part->tileX);parameters.sourceBounds[1]=float(part->tileY);
                parameters.sourceBounds[2]=float(part->tileX+part->contentWidth+(part->tileX+part->contentWidth==image->w?1:0));
                parameters.sourceBounds[3]=float(part->tileY+part->contentHeight+(part->tileY+part->contentHeight==image->h?1:0));
                parameters.sourceMap[0]=1.f/part->w;parameters.sourceMap[1]=1.f/part->h;
                parameters.sourceMap[2]=float(part->uploadX);parameters.sourceMap[3]=float(part->uploadY);
                if(!maskPass&&p.tiled[0]<.5f) {
                    float left=q[0].u,right=left,top=q[0].v,bottom=top;
                    for(const auto& vertex:q){left=std::min(left,vertex.u);right=std::max(right,vertex.u);top=std::min(top,vertex.v);bottom=std::max(bottom,vertex.v);}
                    if(right*image->w<parameters.sourceBounds[0]||bottom*image->h<parameters.sourceBounds[1]||left*image->w>=parameters.sourceBounds[2]||top*image->h>=parameters.sourceBounds[3])continue;
                }
                if(!draw(q,part.get(),clip,parameters,src,dst,destination,pass,geometry))return false;
            }
            return true;
        }
        if (!image || (!recording && !image->srv) || image->w<=0 || image->h<=0) return failure.empty();
        Texture* output=preparedTarget?preparedTarget:target.get();
        if (!destination) destination=output;
        p.viewport[0]=float(activeView.projectionWidth);p.viewport[1]=float(activeView.projectionHeight);
        p.viewport[2]=1.f/activeView.projectionWidth;p.viewport[3]=1.f/activeView.projectionHeight;
        p.sampleOrigin[0]=float(activeView.originX);p.sampleOrigin[1]=float(activeView.originY);
        p.flags[0]=clip?1.f:0.f;
        if (recording) {
            if (pass==DrawPass::Sprite && (!blendFactor(src) || !blendFactor(dst))) {failure="不支持的精灵混合因子";return false;}
            if (geometry && !checkRecordingBudget(geometry->size()*sizeof(Vertex))) return false;
            recording->commands.push_back({q,p,image->recordedId,clip?clip->recordedId:size_t(-1),destination->recordedId,src,dst,pass});
            if (geometry) {
                recording->commands.back().geometry=*geometry;
                recordingGeometryBytes+=recording->commands.back().geometry.capacity()*sizeof(Vertex);
            }
            return checkRecordingBudget();
        }
        // Creator's quad is BL, BR, TL / BR, TR, TL. Matching its diagonal
        // also matches the interpolation rounding at fractional coordinates.
        const Vertex data[]={q[3],q[2],q[0],q[2],q[1],q[0]};
        const size_t count=geometry?geometry->size():6;
        if (count>vertexCapacity) {
            D3D11_BUFFER_DESC desc{};desc.ByteWidth=UINT(count*sizeof(Vertex));
            desc.Usage=D3D11_USAGE_DYNAMIC;desc.BindFlags=D3D11_BIND_VERTEX_BUFFER;desc.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
            ID3D11Buffer* grown=nullptr;
            if (!check(dev->CreateBuffer(&desc,nullptr,&grown),"Grow vertices")) return false;
            release(vertices);vertices=grown;vertexCapacity=count;
            UINT stride=sizeof(Vertex),offset=0;ctx->IASetVertexBuffers(0,1,&vertices,&stride,&offset);
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (!check(ctx->Map(vertices,0,D3D11_MAP_WRITE_DISCARD,0,&mapped),"Map vertices")) return false;
        std::memcpy(mapped.pData,geometry?geometry->data():data,count*sizeof(Vertex)); ctx->Unmap(vertices,0);
        if (!check(ctx->Map(constants,0,D3D11_MAP_WRITE_DISCARD,0,&mapped),"Map constants")) return false;
        std::memcpy(mapped.pData,&p,sizeof(p)); ctx->Unmap(constants,0);
        clearShaderResources();
        ctx->OMSetRenderTargets(1,&destination->rtv,nullptr);
        auto* state=pass==DrawPass::Sprite?blend(src,dst):nullptr;
        if (pass==DrawPass::Sprite && !state) return false;
        ctx->OMSetBlendState(state,nullptr,0xffffffff);
        const bool glass = pass == DrawPass::BlurSprite;
        ctx->PSSetShader(glass?blurCompositePS:(maskPass?maskPS:ps),nullptr,0);
        ID3D11ShaderResourceView* resources[]={image->srv,clip?clip->srv:white->srv,
            glass?blurLevels[0]->srv:nullptr,glass?blurSnapshot->srv:nullptr};
        if (glass) ctx->PSSetConstantBuffers(1,1,&blurConstants);
        ctx->PSSetShaderResources(0,glass?4:2,resources);
        ctx->Draw(UINT(count),0); return true;
    }
    std::array<Vertex,4> quad(const Transform& m,double x,double y,double w,double h,
                             double u0=0,double v0=0,double u1=1,double v1=1) {
        // Keep the camera origin out of the float vertex coordinates, like
        // Creator's world vertices followed by its centered orthographic camera.
        // Adding half the canvas before rounding loses subpixel precision.
        Transform centered=m;centered.x-=activeView.projectionWidth*.5;centered.y-=activeView.projectionHeight*.5;
        return {centered.vertex(x,y,u0,v0),centered.vertex(x+w,y,u1,v0),
                centered.vertex(x+w,y+h,u1,v1),centered.vertex(x,y+h,u0,v1)};
    }
    bool visible(const std::array<Vertex,4>& q) {
        float l=q[0].x,r=l,t=q[0].y,b=t;
        for (auto& v:q) { l=std::min(l,v.x);r=std::max(r,v.x);t=std::min(t,v.y);b=std::max(b,v.y); }
        const double x=activeView.originX-activeView.projectionWidth*.5;
        const double y=activeView.originY-activeView.projectionHeight*.5;
        return r>=x&&b>=y&&l<x+activeView.width&&t<y+activeView.height;
    }
    pr::BackgroundBlurRect blurBounds(const std::array<Vertex,4>& q) const {
        const auto& view=activeView.blurRegion;
        const double xOffset=view.x0+activeView.projectionWidth*.5-activeView.originX;
        const double yOffset=view.y0+activeView.projectionHeight*.5-activeView.originY;
        double left=q[0].x,right=left,top=q[0].y,bottom=top;
        for (const auto& vertex:q) {
            left=std::min(left,double(vertex.x)); right=std::max(right,double(vertex.x));
            top=std::min(top,double(vertex.y)); bottom=std::max(bottom,double(vertex.y));
        }
        return {int(std::clamp(std::floor(left+xOffset),double(view.x0),double(view.x1))),
                int(std::clamp(std::floor(top+yOffset),double(view.y0),double(view.y1))),
                int(std::clamp(std::ceil(right+xOffset),double(view.x0),double(view.x1))),
                int(std::clamp(std::ceil(bottom+yOffset),double(view.y0),double(view.y1)))};
    }
    bool initBlurPipeline() {
        if (blurConstants) return true;
        static const ShaderBytecode code(true);
        if (!code.error.empty()) { failure=code.error; return false; }
        if (!blurVS && !check(dev->CreateVertexShader(code.vertex->GetBufferPointer(),code.vertex->GetBufferSize(),nullptr,&blurVS),"CreateBlurVertexShader")) return false;
        if (!kawasePS && !check(dev->CreatePixelShader(code.pixel->GetBufferPointer(),code.pixel->GetBufferSize(),nullptr,&kawasePS),"CreateKawaseShader")) return false;
        if (!blurCompositePS && !check(dev->CreatePixelShader(code.mask->GetBufferPointer(),code.mask->GetBufferSize(),nullptr,&blurCompositePS),"CreateBlurCompositeShader")) return false;
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth=sizeof(BlurParameters); desc.Usage=D3D11_USAGE_DEFAULT; desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        return check(dev->CreateBuffer(&desc,nullptr,&blurConstants),"CreateBlurConstants");
    }
    // Map pixels in a cropped destination level onto the original full-canvas
    // sampling grid. Subtract the crop origins in double precision before the
    // shader sees them so an exported tile keeps the same sampling phase.
    static BlurParameters blurMapping(const pr::BackgroundBlurLevel& input,const pr::BackgroundBlurLevel& output) {
        BlurParameters p;
        auto axis=[&](int i,int inSize,int inStart,int inLength,int outSize,int outStart) {
            const double ratio=double(inSize)/outSize;
            p.uvMap[i]=float(ratio/inLength);
            p.uvMap[i+2]=float((outStart*ratio-inStart)/inLength);
            // A tool viewport can include pixels outside the design canvas.
            const int first=std::clamp(-int64_t(inStart),int64_t(0),int64_t(inLength-1));
            const int last=std::clamp(int64_t(inSize)-1-inStart,int64_t(first),int64_t(inLength-1));
            p.uvClamp[i]=float((first+.5)/inLength);
            p.uvClamp[i+2]=float((last+.5)/inLength);
            p.details[i]=1.f/inLength;
        };
        axis(0,input.fullSize.width,input.region.x0,input.region.width(),output.fullSize.width,output.region.x0);
        axis(1,input.fullSize.height,input.region.y0,input.region.height(),output.fullSize.height,output.region.y0);
        return p;
    }
    bool ensureBlurTexture(std::unique_ptr<Texture>& texture,int width,int height,bool renderTarget) {
        if (texture && texture->w==width && texture->h==height) return true;
        texture=makeTexture(width,height,nullptr,renderTarget);
        return bool(texture);
    }
    bool prepareBackdrop(const pr::BackgroundBlurRect& bounds) {
        if (recording) {
            auto& command=recording->commands.emplace_back();
            command.pass=DrawPass::BlurBackdrop;
            command.backdropBounds=bounds;
            return checkRecordingBudget();
        }
        if (!initBlurPipeline() || !ensureBlurTexture(blurSnapshot,bounds.width(),bounds.height(),false)) return false;
        auto* source=preparedTarget?preparedTarget:target.get();
        const auto& view=activeView.blurRegion;
        const int rawX=bounds.x0-view.x0, rawY=bounds.y0-view.y0;
        const D3D11_BOX box{UINT(rawX),UINT(rawY),0,UINT(rawX+bounds.width()),UINT(rawY+bounds.height()),1};
        unbind();
        ctx->CopySubresourceRegion(blurSnapshot->tex,0,0,0,0,source->tex,0,&box);

        const auto full=activeView.blurFull;
        pr::BackgroundBlurRect region=bounds;
        region.x0=std::clamp(region.x0,0,full.width-1); region.x1=std::clamp(region.x1,region.x0+1,full.width);
        region.y0=std::clamp(region.y0,0,full.height-1); region.y1=std::clamp(region.y1,region.y0+1,full.height);
        const auto levels=pr::backgroundBlurPlan(full,region);
        pr::BackgroundBlurLevel input{full,view};
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(blurVS,nullptr,0);
        ctx->PSSetShader(kawasePS,nullptr,0);
        ctx->PSSetConstantBuffers(1,1,&blurConstants);
        ctx->OMSetBlendState(nullptr,nullptr,0xffffffff);
        for (size_t i=1;i<levels.size();++i) {
            const auto& output=levels[i];
            auto& destination=blurLevels[i<=3?i-1:5-i];
            if (!ensureBlurTexture(destination,output.region.width(),output.region.height(),true)) return false;
            const D3D11_VIEWPORT viewport{0,0,float(destination->w),float(destination->h),0,1};
            ctx->RSSetViewports(1,&viewport);
            auto p=blurMapping(input,output);
            p.details[2]=i>3?1.f:0.f;
            ctx->UpdateSubresource(blurConstants,0,nullptr,&p,0,0);
            clearShaderResources();
            ctx->OMSetRenderTargets(1,&destination->rtv,nullptr);
            ctx->PSSetShaderResources(0,1,&source->srv);
            ctx->Draw(3,0);
            source=destination.get(); input=output;
        }
        auto composite=blurMapping(input,{full,view});
        composite.details[0]=float(rawX); composite.details[1]=float(rawY);
        ctx->UpdateSubresource(blurConstants,0,nullptr,&composite,0,0);
        unbind(); bindPipeline();
        return true;
    }
    bool drawBackground() {
        const std::array<float,4> color={30/255.f,30/255.f,35/255.f,1};
        const bool coversView=options->showBackground && activeView.insideCanvas();
        const std::array<float,4> clear=coversView ? color : std::array<float,4>{};
        if (recording) std::copy(clear.begin(),clear.end(),recording->background);
        else ctx->ClearRenderTargetView(target->rtv,clear.data());
        if (!options->showBackground || coversView) return true;

        const auto& view=activeView.view;
        const double left=std::max(0.,view.x), top=std::max(0.,view.y);
        const double right=std::min(double(activeView.logicalWidth),view.x+view.width);
        const double bottom=std::min(double(activeView.logicalHeight),view.y+view.height);
        if (right<=left || bottom<=top) return true;
        Transform rect{activeView.scaleX,0,0,activeView.scaleY,
            (left-activeView.cameraX)*activeView.scaleX,(top-activeView.cameraY)*activeView.scaleY};
        Parameters parameters;
        std::copy(color.begin(),color.end(),parameters.tint);
        return draw(quad(rect,0,0,right-left,bottom-top),white.get(),nullptr,parameters,1,0);
    }
    bool nodeSprite(pr::Node& n,MaskState* maskState,double opacity,const Transform& m) {
        auto* comp=n.sprite();
        const auto& override=options->previewSpriteFrame;
        const bool hasOverride=override.node==&n;
        if ((!comp && !hasOverride) || !options->sprites || n.width<=0 || n.height<=0) return true;
        const ordered_json emptySprite;
        const auto& data=comp?comp->json():emptySprite;
        const auto& ref=pr::member(data,"_spriteFrame");
        const auto uuid=hasOverride?override.uuid:pr::strOr(pr::member(ref,"__uuid__"),"");
        const auto spriteQuad=quad(m,0,0,n.width,n.height);
        if (uuid.empty() || !visible(spriteQuad)) return true;
        const int kind=integer(data,"_type",0);
        if (kind<0 || kind>3) { failure="不支持的 Sprite 类型"; return false; }
        Texture frameSize;
        Texture* t=nullptr;
        Texture* sample=nullptr;
        const auto* frameInfo=assetIndex->resolveSpriteFrame(uuid);
        bool atlasSampling=false;
        if (kind<=1 && frameInfo) {
            const auto key="atlas:"+(frameInfo->rawTextureUuid.empty()?frameInfo->plist:frameInfo->rawTextureUuid);
            sample=find(key);
            // Keep cropped-frame support for textures that still require the
            // large-resource path. Normal atlases use the engine's actual UV
            // precision, rather than renormalizing every frame to [0,1].
            if (!sample) {
                const auto* pixels=atlas->getTextureImage(pr::spriteTexturePath(*assetIndex,*frameInfo));
                if (pixels && pixels->width<=16384 && pixels->height<=16384 && pixels->pixels.size()<=budget) {
                    sample=put(key,*pixels);
                    if(!sample)return false;
                }
            }
            if (sample && frameInfo->width>0 && frameInfo->height>0 && frameInfo->trimX>=0 && frameInfo->trimY>=0 &&
                frameInfo->trimX+(frameInfo->rotated?frameInfo->height:frameInfo->width)<=sample->w &&
                frameInfo->trimY+(frameInfo->rotated?frameInfo->width:frameInfo->height)<=sample->h) {
                frameSize.w=int(frameInfo->width);frameSize.h=int(frameInfo->height);
                t=&frameSize;
                atlasSampling=true;
            }
        }
        if (!t) {
            t=sprite(uuid,kind!=0 || jsonBool(data,"_isTrimmedMode",true));
            sample=t;
        }
        if (!t) return failure.empty();
        const int src=integer(data,"_srcBlendFactor",770), dst=integer(data,"_dstBlendFactor",771);
        // Creator packs cascaded opacity into the vertex color's alpha byte.
        Parameters p; p.tint[0]=n.colorR/255.f; p.tint[1]=n.colorG/255.f; p.tint[2]=n.colorB/255.f; p.tint[3]=float(std::floor(opacity)/255);
        // Preserve game-side SpriteExt semantics, even though the historical
        // Creator exporter only serialized these flags. Node scale composes
        // with this local reflection through m.
        bool flipX=false,flipY=false;
        if(auto* ext=n.getEnabledComponent("cc.SpriteExt")) {
            flipX=jsonBool(ext->json(),"flippedX",false);
            flipY=jsonBool(ext->json(),"flippedY",false);
        }
        const bool blur=assetIndex->paths().isHd && pr::spriteBackgroundBlur(n);
        bool backdropReady=false;
        Texture* clip=maskState?maskState->hard:nullptr;
        auto paint=[&](const std::array<Vertex,4>& q,Texture* texture,const Parameters& parameters,
                       const std::vector<Vertex>* geometry=nullptr) {
            if (blur && !backdropReady) {
                const auto bounds=blurBounds(spriteQuad);
                if (bounds.width()<=0 || bounds.height()<=0) return true;
                if (maskState && maskState->hasSoftCoverage) {
                    clip=glassMask(*maskState);
                    if (!clip) return false;
                }
                if (!prepareBackdrop(bounds)) return false;
                backdropReady=true;
            }
            return draw(q,texture,clip,parameters,src,dst,nullptr,
                        blur?DrawPass::BlurSprite:DrawPass::Sprite,geometry);
        };
        auto patch=[&](double x,double y,double w,double h,double u0,double v0,double u1,double v1) {
            if (w<=0 || h<=0) return true;
            if (kind==1) {
                p.uvBounds[0]=float(std::min((u0+u1)/2,u0+.5/t->w));
                p.uvBounds[1]=float(std::min((v0+v1)/2,v0+.5/t->h));
                p.uvBounds[2]=float(std::max((u0+u1)/2,u1-.5/t->w));
                p.uvBounds[3]=float(std::max((v0+v1)/2,v1-.5/t->h));
            }
            auto q=quad(m,flipX?n.width-x:x,flipY?n.height-y:y,flipX?-w:w,flipY?-h:h,u0,v0,u1,v1);
            Parameters parameters=p;
            if (atlasSampling) {
                // Normalize once, after atlas coordinates are calculated in
                // double precision. Rounding frame UVs first changes filtering.
                const double us[]={u0,u1,u1,u0},vs[]={v0,v0,v1,v1};
                for(size_t i=0;i<q.size();++i) {
                    const double x=frameInfo->rotated?(1-vs[i])*t->h:us[i]*t->w;
                    const double y=frameInfo->rotated?us[i]*t->w:vs[i]*t->h;
                    q[i].u=float((frameInfo->trimX+x)/sample->w);
                    q[i].v=float((frameInfo->trimY+y)/sample->h);
                }
                // The engine samples the complete atlas across slice boundaries;
                // clamping each patch to half a texel changes stretched edges.
                parameters.uvBounds[0]=parameters.uvBounds[1]=0;
                parameters.uvBounds[2]=parameters.uvBounds[3]=1;
            }
            return !visible(q) || paint(q,sample,parameters);
        };
        if (kind==1) {
            auto* info=assetIndex->resolveSpriteFrame(uuid);
            double l=std::clamp(info->borderLeft,0.0,double(t->w)),r=std::clamp(info->borderRight,0.0,double(t->w)-l);
            double top=std::clamp(info->borderTop,0.0,double(t->h)),b=std::clamp(info->borderBottom,0.0,double(t->h)-top);
            double sx=l+r>n.width?n.width/std::max(1.,l+r):1;
            double sy=top+b>n.height?n.height/std::max(1.,top+b):1;
            double xs[]={0,l*sx,n.width-r*sx,n.width},ys[]={0,top*sy,n.height-b*sy,n.height};
            double us[]={0,l/t->w,1-r/t->w,1},vs0[]={0,top/t->h,1-b/t->h,1};
            for (int y=0;y<3;++y) for (int x=0;x<3;++x)
                if (!patch(xs[x],ys[y],xs[x+1]-xs[x],ys[y+1]-ys[y],us[x],vs0[y],us[x+1],vs0[y+1])) return false;
            return true;
        }
        if (kind==2) {
            // Creator combines the leading border and first center tile, then
            // repeats the center and finishes with the trailing border. Three
            // spans per axis reproduce that mapping without O(tile count) draws.
            struct Span { double start,length,from,to,period; bool repeat; };
            auto spans=[](double size,double texture,double leading,double trailing) {
                leading=std::clamp(leading,0.,texture);
                trailing=std::clamp(trailing,0.,texture-leading);
                const double middle=texture-leading-trailing;
                const double available=std::max(0.,size-leading-trailing);
                const double borderScale=leading+trailing>size?size/(leading+trailing):1.;
                const double first=std::min(middle,available);
                const double end=leading*borderScale+available;
                return std::array<Span,3>{{
                    {0,leading*borderScale+first,0,leading+first,1,false},
                    {leading*borderScale+first,available-first,leading,texture-trailing,std::max(1.,middle),true},
                    {end,size-end,texture-trailing,texture,1,false}
                }};
            };
            const auto* info=assetIndex->resolveSpriteFrame(uuid);
            const auto xs=spans(n.width,t->w,info->borderLeft,info->borderRight);
            const auto ys=spans(n.height,t->h,info->borderBottom,info->borderTop);
            for (const auto& y:ys) for (const auto& x:xs) {
                if (x.length<=0 || y.length<=0) continue;
                p.tiled[0]=1; p.tiled[1]=x.repeat?1.f:0.f; p.tiled[2]=y.repeat?1.f:0.f;
                p.sampleRect[0]=float(x.from/t->w);p.sampleRect[2]=float(x.to/t->w);
                p.sampleRect[1]=float(1-y.to/t->h);p.sampleRect[3]=float(1-y.from/t->h);
                if (!patch(x.start,n.height-y.start-y.length,x.length,y.length,
                           0,y.repeat?-y.length/y.period:0,
                           x.repeat?x.length/x.period:1,y.repeat?0:1)) return false;
            }
            return true;
        }
        if (kind==3) {
            const int fillType=integer(data,"_fillType",0);
            double start=pr::numOr(pr::member(data,"_fillStart"),0),range=pr::numOr(pr::member(data,"_fillRange"),1);
            if(fillType<0||fillType>2){failure="不支持的填充类型";return false;}
            if(!std::isfinite(start)||!std::isfinite(range)){failure="无效的填充范围";return false;}
            if(range<0){start+=range;range=-range;}
            if(fillType<2) {
                const double first=std::clamp(start,0.,1.),last=std::clamp(start+range,0.,1.);
                if(last<=first)return true;
                // Geometry, rather than a fragment threshold, preserves the
                // engine's top/left coverage at fractional fill boundaries.
                if(fillType==0)return patch(n.width*first,0,n.width*(last-first),n.height,first,0,last,1);
                return patch(0,n.height*(1-last),n.width,n.height*(last-first),0,1-last,1,1-first);
            }
            if(range>=1)return patch(0,0,n.width,n.height,0,0,1,1);
            if(range<=0)return true;
            start-=std::floor(start);
            const double cx=std::clamp(pr::numOr(pr::member(pr::member(data,"_fillCenter"),"x"),.5),0.,1.)*n.width;
            const double cy=std::clamp(pr::numOr(pr::member(pr::member(data,"_fillCenter"),"y"),.5),0.,1.)*n.height;
            constexpr double tau=6.2831853071795864769;
            struct Point {double x,y;};
            auto ray=[&](double turns) {
                const double dx=std::cos(turns*tau),dy=std::sin(turns*tau);
                double distance=DBL_MAX;
                if(dx>1e-12)distance=std::min(distance,(n.width-cx)/dx);
                if(dx<-1e-12)distance=std::min(distance,-cx/dx);
                if(dy>1e-12)distance=std::min(distance,(n.height-cy)/dy);
                if(dy<-1e-12)distance=std::min(distance,-cy/dy);
                return Point{std::clamp(cx+dx*distance,0.,n.width),std::clamp(cy+dy*distance,0.,n.height)};
            };
            std::vector<std::pair<double,Point>> edge{{0,ray(start)},{range,ray(start+range)}};
            for(const Point corner:std::array<Point,4>{{{0,0},{n.width,0},{n.width,n.height},{0,n.height}}}) {
                if(corner.x==cx&&corner.y==cy)continue;
                double delta=std::atan2(corner.y-cy,corner.x-cx)/tau-start;
                delta-=std::floor(delta);
                if(delta>0&&delta<range)edge.push_back({delta,corner});
            }
            std::sort(edge.begin(),edge.end(),[](const auto& a,const auto& b){return a.first<b.first;});
            Transform centered=m;centered.x-=activeView.projectionWidth*.5;centered.y-=activeView.projectionHeight*.5;
            auto vertex=[&](Point point) {
                return centered.vertex(flipX?n.width-point.x:point.x,flipY?point.y:n.height-point.y,
                    point.x/n.width,1-point.y/n.height);
            };
            std::vector<Vertex> geometry;
            for(size_t i=1;i<edge.size();++i) {
                geometry.push_back(vertex({cx,cy}));geometry.push_back(vertex(edge[i-1].second));geometry.push_back(vertex(edge[i].second));
            }
            if(geometry.empty())return true;
            const auto bounds=quad(m,flipX?n.width:0,flipY?n.height:0,flipX?-n.width:n.width,flipY?-n.height:n.height);
            return paint(bounds,t,p,&geometry);
        }
        if(atlasSampling&&!jsonBool(data,"_isTrimmedMode",true)) {
            const double originalWidth=frameInfo->rawWidth,originalHeight=frameInfo->rawHeight;
            if(originalWidth<=0||originalHeight<=0)return true;
            const double sx=n.width/originalWidth,sy=n.height/originalHeight;
            const double x=((originalWidth-frameInfo->width)*.5+frameInfo->offsetX)*sx;
            const double y=((originalHeight-frameInfo->height)*.5-frameInfo->offsetY)*sy;
            return patch(x,y,frameInfo->width*sx,frameInfo->height*sy,0,0,1,1);
        }
        return patch(0,0,n.width,n.height,0,0,1,1);
    }
    bool text(pr::Node& n,Texture* clip,double opacity,const Transform& m) {
        if (!options->showText || (!n.label() && !n.richText())) return true;
        ordered_json signature=ordered_json::array({n.width,n.height,n.anchorX,n.anchorY,n.colorR,n.colorG,n.colorB,n.colorA,n.labelFontFile});
        signature.push_back(options->textRasterBackend);
        signature.push_back(n.previewFontFile);
        signature.push_back(n.previewFontOffsetY);
        if (n.localizedText) signature.push_back({n.localizedTextComponent, *n.localizedText});
        if (n.labelEllipsis) signature.push_back({{"labelDisplay", n.labelEllipsis->displayText}});
        if (n.wrapLabelLayout) {
            auto lines = ordered_json::array();
            for (const auto& line : n.wrapLabelLayout->lines) lines.push_back({line.text, line.x, line.y, line.width});
            signature.push_back(std::move(lines));
        }
        if (n.labelSchemeColor) signature.push_back(*n.labelSchemeColor);
        if (const auto& scheme = n.labelFontScheme) {
            signature.push_back(scheme->fontSize);
            signature.push_back(scheme->outline
                ? ordered_json::array({scheme->outline->width, scheme->outline->color}) : ordered_json());
            signature.push_back(scheme->shadow
                ? ordered_json::array({scheme->shadow->size, scheme->shadow->color}) : ordered_json());
        }
        for (auto& c:n.comps) if (c.type=="cc.Label" || c.type=="cc.RichText" || c.type=="cc.LabelOutline" || c.type=="cc.LabelShadow" || c.type=="cc.LabelExt") {
            auto data=c.json(); data.erase("node"); data.erase("_id"); signature.push_back(std::move(data));
        }
        const std::string key="text:"+signature.dump();
        Texture* t=find(key);
        if (!t) {
            pr::ProfScope timer("gpu.textRaster");
            CpuTimer cpuTimer(recording?&recording->timings.textRasterMs:nullptr);
            pr::Image image; double l=0,top=0;
            if (!pr::renderLocalText(n,*assetIndex,*atlas,options->textRaster,image,l,top,failure)) return false;
            t=put(key,image,l,top); if (!t) return false;
        }
        if ((!recording && !t->srv && t->parts.empty()) || t->w<=0 || t->h<=0) return true;
        Parameters p; p.tint[3]=float(std::floor(opacity)/255);
        auto q=quad(m,t->left,t->top,t->w,t->h);
        auto* comp=n.label()?n.label():n.richText();
        return !visible(q) || draw(q,t,clip,p,integer(comp->json(),"_srcBlendFactor",770),integer(comp->json(),"_dstBlendFactor",771));
    }
    Texture* mask(pr::Node& n,const Transform& m,Texture* parent,size_t level,bool soft=false) {
        auto* comp=n.getEnabledComponent("cc.Mask"); if (!comp) return parent;
        // Mask coverage needs only one channel. Bound actual storage rather
        // than imposing an arbitrary depth limit; supported depth now scales
        // with the target size without unbounded GPU allocations.
        const uint64_t maskBytes=uint64_t(target->w)*target->h;
        auto& pool=soft?softMasks:masks;
        if (!maskBytes || maskBytes>kMaskBudget || level>=kMaskBudget/maskBytes) {
            failure="遮罩纹理超过 256 MiB 资源预算"; return nullptr;
        }
        if (pool.size()<=level) pool.resize(level+1);
        auto& slot=pool[level];
        if (!slot || slot->w!=target->w || slot->h!=target->h) {
            auto bytesIn=[](const auto& textures) {
                uint64_t bytes=0;
                for (const auto& texture:textures) if (texture) bytes+=texture->bytes();
                return bytes;
            };
            if (bytesIn(masks)+bytesIn(softMasks)-(slot?slot->bytes():0)+maskBytes>kMaskBudget) {
                failure="遮罩纹理超过 256 MiB 资源预算"; return nullptr;
            }
            slot=makeTexture(target->w,target->h,nullptr,true,true);
        }
        auto* result=slot.get(); if (!result) return nullptr;
        Parameters p; const auto& data=comp->json();
        p.mask[0]=float(integer(data,"_type",0));
        if (p.mask[0]<0 || p.mask[0]>2) { failure="不支持的遮罩类型"; return nullptr; }
        p.mask[1]=jsonBool(data,"_N$inverted",jsonBool(data,"_inverted",false))?1.f:0.f;
        p.mask[2]=float(pr::numOr(pr::firstNonNull(data,"_N$alphaThreshold","_alphaThreshold"),.1));
        p.mask[3]=parent?1.f:0.f;
        p.flags[3]=p.mask[0]==1 ? float(std::clamp(integer(data,"_segments",64),3,10000)) : (soft?1.f:0.f);
        const double det=m.a*m.d-m.b*m.c;
        if (std::abs(det)<1e-12 || n.width<=0 || n.height<=0) p.flags[2]=1;
        else {
            p.inv0[0]=float(m.d/det/n.width); p.inv0[1]=float(-m.b/det/n.width);
            p.inv0[2]=float((m.b*m.y-m.d*m.x)/det/n.width);
            p.inv1[0]=float(-m.c/det/n.height); p.inv1[1]=float(m.a/det/n.height);
            p.inv1[2]=float((m.c*m.x-m.a*m.y)/det/n.height);
        }
        Texture* image=white.get();
        if (p.mask[0]==2) {
            const auto uuid=pr::strOr(pr::member(pr::member(data,"_spriteFrame"),"__uuid__"),"");
            image=uuid.empty()?nullptr:sprite(uuid);
            if (!image) { image=white.get(); p.flags[1]=1; }
        }
        Transform screen{1,0,0,1,activeView.originX,activeView.originY};
        if(p.mask[0]==2&&!image->parts.empty()) {
            Parameters outside=p;outside.mask[0]=3;outside.mask[1]=p.mask[1]>.5f?0.f:1.f;
            outside.mask[3]=p.mask[1]>.5f&&parent?1.f:0.f;
            const auto full=quad(screen,0,0,target->w,target->h);
            if(!draw(full,white.get(),outside.mask[3]>.5f?parent:nullptr,outside,1,0,result,DrawPass::Mask)||
               !draw(full,image,parent,p,1,0,result,DrawPass::Mask))return nullptr;
            return result;
        }
        if (p.mask[0]==1) {
            // Render the same inscribed polygon as Creator. Initializing the
            // outside coverage also handles inverted and degenerate masks.
            Parameters outside=p;outside.mask[0]=3;
            outside.mask[1]=p.mask[1]>.5f?0.f:1.f;
            outside.mask[3]=p.mask[1]>.5f&&parent?1.f:0.f;
            const auto full=quad(screen,0,0,target->w,target->h);
            if (!draw(full,white.get(),outside.mask[3]>.5f?parent:nullptr,outside,1,0,result,DrawPass::Mask)) return nullptr;
            if (p.flags[2]>.5f) return result;
            const int segments=int(p.flags[3]);
            Transform centered=m;centered.x-=activeView.projectionWidth*.5;centered.y-=activeView.projectionHeight*.5;
            std::vector<Vertex> points;points.reserve(segments);
            for (int i=0;i<segments;++i) {
                const double angle=6.2831853071795864769*i/segments;
                points.push_back(centered.vertex(n.width*(.5+.5*std::cos(angle)),n.height*(.5-.5*std::sin(angle)),0,0));
            }
            std::vector<Vertex> geometry;geometry.reserve(size_t(segments-2)*3);
            for (int i=1;i+1<segments;++i) {
                geometry.push_back(points[0]);geometry.push_back(points[i]);geometry.push_back(points[i+1]);
            }
            p.mask[0]=3;
            if (!draw(full,white.get(),parent,p,1,0,result,DrawPass::Mask,&geometry)) return nullptr;
            return result;
        }
        if (!draw(quad(screen,0,0,target->w,target->h),image,parent,p,1,0,result,DrawPass::Mask)) return nullptr;
        return result;
    }
    // Build a second mask only along an actual glass draw's ancestor chain.
    // Other siblings keep the historical binary coverage in the first R8 mask.
    Texture* glassMask(MaskState& state) {
        if (!state.hasSoftCoverage) return state.hard;
        if (!state.soft) {
            Texture* parent=state.parent?glassMask(*state.parent):nullptr;
            if (failure.empty()) state.soft=mask(state.node,state.transform,parent,state.level,true);
        }
        return state.soft;
    }
    bool overlay(pr::Node& n,bool conditional,bool border) {
        Transform screen{activeView.scaleX,0,0,activeView.scaleY,
            -activeView.cameraX*activeView.scaleX,-activeView.cameraY*activeView.scaleY};Parameters p;
        p.tint[0]=(conditional?180:255)/255.f;p.tint[1]=120/255.f;
        if (!conditional) p.tint[1]=180/255.f;
        p.tint[2]=(conditional?220:50)/255.f;p.tint[3]=(border?(conditional?200:220):(conditional?20:30))/255.f;
        const double x=std::nearbyint(n.absLeft*options->scale), y=std::nearbyint(activeView.logicalHeight-(n.absBottom+n.absHeight)*options->scale);
        const double w=std::nearbyint(n.absWidth*options->scale),h=std::nearbyint(n.absHeight*options->scale);
        if (w<=0 || h<=0) return true;
        if (!border) return draw(quad(screen,x,y,w,h),white.get(),nullptr,p);
        return draw(quad(screen,x,y,w,1),white.get(),nullptr,p) && draw(quad(screen,x,y+h-1,w,1),white.get(),nullptr,p) &&
               draw(quad(screen,x,y,1,h),white.get(),nullptr,p) && draw(quad(screen,x+w-1,y,1,h),white.get(),nullptr,p);
    }
    bool node(pr::Node& n,MaskState* ancestor,double inherited,size_t level) {
        if (n.externalImage && !options->showReferenceImages) return true;
        if (options->hiddenNodes.count(n.idx) || (!n.active && !options->forcedVisibleNodes.count(n.idx))) return true;
        const double nodeOpacity=std::clamp(n.opacity,0.,255.);
        const double opacity=inherited*nodeOpacity; if (opacity<=.5) return true;
        const double childOpacity=inherited*(nodeOpacity/255.);
        auto m=transform(n,options->scale,activeView.logicalHeight);
        m.a*=activeView.scaleX;m.b*=activeView.scaleX;m.c*=activeView.scaleY;m.d*=activeView.scaleY;
        m.x=(m.x-activeView.cameraX)*activeView.scaleX;m.y=(m.y-activeView.cameraY)*activeView.scaleY;
        auto* maskComponent=n.getEnabledComponent("cc.Mask");
        MaskState state{n,m,ancestor,level,ancestor && ancestor->hasSoftCoverage,ancestor?ancestor->hard:nullptr};
        MaskState* current=ancestor;
        if (maskComponent) {
            const auto& data=maskComponent->json();
            state.hasSoftCoverage |= integer(data,"_type",0)==2 && pr::numOr(pr::firstNonNull(data,"_N$alphaThreshold","_alphaThreshold"),.1)==0;
            state.hard=mask(n,m,state.hard,level);
            if (!state.hard) return false;
            current=&state;
        }
        Texture* clip=current?current->hard:nullptr;
        const size_t nextLevel=level+(maskComponent?1:0);
        const auto* sfx=n.getEnabledComponent("cc.SFX");
        if (options->sfxEnabled && !options->sfxRoot.empty() &&
            (options->sfxAllNodes || options->sfxNodeId==n.idx) && sfx &&
            !pr::strOr(pr::member(sfx->json(),"pssPath"),"").empty()) {
            if (!options->sfxExternalFrame) { failure="SFX 需要异步客户端帧"; return false; }
            if (options->sfxFrame && !options->sfxFrame->empty()) {
                auto t=makeSource(*options->sfxFrame);
                Transform screen{activeView.scaleX,0,0,activeView.scaleY,
                    -activeView.cameraX*activeView.scaleX,-activeView.cameraY*activeView.scaleY};
                if (!t || !draw(quad(screen,0,0,t->w,t->h),t.get(),nullptr,Parameters{},1,771)) return false;
            }
        }
        if (n.externalImage && !n.externalImage->empty()) {
            auto& entry=externalTextures[n.externalImage.get()];
            if (entry.image.lock()!=n.externalImage) {
                entry.image=n.externalImage;
                entry.texture=makeSource(*n.externalImage);
            }
            externalUsed.insert(n.externalImage.get());
            Parameters p; p.tint[3]=float(opacity/255.);
            if (!entry.texture || !draw(quad(m,0,0,n.width,n.height),entry.texture.get(),clip,p)) return false;
        }
        if (!nodeSprite(n,current,opacity,m) || !text(n,clip,opacity,m)) return false;
        stats->drawnNodes++;
        for (auto* child:n.children) if (!node(*child,current,childOpacity,nextLevel)) return false;
        if (options->lua) for (auto& dc:n.dynamicChildren) if (dc.node) {
            if (options->dynamicOverlay && !overlay(*dc.node,dc.conditional,false)) return false;
            // Dynamic roots intentionally do not inherit the host's mask (CPU semantics).
            if (!node(*dc.node,nullptr,childOpacity,nextLevel)) return false;
            if (options->dynamicOverlay && !overlay(*dc.node,dc.conditional,true)) return false;
        }
        return true;
    }
    void startTimer() {
        activeTimer=nullptr;
        for (auto& t:timers) {
            if (!t.disjoint) continue;
            if (t.pending) {
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{}; UINT64 begin=0,end=0;
                if (ctx->GetData(t.disjoint,&d,sizeof(d),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK &&
                    ctx->GetData(t.begin,&begin,sizeof(begin),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK &&
                    ctx->GetData(t.end,&end,sizeof(end),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK) {
                    if (!d.Disjoint && d.Frequency) gpuMs=double(end-begin)*1000/d.Frequency;
                    t.pending=false;
                }
            }
            if (!activeTimer && !t.pending) activeTimer=&t;
        }
        if (activeTimer) { ctx->Begin(activeTimer->disjoint);ctx->End(activeTimer->begin); }
    }
    void bindPipeline() {
        D3D11_VIEWPORT viewport{float(-activeView.originX),float(-activeView.originY),
            float(activeView.projectionWidth),float(activeView.projectionHeight),0,1};ctx->RSSetViewports(1,&viewport);
        ctx->RSSetState(raster);ctx->OMSetDepthStencilState(depth,0);
        ctx->IASetInputLayout(layout);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride=sizeof(Vertex),offset=0;ctx->IASetVertexBuffers(0,1,&vertices,&stride,&offset);
        ctx->VSSetShader(vs,nullptr,0);ctx->GSSetShader(nullptr,nullptr,0);
        ctx->VSSetConstantBuffers(0,1,&constants);ctx->PSSetConstantBuffers(0,1,&constants);
        ctx->PSSetSamplers(0,1,&sampler);
    }
    void clearShaderResources() {
        ID3D11ShaderResourceView* empty[4]={};
        ctx->PSSetShaderResources(0,4,empty);
    }
    void unbind() {
        clearShaderResources();ctx->OMSetRenderTargets(0,nullptr,nullptr);
    }
    void cancelPrepared() {
        preparedTarget=nullptr;
        prepared.reset();preparedTextures.clear();preparedOwned.clear();
        uploadCursor=drawCursor=0;uploadRow=0;preparedCleared=false;
    }
    bool beginPrepared(std::shared_ptr<const PreparedFrame> frameData) {
        cancelPrepared();failure.clear();
        if (!frameData || frameData->target>=frameData->resources.size()) {failure="预备 GPU 画面为空";return false;}
        if (assetIndex!=frameData->index) {cache.clear();bytes=0;assetIndex=frameData->index;}
        prepared=std::move(frameData);
        activeView=prepared->view;
        preparedOwned.resize(prepared->resources.size());preparedTextures.resize(prepared->resources.size(),nullptr);
        return true;
    }
    bool cropForPublication(std::unique_ptr<Texture>& image) {
        const auto crop=activeView.crop;
        if (crop.width()==image->w && crop.height()==image->h) return true;
        auto result=makeTexture(crop.width(),crop.height(),nullptr,true);
        if (!result) return false;
        D3D11_BOX box{UINT(crop.x0),UINT(crop.y0),0,UINT(crop.x1),UINT(crop.y1),1};
        ctx->CopySubresourceRegion(result->tex,0,0,0,0,image->tex,0,&box);
        if (!check(dev->GetDeviceRemovedReason(),"Copy cropped background blur view")) return false;
        image=std::move(result);
        return true;
    }
    PrepareStep stepPrepared(double budgetMs) {
        if (!prepared) {failure="没有待发布的 GPU 画面";return PrepareStep::Failed;}
        const auto started=std::chrono::steady_clock::now();
        auto expired=[&] {return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count()>=std::max(0.,budgetMs);};
        auto failed=[&] {unbind();cancelPrepared();return PrepareStep::Failed;};
        if (!initialized) {
            if (!initializationError.empty()) {failure=initializationError;return failed();}
            if (!init()) {initializationError=failure;return failed();}
            initialized=true;
            if (expired()) return PrepareStep::Pending;
        }
        while (uploadCursor<prepared->resources.size()) {
            const auto slot=uploadCursor;const auto& resource=prepared->resources[slot];
            if (!preparedTextures[slot]) {
                if (!resource.cacheKey.empty()) preparedTextures[slot]=find(resource.cacheKey);
                if (preparedTextures[slot]) {
                    ++uploadCursor;if (expired()) return PrepareStep::Pending;continue;
                }
                {
                    pr::ProfScope timer("gpu.preparedCreateTexture");
                    preparedOwned[slot]=makeTexture(resource.width,resource.height,nullptr,resource.target,
                                                   resource.format==DXGI_FORMAT_R8_UNORM);
                }
                if (!preparedOwned[slot]) return failed();
                auto* texture=preparedOwned[slot].get();
                texture->left=resource.left;texture->top=resource.top;texture->used=++frame;
                preparedTextures[slot]=texture;
                if (expired()) return PrepareStep::Pending;
            }
            // Upload at most 256 KiB per non-preemptible D3D call. Incomplete
            // textures remain privately owned, never entering the live cache.
            while (!resource.pixels.empty() && uploadRow<resource.height) {
                const UINT pitch=UINT(resource.width)*4;
                const int rows=std::min(resource.height-uploadRow,std::max(1,int((256*1024)/pitch)));
                D3D11_BOX box{0,UINT(uploadRow),0,UINT(resource.width),UINT(uploadRow+rows),1};
                ctx->UpdateSubresource(preparedTextures[slot]->tex,0,&box,
                    resource.pixels.pixels.data()+size_t(uploadRow)*pitch,pitch,0);
                uploadRow+=rows;
                if (expired()) return PrepareStep::Pending;
            }
            if (!resource.cacheKey.empty()) {
                bytes+=preparedOwned[slot]->bytes()+resource.cacheKey.size()+sizeof(Texture);
                cache.emplace(resource.cacheKey,std::move(preparedOwned[slot]));
            }
            ++uploadCursor;uploadRow=0;
            if (expired()) return PrepareStep::Pending;
        }
        preparedTarget=preparedTextures[prepared->target];
        unbind();
        if (!preparedCleared) {ctx->ClearRenderTargetView(preparedTarget->rtv,prepared->background);preparedCleared=true;}
        bindPipeline();
        startTimer();
        bool ok=true;
        do {
            if (drawCursor>=prepared->commands.size()) break;
            const auto& command=prepared->commands[drawCursor++];
            if (command.pass==DrawPass::BlurBackdrop) ok=prepareBackdrop(command.backdropBounds);
            else ok=draw(command.quad,preparedTextures[command.image],
                        command.clip==size_t(-1)?nullptr:preparedTextures[command.clip],command.parameters,
                        command.sourceBlend,command.destinationBlend,preparedTextures[command.destination],command.pass,
                        command.geometry.empty()?nullptr:&command.geometry);
        } while (ok && !expired());
        if (activeTimer) {ctx->End(activeTimer->end);ctx->End(activeTimer->disjoint);activeTimer->pending=true;}
        unbind();preparedTarget=nullptr;
        if (!ok || !check(dev->GetDeviceRemovedReason(),"GPU device")) return failed();
        if (drawCursor<prepared->commands.size()) return PrepareStep::Pending;
        if (!cropForPublication(preparedOwned[prepared->target])) return failed();
        target=std::move(preparedOwned[prepared->target]);publishedView=activeView.requestedView;
        stagingTarget.reset();masks.clear();softMasks.clear();externalTextures.clear();
        cancelPrepared();evict();return PrepareStep::Complete;
    }
    bool render(pr::Node* root,const pr::AssetIndex& index,pr::AtlasCache& a,const pr::RenderOptions& o,pr::RenderStats& s,
                const GpuPreview::View* view) {
        cancelPrepared();
        failure.clear();
        if (!initialized) {
            if (!initializationError.empty()) { failure=initializationError;return false; }
            if (!init()) { initializationError=failure;return false; }
            initialized=true;
        }
        if (!root) { failure="预览树为空";return false; }
        const int blurCount=index.paths().isHd?pr::backgroundBlurCount(*root,o):0;
        if (!configureView(o,view,activeView,failure,blurCount)) return false;
        if (assetIndex!=&index) { cache.clear();bytes=0;assetIndex=&index; }
        options=&o;stats=&s;atlas=&a;
        const int w=activeView.width,h=activeView.height;
        const bool atomic=GpuPreview::needsViewport(o)||view;
        std::unique_ptr<Texture> previous;
        if(atomic) {
            previous=std::move(target);target=std::move(stagingTarget);
            if(previous&&(previous->w!=w||previous->h!=h)) { masks.clear();softMasks.clear(); }
        }
        if (!target || target->w!=w || target->h!=h) { target=makeTexture(w,h,nullptr,true);masks.clear();softMasks.clear(); }
        if (!target) {if(atomic)target=std::move(previous);return false;}
        // Rendering happens before ImGui's backend, which restores its own state.
        // Unbind all preview resources before binding the texture as a target.
        clearShaderResources();
        bindPipeline();
        startTimer();
        externalUsed.clear();
        const bool ok=drawBackground() && node(*root,nullptr,1,0);
        for (auto it=externalTextures.begin();it!=externalTextures.end();) {
            if (!externalUsed.count(it->first)) it=externalTextures.erase(it); else ++it;
        }
        if (activeTimer) {ctx->End(activeTimer->end);ctx->End(activeTimer->disjoint);activeTimer->pending=true;}
        unbind();
        evict();
        const bool complete=ok&&check(dev->GetDeviceRemovedReason(),"GPU device")&&cropForPublication(target);
        if(complete) {
            publishedView=activeView.requestedView;
            if(atomic)stagingTarget=std::move(previous);
        } else if(atomic) {
            stagingTarget=std::move(target);target=std::move(previous);masks.clear();softMasks.clear();
        }
        return complete;
    }
};

GpuPreview::GpuPreview(ID3D11Device* d,ID3D11DeviceContext* c):impl_(std::make_unique<Impl>(d,c)) {}
GpuPreview::~GpuPreview() = default;
bool GpuPreview::needsViewport(const pr::RenderOptions& options) {
    const double width=options.canvasWidth*options.scale,height=options.canvasHeight*options.scale;
    return width>4096||height>4096||width*height>16.*1024*1024;
}
GpuPreview::View GpuPreview::viewRect() const {return impl_->publishedView;}
bool GpuPreview::render(pr::Node* n,const pr::AssetIndex& i,pr::AtlasCache& a,const pr::RenderOptions& o,pr::RenderStats& s,std::string& e,const View* view) {
    const bool ok=impl_->render(n,i,a,o,s,view);if(!ok)e=impl_->failure.empty()?"GPU 预览初始化失败":impl_->failure;return ok;
}
std::shared_ptr<const GpuPreview::PreparedFrame> GpuPreview::prepare(
    pr::Node* root,const pr::AssetIndex& index,pr::AtlasCache& atlas,const pr::RenderOptions& options,
    pr::RenderStats& stats,std::string& error,size_t byteBudget,bool* budgetExceeded,const View* view) {
    pr::ProfScope timer("gpu.prepareFrame");
    error.clear();
    if (budgetExceeded) *budgetExceeded=false;
    if (!root) {error="预览树为空";return {};}
    auto result=std::make_shared<PreparedFrame>();result->index=&index;
    CpuTimer cpuTimer(&result->timings.totalMs);
    Impl recorder(nullptr,nullptr);recorder.recording=result.get();
    recorder.recordingBudget=byteBudget;
    const int blurCount=index.paths().isHd?pr::backgroundBlurCount(*root,options):0;
    if(!configureView(options,view,recorder.activeView,error,blurCount))return {};
    result->view=recorder.activeView;
    recorder.assetIndex=&index;recorder.atlas=&atlas;recorder.options=&options;recorder.stats=&stats;
    recorder.target=recorder.makeTexture(recorder.activeView.width,recorder.activeView.height,nullptr,true);
    pr::Image pixel(1,1,255,255,255,255);recorder.white=recorder.makeTexture(1,1,&pixel);
    if (!recorder.target || !recorder.white || !recorder.drawBackground() || !recorder.node(*root,nullptr,1,0)) {
        if (budgetExceeded) *budgetExceeded=recorder.recordingBudgetExceeded;
        error=recorder.failure.empty()?"GPU 画面准备失败":recorder.failure;return {};
    }
    result->target=recorder.target->recordedId;
    return result;
}
size_t GpuPreview::preparedBytes(const PreparedFrame& frame) {
    // Capacity, not just populated count, is charged to the prewarm budget.
    size_t bytes=sizeof(frame)+frame.resources.capacity()*sizeof(PreparedFrame::Resource)+
        frame.commands.capacity()*sizeof(PreparedFrame::Command);
    for (const auto& command:frame.commands) bytes+=command.geometry.capacity()*sizeof(Vertex);
    for (const auto& resource:frame.resources) bytes+=resource.pixels.pixels.capacity()+resource.cacheKey.capacity();
    return bytes;
}
GpuPreview::PreparationTimings GpuPreview::preparationTimings(const PreparedFrame& frame) {return frame.timings;}
bool GpuPreview::beginPrepared(std::shared_ptr<const PreparedFrame> frame,std::string& error) {
    const bool ok=impl_->beginPrepared(std::move(frame));if(!ok)error=impl_->failure;return ok;
}
GpuPreview::PrepareStep GpuPreview::stepPrepared(std::string& error,double budgetMs) {
    const auto result=impl_->stepPrepared(budgetMs);if(result==PrepareStep::Failed)error=impl_->failure;return result;
}
void GpuPreview::cancelPrepared() {impl_->cancelPrepared();}
bool GpuPreview::preparedPending() const {return bool(impl_->prepared);}
void GpuPreview::invalidate() {
    impl_->cancelPrepared();impl_->cache.clear();impl_->externalTextures.clear();impl_->bytes=0;impl_->assetIndex=nullptr;
    impl_->blurLevels={};impl_->blurSnapshot.reset();impl_->softMasks.clear();
}
ID3D11ShaderResourceView* GpuPreview::view() const {return impl_->target?impl_->target->srv:nullptr;}
ID3D11Texture2D* GpuPreview::texture() const {return impl_->target?impl_->target->tex:nullptr;}
ID3D11BlendState* GpuPreview::presentationBlend() const {return impl_->blend(1,771);}
size_t GpuPreview::cacheBytes() const {return impl_->bytes;}
double GpuPreview::gpuMilliseconds() const {return impl_->gpuMs;}
bool GpuPreview::readback(pr::Image& image,std::string& error,bool straightAlpha) {
    auto& i=*impl_; if (!i.target) {error="没有 GPU 画面";return false;}
    return readbackRegion(0,0,i.target->w,i.target->h,image,error,straightAlpha);
}
bool GpuPreview::readbackRegion(int x,int y,int width,int height,pr::Image& image,std::string& error,bool straightAlpha) {
    auto& i=*impl_;if(!i.target){error="没有 GPU 画面";return false;}
    if(x<0||y<0||width<=0||height<=0||int64_t(x)+width>i.target->w||int64_t(y)+height>i.target->h) {
        error="无效的 GPU 像素读取区域";return false;
    }
    D3D11_TEXTURE2D_DESC d{};i.target->tex->GetDesc(&d);
    d.Width=UINT(width);d.Height=UINT(height);
    d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging=nullptr;
    if (!i.check(i.dev->CreateTexture2D(&d,nullptr,&staging),"Create readback texture")) {error=i.failure;return false;}
    D3D11_BOX region{UINT(x),UINT(y),0,UINT(x+width),UINT(y+height),1};
    i.ctx->CopySubresourceRegion(staging,0,0,0,0,i.target->tex,0,&region);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (!i.check(i.ctx->Map(staging,0,D3D11_MAP_READ,0,&mapped),"Readback")) {release(staging);error=i.failure;return false;}
    image=pr::Image(d.Width,d.Height);
    for(UINT y=0;y<d.Height;++y) std::memcpy(image.at(0,y),static_cast<const uint8_t*>(mapped.pData)+size_t(y)*mapped.RowPitch,size_t(d.Width)*4);
    i.ctx->Unmap(staging,0);release(staging);
    if (straightAlpha) pr::toStraightAlpha(image);
    return true;
}

std::unique_ptr<GpuPreview> GpuPreview::createOffscreenRenderer() const {
    return std::make_unique<GpuPreview>(impl_->dev, impl_->ctx);
}

bool GpuPreview::renderImage(pr::Node* root,const pr::AssetIndex& index,pr::AtlasCache& atlas,
                             const pr::RenderOptions& options,pr::Image& image,std::string& error,bool straightAlpha) {
    ViewTransform view;
    if(!configureView(options,nullptr,view,error))return false;
    const int width=view.logicalWidth,height=view.logicalHeight;
    if(uint64_t(width)*height*4>256ull*1024*1024) {
        error="整图像素超过 256 MiB 读取预算，请使用流式 PNG 导出";return false;
    }
    try {
        pr::Image complete(width,height);
        GpuPreview renderer(impl_->dev,impl_->ctx);
        for(int y=0;y<height;y+=2048)for(int x=0;x<width;x+=2048) {
            View region{double(x),double(y),double(std::min(2048,width-x)),double(std::min(2048,height-y)),1};
            pr::RenderStats stats;pr::Image tile;
            if(!renderer.render(root,index,atlas,options,stats,error,&region)||!renderer.readback(tile,error,straightAlpha))return false;
            for(int row=0;row<tile.height;++row)
                std::memcpy(complete.at(x,y+row),tile.at(0,row),size_t(tile.width)*4);
        }
        image=std::move(complete);return true;
    } catch(const std::exception& exception) {
        error="读取 GPU 整图失败: "+std::string(exception.what());return false;
    }
}

bool GpuPreview::writePng(pr::Node* root,const pr::AssetIndex& index,pr::AtlasCache& atlas,
                          const pr::RenderOptions& options,const std::string& path,std::string& error,
                          const std::function<bool(int,int)>& progress) {
    ViewTransform view;
    if(!configureView(options,nullptr,view,error))return false;
    const int width=view.logicalWidth,height=view.logicalHeight;
    if(uint64_t(width)*4>UINT_MAX) {error="PNG 行宽超过编码器限制";return false;}
    if(uint64_t(width)*4>16ull*1024*1024) {error="PNG 单行超过 16 MiB 流式缓冲预算";return false;}
    struct Temporary {
        fs::path path;bool committed=false;
        ~Temporary(){if(!committed&&!path.empty())DeleteFileW(path.c_str());}
    } temporary;
    struct Encoding {
        HRESULT apartment=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        IWICImagingFactory* factory=nullptr;IWICStream* stream=nullptr;
        IWICBitmapEncoder* encoder=nullptr;IWICBitmapFrameEncode* frame=nullptr;
        IPropertyBag2* properties=nullptr;
        ~Encoding(){release(properties);release(frame);release(encoder);release(stream);release(factory);if(SUCCEEDED(apartment))CoUninitialize();}
    } encoding;
    auto check=[&](HRESULT status,const char* operation) {
        if(SUCCEEDED(status))return true;
        char code[40];std::snprintf(code,sizeof(code)," (0x%08lx)",static_cast<unsigned long>(status));
        error="PNG 流式导出失败: "+std::string(operation)+code;return false;
    };
    try {
        if(FAILED(encoding.apartment)&&encoding.apartment!=RPC_E_CHANGED_MODE)
            return check(encoding.apartment,"CoInitializeEx");
        const auto destination=fs::absolute(u8path(path));
        std::error_code ec;fs::create_directories(destination.parent_path(),ec);
        if(ec){error="无法创建 PNG 目录: "+ec.message();return false;}
        GUID identity{};wchar_t guidText[40]{};
        if(!check(CoCreateGuid(&identity),"CoCreateGuid"))return false;
        StringFromGUID2(identity,guidText,40);
        std::wstring name=L"gpu-";
        for(const auto ch:guidText)if((ch>=L'0'&&ch<=L'9')||(ch>=L'A'&&ch<=L'F')||(ch>=L'a'&&ch<=L'f'))name+=ch;
        temporary.path=destination.parent_path()/(name+L".tmp.png");
        if(!check(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,
            __uuidof(IWICImagingFactory),reinterpret_cast<void**>(&encoding.factory)),"Create PNG factory")||
           !check(encoding.factory->CreateStream(&encoding.stream),"Create PNG stream")||
           !check(encoding.stream->InitializeFromFilename(temporary.path.c_str(),GENERIC_WRITE),"Open PNG temporary file")||
           !check(encoding.factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoding.encoder),"Create PNG encoder")||
           !check(encoding.encoder->Initialize(encoding.stream,WICBitmapEncoderNoCache),"Initialize PNG encoder")||
           !check(encoding.encoder->CreateNewFrame(&encoding.frame,&encoding.properties),"Create PNG frame")||
           !check(encoding.frame->Initialize(encoding.properties),"Initialize PNG frame")||
           !check(encoding.frame->SetSize(UINT(width),UINT(height)),"Set PNG size"))return false;
        WICPixelFormatGUID format=GUID_WICPixelFormat32bppRGBA;
        if(!check(encoding.frame->SetPixelFormat(&format),"Set PNG pixel format"))return false;
        const bool bgra=IsEqualGUID(format,GUID_WICPixelFormat32bppBGRA);
        if(!bgra&&!IsEqualGUID(format,GUID_WICPixelFormat32bppRGBA)){error="PNG 编码器不支持完整 RGBA";return false;}
        // One row band is at most 16 MiB. Large canvases are drawn in regions;
        // ordinary canvases reuse one complete GPU result so export cannot
        // introduce interpolation differences by changing viewport origins.
        const int bandRows=std::max(1,int(std::min<uint64_t>(256,(16ull*1024*1024)/(uint64_t(width)*4))));
        GpuPreview renderer(impl_->dev,impl_->ctx);
        const bool whole=!needsViewport(options);
        if(whole) {
            pr::RenderStats stats;
            if(!renderer.render(root,index,atlas,options,stats,error))return false;
        }
        for(int y=0;y<height;y+=bandRows) {
            if(progress&&!progress(y,height)){error="已取消 PNG 导出";return false;}
            pr::Image band(width,std::min(bandRows,height-y));
            for(int x=0;x<width;x+=2048) {
                View region{double(x),double(y),double(std::min(2048,width-x)),double(band.height),1};
                pr::RenderStats stats;pr::Image tile;
                if(whole) {
                    if(!renderer.readbackRegion(x,y,int(region.width),int(region.height),tile,error,true))return false;
                } else if(!renderer.render(root,index,atlas,options,stats,error,&region)||!renderer.readback(tile,error,true))return false;
                for(int row=0;row<tile.height;++row)
                    std::memcpy(band.at(x,row),tile.at(0,row),size_t(tile.width)*4);
            }
            if(bgra)for(size_t i=0;i<band.pixels.size();i+=4)std::swap(band.pixels[i],band.pixels[i+2]);
            if(!check(encoding.frame->WritePixels(UINT(band.height),UINT(width)*4,UINT(band.pixels.size()),band.pixels.data()),"Write PNG rows"))return false;
        }
        if(progress&&!progress(height,height)){error="已取消 PNG 导出";return false;}
        if(!check(encoding.frame->Commit(),"Commit PNG frame")||!check(encoding.encoder->Commit(),"Commit PNG file"))return false;
        release(encoding.properties);release(encoding.frame);release(encoding.encoder);release(encoding.stream);
        if(!MoveFileExW(temporary.path.c_str(),destination.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
            error="发布 PNG 文件失败（Win32 "+std::to_string(GetLastError())+"）";return false;
        }
        temporary.committed=true;return true;
    } catch(const std::exception& exception) {
        error="PNG 流式导出失败: "+std::string(exception.what());return false;
    }
}

void GpuPreview::bindPresentationBlend() const { impl_->ctx->OMSetBlendState(presentationBlend(), nullptr, 0xffffffff); }
