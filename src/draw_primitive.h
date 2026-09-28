#pragma once
// draw_primitive.h — Pillow ImageDraw 的矩形/线段原语（libImaging/Draw.c）
//
// 与 glyph_raster 的"文本掩码"路径并列：这里放的是 ImageDraw 的几何原语。
// 参考实现用到两处：label_texture.paint_label 的下划线矩形、rich_text.render_text_fragment
// 的下划线线段。
#include "raster_image.h"

#include <string>

namespace pr {

// Pillow ImageDraw.rectangle(xy, fill=...)：_imaging.c 把 4 个坐标做 (int) 截断，
// Draw.c ImagingDrawRectangle(fill=1) 按闭区间逐行画，行内 [x0,x1] 闭区间。
// 注意 ImageDraw.Draw(im)（mode 省略）时 blend == 0，走的是 draw32 而不是 draw32rgba：
// hline32 是整像素原样写入，会把 4 个通道（含 alpha）一起覆盖，不做任何混合。
// x1 < x0 或 y1 < y0 时参考实现抛 ValueError，这里返回 false 并在 err 里说明（不静默交换）。
bool drawFilledRect(Image& image, double x0, double y0, double x1, double y1,
                    const uint8_t ink[4], std::string& err);

// Pillow ImageDraw.line(xy, fill=..., width=...)（两点）。按 _draw_lines 分两条路：
//   width <= 1 → ImagingDrawLine（line32 的 Bresenham）+ 末尾补画端点 pixel（point32）
//   width >  1 → ImagingDrawWideLine：4 顶点多边形交 polygon_generic 扫描填充
// 两者同样走 draw32（整像素原样写入，含 alpha）。
// 宽线只在 y0 == y1 时支持：此时 4 条边全是水平边（在边表初始化时直接画掉）、行内交点
// 最多 2 个且两条竖边 dx == 0（跳过 Draw.c 的"角点连接"分支），整条路径可逐字推导；
// 其它方向的宽线依赖 qsort 对并列元素的顺序与浮点角点修正，无法保证逐位一致，
// 故直接返回 false 报告不支持（本语料全部调用点都是水平下划线）。
bool drawLine(Image& image, double x0, double y0, double x1, double y1, const uint8_t ink[4],
              int width, std::string& err);

} // namespace pr