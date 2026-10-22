#pragma once
// text_raster.h — 文本栅格后端接口（字形/描边 → 灰度掩码）
//
// 把「字形光栅化」从不依赖具体库的组装层里抽出来，便于替换后端口径：
//   * "freetype"：与 Pillow 12.2.0 同口径的现有实现（GlyphEngine，默认）
//   * "native"  ：候选游戏文字路径（FreeType/GDI；GUI 默认）
//   * "skia/cocos"：显式外部 Skia 对照后端，不内嵌运行库
// 组装层（drawText/blendMask/label_paint/rich_paint）只依赖本接口，与后端无关。
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pr {

// 文本掩码（对应 Pillow getmask2 返回的 "L" 掩码与 offset）
struct TextMask {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels;   // width*height
    int offsetX = 0;
    int offsetY = 0;

    bool empty() const { return width <= 0 || height <= 0 || pixels.empty(); }
};

// 一次字形掩码请求。参数口径与 Pillow
// `font.getmask2(text, "L", anchor=..., stroke_width=..., stroke_filled=..., start=(sx, sy))`
// 对齐；后端实现负责把该口径映射到自身库。
class ITextRaster {
public:
    virtual ~ITextRaster() = default;
    // Engine-compatible canvases must retain their fractional placement and
    // straight pixels until the GPU applies the node transform and blend.
    virtual bool usesEngineCanvas() const { return false; }
    virtual bool usesNativeFontProfile() const { return false; }

    // text 为 UTF-8；anchor 为 Pillow 两字符锚点（"la"/"ls"/"lt" 等）。
    virtual bool renderMask(const std::string& fontPath, int faceIndex, double size,
                            const std::string& text, const std::string& anchor, double strokeWidth,
                            bool strokeFilled, double startX, double startY, TextMask& out,
                            std::string& err) = 0;
    // Preserve font provenance: a system font and an explicitly selected TTF
    // can resolve to the same file but use different native rendering paths.
    virtual bool renderSystemMask(const std::string& family, const std::string& fontPath,
                            int faceIndex, double size, const std::string& text,
                            const std::string& anchor, double strokeWidth, bool strokeFilled,
                            double startX, double startY, TextMask& out, std::string& err) {
        (void)family;
        return renderMask(fontPath,faceIndex,size,text,anchor,strokeWidth,strokeFilled,startX,startY,out,err);
    }
};

// 按名字创建后端；未知名字返回 nullptr 并写 err。
std::unique_ptr<ITextRaster> createTextRaster(const std::string& backend, std::string& err);

// 默认后端名。
const char* defaultTextRasterBackend();

// 已注册的后端名（逗号分隔），用于错误提示。
std::string availableTextRasterBackends();
std::unique_ptr<ITextRaster> createNativeTextRaster();

} // namespace pr
