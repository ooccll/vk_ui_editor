#include "gpu_preview.h"
#include "json_util.h"
#include "layout_world.h"
#include "prof.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>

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
    Texture() = default;
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    ~Texture() { release(rtv); release(srv); release(tex); }
    size_t bytes() const { return size_t(w) * h * (format==DXGI_FORMAT_R8_UNORM?1:4); }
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
};
static constexpr const char* shader = R"HLSL(
cbuffer Parameters : register(b0) {
    float4 tint, viewport, fill, center, inv0, inv1, maskInfo, flags, uvBounds, tiled, sampleRect;
};
Texture2D source : register(t0);
Texture2D maskTexture : register(t1);
SamplerState linearClamp : register(s0);
struct V { float4 p : SV_POSITION; float2 uv : TEXCOORD0; };
V vs(float2 p : POSITION, float2 uv : TEXCOORD0) {
    V o; o.p = float4(p.x * viewport.z * 2, -p.y * viewport.w * 2, 0, 1);
    o.uv = uv; return o;
}
float4 ps(V v) : SV_TARGET {
    if (flags.x > .5 && maskTexture.Load(int3(v.p.xy, 0)).r < .5) discard;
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
    return source.SampleLevel(linearClamp,clamp(uv,uvBounds.xy,uvBounds.zw),0) * tint;
}
float4 maskPS(V v) : SV_TARGET {
    // Constant coverage is used for clearing/copying a mask and for rasterized
    // polygon geometry. No per-pixel trigonometry is needed for ellipse masks.
    if (maskInfo.x > 2.5) {
        float coverage = maskInfo.y > .5 ? 0 : 1;
        if (maskInfo.w > .5) coverage = min(coverage,maskTexture.Load(int3(v.p.xy,0)).r);
        return coverage.xxxx;
    }
    float2 uv = float2(dot(float3(v.p.xy,1),inv0.xyz),dot(float3(v.p.xy,1),inv1.xyz));
    bool inside = all(uv >= 0) && all(uv < 1) && flags.z < .5;
    if (maskInfo.x > 1.5) {
        inside = inside && flags.y < .5 && source.SampleLevel(linearClamp,uv,0).a >= maskInfo.z;
    }
    float coverage = (maskInfo.y > .5 ? !inside : inside) ? 1 : 0;
    if (maskInfo.w > .5) coverage = min(coverage,maskTexture.Load(int3(v.p.xy,0)).r);
    return coverage.xxxx;
}
)HLSL";

// C++ local-static initialization serializes the one compilation per process.
// Each renderer still owns its device-specific shader objects.
struct ShaderBytecode {
    ID3DBlob *vertex=nullptr, *pixel=nullptr, *mask=nullptr;
    std::string error;
    ShaderBytecode() {
        pr::ProfScope timer("gpu.compileShaders");
        auto compile=[&](const char* entry,const char* profile,ID3DBlob** code) {
            ID3DBlob* details=nullptr;
            const HRESULT hr=D3DCompile(shader,std::strlen(shader),"gpu_preview",nullptr,nullptr,
                entry,profile,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code,&details);
            if (FAILED(hr)) {
                char status[64];std::snprintf(status,sizeof(status),"D3DCompile (0x%08lx)",static_cast<unsigned long>(hr));
                error=status;
                if (details) error.append(": ").append(static_cast<const char*>(details->GetBufferPointer()),details->GetBufferSize());
            }
            release(details);return SUCCEEDED(hr);
        };
        if (compile("vs","vs_4_0",&vertex) && compile("ps","ps_4_0",&pixel)) compile("maskPS","ps_4_0",&mask);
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
        bool mask=false;
        std::vector<Vertex> geometry;
    };
    const pr::AssetIndex* index=nullptr;
    std::vector<Resource> resources;
    std::vector<Command> commands;
    size_t target=0;
    PreparationTimings timings;
    float background[4]={};
};

struct GpuPreview::Impl {
    ID3D11Device* dev;
    ID3D11DeviceContext* ctx;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11PixelShader* maskPS = nullptr;
    ID3D11InputLayout* layout = nullptr;
    ID3D11Buffer* vertices = nullptr;
    size_t vertexCapacity = 6;
    ID3D11Buffer* constants = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    ID3D11RasterizerState* raster = nullptr;
    ID3D11DepthStencilState* depth = nullptr;
    std::map<std::pair<int,int>,ID3D11BlendState*> blends;
    std::unique_ptr<Texture> target, white;
    std::vector<std::unique_ptr<Texture>> masks;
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
    Texture* put(const std::string& key,const pr::Image& image,double left=0,double top=0) {
        auto t=image.empty()?std::make_unique<Texture>():makeTexture(image.width,image.height,&image);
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
            if (w>16384 || h>16384 || int64_t(w)*h>64*1024*1024) { failure="原始精灵尺寸超出限制"; return nullptr; }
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
              int src=770,int dst=771,Texture* destination=nullptr,bool maskPass=false,
              const std::vector<Vertex>* geometry=nullptr) {
        if (!image || (!recording && !image->srv) || image->w<=0 || image->h<=0) return failure.empty();
        Texture* output=preparedTarget?preparedTarget:target.get();
        if (!destination) destination=output;
        p.viewport[0]=float(output->w); p.viewport[1]=float(output->h);
        p.viewport[2]=1.f/output->w; p.viewport[3]=1.f/output->h;
        p.flags[0]=clip?1.f:0.f;
        if (recording) {
            if (!maskPass && (!blendFactor(src) || !blendFactor(dst))) {failure="不支持的精灵混合因子";return false;}
            if (geometry && !checkRecordingBudget(geometry->size()*sizeof(Vertex))) return false;
            recording->commands.push_back({q,p,image->recordedId,clip?clip->recordedId:size_t(-1),destination->recordedId,src,dst,maskPass});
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
        ID3D11ShaderResourceView* unbind[2]={nullptr,nullptr}; ctx->PSSetShaderResources(0,2,unbind);
        ctx->OMSetRenderTargets(1,&destination->rtv,nullptr);
        auto* state=maskPass?nullptr:blend(src,dst);
        if (!maskPass && !state) return false;
        ctx->OMSetBlendState(state,nullptr,0xffffffff);
        ctx->PSSetShader(maskPass?maskPS:ps,nullptr,0);
        ID3D11ShaderResourceView* resources[]={image->srv,clip?clip->srv:white->srv};
        ctx->PSSetShaderResources(0,2,resources);
        ctx->Draw(UINT(count),0); return true;
    }
    std::array<Vertex,4> quad(const Transform& m,double x,double y,double w,double h,
                             double u0=0,double v0=0,double u1=1,double v1=1) {
        // Keep the camera origin out of the float vertex coordinates, like
        // Creator's world vertices followed by its centered orthographic camera.
        // Adding half the canvas before rounding loses subpixel precision.
        Transform centered=m;centered.x-=target->w*.5;centered.y-=target->h*.5;
        return {centered.vertex(x,y,u0,v0),centered.vertex(x+w,y,u1,v0),
                centered.vertex(x+w,y+h,u1,v1),centered.vertex(x,y+h,u0,v1)};
    }
    bool visible(const std::array<Vertex,4>& q) {
        float l=q[0].x,r=l,t=q[0].y,b=t;
        for (auto& v:q) { l=std::min(l,v.x);r=std::max(r,v.x);t=std::min(t,v.y);b=std::max(b,v.y); }
        return r>=-target->w*.5 && b>=-target->h*.5 && l<target->w*.5 && t<target->h*.5;
    }
    bool nodeSprite(pr::Node& n,Texture* clip,double opacity,const Transform& m) {
        auto* comp=n.sprite(); if (!comp || !options->sprites || n.width<=0 || n.height<=0) return true;
        auto& data=comp->json(); const auto& ref=pr::member(data,"_spriteFrame");
        std::string uuid=pr::strOr(pr::member(ref,"__uuid__"),"");
        if (uuid.empty() || !visible(quad(m,0,0,n.width,n.height))) return true;
        const int kind=integer(data,"_type",0);
        if (kind<0 || kind>3) { failure="不支持的 Sprite 类型"; return false; }
        Texture frameSize;
        Texture* t=nullptr;
        Texture* sample=nullptr;
        const auto* frameInfo=assetIndex->resolveSpriteFrame(uuid);
        bool atlasSampling=false;
        if (kind<=1 && frameInfo && !frameInfo->rotated &&
            (kind==1 || jsonBool(data,"_isTrimmedMode",true))) {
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
                frameInfo->trimX+frameInfo->width<=sample->w && frameInfo->trimY+frameInfo->height<=sample->h) {
                frameSize.w=int(frameInfo->trimX+frameInfo->width)-int(frameInfo->trimX);
                frameSize.h=int(frameInfo->trimY+frameInfo->height)-int(frameInfo->trimY);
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
        Parameters p; p.tint[0]=n.colorR/255.f; p.tint[1]=n.colorG/255.f; p.tint[2]=n.colorB/255.f; p.tint[3]=float(opacity/255);
        bool flipX=false,flipY=false;
        if (auto* ext=n.getEnabledComponent("cc.SpriteExt")) {
            flipX=jsonBool(ext->json(),"flippedX",false); flipY=jsonBool(ext->json(),"flippedY",false);
        }
        auto patch=[&](double x,double y,double w,double h,double u0,double v0,double u1,double v1) {
            if (w<=0 || h<=0) return true;
            if (kind==1) {
                p.uvBounds[0]=float(std::min((u0+u1)/2,u0+.5/t->w));
                p.uvBounds[1]=float(std::min((v0+v1)/2,v0+.5/t->h));
                p.uvBounds[2]=float(std::max((u0+u1)/2,u1-.5/t->w));
                p.uvBounds[3]=float(std::max((v0+v1)/2,v1-.5/t->h));
            }
            // Flip local geometry to retain asymmetric nine-slice borders.
            auto q=quad(m,flipX?n.width-x:x,flipY?n.height-y:y,flipX?-w:w,flipY?-h:h,u0,v0,u1,v1);
            Parameters parameters=p;
            if (atlasSampling) {
                for(auto& vertex:q) {
                    vertex.u=float((frameInfo->trimX+double(vertex.u)*t->w)/sample->w);
                    vertex.v=float((frameInfo->trimY+double(vertex.v)*t->h)/sample->h);
                }
                // The engine samples the complete atlas across slice boundaries;
                // clamping each patch to half a texel changes stretched edges.
                parameters.uvBounds[0]=parameters.uvBounds[1]=0;
                parameters.uvBounds[2]=parameters.uvBounds[3]=1;
            }
            return !visible(q) || draw(q,sample,clip,parameters,src,dst);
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
            p.fill[0]=float(integer(data,"_fillType",0));
            p.fill[1]=float(pr::numOr(pr::member(data,"_fillStart"),0));
            p.fill[2]=float(pr::numOr(pr::member(data,"_fillRange"),1));
            p.center[0]=float(pr::numOr(pr::member(pr::member(data,"_fillCenter"),"x"),.5));
            p.center[1]=float(pr::numOr(pr::member(pr::member(data,"_fillCenter"),"y"),.5));
            if (p.fill[0]<0 || p.fill[0]>2) { failure="不支持的填充类型"; return false; }
        }
        return patch(0,0,n.width,n.height,0,0,1,1);
    }
    bool text(pr::Node& n,Texture* clip,double opacity,const Transform& m) {
        if (!options->showText || (!n.label() && !n.richText())) return true;
        ordered_json signature=ordered_json::array({n.width,n.height,n.anchorX,n.anchorY,n.colorR,n.colorG,n.colorB,n.colorA,n.labelFontFile});
        signature.push_back(options->textRasterBackend);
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
        if ((!recording && !t->srv) || t->w<=0 || t->h<=0) return true;
        Parameters p; p.tint[3]=float(opacity/255);
        auto q=quad(m,t->left,t->top,t->w,t->h);
        auto* comp=n.label()?n.label():n.richText();
        return !visible(q) || draw(q,t,clip,p,integer(comp->json(),"_srcBlendFactor",770),integer(comp->json(),"_dstBlendFactor",771));
    }
    Texture* mask(pr::Node& n,const Transform& m,Texture* parent,size_t level) {
        auto* comp=n.getEnabledComponent("cc.Mask"); if (!comp) return parent;
        // Mask coverage needs only one channel. Bound actual storage rather
        // than imposing an arbitrary depth limit; supported depth now scales
        // with the target size without unbounded GPU allocations.
        const uint64_t maskBytes=uint64_t(target->w)*target->h;
        if (!maskBytes || maskBytes>budget || level>=budget/maskBytes) {
            failure="遮罩纹理超过 256 MiB 资源预算"; return nullptr;
        }
        while (masks.size()<=level) masks.push_back(nullptr);
        if (!masks[level]) masks[level]=makeTexture(target->w,target->h,nullptr,true,true);
        auto* result=masks[level].get(); if (!result) return nullptr;
        Parameters p; const auto& data=comp->json();
        p.mask[0]=float(integer(data,"_type",0));
        if (p.mask[0]<0 || p.mask[0]>2) { failure="不支持的遮罩类型"; return nullptr; }
        p.mask[1]=jsonBool(data,"_N$inverted",jsonBool(data,"_inverted",false))?1.f:0.f;
        p.mask[2]=float(pr::numOr(pr::firstNonNull(data,"_N$alphaThreshold","_alphaThreshold"),.1));
        p.mask[3]=parent?1.f:0.f;
        p.flags[3]=float(std::clamp(integer(data,"_segments",64),3,10000));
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
        Transform screen{1,0,0,1,0,0};
        if (p.mask[0]==1) {
            // Render the same inscribed polygon as Creator. Initializing the
            // outside coverage also handles inverted and degenerate masks.
            Parameters outside=p;outside.mask[0]=3;
            outside.mask[1]=p.mask[1]>.5f?0.f:1.f;
            outside.mask[3]=p.mask[1]>.5f&&parent?1.f:0.f;
            const auto full=quad(screen,0,0,target->w,target->h);
            if (!draw(full,white.get(),outside.mask[3]>.5f?parent:nullptr,outside,1,0,result,true)) return nullptr;
            if (p.flags[2]>.5f) return result;
            const int segments=int(p.flags[3]);
            Transform centered=m;centered.x-=target->w*.5;centered.y-=target->h*.5;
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
            if (!draw(full,white.get(),parent,p,1,0,result,true,&geometry)) return nullptr;
            return result;
        }
        if (!draw(quad(screen,0,0,target->w,target->h),image,parent,p,1,0,result,true)) return nullptr;
        return result;
    }
    bool overlay(pr::Node& n,bool conditional,bool border) {
        Transform screen{1,0,0,1,0,0}; Parameters p;
        p.tint[0]=(conditional?180:255)/255.f;p.tint[1]=120/255.f;
        if (!conditional) p.tint[1]=180/255.f;
        p.tint[2]=(conditional?220:50)/255.f;p.tint[3]=(border?(conditional?200:220):(conditional?20:30))/255.f;
        const double x=std::nearbyint(n.absLeft*options->scale), y=std::nearbyint(target->h-(n.absBottom+n.absHeight)*options->scale);
        const double w=std::nearbyint(n.absWidth*options->scale),h=std::nearbyint(n.absHeight*options->scale);
        if (w<=0 || h<=0) return true;
        if (!border) return draw(quad(screen,x,y,w,h),white.get(),nullptr,p);
        return draw(quad(screen,x,y,w,1),white.get(),nullptr,p) && draw(quad(screen,x,y+h-1,w,1),white.get(),nullptr,p) &&
               draw(quad(screen,x,y,1,h),white.get(),nullptr,p) && draw(quad(screen,x+w-1,y,1,h),white.get(),nullptr,p);
    }
    bool node(pr::Node& n,Texture* parent,double inherited,size_t level) {
        if (n.externalImage && !options->showReferenceImages) return true;
        if (options->hiddenNodes.count(n.idx) || (!n.active && !options->forcedVisibleNodes.count(n.idx))) return true;
        const double opacity=inherited*std::clamp(n.opacity,0.,255.)/255.; if (opacity<=.5) return true;
        const auto m=transform(n,options->scale,target->h);
        Texture* clip=mask(n,m,parent,level);
        if (!failure.empty()) return false;
        const size_t nextLevel=level+(n.getEnabledComponent("cc.Mask")?1:0);
        const auto* sfx=n.getEnabledComponent("cc.SFX");
        if (options->sfxEnabled && !options->sfxRoot.empty() &&
            (options->sfxAllNodes || options->sfxNodeId==n.idx) && sfx &&
            !pr::strOr(pr::member(sfx->json(),"pssPath"),"").empty()) {
            if (!options->sfxExternalFrame) { failure="SFX 需要异步客户端帧"; return false; }
            if (options->sfxFrame && !options->sfxFrame->empty()) {
                auto t=makeTexture(options->sfxFrame->width,options->sfxFrame->height,options->sfxFrame);
                Transform screen{1,0,0,1,0,0};
                if (!t || !draw(quad(screen,0,0,t->w,t->h),t.get(),nullptr,Parameters{},1,771)) return false;
            }
        }
        if (n.externalImage && !n.externalImage->empty()) {
            auto& entry=externalTextures[n.externalImage.get()];
            if (entry.image.lock()!=n.externalImage) {
                entry.image=n.externalImage;
                entry.texture=makeTexture(n.externalImage->width,n.externalImage->height,n.externalImage.get());
            }
            externalUsed.insert(n.externalImage.get());
            Parameters p; p.tint[3]=float(opacity/255.);
            if (!entry.texture || !draw(quad(m,0,0,n.width,n.height),entry.texture.get(),clip,p)) return false;
        }
        if (!nodeSprite(n,clip,opacity,m) || !text(n,clip,opacity,m)) return false;
        stats->drawnNodes++;
        for (auto* child:n.children) if (!node(*child,clip,opacity,nextLevel)) return false;
        if (options->lua) for (auto& dc:n.dynamicChildren) if (dc.node) {
            if (options->dynamicOverlay && !overlay(*dc.node,dc.conditional,false)) return false;
            // Dynamic roots intentionally do not inherit the host's mask (CPU semantics).
            if (!node(*dc.node,nullptr,opacity,nextLevel)) return false;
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
    void bindPipeline(int w,int h) {
        D3D11_VIEWPORT viewport{0,0,float(w),float(h),0,1};ctx->RSSetViewports(1,&viewport);
        ctx->RSSetState(raster);ctx->OMSetDepthStencilState(depth,0);
        ctx->IASetInputLayout(layout);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride=sizeof(Vertex),offset=0;ctx->IASetVertexBuffers(0,1,&vertices,&stride,&offset);
        ctx->VSSetShader(vs,nullptr,0);ctx->GSSetShader(nullptr,nullptr,0);
        ctx->VSSetConstantBuffers(0,1,&constants);ctx->PSSetConstantBuffers(0,1,&constants);
        ctx->PSSetSamplers(0,1,&sampler);
    }
    void unbind() {
        ID3D11ShaderResourceView* empty[2]={};
        ctx->PSSetShaderResources(0,2,empty);ctx->OMSetRenderTargets(0,nullptr,nullptr);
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
        preparedOwned.resize(prepared->resources.size());preparedTextures.resize(prepared->resources.size(),nullptr);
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
        bindPipeline(preparedTarget->w,preparedTarget->h);
        startTimer();
        bool ok=true;
        do {
            if (drawCursor>=prepared->commands.size()) break;
            const auto& command=prepared->commands[drawCursor++];
            ok=draw(command.quad,preparedTextures[command.image],
                command.clip==size_t(-1)?nullptr:preparedTextures[command.clip],command.parameters,
                command.sourceBlend,command.destinationBlend,preparedTextures[command.destination],command.mask,
                command.geometry.empty()?nullptr:&command.geometry);
        } while (ok && !expired());
        if (activeTimer) {ctx->End(activeTimer->end);ctx->End(activeTimer->disjoint);activeTimer->pending=true;}
        unbind();preparedTarget=nullptr;
        if (!ok || !check(dev->GetDeviceRemovedReason(),"GPU device")) return failed();
        if (drawCursor<prepared->commands.size()) return PrepareStep::Pending;
        target=std::move(preparedOwned[prepared->target]);masks.clear();externalTextures.clear();
        cancelPrepared();evict();return PrepareStep::Complete;
    }
    bool render(pr::Node* root,const pr::AssetIndex& index,pr::AtlasCache& a,const pr::RenderOptions& o,pr::RenderStats& s) {
        cancelPrepared();
        failure.clear();
        if (!initialized) {
            if (!initializationError.empty()) { failure=initializationError;return false; }
            if (!init()) { initializationError=failure;return false; }
            initialized=true;
        }
        if (!root) { failure="预览树为空";return false; }
        if (assetIndex!=&index) { cache.clear();bytes=0;assetIndex=&index; }
        options=&o;stats=&s;atlas=&a;
        const int w=int(o.canvasWidth*o.scale),h=int(o.canvasHeight*o.scale);
        if (!target || target->w!=w || target->h!=h) { target=makeTexture(w,h,nullptr,true);masks.clear(); }
        if (!target) return false;
        // Rendering happens before ImGui's backend, which restores its own state.
        // Unbind all preview resources before binding the texture as a target.
        ID3D11ShaderResourceView* empty[2]={};ctx->PSSetShaderResources(0,2,empty);
        const float bg[4]={o.showBackground?30/255.f:0,o.showBackground?30/255.f:0,o.showBackground?35/255.f:0,o.showBackground?1.f:0};
        ctx->ClearRenderTargetView(target->rtv,bg);
        bindPipeline(w,h);
        startTimer();
        externalUsed.clear();
        const bool ok=node(*root,nullptr,255,0);
        for (auto it=externalTextures.begin();it!=externalTextures.end();) {
            if (!externalUsed.count(it->first)) it=externalTextures.erase(it); else ++it;
        }
        if (activeTimer) {ctx->End(activeTimer->end);ctx->End(activeTimer->disjoint);activeTimer->pending=true;}
        ctx->PSSetShaderResources(0,2,empty);ctx->OMSetRenderTargets(0,nullptr,nullptr);
        evict();
        return ok && check(dev->GetDeviceRemovedReason(),"GPU device");
    }
};

GpuPreview::GpuPreview(ID3D11Device* d,ID3D11DeviceContext* c):impl_(std::make_unique<Impl>(d,c)) {}
GpuPreview::~GpuPreview() = default;
bool GpuPreview::render(pr::Node* n,const pr::AssetIndex& i,pr::AtlasCache& a,const pr::RenderOptions& o,pr::RenderStats& s,std::string& e) {
    const bool ok=impl_->render(n,i,a,o,s);if(!ok)e=impl_->failure.empty()?"GPU 预览初始化失败":impl_->failure;return ok;
}
std::shared_ptr<const GpuPreview::PreparedFrame> GpuPreview::prepare(
    pr::Node* root,const pr::AssetIndex& index,pr::AtlasCache& atlas,const pr::RenderOptions& options,
    pr::RenderStats& stats,std::string& error,size_t byteBudget,bool* budgetExceeded) {
    pr::ProfScope timer("gpu.prepareFrame");
    error.clear();
    if (budgetExceeded) *budgetExceeded=false;
    if (!root) {error="预览树为空";return {};}
    auto result=std::make_shared<PreparedFrame>();result->index=&index;
    CpuTimer cpuTimer(&result->timings.totalMs);
    Impl recorder(nullptr,nullptr);recorder.recording=result.get();
    recorder.recordingBudget=byteBudget;
    recorder.assetIndex=&index;recorder.atlas=&atlas;recorder.options=&options;recorder.stats=&stats;
    recorder.target=recorder.makeTexture(int(options.canvasWidth*options.scale),int(options.canvasHeight*options.scale),nullptr,true);
    pr::Image pixel(1,1,255,255,255,255);recorder.white=recorder.makeTexture(1,1,&pixel);
    if (!recorder.target || !recorder.white || !recorder.node(*root,nullptr,255,0)) {
        if (budgetExceeded) *budgetExceeded=recorder.recordingBudgetExceeded;
        error=recorder.failure.empty()?"GPU 画面准备失败":recorder.failure;return {};
    }
    result->target=recorder.target->recordedId;
    if (options.showBackground) {
        result->background[0]=result->background[1]=30/255.f;
        result->background[2]=35/255.f;result->background[3]=1;
    }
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
void GpuPreview::invalidate() { impl_->cancelPrepared();impl_->cache.clear();impl_->externalTextures.clear();impl_->bytes=0;impl_->assetIndex=nullptr; }
ID3D11ShaderResourceView* GpuPreview::view() const {return impl_->target?impl_->target->srv:nullptr;}
ID3D11Texture2D* GpuPreview::texture() const {return impl_->target?impl_->target->tex:nullptr;}
ID3D11BlendState* GpuPreview::presentationBlend() const {return impl_->blend(1,771);}
size_t GpuPreview::cacheBytes() const {return impl_->bytes;}
double GpuPreview::gpuMilliseconds() const {return impl_->gpuMs;}
bool GpuPreview::readback(pr::Image& image,std::string& error,bool straightAlpha) {
    auto& i=*impl_; if (!i.target) {error="没有 GPU 画面";return false;}
    D3D11_TEXTURE2D_DESC d{};i.target->tex->GetDesc(&d);
    d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging=nullptr;
    if (!i.check(i.dev->CreateTexture2D(&d,nullptr,&staging),"Create readback texture")) {error=i.failure;return false;}
    i.ctx->CopyResource(staging,i.target->tex);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (!i.check(i.ctx->Map(staging,0,D3D11_MAP_READ,0,&mapped),"Readback")) {release(staging);error=i.failure;return false;}
    image=pr::Image(d.Width,d.Height);
    for(UINT y=0;y<d.Height;++y) std::memcpy(image.at(0,y),static_cast<const uint8_t*>(mapped.pData)+size_t(y)*mapped.RowPitch,size_t(d.Width)*4);
    i.ctx->Unmap(staging,0);release(staging);
    if (straightAlpha) for(size_t p=0;p<image.pixels.size();p+=4) {
        const unsigned a=image.pixels[p+3];
        for(int c=0;c<3;++c)image.pixels[p+c]=a?std::min(255u,(image.pixels[p+c]*255u+a/2)/a):0;
    }
    return true;
}

void GpuPreview::bindPresentationBlend() const { impl_->ctx->OMSetBlendState(presentationBlend(), nullptr, 0xffffffff); }
