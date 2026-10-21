#pragma once
#include "measurement_geometry.h"
#include "raster_image.h"
#include <cstdint>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

namespace prefab_ai::spatial {
// Integer document pixel cells. Only alpha >= 32 is retained; no RGBA frames are cached.
struct PixelMask {
    int left=0,top=0,width=0,height=0;
    uint64_t count=0;
    std::vector<uint64_t> words;
    PixelMask(int l,int t,int w,int h):left(l),top(t),width(w),height(h),words((uint64_t(w)*h+63)/64) {}
    bool at(int64_t x,int64_t y) const {
        x-=left;y-=top;if(x<0||y<0||x>=width||y>=height)return false;
        const auto bit=uint64_t(y)*width+x;return (words[bit/64]>>(bit%64))&1;
    }
    void set(int x,int y) {
        const auto bit=uint64_t(y-top)*width+x-left;auto& word=words[bit/64];const auto mask=UINT64_C(1)<<(bit%64);
        if(!(word&mask)){word|=mask;++count;}
    }
    size_t bytes() const {return sizeof(PixelMask)+words.capacity()*sizeof(uint64_t);}
    ordered_json bounds() const {return rectangle(left,top,double(left)+width,double(top)+height);}
    template<class Visitor> void each(Visitor&& visit) const {
        // Skip transparent 64-pixel runs without walking the full bounding rectangle.
        for(size_t i=0;i<words.size();++i) {
            unsigned offset=0;for(uint64_t bits=words[i];bits;bits>>=1,++offset)if(bits&1) {
                const auto pixel=uint64_t(i)*64+offset;
                visit(left+int(pixel%width),top+int(pixel/width));
            }
        }
    }
};
inline std::shared_ptr<const PixelMask> pixelMask(const pr::Image& image,int dx,int dy) {
    int l=image.width,t=image.height,r=-1,b=-1;
    for(int y=0;y<image.height;++y)for(int x=0;x<image.width;++x)if(image.at(x,y)[3]>=32) {
        l=std::min(l,x);t=std::min(t,y);r=std::max(r,x);b=std::max(b,y);
    }
    if(r<l)return {};
    auto mask=std::make_shared<PixelMask>(l-dx,t-dy,r-l+1,b-t+1);
    for(int y=t;y<=b;++y)for(int x=l;x<=r;++x)if(image.at(x,y)[3]>=32)mask->set(x-dx,y-dy);
    return mask;
}
inline std::shared_ptr<const PixelMask> unionMask(const std::shared_ptr<const PixelMask>& a,const std::shared_ptr<const PixelMask>& b) {
    if(!a)return b;if(!b)return a;
    const int l=std::min(a->left,b->left),t=std::min(a->top,b->top);
    const int64_t r=std::max(int64_t(a->left)+a->width,int64_t(b->left)+b->width),
        bottom=std::max(int64_t(a->top)+a->height,int64_t(b->top)+b->height);
    const int64_t width=r-l,height=bottom-t;
    if(width<=0||height<=0||width>16000000||height>16000000||width*height>16000000)return {};
    auto out=std::make_shared<PixelMask>(l,t,int(r-l),int(bottom-t));
    for(const auto& src:{a,b})src->each([&](int x,int y){out->set(x,y);});
    return out;
}
struct Shape {
    bool available=false;
    std::string reason;
    ordered_json bounds;
    std::shared_ptr<const PixelMask> pixels; // null denotes an analytic rectangle, not unknown pixels
};
inline bool emptyReason(const std::string& r) {
    return r=="no_component"||r=="empty_content"||r=="transparent_or_below_threshold"||r=="hidden"||r=="fully_clipped"||r=="layer_disabled";
}
struct MaskCache {
    using Key=std::tuple<int,std::string,std::string>;
    struct Entry {std::shared_ptr<const PixelMask> mask;uint64_t stamp;};
    static constexpr size_t capacity=64*1024*1024;
    std::map<Key,Entry> entries;
    size_t used=0;uint64_t clock=0;
    void clear(){entries.clear();used=0;clock=0;}
    std::shared_ptr<const PixelMask> get(const Key& key) {
        auto it=entries.find(key);if(it==entries.end())return {};it->second.stamp=++clock;return it->second.mask;
    }
    void put(const Key& key,std::shared_ptr<const PixelMask> mask) {
        if(!mask)return;
        auto old=entries.find(key);if(old!=entries.end()){used-=old->second.mask->bytes();entries.erase(old);}
        const auto bytes=mask->bytes();if(bytes>capacity)return;
        while(used+bytes>capacity&&!entries.empty()) {
            auto oldest=entries.begin();for(auto it=entries.begin();it!=entries.end();++it)if(it->second.stamp<oldest->second.stamp)oldest=it;
            used-=oldest->second.mask->bytes();entries.erase(oldest);
        }
        used+=bytes;entries.emplace(key,Entry{std::move(mask),++clock});
    }
};
}
