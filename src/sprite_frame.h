#pragma once
// sprite_frame.h — 图集帧的裁切与精灵渲染（对应 atlas_reader.py + renderer._apply_tint）
#include "asset_index.h"
#include "raster_image.h"

#include <cstdint>
#include <tuple>

namespace pr {

// 精灵设置：对应 renderer 里从 cc.Sprite 组件数据读出的字段
// （_preview* 由渲染层注入，与参考实现一致）
struct SpriteSettings {
    int type = 0;                  // _type：0 SIMPLE / 1 SLICED / 2 TILED / 3 FILLED
    bool trimmedMode = true;       // _isTrimmedMode
    double previewScaleX = 1.0;    // 渲染层注入的世界缩放 × 视口缩放
    double previewScaleY = 1.0;
    bool previewNativeTexture = false;
    int fillType = 0;              // 0 横向 / 1 纵向 / 2 径向
    double fillStart = 0.0;
    double fillRange = 1.0;
    double fillCenterX = 0.5;
    double fillCenterY = 0.5;
    // 精灵缩放采样口径：<0 = pillow（复刻 PIL.Image.resize，默认）；
    // 0..3 = 引擎口径 GPU 双线性变体（见 raster_image.resizeBilinearEngine）。
    int samplerModel = -1;
    // true = 只做帧准备（裁切/未裁剪还原），不缩放到目标尺寸，供融合管线自行采样。
    bool noResize = false;
};

class AtlasCache {
public:
    explicit AtlasCache(const AssetIndex& index) : index_(index) {}

    // atlas_reader.get_sprite_image：解析纹理路径、解码（带缓存）、按帧裁切并处理旋转
    bool getSpriteImage(const SpriteMeta& info, Image& out);
    // Borrow the decoded source texture for GPU atlas sampling. Valid for the
    // lifetime of this cache; callers must not mutate the returned pixels.
    const Image* getTextureImage(const std::string& texturePath);

    // 预解码一批纹理（并行）。解码结果与按需解码完全一致，只是把「逐张串行解码」
    // 提前并摊到多核上；解码失败的条目不入缓存，仍会在绘制时按原逻辑重试并计缺失。
    void prefetch(const std::vector<std::string>& texturePaths);

    // 已渲染精灵表面缓存：键覆盖 renderSpriteFrame 的全部入参（帧身份 + 目标尺寸 + 全部设置），
    // 因此命中结果是逐字节相同的重算结果，不影响像素口径；命中省掉缩放/九宫格/平铺/填充。
    bool surfaceLookup(const SpriteMeta& info, int targetWidth, int targetHeight,
                       const SpriteSettings& settings, Image& out);
    void surfaceStore(const SpriteMeta& info, int targetWidth, int targetHeight,
                      const SpriteSettings& settings, const Image& image);
    // 缓存占用字节数（调试/测试用）
    void releaseDecoded();
    void recordTextureUse(const std::string& path) { usedTextures_.insert(path); }
    const std::set<std::string>& usedTextures() const { return usedTextures_; }
    bool invalidateTextures(const std::function<bool(const std::string&)>& changed);
    size_t surfaceBytes() const { return surfaceBytes_; }
    size_t cacheBytes() const {
        size_t bytes = surfaceBytes_;
        for (const auto& entry : textures_) bytes += entry.second.pixels.capacity();
        return bytes;
    }

private:
    const AssetIndex& index_;
    std::set<std::string> usedTextures_;
    std::map<std::string, Image> textures_;   // 对应 atlas_reader._texture_cache

    // 键：帧身份（AssetIndex 存活期内稳定）+ 目标尺寸 + 全部 SpriteSettings 字段
    using SurfaceKey = std::tuple<const SpriteMeta*, int, int, int, bool, bool, bool, int, int,
                                  double, double, double, double, double, double>;
    struct SurfaceEntry {
        Image image;
        uint64_t lastUse = 0;
    };
    std::map<SurfaceKey, SurfaceEntry> surfaces_;
    size_t surfaceBytes_ = 0;
    uint64_t surfaceTick_ = 0;
    // 表面缓存上限：超过后按最近使用时间淘汰（大图表面单张可达数 MB）。
    static constexpr size_t kSurfaceBudgetBytes = 192ull * 1024ull * 1024ull;

    static SurfaceKey makeSurfaceKey(const SpriteMeta& info, int targetWidth, int targetHeight,
                                     const SpriteSettings& s);
};

// 精灵帧对应的纹理文件路径（resolveTexturePath 为空时退回 plist 同名 .png）。
// 按需解码与预取共用，避免两处口径漂移。
std::string spriteTexturePath(const AssetIndex& index, const SpriteMeta& info);

// atlas_reader.render_sprite_frame；失败（纹理缺失等）返回 false
bool renderSpriteFrame(AtlasCache& cache, const SpriteMeta& info, int targetWidth,
                       int targetHeight, const SpriteSettings& settings, Image& out);

// 输出并清零取帧管线各段的累计耗时（PREFAB_PROFILE=1 时才有内容）
void reportSpriteFrameProfile();

// atlas_reader._apply_fill_mask（横向 / 纵向矩形；径向按角度扫描）
Image applyFillMask(const Image& base, int fillType, double fillStart, double fillRange,
                    double centerX, double centerY);

// atlas_reader.render_nine_slice
Image renderNineSlice(const Image& src, int targetWidth, int targetHeight, int borderTop,
                      int borderBottom, int borderLeft, int borderRight, int model = -1);

// 下列两个是 Pillow 原语的等价实现，作为独立原语导出以便对拍：
// PIL Image.crop（窗口可越界，越界部分按 0 填充）
Image cropPil(const Image& src, int left, int top, int right, int bottom);
// PIL Image.Transpose.ROTATE_90（逆时针 90°）
Image rotate90(const Image& src);

} // namespace pr
