#pragma once
#include "prefab_cli.h"
#include "raster_image.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace inspector::polygon {

struct Point { double x, y; };
using Outline = std::vector<Point>;
inline constexpr size_t maxPoints = 50;

inline double turn(Point a, Point b, Point c) {
    return (b.x-a.x)*(c.y-a.y) - (b.y-a.y)*(c.x-a.x);
}
inline bool intersects(Point a, Point b, Point c, Point d) {
    const auto overlap = [](double a,double b,double c,double d) {
        return std::max(std::min(a,b),std::min(c,d)) <= std::min(std::max(a,b),std::max(c,d));
    };
    return overlap(a.x,b.x,c.x,d.x) && overlap(a.y,b.y,c.y,d.y) &&
        turn(a,b,c)*turn(a,b,d)<=0 && turn(c,d,a)*turn(c,d,b)<=0;
}

inline void validate(const Outline& points) {
    const size_t n=points.size();
    if (n<3 || n>256) throw std::runtime_error("轮廓需要至少三个顶点，新轮廓最多 50 点");
    double area=0;
    for (size_t i=0;i<n;++i) {
        const auto a=points[i], b=points[(i+1)%n], c=points[(i+2)%n];
        if (!std::isfinite(a.x) || !std::isfinite(a.y)) throw std::runtime_error("无效顶点");
        if ((a.x==b.x && a.y==b.y) || (turn(a,b,c)==0 && (b.x-a.x)*(c.x-b.x)+(b.y-a.y)*(c.y-b.y)<0))
            throw std::runtime_error("请移开重合或折返的顶点");
        area += a.x*b.y-a.y*b.x;
        for (size_t j=i+2;j<n;++j) {
            if (i==0 && j+1==n) continue;
            if (intersects(a,b,points[j],points[(j+1)%n])) throw std::runtime_error("轮廓边不能相交");
        }
    }
    if (area==0) throw std::runtime_error("轮廓面积为零");
}

inline void reduce(Outline& points) {
    validate(points);
    while (points.size()>maxPoints) {
        const auto n=points.size();
        size_t best=n;
        double smallest=std::numeric_limits<double>::infinity();
        for (size_t i=0;i<n;++i) {
            const auto prev=(i+n-1)%n, next=(i+1)%n;
            const auto a=points[prev], b=points[i], c=points[next];
            const double cost=std::abs(turn(a,b,c));
            if (cost>=smallest) continue;
            bool occupied=false;
            for (size_t j=0;j<n && !occupied;++j) {
                if (j==prev || j==i || j==next) continue;
                const auto p=points[j];
                const double u=turn(a,b,p),v=turn(b,c,p),w=turn(c,a,p);
                occupied=cost==0 ? intersects(a,c,p,p) : ((u>=0 && v>=0 && w>=0) || (u<=0 && v<=0 && w<=0));
            }
            if (!occupied) { best=i; smallest=cost; }
        }
        if (best==n) throw std::runtime_error("无法将轮廓简化到 50 点");
        points.erase(points.begin()+best);
    }
}

inline Outline read(const std::string& raw) {
    Outline out;
    if (raw.empty()) return out;
    const auto data=ordered_json::parse(raw,nullptr,false);
    if (!data.is_array() || data.size()>256) throw std::runtime_error("按钮轮廓数据无效");
    for (const auto& p:data) {
        if (!p.is_object() || !p.contains("x") || !p.contains("y") || !p["x"].is_number() || !p["y"].is_number())
            throw std::runtime_error("轮廓顶点需要 X 和 Y 坐标");
        const Point v{p["x"].get<double>(),p["y"].get<double>()};
        if (!(v.x>=0 && v.x<=1 && v.y>=0 && v.y<=1)) throw std::runtime_error("顶点必须位于按钮内");
        out.push_back(v);
    }
    reduce(out);
    return out;
}

inline std::string storage(const Outline& points) {
    if (points.empty()) return {};
    validate(points);
    if (points.size()>maxPoints) throw std::runtime_error("轮廓最多 50 点");
    Outline grid;
    for (auto p:points) {
        if (!(p.x>=0 && p.x<=1 && p.y>=0 && p.y<=1)) throw std::runtime_error("顶点必须位于按钮内");
        p={std::round(p.x*100),std::round(p.y*100)};
        if (grid.empty() || grid.back().x!=p.x || grid.back().y!=p.y) grid.push_back(p);
    }
    if (grid.size()>1 && grid.front().x==grid.back().x && grid.front().y==grid.back().y) grid.pop_back();
    validate(grid);
    auto data=ordered_json::array();
    for (auto p:grid) data.push_back({{"x",p.x/100},{"y",p.y/100}});
    return data.dump();
}

inline double distanceSquared(Point p, Point a, Point b) {
    const double dx=b.x-a.x, dy=b.y-a.y, len=dx*dx+dy*dy;
    const double t=len>0 ? std::clamp(((p.x-a.x)*dx+(p.y-a.y)*dy)/len,0.,1.) : 0;
    const double x=p.x-a.x-t*dx, y=p.y-a.y-t*dy;
    return x*x+y*y;
}

inline void simplifyArc(const Outline& loop,size_t start,size_t end,double tolerance,Outline& out) {
    std::vector<std::pair<size_t,size_t>> stack{{start,end}};
    while (!stack.empty()) {
        const auto [a,b]=stack.back(); stack.pop_back();
        size_t split=a;
        double largest=tolerance;
        for (size_t i=a+1;i<b;++i) {
            const double d=distanceSquared(loop[i],loop[a],loop[b]);
            if (d>largest) { largest=d; split=i; }
        }
        if (split==a) out.push_back(loop[a]);
        else { stack.emplace_back(split,b); stack.emplace_back(a,split); }
    }
}

inline Outline fromMask(const pr::Image& image) {
    const int w=image.width,h=image.height;
    const auto solid=[&](int x,int y){ return x>=0 && y>=0 && x<w && y<h && image.at(x,y)[3]>=128; };
    int firstX=-1,firstY=-1;
    size_t perimeter=0;
    for (int y=0;y<h;++y) for (int x=0;x<w;++x) if (solid(x,y)) {
        if (firstX<0) { firstX=x; firstY=y; }
        perimeter += !solid(x-1,y) + !solid(x+1,y) + !solid(x,y-1) + !solid(x,y+1);
    }
    if (!perimeter) throw std::runtime_error("遮罩没有不透明像素");
    Outline loop;
    int x=firstX,y=firstY;
    size_t walked=0;
    do {
        loop.push_back({double(x),double(y)});
        const bool nw=solid(x-1,y-1),ne=solid(x,y-1),sw=solid(x-1,y),se=solid(x,y);
        const bool right=se&&!ne, down=sw&&!se, left=nw&&!sw, up=ne&&!nw;
        if (int(right)+down+left+up!=1) throw std::runtime_error("遮罩需要单个连续的实心区域");
        x+=int(right)-left; y+=int(down)-up;
        if (++walked>perimeter) throw std::runtime_error("遮罩轮廓未闭合");
    } while(x!=firstX || y!=firstY);
    if (walked!=perimeter) throw std::runtime_error("遮罩不能包含内孔或分离色块");
    size_t opposite=1;
    for (size_t i=2;i<loop.size();++i)
        if (distanceSquared(loop[i],loop[0],loop[0])>distanceSquared(loop[opposite],loop[0],loop[0])) opposite=i;
    loop.push_back(loop.front());
    Outline out;
    const auto simplify=[&](double tolerance) {
        out.clear(); simplifyArc(loop,0,opposite,tolerance,out);
        simplifyArc(loop,opposite,loop.size()-1,tolerance,out);
    };
    for (double tolerance=1;;tolerance*=2) { simplify(tolerance); if(out.size()<=256) break; }
    if (out.size()<3) simplify(0);
    for (auto& p:out) { p.x/=w; p.y=1-p.y/h; }
    reduce(out);
    return out;
}

} // namespace inspector::polygon
