#include "text_raster.h"
#include "font_resolve.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <filesystem>
#include <fstream>

int main(int argc, char**) {
    int checks=0;
    auto check=[&](bool ok,const char* message){++checks;if(!ok)throw std::runtime_error(message);};
    try {
        const auto before=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
        {
            std::string error;auto raster=pr::createTextRaster("native",error);
            check(bool(raster),"native backend creation");
            check(raster->usesNativeFontProfile()&&raster->usesEngineCanvas(),"native profile retains local canvas");
            pr::TextMask system,outlined,asset;
            check(raster->renderSystemMask("Arial","not-a-font.ttf",0,24,"A汉字 & gj","ls",0,true,0,0,system,error),error.c_str());
            check(!system.empty()&&system.offsetY<0,"system glyphs render above baseline without a font-file dependency");
            check(*std::max_element(system.pixels.begin(),system.pixels.end())>128,"system font has visible coverage");
            check(raster->renderSystemMask("Arial","",0,24,"A汉字 & gj","ls",2,true,0,0,outlined,error),error.c_str());
            check(outlined.offsetX<=system.offsetX&&outlined.offsetY<=system.offsetY&&
                  outlined.width>=system.width&&outlined.height>=system.height,"system outline encloses fill");
            for(int y=0;y<system.height;++y)for(int x=0;x<system.width;++x) {
                const int dx=x+system.offsetX-outlined.offsetX,dy=y+system.offsetY-outlined.offsetY;
                check(outlined.pixels[size_t(dy)*outlined.width+dx]>=system.pixels[size_t(y)*system.width+x],"outline retains original coverage");
            }
            check(raster->renderMask("C:/Windows/Fonts/arial.ttf",0,24,"Agj","ls",0,true,0,0,asset,error),error.c_str());
            check(!asset.empty()&&asset.offsetY<0,"explicit TTF path renders with FreeType");
            check(!raster->renderMask("missing-asset.ttf",0,24,"A","ls",0,true,0,0,asset,error),"missing TTF is reported");
            check(raster->renderSystemMask("Arial","",0,24," ","ls",0,true,0,0,asset,error)&&asset.empty(),"whitespace has no glyph ink");
            check(!raster->renderSystemMask("Arial","",0,std::numeric_limits<double>::infinity(),"A","ls",0,true,0,0,asset,error),"invalid size is rejected");
            check(!raster->renderSystemMask("Arial","",0,24,"A","ls",65,true,0,0,asset,error),"oversized stroke is rejected");
            for(int size=8;size<82;++size)
                check(raster->renderSystemMask("Arial","",0,size,"Hi","ls",0,true,0,0,asset,error),error.c_str());
            ordered_json rich={{"__type__","cc.RichText"},{"_N$font",{{"__uuid__","explicit-font"}}}};
            check(!pr::textUsesSystemFont(rich)&&pr::paintSystemFontFamily(rich,true).empty(),"RichText explicit font is not a system font");
            rich["_N$font"]=nullptr;
            check(pr::textUsesSystemFont(rich)&&pr::paintSystemFontFamily(rich,true)=="Arial","RichText default system route");
            check(GetModuleHandleW(L"libSkiaSharp.dll")==nullptr,"native renderer does not load Skia");
        }
        GdiFlush();
        check(GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS)<=before+2,"native font and bitmap handles are released");
        const auto directory = std::filesystem::path("tests/out/font_file_release") / std::to_string(GetCurrentProcessId());
        std::filesystem::create_directories(directory);
        for (const std::string backend : {"native", "freetype", "cocos"}) {
            if (backend == "cocos" && argc < 2) continue; // Explicit optional Skia integration.
            const auto path = directory / std::filesystem::u8path(backend + "-测试字体.ttf");
            std::filesystem::copy_file("C:/Windows/Fonts/arial.ttf", path, std::filesystem::copy_options::overwrite_existing);
            std::string error;
            auto raster = pr::createTextRaster(backend, error);
            check(bool(raster), error.c_str());
            pr::TextMask first, later;
            check(raster->renderMask(path.u8string(),0,24,"Agj汉字","ls",0,true,0,0,first,error),error.c_str());
            // An updater can replace and remove the source while the face is alive.
            const auto renamed = path.wstring() + L".old";
            std::filesystem::rename(path, renamed);
            { std::ofstream replacement(path, std::ios::binary); replacement << "updated file"; }
            std::filesystem::remove(path);
            std::filesystem::remove(renamed);
            check(raster->renderMask(path.u8string(),0,24,"Agj汉字","ls",0,true,0,0,later,error),error.c_str());
            check(first.pixels == later.pixels && first.width == later.width && first.offsetY == later.offsetY,
                  "source font replacement changed an existing face");
            check(raster->renderMask(path.u8string(),0,31,"New glyphs XYZ","ls",1,true,0,0,later,error),error.c_str());
        }
        std::filesystem::remove(directory);
        std::printf("PASS native FreeType/GDI routing, masks, limits and lifetime: %d checks\n",checks);
        return 0;
    } catch(const std::exception& error) {std::fprintf(stderr,"FAIL %s\n",error.what());return 1;}
}
