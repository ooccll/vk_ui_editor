#include "gpu_preview.h"
#include "json_util.h"
#include "layout_world.h"
#include "prof.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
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
    double left = 0, top = 0;
    uint64_t used = 0;
    Texture() = default;
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    ~Texture() { release(rtv); release(srv); release(tex); }
    size_t bytes() const { return size_t(w) * h * 4; }
};
struct Vertex { float x, y, u, v; };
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
};
static constexpr const char* shader = R"HLSL(
cbuffer Parameters : register(b0) {
    float4 tint, viewport, fill, center, inv0, inv1, maskInfo, flags, uvBounds;
};
Texture2D source : register(t0);
Texture2D maskTexture : register(t1);
SamplerState linearClamp : register(s0);
struct V { float4 p : SV_POSITION; float2 uv : TEXCOORD0; };
V vs(float2 p : POSITION, float2 uv : TEXCOORD0) {
    V o; o.p = float4(p.x * viewport.z * 2 - 1, 1 - p.y * viewport.w * 2, 0, 1);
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
    return source.Sample(linearClamp,clamp(v.uv,uvBounds.xy,uvBounds.zw)) * tint;
}
float4 maskPS(V v) : SV_TARGET {
    float2 uv = float2(dot(float3(v.p.xy,1),inv0.xyz),dot(float3(v.p.xy,1),inv1.xyz));
    bool inside = all(uv >= 0) && all(uv < 1) && flags.z < .5;
    if (maskInfo.x > .5 && maskInfo.x < 1.5) {
        float2 d = (uv-.5)*2; inside = inside && dot(d,d) <= 1;
    } else if (maskInfo.x > 1.5) {
        inside = inside && flags.y < .5 && source.Sample(linearClamp,uv).a >= maskInfo.z;
    }
    float coverage = (maskInfo.y > .5 ? !inside : inside) ? 1 : 0;
    if (maskInfo.w > .5) coverage = min(coverage,maskTexture.Load(int3(v.p.xy,0)).r);
    return coverage.xxxx;
}
)HLSL";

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

struct GpuPreview::Impl {
    ID3D11Device* dev;
    ID3D11DeviceContext* ctx;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11PixelShader* maskPS = nullptr;
    ID3D11InputLayout* layout = nullptr;
    ID3D11Buffer* vertices = nullptr;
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

    Impl(ID3D11Device* d,ID3D11DeviceContext* c):dev(d),ctx(c) { dev->AddRef(); ctx->AddRef(); }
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
    std::unique_ptr<Texture> makeTexture(int w,int h,const pr::Image* pixels=nullptr,bool rt=false) {
        if (w<=0 || h<=0 || w>16384 || h>16384 || uint64_t(w)*h*4>budget) {
            failure="GPU 纹理尺寸或容量超出限制"; return {};
        }
        auto t=std::make_unique<Texture>(); t->w=w; t->h=h;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=w; desc.Height=h; desc.MipLevels=desc.ArraySize=1;
        desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count=1;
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
        ID3DBlob *vcode=nullptr,*pcode=nullptr,*mcode=nullptr,*errors=nullptr;
        auto compile=[&](const char* entry,const char* profile,ID3DBlob** code) {
            HRESULT hr=D3DCompile(shader,std::strlen(shader),"gpu_preview",nullptr,nullptr,entry,profile,
                                 D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code,&errors);
            const bool ok=check(hr,"D3DCompile");
            if (!ok && errors) failure.append(": ").append(static_cast<const char*>(errors->GetBufferPointer()),errors->GetBufferSize());
            release(errors); return ok;
        };
        bool ok=compile("vs","vs_4_0",&vcode) && compile("ps","ps_4_0",&pcode) && compile("maskPS","ps_4_0",&mcode);
        if (ok) {
            D3D11_INPUT_ELEMENT_DESC elements[]={{"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,8,D3D11_INPUT_PER_VERTEX_DATA,0}};
            ok=check(dev->CreateVertexShader(vcode->GetBufferPointer(),vcode->GetBufferSize(),nullptr,&vs),"CreateVertexShader") &&
               check(dev->CreatePixelShader(pcode->GetBufferPointer(),pcode->GetBufferSize(),nullptr,&ps),"CreatePixelShader") &&
               check(dev->CreatePixelShader(mcode->GetBufferPointer(),mcode->GetBufferSize(),nullptr,&maskPS),"CreateMaskShader") &&
               check(dev->CreateInputLayout(elements,2,vcode->GetBufferPointer(),vcode->GetBufferSize(),&layout),"CreateInputLayout");
        }
        release(vcode); release(pcode); release(mcode);
        if (!ok) return false;
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth=sizeof(Vertex)*6; bd.Usage=D3D11_USAGE_DYNAMIC;
        bd.BindFlags=D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
        if (!check(dev->CreateBuffer(&bd,nullptr,&vertices),"CreateVertexBuffer")) return false;
        bd.ByteWidth=sizeof(Parameters); bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        if (!check(dev->CreateBuffer(&bd,nullptr,&constants),"CreateConstantBuffer")) return false;
        D3D11_SAMPLER_DESC sd{}; sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD=D3D11_FLOAT32_MAX;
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
        auto* result=t.get(); cache.emplace(key,std::move(t)); return result;
    }
    Texture* sprite(const std::string& uuid,bool trimmed=true) {
        const std::string key="sprite:"+uuid+(trimmed?":trim":":raw");
        if (auto* t=find(key)) return t;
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
              int src=770,int dst=771,Texture* destination=nullptr,bool maskPass=false) {
        if (!image || !image->srv) return failure.empty();
        if (!destination) destination=target.get();
        p.viewport[0]=float(target->w); p.viewport[1]=float(target->h);
        p.viewport[2]=1.f/target->w; p.viewport[3]=1.f/target->h;
        p.flags[0]=clip?1.f:0.f;
        const Vertex data[]={q[0],q[1],q[2],q[0],q[2],q[3]};
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (!check(ctx->Map(vertices,0,D3D11_MAP_WRITE_DISCARD,0,&mapped),"Map vertices")) return false;
        std::memcpy(mapped.pData,data,sizeof(data)); ctx->Unmap(vertices,0);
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
        ctx->Draw(6,0); return true;
    }
    std::array<Vertex,4> quad(const Transform& m,double x,double y,double w,double h,
                             double u0=0,double v0=0,double u1=1,double v1=1) {
        return {m.vertex(x,y,u0,v0),m.vertex(x+w,y,u1,v0),m.vertex(x+w,y+h,u1,v1),m.vertex(x,y+h,u0,v1)};
    }
    bool visible(const std::array<Vertex,4>& q) {
        float l=q[0].x,r=l,t=q[0].y,b=t;
        for (auto& v:q) { l=std::min(l,v.x);r=std::max(r,v.x);t=std::min(t,v.y);b=std::max(b,v.y); }
        return r>=0 && b>=0 && l<target->w && t<target->h;
    }
    bool nodeSprite(pr::Node& n,Texture* clip,double opacity,const Transform& m) {
        auto* comp=n.sprite(); if (!comp || !options->sprites || n.width<=0 || n.height<=0) return true;
        auto& data=comp->json(); const auto& ref=pr::member(data,"_spriteFrame");
        std::string uuid=pr::strOr(pr::member(ref,"__uuid__"),"");
        if (uuid.empty() || !visible(quad(m,0,0,n.width,n.height))) return true;
        const int kind=integer(data,"_type",0);
        if (kind<0 || kind>3) { failure="不支持的 Sprite 类型"; return false; }
        Texture* t=sprite(uuid,kind!=0 || jsonBool(data,"_isTrimmedMode",true));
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
            return !visible(q) || draw(q,t,clip,p,src,dst);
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
            if (std::ceil(n.width/t->w)*std::ceil(n.height/t->h)>16384) { failure="平铺精灵超过单帧绘制上限"; return false; }
            for (double bottom=n.height;bottom>0;bottom-=t->h) for (double x=0;x<n.width;x+=t->w) {
                const double w=std::min(double(t->w),n.width-x),h=std::min(double(t->h),bottom);
                if (!patch(x,bottom-h,w,h,0,1-h/t->h,w/t->w,1)) return false;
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
        for (auto& c:n.comps) if (c.type=="cc.Label" || c.type=="cc.RichText" || c.type=="cc.LabelOutline" || c.type=="cc.LabelShadow" || c.type=="cc.LabelExt") {
            auto data=c.json(); data.erase("node"); data.erase("_id"); signature.push_back(std::move(data));
        }
        const std::string key="text:"+signature.dump();
        Texture* t=find(key);
        if (!t) {
            pr::ProfScope timer("gpu.textRaster");
            pr::Image image; double l=0,top=0;
            if (!pr::renderLocalText(n,*assetIndex,*atlas,options->textRaster,image,l,top,failure)) return false;
            t=put(key,image,l,top); if (!t) return false;
        }
        if (!t->srv) return true;
        Parameters p; p.tint[3]=float(opacity/255);
        auto q=quad(m,t->left,t->top,t->w,t->h);
        auto* comp=n.label()?n.label():n.richText();
        return !visible(q) || draw(q,t,clip,p,integer(comp->json(),"_srcBlendFactor",770),integer(comp->json(),"_dstBlendFactor",771));
    }
    Texture* mask(pr::Node& n,const Transform& m,Texture* parent,size_t level) {
        auto* comp=n.getEnabledComponent("cc.Mask"); if (!comp) return parent;
        if (level>=32) { failure="遮罩嵌套超过 32 层"; return nullptr; }
        while (masks.size()<=level) masks.push_back(nullptr);
        if (!masks[level]) masks[level]=makeTexture(target->w,target->h,nullptr,true);
        auto* result=masks[level].get(); if (!result) return nullptr;
        Parameters p; const auto& data=comp->json();
        p.mask[0]=float(integer(data,"_type",0));
        if (p.mask[0]<0 || p.mask[0]>2) { failure="不支持的遮罩类型"; return nullptr; }
        p.mask[1]=jsonBool(data,"_N$inverted",jsonBool(data,"_inverted",false))?1.f:0.f;
        p.mask[2]=float(pr::numOr(pr::firstNonNull(data,"_N$alphaThreshold","_alphaThreshold"),.1));
        p.mask[3]=parent?1.f:0.f;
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
    bool render(pr::Node* root,const pr::AssetIndex& index,pr::AtlasCache& a,const pr::RenderOptions& o,pr::RenderStats& s) {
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
        D3D11_VIEWPORT viewport{0,0,float(w),float(h),0,1};ctx->RSSetViewports(1,&viewport);
        ctx->RSSetState(raster);ctx->OMSetDepthStencilState(depth,0);
        ctx->IASetInputLayout(layout);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride=sizeof(Vertex),offset=0;ctx->IASetVertexBuffers(0,1,&vertices,&stride,&offset);
        ctx->VSSetShader(vs,nullptr,0);ctx->GSSetShader(nullptr,nullptr,0);
        ctx->VSSetConstantBuffers(0,1,&constants);ctx->PSSetConstantBuffers(0,1,&constants);
        ctx->PSSetSamplers(0,1,&sampler);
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
void GpuPreview::invalidate() { impl_->cache.clear();impl_->externalTextures.clear();impl_->bytes=0;impl_->assetIndex=nullptr; }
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
