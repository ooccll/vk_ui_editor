// text_raster.cpp — 文本栅格后端工厂
//
// 目前只有 "freetype" 一个后端（与 Pillow 同口径）。新增后端时在此登记，
// 组装层与渲染主流程不需要改动。
#include "text_raster.h"

#include "glyph_raster.h"
#include "text_raster_skia.h"

namespace pr {

const char* defaultTextRasterBackend() { return "freetype"; }

std::string availableTextRasterBackends() { return "freetype, skia, cocos"; }

std::unique_ptr<ITextRaster> createTextRaster(const std::string& backend, std::string& err) {
    // "pillow" 作为历史别名，与 "freetype" 等价（同一实现）。
    if (backend.empty() || backend == "freetype" || backend == "pillow") {
        return std::unique_ptr<ITextRaster>(new GlyphEngine());
    }
    if (backend == "skia") {
        return createSkiaTextRaster(err);   // 失败时 err 已写明原因（DLL 缺失等）
    }
    if (backend == "cocos") return createSkiaTextRaster(err, true);
    err = "未知文本栅格后端: " + backend + "（可用: " + availableTextRasterBackends() + "）";
    return nullptr;
}

} // namespace pr
