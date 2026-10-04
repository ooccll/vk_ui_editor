#pragma once
// particle_sim.h — 把 .pss 的发射器/模块做**近似** CPU 模拟，产出待绘制的粒子四边形。
//
// 这是近似预览：曲线插值、随机数、方向/重力/力场等与引擎并不逐像素一致；
// 引擎中依赖网格/骨骼/轨道/光束/拖尾等模块的发射器无法在此还原。
#include "pss_file.h"

#include <cstdint>
#include <vector>

namespace pr {

// PARSYS_CLASS_TYPE 中本模拟器会解释的模块
enum PssModuleType : uint32_t {
    kPssModShapePoint = 0,
    kPssModShapeRectangle = 1,
    kPssModShapeCirque = 2,
    kPssModShapeSphere = 3,
    kPssModShapeCylinder = 4,
    kPssModShapePolygon = 37,
    kPssModShapeCustom = 39,
    kPssModTranslation = 5,
    kPssModRotation = 6,
    kPssModScale = 7,
    kPssModSpawnRate = 8,
    kPssModSpawnAmount = 9,
    kPssModSpawnBurst = 10,
    kPssModLifetime = 13,
    kPssModColor = 14,
    kPssModColorLifetime = 15,
    kPssModSize = 16,
    kPssModSizeLifetime = 17,
    kPssModSizeScaleLifetime = 18,
    kPssModVelocity = 19,
    kPssModVelocityLifetime = 20,
    kPssModVelocityAndDirectionLifetime = 36,
    kPssModRotationZ = 21,
    kPssModRotationLifetime = 22,
    kPssModLauncherRotationMultiply = 34,   // 与 6 等效（同为设置发射器旋转）
    kPssModSubUV = 26,
    kPssModSubUVLifetime = 27,
    kPssModUVAni = 28,
    kPssModPickLauncherPos = 29,
    kPssModParticleTrack = 30,
    kPssModLauncherTrack = 31,
    kPssModVirtualBaffle = 38,
    kPssModArcVirtualBaffle = 45,
    kPssModPickLauncherPosNew = 46,
    kPssModSaturate = 47,
    // 受力类（Update 模块，需要按帧积分）
    kPssModForceField = 23,
    kPssModForceAggregate = 24,
    kPssModForceWhirlwind = 25,
    kPssModForceDrag = 32,
    kPssModForceDragJx3 = 35,
    kPssModForceFieldNew = 43,
};

struct SfxSimParams {
    // 采样时刻（秒）。单次播放时从 0 起算。
    float timeSeconds = 0.0f;
    // pss 单位 → 像素的比例（通常取节点世界缩放 × 视口缩放）。
    float pixelPerUnit = 1.0f;
    // 宿主节点的世界旋转（度）。引擎里特效整体随节点旋转，粒子面片与出生位置一起转。
    float nodeRotationDeg = 0.0f;
    float zOffset = 0.0f;
    bool perspective = false;
    uint32_t seed = 20240501u;
};

// pss 局部空间的粒子（y 轴向上，与引擎一致；映射到屏幕时再翻转）
struct SfxParticle {
    float x = 0.0f;
    float y = 0.0f;
    float size = 0.0f;        // 四边形宽（pss 单位）
    float sizeH = 0.0f;       // 四边形高（pss 单位）
    float rotationDeg = 0.0f;
    float widthScale = 1.0f;
    float heightScale = 1.0f;
    float rgba[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    // 纹理 UV 矩形（**引擎 UV 空间**：原点左下。默认整张 (0,0)-(1,1)）。
    // 由 SUBUV(26) / SUBUV_LIFETIME(27) 的格子与 UVANI(28) 的偏移合成。
    float uvU0 = 0.0f, uvV0 = 0.0f, uvU1 = 1.0f, uvV1 = 1.0f;
    int materialIndex = 0;    // 发射器的 materialIndex（选择材质/贴图/混合）
    uint8_t particleType = 0;
    uint8_t sortMode = 0;
    int emitterOrder = 0;
    float age = 0.0f;
    float depth = 0.0f;
    float velocityX = 0.0f, velocityY = 0.0f, velocityZ = 0.0f;
    int meshShape = -1;
};

struct SfxSimResult {
    std::vector<SfxParticle> particles;
    // 引擎能画、本模拟器无法近似还原的模块类型（去重）
    std::vector<uint32_t> unsupportedModules;
};

// 按时刻 t 直接求值（无历史状态）：对每个发射器枚举其粒子并做解析式位置/颜色/尺寸求值。
void simulatePss(const PssFile& pss, const SfxSimParams& params, SfxSimResult& out);

} // namespace pr
