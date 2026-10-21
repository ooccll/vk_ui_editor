#pragma once
// text_raster_skia.h — Skia 文本栅格后端（动态加载 libSkiaSharp.dll）
//
// Skia 由运行时按需加载：缺失或不兼容时 createSkiaTextRaster 返回 nullptr 并写 err，
// 调用方（createTextRaster 工厂）据此回退，不会让构建或启动依赖 Skia。
#include "text_raster.h"

#include <memory>
#include <string>

namespace pr {

// 创建 Skia 后端；失败返回 nullptr 并在 err 中写明原因。
std::unique_ptr<ITextRaster> createSkiaTextRaster(std::string& err, bool engineCanvas = false);

// 探测可用性（只做加载与符号解析，不创建实例）。
bool skiaTextRasterAvailable(std::string& reason);

}   // namespace pr
