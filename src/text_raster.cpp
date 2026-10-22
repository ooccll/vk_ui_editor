// text_raster.cpp — 文本栅格后端工厂
//
// native 为无需附带运行库的候选游戏文字后端；旧后端保留用于显式对照。
#include "text_raster.h"

#include "glyph_raster.h"
#include "text_raster_skia.h"

namespace pr {

const char* defaultTextRasterBackend() { return "freetype"; }

std::string availableTextRasterBackends() { return "freetype, native, skia, cocos"; }

std::unique_ptr<ITextRaster> createTextRaster(const std::string& backend, std::string& err) {
    // "pillow" 作为历史别名，与 "freetype" 等价（同一实现）。
    if (backend.empty() || backend == "freetype" || backend == "pillow") {
        return std::unique_ptr<ITextRaster>(new GlyphEngine());
    }
    if (backend == "skia") {
        return createSkiaTextRaster(err);   // 失败时 err 已写明原因（DLL 缺失等）
    }
    if (backend == "cocos") return createSkiaTextRaster(err, true);
    if (backend == "native") return createNativeTextRaster();
    err = "未知文本栅格后端: " + backend + "（可用: " + availableTextRasterBackends() + "）";
    return nullptr;
}

} // namespace pr
