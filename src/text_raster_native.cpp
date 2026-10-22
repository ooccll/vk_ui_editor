// Standalone candidate for the game's native font routes. The HD client's
// exact parameters are not certified: game-output comparison is deferred.
#include "text_raster.h"
#include "glyph_raster.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <climits>
#include <cstring>
#include <deque>
#include <map>

namespace pr {
namespace {
bool validRequest(double size,double stroke,double x,double y,std::string& error) {
    if(!std::isfinite(size)||size<=0||size>4096||!std::isfinite(stroke)||stroke<0||stroke>64||
       !std::isfinite(x)||!std::isfinite(y)||std::abs(x)>1||std::abs(y)>1) {
        error="原生文字请求的字号、描边或子像素偏移超出范围";return false;
    }
    return true;
}
std::wstring wideText(const std::string& text) {
    if(text.empty()||text.size()>4*1024*1024)return {};
    const int count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),nullptr,0);
    if(count<=0)return {};
    std::wstring result(size_t(count),L'\0');
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),result.data(),count);
    return result;
}
struct Canvas {
    HDC dc=CreateCompatibleDC(nullptr);
    HBITMAP bitmap=nullptr;
    HGDIOBJ oldBitmap=nullptr,oldFont=nullptr;
    ~Canvas() {
        if(dc&&oldBitmap)SelectObject(dc,oldBitmap);
        if(dc&&oldFont)SelectObject(dc,oldFont);
        if(bitmap)DeleteObject(bitmap);
        if(dc)DeleteDC(dc);
    }
};

// Round bitmap outline for the GDI system-font path. This is explicitly a
// candidate approximation, independent of the FreeType outline/stroker path.
void expandMask(const TextMask& input,int radius,TextMask& output) {
    output=input;std::fill(output.pixels.begin(),output.pixels.end(),0);
    for(int dy=-radius;dy<=radius;++dy) {
        const int rx=int(std::floor(std::sqrt(double(radius*radius-dy*dy))));
        for(int y=std::max(0,-dy);y<std::min(input.height,input.height-dy);++y) {
            const auto* source=input.pixels.data()+size_t(y+dy)*input.width;
            auto* target=output.pixels.data()+size_t(y)*input.width;
            std::deque<int> window;int added=-1;
            for(int x=0;x<input.width;++x) {
                const int right=std::min(input.width-1,x+rx);
                while(added<right) {
                    ++added;
                    while(!window.empty()&&source[window.back()]<=source[added])window.pop_back();
                    window.push_back(added);
                }
                while(!window.empty()&&window.front()<x-rx)window.pop_front();
                target[x]=std::max(target[x],source[window.front()]);
            }
        }
    }
}
class NativeTextRaster final : public ITextRaster {
    GlyphEngine glyphs_{true};
    std::map<std::pair<std::wstring,int>,HFONT> fonts_;
public:
    ~NativeTextRaster() override {for(auto& item:fonts_)DeleteObject(item.second);}
    bool usesEngineCanvas() const override {return true;}
    bool usesNativeFontProfile() const override {return true;}
    bool renderMask(const std::string& path,int index,double size,const std::string& text,
                    const std::string& anchor,double stroke,bool filled,double x,double y,
                    TextMask& out,std::string& error) override {
        out={};error.clear();
        if(!validRequest(size,stroke,x,y,error))return false;
        return glyphs_.renderMask(path,index,size,text,anchor,stroke,filled,x,y,out,error);
    }
    bool renderSystemMask(const std::string& family,const std::string&,int,double size,
                    const std::string& text,const std::string& anchor,double stroke,bool filled,
                    double startX,double startY,TextMask& out,std::string& error) override {
        out={};error.clear();
        if(!validRequest(size,stroke,startX,startY,error))return false;
        if(anchor.size()!=2||std::string("lmr").find(anchor[0])==std::string::npos||
           std::string("atsbmd").find(anchor[1])==std::string::npos) {
            error="原生系统字体不支持此锚点: "+anchor;return false;
        }
        if(text.empty())return true;
        const auto content=wideText(text),face=wideText(family.empty()?"Arial":family);
        if(content.empty()||face.empty()||face.size()>=LF_FACESIZE) {
            error="系统字体文字或字体名无效";return false;
        }
        Canvas canvas;
        if(!canvas.dc){error="无法创建系统文字绘制上下文";return false;}
        const auto key=std::make_pair(face,std::max(1,int(std::lround(size))));
        auto found=fonts_.find(key);
        if(found==fonts_.end()) {
            LOGFONTW description{};description.lfHeight=-key.second;
            description.lfWeight=FW_NORMAL;description.lfCharSet=DEFAULT_CHARSET;
            description.lfQuality=ANTIALIASED_QUALITY;
            std::copy(face.begin(),face.end(),description.lfFaceName);
            HFONT font=CreateFontIndirectW(&description);
            if(!font){error="无法创建系统字体";return false;}
            if(fonts_.size()>=64){DeleteObject(fonts_.begin()->second);fonts_.erase(fonts_.begin());}
            found=fonts_.emplace(key,font).first;
        }
        canvas.oldFont=SelectObject(canvas.dc,found->second);
        TEXTMETRICW metrics{};SIZE extent{};
        if(!GetTextMetricsW(canvas.dc,&metrics)||!GetTextExtentPoint32W(canvas.dc,content.data(),int(content.size()),&extent)) {
            error="系统字体测量失败";return false;
        }
        const int radius=int(std::ceil(stroke)),pad=int(std::ceil(size))+radius+2;
        const int64_t width=int64_t(extent.cx)+pad*2,height=int64_t(metrics.tmHeight)+pad*2;
        if(width<=0||height<=0||width>INT_MAX||height>INT_MAX||width*height>64ll*1024*1024||
           (radius&&width*height*(2*radius+1)>128ll*1024*1024)) {
            error="系统文字掩码超过绘制预算";return false;
        }
        BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=LONG(width);info.bmiHeader.biHeight=-LONG(height);
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        void* pixels=nullptr;
        canvas.bitmap=CreateDIBSection(canvas.dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        if(!canvas.bitmap||!pixels){error="系统文字位图分配失败";return false;}
        canvas.oldBitmap=SelectObject(canvas.dc,canvas.bitmap);
        std::memset(pixels,0,size_t(width*height)*4);
        SetTextColor(canvas.dc,RGB(255,255,255));SetBkMode(canvas.dc,TRANSPARENT);
        RECT rectangle{pad,pad,LONG(width-pad),LONG(height-pad)};
        if(!DrawTextW(canvas.dc,content.data(),int(content.size()),&rectangle,DT_SINGLELINE|DT_NOPREFIX|DT_NOCLIP)) {
            error="系统文字绘制失败";return false;
        }
        GdiFlush();
        TextMask mask;mask.width=int(width);mask.height=int(height);mask.pixels.resize(size_t(width*height));
        int inkTop=mask.height,inkBottom=0;
        for(int y=0;y<mask.height;++y)for(int x=0;x<mask.width;++x) {
            const size_t i=size_t(y)*mask.width+x;
            const auto value=static_cast<const uint8_t*>(pixels)[i*4+2];mask.pixels[i]=value;
            if(value){inkTop=std::min(inkTop,y);inkBottom=std::max(inkBottom,y+1);}
        }
        if(inkBottom==0)return true;
        if(radius) {
            TextMask expanded;expandMask(mask,radius,expanded);
            if(!filled)for(size_t i=0;i<expanded.pixels.size();++i)
                expanded.pixels[i]=uint8_t(std::max(0,int(expanded.pixels[i])-mask.pixels[i]));
            mask=std::move(expanded);
        }
        int l=mask.width,t=mask.height,r=0,b=0;
        for(int y=0;y<mask.height;++y)for(int x=0;x<mask.width;++x)if(mask.pixels[size_t(y)*mask.width+x]) {
            l=std::min(l,x);t=std::min(t,y);r=std::max(r,x+1);b=std::max(b,y+1);
        }
        if(r<=l||b<=t)return true;
        const int anchorX=anchor[0]=='r'?extent.cx:anchor[0]=='m'?extent.cx/2:0;
        int anchorY=0;
        switch(anchor[1]) {
        case 's':anchorY=metrics.tmAscent;break;
        case 't':anchorY=inkTop-pad;break;
        case 'b':anchorY=inkBottom-pad;break;
        case 'm':anchorY=metrics.tmHeight/2;break;
        case 'd':anchorY=metrics.tmHeight;break;
        }
        out.width=r-l;out.height=b-t;out.offsetX=l-pad-anchorX+int(std::lround(startX));
        out.offsetY=t-pad-anchorY+int(std::lround(startY));out.pixels.resize(size_t(out.width)*out.height);
        for(int y=0;y<out.height;++y)
            std::memcpy(out.pixels.data()+size_t(y)*out.width,mask.pixels.data()+size_t(y+t)*mask.width+l,size_t(out.width));
        return true;
    }
};
} // namespace
std::unique_ptr<ITextRaster> createNativeTextRaster() {return std::make_unique<NativeTextRaster>();}
} // namespace pr
