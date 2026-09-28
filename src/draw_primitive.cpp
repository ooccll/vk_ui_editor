// draw_primitive.cpp — Pillow ImageDraw 的矩形/线段原语（libImaging/Draw.c）
#include "draw_primitive.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pr {

namespace {

// ImageDraw.Draw(im)（mode 省略）时 blend == 0，DRAWINIT 选 draw32 而不是 draw32rgba：
// point32 / hline32 / line32 都是 `image32[y][x] = ink` 的**整像素原样写入**，
// ink 就是 RGBA 四个字节（_imaging.c getink 的 ink[0..3] = r,g,b,a）。
// 所以矩形/线段会把目标像素的 4 个通道一起覆盖，不做任何混合（含 alpha）。
void writePixel(Image& image, int x, int y, const uint8_t ink[4]) {
    if (x < 0 || x >= image.width || y < 0 || y >= image.height) return;
    uint8_t* out = image.at(x, y);
    for (int c = 0; c < 4; c++) out[c] = ink[c];
}

// Draw.c point32
void point32(Image& image, int x, int y, const uint8_t ink[4]) {
    writePixel(image, x, y, ink);
}

// Draw.c hline32
void hline32(Image& image, int x0, int y0, int x1, const uint8_t ink[4]) {
    if (y0 < 0 || y0 >= image.height) return;
    if (x0 < 0) x0 = 0;
    else if (x0 >= image.width) return;
    if (x1 < 0) return;
    else if (x1 >= image.width) x1 = image.width - 1;
    for (int x = x0; x <= x1; x++) writePixel(image, x, y0, ink);
}

// Draw.c line32（Bresenham；不含末点，末点由 _draw_lines 补画）
void line32(Image& image, int x0, int y0, int x1, int y1, const uint8_t ink[4]) {
    int i, n, e;
    int dx, dy, xs, ys;
    dx = x1 - x0;
    if (dx < 0) { dx = -dx; xs = -1; } else { xs = 1; }
    dy = y1 - y0;
    if (dy < 0) { dy = -dy; ys = -1; } else { ys = 1; }
    n = (dx > dy) ? dx : dy;

    if (dx == 0) {
        for (i = 0; i < dy; i++) {
            point32(image, x0, y0, ink);
            y0 += ys;
        }
    } else if (dy == 0) {
        for (i = 0; i < dx; i++) {
            point32(image, x0, y0, ink);
            x0 += xs;
        }
    } else if (dx > dy) {
        n = dx;
        dy += dy;
        e = dy - dx;
        dx += dx;
        for (i = 0; i < n; i++) {
            point32(image, x0, y0, ink);
            if (e >= 0) {
                y0 += ys;
                e -= dx;
            }
            e += dy;
            x0 += xs;
        }
    } else {
        n = dy;
        dx += dx;
        e = dx - dy;
        dy += dy;
        for (i = 0; i < n; i++) {
            point32(image, x0, y0, ink);
            if (e >= 0) {
                x0 += xs;
                e -= dy;
            }
            e += dx;
            y0 += ys;
        }
    }
}

// Draw.c 的 ROUND_UP / ROUND_DOWN（远离/朝向零取整到最近整数）
int roundUpInt(double f) {
    return static_cast<int>(f >= 0.0 ? std::floor(f + 0.5) : -std::floor(std::fabs(f) + 0.5));
}
int roundDownInt(double f) {
    return static_cast<int>(f >= 0.0 ? std::ceil(f - 0.5) : -std::ceil(std::fabs(f) - 0.5));
}

// Draw.c 的 Edge
struct WideEdge {
    int x0 = 0;
    int y0 = 0;
    int xmin = 0;
    int ymin = 0;
    int xmax = 0;
    int ymax = 0;
    float dx = 0.0f;
};

// Draw.c add_edge
void addEdge(WideEdge& e, int x0, int y0, int x1, int y1) {
    e.xmin = std::min(x0, x1);
    e.xmax = std::max(x0, x1);
    e.ymin = std::min(y0, y1);
    e.ymax = std::max(y0, y1);
    if (y0 == y1) {
        e.dx = 0.0f;
    } else {
        e.dx = static_cast<float>(x1 - x0) / static_cast<float>(y1 - y0);
    }
    e.x0 = x0;
    e.y0 = y0;
}

} // namespace

bool drawFilledRect(Image& image, double x0d, double y0d, double x1d, double y1d,
                    const uint8_t ink[4], std::string& err) {
    // _draw_rectangle 在 (int) 截断之前就检查了顺序，不是就抛 ValueError
    if (x1d < x0d || y1d < y0d) {
        err = "矩形坐标顺序非法（Pillow 要求 x1 >= x0 且 y1 >= y0）";
        return false;
    }
    const int x0 = static_cast<int>(x0d);
    const int y0 = static_cast<int>(y0d);
    const int x1 = static_cast<int>(x1d);
    const int y1 = static_cast<int>(y1d);
    int top = y0;
    int bottom = y1;
    if (top > bottom) std::swap(top, bottom);
    if (top < 0) top = 0;
    else if (top >= image.height) return true;
    if (bottom < 0) return true;
    else if (bottom > image.height) bottom = image.height;
    // ImagingDrawRectangle(fill=1)：y 在闭区间 [top,bottom]，行内 x 在闭区间 [x0,x1]
    for (int y = top; y <= bottom; y++) hline32(image, x0, y, x1, ink);
    return true;
}

namespace {

// Draw.c polygon_generic 的 hline == hline32（hasAlpha == 0）分支。
// 见头文件对"只支持水平方向"的说明。
bool fillWidePolygon(Image& image, const WideEdge* e, int n, const uint8_t ink[4],
                     std::string& err) {
    const WideEdge* edgeTable[4];
    int edgeCount = 0;
    int ymin = image.height - 1;
    int ymax = 0;
    for (int i = 0; i < n; i++) {
        if (ymin > e[i].ymin) ymin = e[i].ymin;
        if (ymax < e[i].ymax) ymax = e[i].ymax;
        if (e[i].ymin == e[i].ymax) {
            // hasAlpha != 1：水平边在边表初始化时立即画掉，不进扫描线
            hline32(image, e[i].xmin, e[i].ymin, e[i].xmax, ink);
            continue;
        }
        if (edgeCount >= 4) {
            err = "宽线多边形边数超出支持范围";
            return false;
        }
        edgeTable[edgeCount++] = &e[i];
    }
    if (ymin < 0) ymin = 0;
    if (ymax > image.height) ymax = image.height;

    for (; ymin <= ymax; ymin++) {
        float xx[8];
        int j = 0;
        for (int i = 0; i < edgeCount; i++) {
            const WideEdge* current = edgeTable[i];
            if (ymin >= current->ymin && ymin <= current->ymax) {
                xx[j++] = static_cast<float>(ymin - current->y0) * current->dx
                        + static_cast<float>(current->x0);
                if (ymin == current->ymax && ymin < ymax) {
                    xx[j] = xx[j - 1];
                    j++;
                } else if ((ymin == current->ymin || ymin == current->ymax)
                           && current->dx != 0) {
                    // Draw.c 的"角点连接"分支只在 dx != 0 时进入（非水平宽线）
                    err = "宽线只支持水平方向";
                    return false;
                }
            }
        }
        if (j > 2) {
            // qsort 对并列元素的顺序不可移植，j > 2 时无法保证逐位一致
            err = "宽线扫描线交点数超出支持范围";
            return false;
        }
        std::sort(xx, xx + j);
        for (int i = 1; i < j; i += 2) {
            hline32(image, roundUpInt(xx[i - 1]), ymin, roundDownInt(xx[i]), ink);
        }
    }
    return true;
}

} // namespace

bool drawLine(Image& image, double x0d, double y0d, double x1d, double y1d,
              const uint8_t ink[4], int width, std::string& err) {
    const int x0 = static_cast<int>(x0d);
    const int y0 = static_cast<int>(y0d);
    const int x1 = static_cast<int>(x1d);
    const int y1 = static_cast<int>(y1d);

    if (width <= 1) {
        // _draw_lines 的 thin 路径：画线段，再补画末点
        line32(image, x0, y0, x1, y1, ink);
        point32(image, x1, y1, ink);
        return true;
    }
    if (y0 != y1) {
        err = "宽线只支持水平方向";
        return false;
    }

    const int dx = x1 - x0;
    const int dy = y1 - y0;
    if (dx == 0 && dy == 0) {
        point32(image, x0, y0, ink);
        return true;
    }
    const double bigHypotenuse = std::hypot(static_cast<double>(dx), static_cast<double>(dy));
    const double smallHypotenuse = (width - 1) / 2.0;
    const double ratioMax = static_cast<double>(roundUpInt(smallHypotenuse)) / bigHypotenuse;
    const double ratioMin = static_cast<double>(roundDownInt(smallHypotenuse)) / bigHypotenuse;
    const int dxmin = roundDownInt(ratioMin * dy);
    const int dxmax = roundDownInt(ratioMax * dy);
    const int dymin = roundDownInt(ratioMin * dx);
    const int dymax = roundDownInt(ratioMax * dx);

    const int vertices[4][2] = {
        {x0 - dxmin, y0 + dymax},
        {x1 - dxmin, y1 + dymax},
        {x1 + dxmax, y1 - dymin},
        {x0 + dxmax, y0 - dymin},
    };
    WideEdge edges[4];
    for (int i = 0; i < 4; i++) {
        addEdge(edges[i], vertices[i][0], vertices[i][1], vertices[(i + 1) % 4][0],
                vertices[(i + 1) % 4][1]);
    }
    return fillWidePolygon(image, edges, 4, ink, err);
}

} // namespace pr