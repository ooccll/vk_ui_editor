#pragma once
// sfx_render.h — SFX 预览的资源解析与缓存（pss + 贴图）
//
// 路径口径：.prefab 的 cc.SFX.pssPath 与 .pss 内部的贴图/材质名都是相对**客户端根**
// 的 "data\\source\\..." 路径（GBK 已在上游转 UTF-8），数据根即包含 data 目录的那一层
// （例：G:\\HD\\sword3-products\\client）。
#include "pss_file.h"
#include "raster_image.h"

#include <memory>
#include <string>
#include <vector>

namespace pr {

struct SfxMaterialLayer {
    Image image;
    bool mask = false;
    double speedU = 0.0, speedV = 0.0;
    double rotationDeg = 0.0;
    double offsetU = 0.0, offsetV = 0.0;
    double alphaBoost = 0.0;
};

// 一个材质槽：贴图 + 混合模式（发射器按 materialIndex 取用）
struct SfxMaterialSlot {
    Image texture;                 // 已解码贴图（可能为空）
    bool textureOk = false;
    std::string texturePath;
    int srcFactor = 770;
    int dstFactor = 771;
    // 材质 UV 动画（来自材质定义 .JsonDef 的颜色层参数；默认无动画）
    bool hasUv = false;
    double uvSpeedU = 0.0, uvSpeedV = 0.0;   // 归一化 UV / 秒
    double uvRotDeg = 0.0;                   // 静态 UV 旋转角（度）
    double uvOffU = 0.0, uvOffV = 0.0;       // 静态偏移
    // 材质着色（来自材质定义；标准 UI 材质默认中性：sat=0 / 亮度=1 / 灰度=0 / 白 BaseColor）
    double saturation = 0.0;
    double brightness = 1.0;
    double grayScale = 0.0;
    double baseColorR = 1.0, baseColorG = 1.0, baseColorB = 1.0;
    std::vector<SfxMaterialLayer> layers;
    bool hasLayerAnimation = false;
};

struct SfxAssets {
    PssFile pss;
    Image texture;                 // material[0] 的贴图（兼容/汇总用）
    std::string pssPath;           // 实际命中的 .pss 绝对路径
    std::string texturePath;       // 实际命中的贴图绝对路径
    // 材质混合（来自材质定义 .JsonDef 的 RenderState.BlendMode，缺省标准 alpha）
    int srcFactor = 770;           // material[0] 的混合（兼容用）
    int dstFactor = 771;
    std::vector<SfxMaterialSlot> materialSlots;   // 按 .pss 内的材质顺序
    bool pssOk = false;
    bool textureOk = false;
    std::vector<std::string> warnings;
};

// 解析并以进程内缓存加载（同名 pss 只读盘一次）。
// 返回 false 且 err 非空 = 致命（pss 打开/解析失败）；out 在非致命情况下也可携带告警。
bool loadSfxAssets(const std::string& dataRoot, const std::string& pssRelPath,
                   std::shared_ptr<const SfxAssets>& out, std::string& err);

// 从 .prefab 路径推导特效数据根（含 data 目录的客户端根）。
// 复用 asset_index 的项目路径推导（clientMui 的上一级即 <产品根>/client），
// 失败时沿 prefab 所在目录逐级向上查找 client/data/source/other。找不到返回空串。
std::string detectSfxRootFromPrefab(const std::string& prefabPath);

// 特效近似时长（秒）：各发射器 delay + 发射时长 + 最长粒子寿命 的最大值，夹到 [0.1, 30]。
// 供 GUI「播放一次」的时间轴上限使用。
double sfxDurationSeconds(const PssFile& pss);

// 清空缓存（数据根变更或调试用）
void clearSfxCache();

// 按材质各层的 UV 动画重新合成一张当前帧纹理；无动画时返回空图，调用方继续使用缓存纹理。
Image composeSfxMaterialFrame(const SfxMaterialSlot& slot, double timeSeconds);

} // namespace pr
