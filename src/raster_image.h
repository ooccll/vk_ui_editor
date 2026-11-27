#pragma once
// raster_image.h — RGBA 软件帧缓冲与合成原语（对应 raster_ops.py）
//
// 只做显式整数/浮点算术的像素操作：不依赖任何图形运行时，也不依赖 JSON/CLI 层。
// 参考实现里这些函数的算术是完全确定的（手写双线性采样 + 显式取整 + 显式 blend
// 因子），因此可逐字节复刻。
#include <cstdint>
#include <string>
#include <vector>

namespace pr {

// RGBA8888，非预乘，行主序
struct Image {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels;   // width*height*4

    Image() = default;
    Image(int w, int h, uint8_t r = 0, uint8_t g = 0, uint8_t b = 0, uint8_t a = 0);

    bool empty() const { return width <= 0 || height <= 0; }
    uint8_t* at(int x, int y) { return pixels.data() + (static_cast<size_t>(y) * width + x) * 4; }
    const uint8_t* at(int x, int y) const {
        return pixels.data() + (static_cast<size_t>(y) * width + x) * 4;
    }
};

// 8 位单通道掩码（Pillow 的 "L" 图，用于 clip 与 node_mask）
struct Mask {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels;   // width*height

    Mask() = default;
    Mask(int w, int h, uint8_t value);

    bool empty() const { return width <= 0 || height <= 0; }
    uint8_t at(int x, int y) const {
        return pixels[static_cast<size_t>(y) * width + x];
    }
    uint8_t& at(int x, int y) {
        return pixels[static_cast<size_t>(y) * width + x];
    }
};

// 输出像素坐标的矩形裁剪区，[x0,x1) × [y0,y1)，x1/y1 为开区间。
// active=false 表示不做裁剪（等价于整幅），此时各落像素原语的行为与未引入本类型前完全一致。
struct ClipRect {
    bool active = false;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

// 解码 PNG（stb_image），统一转 RGBA8888；失败返回 false
bool decodePng(const std::string& path, Image& out, std::string& err);

// Validate the PNG IHDR and read dimensions without decoding/allocating pixels.
// This is metadata inspection, not validation of the compressed pixel stream.
bool pngDimensions(const std::string& path, int& width, int& height, std::string& err);

// 从内存解码 PNG/JPEG/TGA 等 stb 支持的图像格式，供剪贴板和网络附件使用。
bool decodeImageBytes(const std::string& bytes, Image& out, std::string& err);

// 按魔数自动识别 PNG/TGA/JPEG（内置 stb）及 DDS，统一转 RGBA8888。
// 特效贴图（SFX/pss 引用的材质纹理）多为 .tga，走这条。
bool decodeImage(const std::string& path, Image& out, std::string& err);

// 编码 PNG（stb_image_write，RGBA 8bpp）；编码到内存再自己按宽字符路径落盘，
// 避免 stb 内部 fopen 对非 ASCII 路径失效
bool encodePngRgba(const Image& image, std::string& out, std::string& err);
bool writePngRgba(const std::string& path, const Image& image, std::string& err);
void toStraightAlpha(Image& image);

// PIL Image.convert("L")（Pillow L24 宏）；结果装入 8 位单通道掩码
Mask toGrayL(const Image& src);

// PIL Image.resize 的 "L" 单通道口径；filter: 0=BILINEAR、1=LANCZOS
Mask resizeL(const Mask& src, int outWidth, int outHeight, int filter);

// PIL Image.crop：输出尺寸恒为 (right-left, bottom-top)，窗口越界部分按 0 填充
Image cropImage(const Image& src, int left, int top, int right, int bottom);

// 视口（对应 renderer._build_viewport 产出的 dict）
struct Viewport {
    double scale = 1.0;
    double offsetX = 0.0;
    double offsetY = 0.0;
    int imgW = 0;
    int imgH = 0;
};

// raster_ops.transform_surface 的节点参数
struct TransformNode {
    bool hasLinear = false;
    double linA = 1.0, linB = 0.0, linC = 0.0, linD = 1.0;
    double worldScaleX = 1.0;
    double worldScaleY = 1.0;
    double worldRotationZ = 0.0;
    double width = 0.0;
    double height = 0.0;
    double anchorX = 0.5;
    double anchorY = 0.5;
    double worldAnchorX = 0.0;
    double worldAnchorY = 0.0;
};

// raster_ops.transform_surface：把局部纹理按节点变换采样到像素中心。
// 返回 false 表示变换退化或落在视口外（对应 Python 返回 None）。
bool transformSurface(const Image& image, const TransformNode& node, const Viewport& viewport,
                      double left, double top, bool hasLocalSize, double localSizeW,
                      double localSizeH, bool halfGridSprite, Image& out, int& outX, int& outY);

// raster_ops.composite：RenderTexture 的 RGB 混合 + 独立 source-over alpha
// rect 非空且 active 时，只写入该矩形内的像素（矩形外保持原值）。
void composite(Image& base, const Image& source, int x, int y, int srcFactor = 770,
               int dstFactor = 771, const Mask* clip = nullptr, const ClipRect* rect = nullptr);

struct BackgroundBlurLevel;
// DX Sprite 背景模糊。source 为已经落位、尚未着色的纹理，target 表示 base 在完整画布中的区域。
void compositeSpriteBackgroundBlur(Image& base, const Image& source, int x, int y,
                                   int r, int g, int b, double opacity, const Mask* clip,
                                   const BackgroundBlurLevel& target);

// 对应 PIL.Image.resize(size, Resampling.BILINEAR)：逐通道独立缩放
// （raster_ops.resize_texture 先 split 再逐 band resize 再 merge），
// 复刻 libImaging/Resample.c 的 BILINEAR 8bpc 两遍实现（22 位定点系数）
Image resizeBilinear(const Image& src, int outWidth, int outHeight);

// 对应 RGBA 图直接调 PIL.Image.resize(size, BILINEAR)：Image.py 对 RGBA/LA + 非 NEAREST
// 会先 convert("RGBa")（预乘）、缩放、再 convert("RGBA")（还原整数除法 + CLIP8）。
// 与 resize_texture 的逐通道语义**不同**（alpha 为 0 处 RGB 会被清零）；
// 参考实现里只有 renderer._render_bmfont_text 的字形缩放走这条路。
Image resizeBilinearRgba(const Image& src, int outWidth, int outHeight);

// 引擎口径的融合精灵绘制：把「双线性采样 + tint + alpha 混合」放进同一次浮点运算，
// 只在写入帧缓冲时量化一次（对应引擎着色器的行为），避免「缩放/着色/合成」各自
// 量化到 8 位带来的累计误差。仅用于轴对齐、无旋转、无裁剪、src/dst 混合为 770/771
// 的简单精灵慢路径（无缩放翻转）。
// frame 为准备好的帧像素；left/top/width/height 为屏幕空间的**非整数四边形**。
// 目标像素中心映射回纹理后双线性采样（clamp-to-edge），因此不引入整数尺寸/落位的量化。
void drawSpriteFused(Image& base, const Image& frame, double left, double top, double width,
                     double height, int r, int g, int b, double opacity,
                     const ClipRect* rect = nullptr);

// 同上，但只取帧内的一个**源矩形**（九宫格的单个 patch）。uv 映射到 [srcX, srcX+srcW]，
// 采样时按整张帧做 clamp-to-edge（与 GPU 采样整张贴图一致，不裁到子矩形）。
void drawSpriteFusedRect(Image& base, const Image& frame, double srcX, double srcY, double srcW,
                         double srcH, double dstX, double dstY, double dstW, double dstH,
                         int r, int g, int b, double opacity, const ClipRect* rect = nullptr);

// 引擎口径：GPU 双线性采样（clamp-to-edge、非预乘、逐通道 4 texel 加权）。
// 目标像素中心 (i+0.5, j+0.5) 映射回源纹理，取周围 4 个 texel 加权；缩小不做
// filtered/area resize（这与 PIL.Image.resize 的口径不同，后者在缩小时用三角滤波加宽支撑）。
// 用于对齐引擎输出（验收基准 M:\png）。
// model: 0 直通+round / 1 预乘 alpha / 2 mip 近似 / 3 直通+截断
Image resizeBilinearEngine(const Image& src, int outWidth, int outHeight, int model = 0);

// 对应 PIL.ImageFilter.GaussianBlur（libImaging/BoxBlur.c）：
// _gaussian_blur_radius 求分数半径 → ImagingBoxBlur 以 3 遍盒式模糊近似。
// 用于 cc.LabelShadow 的 alpha 通道模糊（blur / 2）。
Mask gaussianBlurL(const Mask& src, float radius);

// raster_ops.intersect_masks：ImageChops.darker，即逐像素取 min
Mask intersectMasks(const Mask& parent, const Mask& child);

// raster_ops.node_mask 的节点几何参数
struct MaskNode {
    bool hasLinear = false;
    double linA = 1.0, linB = 0.0, linC = 0.0, linD = 1.0;
    int ellipseSegments = 0; // 0 keeps the legacy analytic ellipse.
    double worldScaleX = 1.0;
    double worldScaleY = 1.0;
    double worldRotationZ = 0.0;
    double width = 0.0;
    double height = 0.0;
    double anchorX = 0.5;
    double anchorY = 0.5;
    double worldAnchorX = 0.0;
    double worldAnchorY = 0.0;
    double absLeft = 0.0;
    double absBottom = 0.0;
    double absWidth = 0.0;
    double absHeight = 0.0;
};

// raster_ops.node_mask：矩形(0)/椭圆(1)/图片 alpha(2) 遮罩，可反相。
// spriteTexture 为 kind==2 时的帧图像（已按 round(|sx|)×round(|sy|) 渲染），可为空。
Mask nodeMask(const MaskNode& node, const Viewport& viewport, int kind, bool inverted,
              double alphaThreshold, const Image* spriteTexture);

// DX glass with a zero-threshold image mask uses the actual filtered texture alpha.
Mask backgroundBlurImageMask(const MaskNode& node, const Viewport& viewport,
                             bool inverted, const Image* spriteTexture);

// PIL Image.alpha_composite：imSrc 覆盖到 imDst 上（libImaging/AlphaComposite.c，
// 7 位精度整数实现，src.a==0 时整像素直拷）
Image alphaComposite(const Image& dst, const Image& src);

// renderer._alpha_composite_clipped(base, overlay, x, y)：把 overlay 画到 base 的 (x, y)。
// 参考实现先把 overlay 裁到画布内的那一块、再在 (left, top) 做 alpha_composite，
// 所以**负偏移**是裁掉越界部分（不是把背景补零）；x/y 完全在画布外时不动。
void alphaCompositeClipped(Image& base, const Image& overlay, int x, int y);

// PIL Image.point(lambda a: round(a * numerator / denominator))（对 0..255 建 LUT，
// round 为平局取偶）
Mask maskPointRound(const Mask& src, int numerator, int denominator);

// PIL Image.point(lambda a: round(a * numerator / denominator))：numerator 允许浮点
// （label 的 opacity 用）。求值须按 Python 的 (a * numerator) / denominator 顺序。
Mask maskPointRoundScaled(const Mask& src, double numerator, double denominator);

// PIL Image.putalpha：替换 alpha 通道（尺寸不符时按参考实现的裁剪行为处理）
Image putAlpha(const Image& src, const Mask& alpha);

// PIL Image.transform(size, Image.Transform.AFFINE, a, BILINEAR)：
// 复刻 libImaging/Geometry.c 的 ImagingGenericTransform + affine_transform +
// bilinear_filter8 / bilinear_filter32RGB（坐标按 (x+0.5, y+0.5) 映射，越界返回 0 并由
// fill 写零；采样为双线性且**截断取整**而非四舍五入）。a = (a0,a1,a2,a3,a4,a5)。
Image transformAffineBilinear(const Image& src, int outWidth, int outHeight, const double a[6]);
Mask transformAffineBilinearL(const Mask& src, int outWidth, int outHeight, const double a[6]);

// PIL Image.getchannel(c)：取单通道为掩码（"L"）
Mask channelOf(const Image& src, int channel);

// PIL Image.transpose(FLIP_LEFT_RIGHT) / FLIP_TOP_BOTTOM
Image flipLeftRight(const Image& src);
Image flipTopBottom(const Image& src);

// 对应 PIL.Image.rotate(angle, BILINEAR, expand=True, center=(cx, cy))（"L" 单通道口径）：
// Image.py 先把角度取模、算逆向仿射矩阵（cos/sin 各自 round(x, 15)）再交给
// transform(AFFINE, BILINEAR)，所以直接复刻矩阵后走 transformAffineBilinearL。
Mask rotateMask(const Mask& src, double angleDeg, double centerX, double centerY);

// raster_ops.rotate_texture：逐通道 rotate 再 merge（避免 Pillow 对带 alpha 图的预乘）
Image rotateTexture(const Image& src, double angleDeg, double centerX, double centerY);

// renderer._apply_tint：float32 数组就地乘（乘数先由 float64 降为 float32）+
// clip 后 astype 截断；纯白且 opacity >= 254 时直接返回原图（该捷径是 _apply_tint 独有）
Image applyTint(const Image& src, int r, int g, int b, double opacity);

// 不带"纯白 + opacity>=254 直接返回"捷径的版本：renderer._render_bmfont_text 的字形
// 着色无条件走 float32 乘法，不能套用 _apply_tint 的捷径（会差 1）
Image tintFloat32(const Image& src, int r, int g, int b, double opacity);

// 与 tintFloat32 同算术的原地版本：源与目标同一块缓冲。只在调用方确认该 Image 独占
// （本次新建、无人共享）时使用，可省掉一次整图拷贝。
void applyTintInPlace(Image& image, int r, int g, int b, double opacity);

// PIL Image.merge("RGBA", [band.transform(size, AFFINE, a, BILINEAR) for band in
// src.split()])：逐通道仿射（"L" 走 bilinear_filter8）再合并。
// 参考实现一律逐通道变换——对带 alpha 的整图直接 transform 会先转预乘再还原。
Image shearChannels(const Image& src, int outWidth, int outHeight, const double a[6]);

} // namespace pr
