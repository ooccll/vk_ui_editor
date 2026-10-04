// particle_sim.cpp — .pss 发射器/模块的近似 CPU 模拟实现
#include "particle_sim.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>

namespace pr {

namespace {

constexpr float kPi = 3.14159265358979323846f;
// 安全上限：防止异常参数导致巨量粒子拖垮预览
constexpr int kMaxParticles = 4000;
constexpr float kMaxLife = 120.0f;
constexpr float kMaxRate = 2000.0f;

uint32_t hash32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// 确定性随机：同一 (seed, 发射器, 粒子序号, 通道) 恒定
float frand(uint32_t seed, int emitter, int index, int salt) {
    const uint32_t h = hash32(seed ^ (static_cast<uint32_t>(emitter) * 0x9E3779B9u)
                              ^ (static_cast<uint32_t>(index) * 0x85EBCA6Bu)
                              ^ (static_cast<uint32_t>(salt) * 0xC2B2AE35u));
    return static_cast<float>(h & 0xFFFFFFu) / 16777216.0f;
}

const PssKeyFrame* distOf(const PssModule* m, size_t idx) {
    if (m == nullptr || idx >= m->params.size()) return nullptr;
    const PssParam& p = m->params[idx];
    return p.type == kPssParamDistribution ? &p.dist : nullptr;
}

float scalarOf(const PssModule* m, size_t idx, float def) {
    if (m == nullptr || idx >= m->params.size()) return def;
    const PssParam& p = m->params[idx];
    if (p.type == kPssParamDistribution) return def;
    if (p.type == kPssParamFloat) return p.scalar;
    return static_cast<float>(p.intValue);
}

int intOf(const PssModule* m, size_t idx, int def) {
    if (m == nullptr || idx >= m->params.size()) return def;
    const PssParam& p = m->params[idx];
    if (p.type == kPssParamInt || p.type == kPssParamDword || p.type == kPssParamBool) {
        return p.intValue;
    }
    if (p.type == kPssParamFloat) return static_cast<int>(p.scalar);
    return def;
}

// 采样一个分布到 out[0..outN-1]；RANDOM_* 类按引擎口径合成，其余原样。
// 引擎 KG3D_RANDOM_*::GetRandomWithNum（KG3D_ParticleMath.cpp:300）为**对称**偏移：
//   value + offset * (2*rand - 1)  即 value ± offset（rand ∈ [0,1)）
void distSample(const PssKeyFrame* d, float frame, float rnd, float* out, int outN) {
    for (int c = 0; c < outN; c++) out[c] = 0.0f;
    if (d == nullptr) return;
    float v[8];
    d->sampleN(frame, v, 8);
    const float r = 2.0f * rnd - 1.0f;   // [-1, 1)
    switch (d->classId) {
        case 6:   // RANDOM_FLOAT: value, offset
        case 10:  // RANDOM_DWORD
        case 2:   // VECTOR2
            if (outN > 0) out[0] = (d->classId == 6 || d->classId == 10) ? v[0] + v[1] * r : v[0];
            if (outN > 1) out[1] = v[1];
            break;
        case 7:   // RANDOM_VECTOR2: value2, offset2
            if (outN > 0) out[0] = v[0] + v[2] * r;
            if (outN > 1) out[1] = v[1] + v[3] * r;
            break;
        case 8:   // RANDOM_VECTOR3: value3, offset3
            if (outN > 0) out[0] = v[0] + v[3] * r;
            if (outN > 1) out[1] = v[1] + v[4] * r;
            if (outN > 2) out[2] = v[2] + v[5] * r;
            break;
        case 9:   // RANDOM_COLOR: value4, offset4
            for (int c = 0; c < outN && c < 4; c++) out[c] = v[c] + v[4 + c] * r;
            break;
        default:
            for (int c = 0; c < outN; c++) out[c] = v[c];
            break;
    }
}

float distScalar(const PssKeyFrame* d, float frame, float rnd, float def) {
    if (d == nullptr) return def;
    float v[4];
    distSample(d, frame, rnd, v, 1);
    return v[0];
}

bool isUnsupportedModule(uint32_t type) {
    switch (type) {
        case kPssModShapePoint:
        case kPssModShapeRectangle:
        case kPssModShapeCirque:
        case kPssModShapeSphere:
        case kPssModShapeCylinder:
        case kPssModShapePolygon:
        case kPssModTranslation:
        case kPssModRotation:
        case kPssModScale:
        case kPssModSpawnRate:
        case kPssModSpawnAmount:
        case kPssModLifetime:
        case kPssModColor:
        case kPssModColorLifetime:
        case kPssModSize:
        case kPssModSizeLifetime:
        case kPssModSizeScaleLifetime:
        case kPssModVelocity:
        case kPssModVelocityLifetime:
        case kPssModVelocityAndDirectionLifetime:
        case kPssModForceField:
        case kPssModForceAggregate:
        case kPssModForceWhirlwind:
        case kPssModForceDrag:
        case kPssModForceDragJx3:
        case kPssModForceFieldNew:
        case kPssModRotationZ:
        case kPssModLauncherRotationMultiply:
        case kPssModRotationLifetime:
        case kPssModSubUV:
        case kPssModSubUVLifetime:
        case kPssModUVAni:
        case kPssModPickLauncherPos:
        case kPssModParticleTrack:
        case kPssModLauncherTrack:
        case kPssModVirtualBaffle:
        case kPssModPickLauncherPosNew:
        case kPssModSaturate:
            return false;
        default:
            return true;   // 力场/轨道/虚拟挡板/点光源/条件等，近似预览不还原
    }
}

void addUnsupported(SfxSimResult& out, uint32_t type) {
    if (std::find(out.unsupportedModules.begin(), out.unsupportedModules.end(), type)
        == out.unsupportedModules.end()) {
        out.unsupportedModules.push_back(type);
    }
}

} // namespace

// 引擎 PARSYS_LAUNCHER_TYPE：0=普通粒子，1=mesh 粒子，2=拖尾，3=光束，4=刀光，
// 5=模型引用，6=声音引用，7=贴花，8=点光源，9=wwise，10=动态面板，11=FleX。
// 其中 mesh/拖尾/光束/刀光 用「公告板贴图」近似（形态不还原，但至少能看见层）；
// 声音/点光源/贴花/模型引用/FleX/wwise/动态面板 不产生可绘制的 2D 粒子，跳过。
bool launcherDrawableAsBillboard(uint8_t type) {
    return type <= 4;
}
bool launcherSkippable(uint8_t type) {
    return type == 6 || type == 8 || type == 9 || type == 10 || type == 11;
}

void simulatePss(const PssFile& pss, const SfxSimParams& params, SfxSimResult& out) {
    const float t = std::max(0.0f, params.timeSeconds);
    std::map<uint32_t, int> emitterIdToIndex;
    for (size_t ei = 0; ei < pss.emitters.size(); ei++) {
        emitterIdToIndex[pss.emitters[ei].id] = static_cast<int>(ei);
    }
    for (size_t ei = 0; ei < pss.emitters.size(); ei++) {
        const PssEmitter& e = pss.emitters[ei];
        const int emitterIdx = static_cast<int>(ei);

        if (launcherSkippable(e.launcherType)) {
            addUnsupported(out, 0xFFFF0000u | e.launcherType);
            continue;
        }
        if (!launcherDrawableAsBillboard(e.launcherType)) {
            addUnsupported(out, 0xFFFF0000u | e.launcherType);
            continue;
        }
        if (e.launcherType != 0) {
            // mesh/拖尾/光束/刀光：按公告板近似，标记"形态未还原"
            addUnsupported(out, 0xFFFF0000u | e.launcherType);
        }
        for (const PssModule& m : e.modules) {
            if (isUnsupportedModule(m.type)) addUnsupported(out, m.type);
        }

        const PssModule* modSpawnRate = e.module(kPssModSpawnRate);
        const PssModule* modSpawnAmount = e.module(kPssModSpawnAmount);
        const PssModule* modLife = e.module(kPssModLifetime);
        const PssModule* modColor = e.module(kPssModColor);
        const PssModule* modColorLife = e.module(kPssModColorLifetime);
        const PssModule* modSize = e.module(kPssModSize);
        const PssModule* modSizeLife = e.module(kPssModSizeLifetime);
        const PssModule* modSizeScale = e.module(kPssModSizeScaleLifetime);
        const PssModule* modVel = e.module(kPssModVelocity);
        const PssModule* modVelLife = e.module(kPssModVelocityLifetime);
        const PssModule* modVelDirLife = e.module(kPssModVelocityAndDirectionLifetime);
        const PssModule* modRot = e.module(kPssModRotationZ);
        const PssModule* modRotLife = e.module(kPssModRotationLifetime);
        const PssModule* modShape = nullptr;
        for (uint32_t shapeType : {kPssModShapeSphere, kPssModShapeRectangle, kPssModShapeCirque,
                                   kPssModShapeCylinder, kPssModShapePolygon, kPssModShapePoint}) {
            if (e.module(shapeType) != nullptr) { modShape = e.module(shapeType); break; }
        }
        const PssModule* modTrans = e.module(kPssModTranslation);
        const PssModule* modRotL = e.module(kPssModRotation);
        if (modRotL == nullptr) modRotL = e.module(kPssModLauncherRotationMultiply);   // 34 与 6 等效
        const PssModule* modScale = e.module(kPssModScale);
        const PssModule* modSubUV = e.module(kPssModSubUV);
        const PssModule* modSubUVLife = e.module(kPssModSubUVLifetime);
        const PssModule* modUVAni = e.module(kPssModUVAni);
        const PssModule* modPick = e.module(kPssModPickLauncherPos);
        const PssModule* modPickNew = e.module(kPssModPickLauncherPosNew);
        const PssModule* modParticleTrack = e.module(kPssModParticleTrack);
        const PssModule* modLauncherTrack = e.module(kPssModLauncherTrack);
        const PssModule* modBaffle = e.module(kPssModVirtualBaffle);
        const PssModule* modSaturate = e.module(kPssModSaturate);
        // 受力类模块（Update，每帧改速度/位置）——存在时改用按帧积分
        const PssModule* modForce = e.module(kPssModForceField);
        const PssModule* modAggregate = e.module(kPssModForceAggregate);
        const PssModule* modWhirl = e.module(kPssModForceWhirlwind);
        const PssModule* modDrag = e.module(kPssModForceDrag);
        const PssModule* modDragJx3 = e.module(kPssModForceDragJx3);
        const PssModule* modForceNew = e.module(kPssModForceFieldNew);
        const bool hasForces = (modForce != nullptr || modAggregate != nullptr || modWhirl != nullptr
            || modDrag != nullptr || modDragJx3 != nullptr || modForceNew != nullptr || modBaffle != nullptr)
            // 调试开关：置 PREFAB_SFX_NO_FORCE=1 可关闭受力（用于 A/B 对比验证）
            && std::getenv("PREFAB_SFX_NO_FORCE") == nullptr;

        // 发射时间线：保留每个粒子的真实出生时刻，避免 SPAWN_AMOUNT 的 start 被丢弃。
        std::vector<float> births;
        float emitEnd = e.durationTime > 0.0f ? e.durationTime : 1.0f;
        if (modSpawnAmount != nullptr && modSpawnAmount->params.size() >= 3) {
            const float start = scalarOf(modSpawnAmount, 0, 0.0f);
            const float end = scalarOf(modSpawnAmount, 1, e.durationTime);
            const int amount = std::max(0, intOf(modSpawnAmount, 2, 0));
            emitEnd = std::max(start, end);
            if (amount > 0 && end > start) {
                births.reserve(static_cast<size_t>(std::min(amount, kMaxParticles)));
                for (int i = 0; i < amount && static_cast<int>(births.size()) < kMaxParticles; i++) {
                    births.push_back(start + (end - start) * static_cast<float>(i) / amount);
                }
            }
        } else if (modSpawnRate != nullptr) {
            const PssKeyFrame* rateDist = distOf(modSpawnRate, 0);
            // 用固定小步长积分随发射器时间变化的 SpawnRate；保留累计小数避免系统性少发。
            const float step = 1.0f / 60.0f;
            float carry = 0.0f;
            for (float tm = 0.0f; tm < emitEnd && static_cast<int>(births.size()) < kMaxParticles; tm += step) {
                const float rate = std::max(0.0f, std::min(kMaxRate,
                    distScalar(rateDist, tm, frand(params.seed, emitterIdx,
                                                   static_cast<int>(tm / step), 1), 0.0f)));
                carry += rate * step;
                while (carry >= 1.0f && static_cast<int>(births.size()) < kMaxParticles) {
                    births.push_back(tm);
                    carry -= 1.0f;
                }
            }
        }
        const PssModule* modSpawnBurst = e.module(kPssModSpawnBurst);
        if (modSpawnBurst != nullptr) {
            for (size_t bi = 0; bi < modSpawnBurst->bursts.size(); bi++) {
                const PssSpawnBurst& b = modSpawnBurst->bursts[bi];
                const int lo = std::max(0, b.countLow);
                const int hi = std::max(lo, b.countHigh);
                const int count = lo + static_cast<int>(frand(params.seed, emitterIdx,
                    static_cast<int>(bi), 90) * static_cast<float>(hi - lo + 1));
                emitEnd = std::max(emitEnd, b.startTime);
                for (int j = 0; j < count && static_cast<int>(births.size()) < kMaxParticles; j++) {
                    births.push_back(b.startTime);
                }
            }
        }
        if (births.empty()) continue;
        std::sort(births.begin(), births.end());

        // 发射器偏移/旋转/缩放（近似：取分布常量值）
        auto startFrame = [](const PssKeyFrame* d) {
            return d != nullptr ? static_cast<float>(d->startFrame) : 0.0f;
        };
        auto lifeFrame = [](const PssKeyFrame* d, float lifeT) {
            return d != nullptr
                ? static_cast<float>(d->startFrame) + (d->endFrame - d->startFrame) * lifeT
                : 0.0f;
        };
        const int shapeType = modShape != nullptr ? static_cast<int>(modShape->type) : 0;
        // mesh 发射器：SIZE 是「网格缩放」而非像素尺寸。
        // 引擎 KG3D_ParticleMeshLauncher 把源坐标 ×100（.cpp:324），mesh 空间 1 单位 = 100 引擎单位；
        // 若该 mesh 自带几何（PANEL/PANEL_XY 为 r1×r2 平面，KG3D_ParticleMeshStaticData.cpp:762），
        // 则直接用真实网格尺寸替代 ×100 的经验值。
        float meshUnitW = 100.0f, meshUnitH = 100.0f;
        if (e.launcherType == 1 && e.hasMeshData && e.meshRadius1 > 0.0f) {
            // 各形状的包围尺寸（KG3D_ParticleMeshStaticData.cpp:762-800 的 Pos1/Pos2）
            const float r1 = e.meshRadius1;
            const float r2 = e.meshRadius2 > 0.0f ? e.meshRadius2 : r1;
            const float hh = e.meshHeight > 0.0f ? e.meshHeight : r1;
            switch (e.meshShape) {
                case 0:  meshUnitW = r1; meshUnitH = r2; break;        // PANEL
                case 1:  meshUnitW = r1; meshUnitH = r2; break;        // PANEL_XY
                case 2:  meshUnitW = r1; meshUnitH = hh; break;        // BOX
                case 3:  meshUnitW = r1; meshUnitH = hh; break;        // PYRAMID
                case 4:  meshUnitW = 2.0f * r2; meshUnitH = 2.0f * r2; break;   // CIRQUE
                case 5:                                                          // HEMISPHERE
                case 6:  meshUnitW = 2.0f * r1; meshUnitH = r1; break;          // HEMISPHERE_UV
                // 半球几何为 Pos1(-r1,0,-r1)~Pos2(r1,r1,r1)：宽 2r1、高 r1（不用 fHeight）
                case 7:  meshUnitW = 2.0f * r1; meshUnitH = 2.0f * r1; break;   // SPHERE
                case 8:  meshUnitW = 2.0f * r1; meshUnitH = hh; break;          // CYLINDER
                case 9:  meshUnitW = 2.0f * r1; meshUnitH = 2.0f * r1; break;   // TORUS
                default: meshUnitW = 100.0f; meshUnitH = 100.0f; break;         // TUBULAR/CUSTOM：外部网格
            }
        }
        const float launcherSizeUnitW = (e.launcherType == 1) ? meshUnitW : 1.0f;
        const float launcherSizeUnitH = (e.launcherType == 1) ? meshUnitH : 1.0f;
        // POINT/RECTANGLE/CIRQUE 时引擎把 NORMAL 方向提升为 ICON（KG3D_ParticleModule.cpp:2145）
        const bool shapeSimple = shapeType >= static_cast<int>(kPssModShapePoint)
            && shapeType <= static_cast<int>(kPssModShapeCirque);

        const int cap = std::min(static_cast<int>(births.size()), kMaxParticles);
        for (int i = 0; i < cap; i++) {
            const float birth = births[static_cast<size_t>(i)];
            const float rnd = frand(params.seed, emitterIdx, i, 7);
            const float spawnFrame = birth;
            const float life = std::max(0.001f,
                std::min(kMaxLife, distScalar(distOf(modLife, 0), spawnFrame,
                                              rnd, 1.0f)));
            const float age = t - birth - e.delayTime;
            if (age < 0.0f || age >= life) continue;
            const float lifeT = age / life;

            float trans[4] = {0, 0, 0, 0};
            if (modTrans != nullptr) distSample(distOf(modTrans, 0), spawnFrame, rnd, trans, 3);
            float scaleV[4] = {1, 1, 1, 1};
            if (modScale != nullptr) distSample(distOf(modScale, 0), spawnFrame, rnd, scaleV, 3);
            float quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            if (modRotL != nullptr) distSample(distOf(modRotL, 0), spawnFrame, rnd, quat, 4);
            auto rotByQuat = [&](float& x, float& y, float& z) {
                const float qx = quat[0], qy = quat[1], qz = quat[2], qw = quat[3];
                const float tx = 2.0f * (qy * z - qz * y);
                const float ty = 2.0f * (qz * x - qx * z);
                const float tz = 2.0f * (qx * y - qy * x);
                x += qw * tx + (qy * tz - qz * ty);
                y += qw * ty + (qz * tx - qx * tz);
                z += qw * tz + (qx * ty - qy * tx);
            };

            // ---------------- 出生位置（发射器局部偏移）与法线 ----------------
            // 注意：发射器变换是标准 TRS —— world = T + R·S·local。
            // 平移模块 (5) 只作为 T 参与，**不**再随旋转/缩放变换；形状偏移才是 local。
            float sx = 0.0f;
            float sy = 0.0f;
            float sz = 0.0f;
            float nx = 0.0f, ny = 1.0f, nz = 0.0f;   // 法线（NORMAL 方向用）
            if (modShape != nullptr) {
                if (shapeType == kPssModShapeSphere) {
                    const float radius = distScalar(distOf(modShape, 2), spawnFrame,
                                                    frand(params.seed, emitterIdx, i, 22), 0.0f);
                    const float theta = frand(params.seed, emitterIdx, i, 3) * 2.0f * kPi;
                    const float phi = (frand(params.seed, emitterIdx, i, 12) - 0.5f) * kPi;
                    const float r = radius * std::cbrt(frand(params.seed, emitterIdx, i, 13));
                    nx = std::cos(phi) * std::cos(theta);
                    ny = std::sin(phi);
                    nz = std::cos(phi) * std::sin(theta);
                    sx += r * nx; sy += r * ny; sz += r * nz;
                } else if (shapeType == kPssModShapeRectangle) {
                    const float width = distScalar(distOf(modShape, 0), spawnFrame,
                                                   frand(params.seed, emitterIdx, i, 23), 0.0f);
                    const float height = distScalar(distOf(modShape, 1), spawnFrame,
                                                    frand(params.seed, emitterIdx, i, 24), 0.0f);
                    sx += (frand(params.seed, emitterIdx, i, 4) - 0.5f) * width;
                    sy += (frand(params.seed, emitterIdx, i, 5) - 0.5f) * height;
                } else if (shapeType == kPssModShapeCirque) {
                    const float theta = frand(params.seed, emitterIdx, i, 3) * 2.0f * kPi;
                    const float rr = distScalar(distOf(modShape, 1), spawnFrame,
                                                frand(params.seed, emitterIdx, i, 25), 0.0f);
                    nx = std::cos(theta); ny = std::sin(theta); nz = 0.0f;
                    sx += rr * nx; sy += rr * ny;
                } else if (shapeType == kPssModShapeCylinder) {
                    // 参数：posType(0=边缘以内/1=边缘以上)、sector、angle、radius、height
                    // 引擎在 XZ 平面取半径、Y 为轴向高度（KG3D_ParticleModule.cpp:649-669）。
                    // 2D 预览把半径放到屏幕平面（与圆环/球一致），轴向高度忽略。
                    const int posType = intOf(modShape, 0, 0);
                    const bool sector = scalarOf(modShape, 1, 0.0f) != 0.0f;
                    const float angleDeg = scalarOf(modShape, 2, 0.0f);
                    float radius = distScalar(distOf(modShape, 3), spawnFrame,
                                              rnd, scalarOf(modShape, 3, 0.0f));
                    if (posType == 0) radius *= frand(params.seed, emitterIdx, i, 17);   // POS_IN
                    float a;
                    if (sector) {
                        const float half = angleDeg * kPi / 180.0f * 0.5f;
                        a = (frand(params.seed, emitterIdx, i, 18) * 2.0f - 1.0f) * half;
                    } else {
                        a = frand(params.seed, emitterIdx, i, 18) * 2.0f * kPi;
                    }
                    nx = std::cos(a); ny = std::sin(a); nz = 0.0f;
                    sx += nx * radius; sy += ny * radius;
                } else if (shapeType == kPssModShapePolygon) {
                    // 参数：initialType(0=顺序/1=随机)、slicesRadius、slicesAngle、slicesAmount、
                    //       tailEndRadius、tailEndHeight（KG3D_ParticleModule.cpp:778-802）
                    const int initialType = intOf(modShape, 0, 0);
                    const float sliceRadius = distScalar(distOf(modShape, 1), spawnFrame, rnd, 0.0f);
                    const float sliceAngle = distScalar(distOf(modShape, 2), spawnFrame, rnd, 0.0f);
                    const int sliceAmount = std::max(1, static_cast<int>(distScalar(distOf(modShape, 3), spawnFrame, rnd, 1.0f)));
                    const float tailRadius = distScalar(distOf(modShape, 4), spawnFrame, rnd, 0.0f);
                    int idx = initialType == 0 ? (i % sliceAmount)
                                               : static_cast<int>(frand(params.seed, emitterIdx, i, 19) * sliceAmount);
                    float radius = sliceRadius;
                    if (tailRadius > 0.0f) {
                        radius = sliceRadius + (frand(params.seed, emitterIdx, i, 20) * 2.0f - 1.0f) * tailRadius;
                    }
                    const float spread = (radius > 1e-6f)
                        ? std::asin(std::min(1.0f, tailRadius / radius)) : 0.0f;
                    const float base = static_cast<float>(idx) * sliceAngle * kPi / 180.0f;
                    const float a = base + (frand(params.seed, emitterIdx, i, 21) * 2.0f - 1.0f) * spread;
                    nx = std::cos(a); ny = std::sin(a); nz = 0.0f;
                    sx += nx * radius; sy += ny * radius;
                    const float tailHeight = distScalar(distOf(modShape, 5),
                                                        spawnFrame,
                                                        frand(params.seed, emitterIdx, i, 26), 0.0f);
                    sy += (frand(params.seed, emitterIdx, i, 27) - 0.5f) * tailHeight;
                }
            }

            // ---------------- 初速度方向（引擎 DIRECTION_TYPE 口径） ----------------
            int dirType = modVel != nullptr ? intOf(modVel, 0, 0) : 0;
            if (shapeSimple && dirType == 0) dirType = 2;   // NORMAL → ICON
            float dirX, dirY, dirZ;
            if (dirType == 1) {                             // RAN3D：全随机 3D
                const float theta = frand(params.seed, emitterIdx, i, 11) * 2.0f * kPi;
                const float phi = (frand(params.seed, emitterIdx, i, 12) - 0.5f) * kPi;
                dirX = std::cos(phi) * std::cos(theta);
                dirY = std::sin(phi);
                dirZ = std::cos(phi) * std::sin(theta);
            } else if (dirType == 2) {                      // ICON：基向量 +Y + 散射
                const float scatterDeg = modVel != nullptr
                    ? distScalar(distOf(modVel, 2), spawnFrame,
                                 frand(params.seed, emitterIdx, i, 14), scalarOf(modVel, 2, 0.0f))
                    : 0.0f;
                const bool normalOffset = modVel != nullptr && scalarOf(modVel, 3, 0.0f) != 0.0f;
                dirX = 0.0f; dirY = 1.0f; dirZ = 0.0f;
                if (normalOffset) {
                    // 绕轴 k=(nz,0,-nx)/|..| 把 +Y 旋转 scatter 度：v' = v·cosθ + (v×k)·sinθ
                    const float ax = nz, az = -nx;
                    const float len = std::sqrt(ax * ax + az * az);
                    if (len > 1e-6f) {
                        const float rad = scatterDeg * kPi / 180.0f;
                        const float c = std::cos(rad), s = std::sin(rad);
                        const float kx = ax / len, kz = az / len;
                        dirX = kz * s;
                        dirY = c;
                        dirZ = -kx * s;
                    }
                } else {
                    // RollPitchYaw(pitch=±scatter, yaw=±90°, roll=0) 作用于 (0,1,0)
                    const float yaw = (frand(params.seed, emitterIdx, i, 15) * 2.0f - 1.0f) * (kPi * 0.5f);
                    const float pitch = (frand(params.seed, emitterIdx, i, 16) < 0.5f ? -1.0f : 1.0f)
                        * scatterDeg * kPi / 180.0f;
                    // yaw 绕 Y 不改变 (0,1,0)；pitch 绕 X 把 Y 倾到 Z
                    dirX = 0.0f;
                    dirY = std::cos(pitch);
                    dirZ = std::sin(pitch);
                    (void)yaw;
                }
                const float len = std::sqrt(dirX * dirX + dirY * dirY + dirZ * dirZ);
                if (len > 1e-6f) { dirX /= len; dirY /= len; dirZ /= len; }
            } else {                                        // NORMAL：粒子法线
                const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (len > 1e-6f) { dirX = nx / len; dirY = ny / len; dirZ = nz / len; }
                else { dirX = 0.0f; dirY = 1.0f; dirZ = 0.0f; }
            }

            // 速度大小（出生值；若含寿命速度模块则按寿命曲线取值）
            float speed = modVel != nullptr
                ? distScalar(distOf(modVel, 1), spawnFrame, rnd,
                             scalarOf(modVel, 1, 0.0f))
                : 0.0f;
            float vx = dirX * speed, vy = dirY * speed, vz = dirZ * speed;
            if (modVelLife != nullptr) {                    // 20：速度随寿命
                const PssKeyFrame* d = distOf(modVelLife, 1);
                if (d != nullptr) {
                    // 受力积分从粒子出生速度开始；无受力时可直接取当前速度。
                    speed = distScalar(d, hasForces ? lifeFrame(d, 0.0f) : lifeFrame(d, lifeT), rnd, speed);
                    vx = dirX * speed; vy = dirY * speed; vz = dirZ * speed;
                }
            } else if (modVelDirLife != nullptr) {          // 36：速度与方向随寿命（直接给矢量）
                const PssKeyFrame* d = distOf(modVelDirLife, 0);
                if (d != nullptr) {
                    float vv[4];
                    distSample(d, hasForces ? lifeFrame(d, 0.0f) : lifeFrame(d, lifeT), 0.5f, vv, 3);
                    vx = vv[0]; vy = vv[1]; vz = vv[2];
                }
            }
            // 施加发射器变换：local 先缩放(S)再旋转(R)，最后加平移(T)
            sx *= scaleV[0];
            sy *= scaleV[1];
            sz *= scaleV[2];
            rotByQuat(sx, sy, sz);
            rotByQuat(vx, vy, vz);

            // 尺寸：引擎 SIZE 的 vSize=(x,y,z) 是**宽/高/深**；percent>0 时 y = x*percent
            // （KG3D_ParticleModule.cpp:1916）。z 对 2D 预览无用。
            float sizeW = 20.0f;
            float sizeHt = 20.0f;
            if (modSize != nullptr) {
                const PssKeyFrame* d = distOf(modSize, 1);
                float sv[3] = {20.0f, 20.0f, 0.0f};
                distSample(d, spawnFrame, rnd, sv, 3);
                sizeW = sv[0];
                sizeHt = sv[1];
                const float percent = scalarOf(modSize, 0, 0.0f);
                if (percent > 0.0f) sizeHt = sizeW * percent;
                if (sizeW <= 0.0f) sizeW = 20.0f;
                if (sizeHt <= 0.0f) sizeHt = sizeW;
            }
            if (modSizeLife != nullptr) {                   // 17：寿命尺寸曲线（直接取值）
                const PssKeyFrame* d = distOf(modSizeLife, 1);
                if (d != nullptr) {
                    float sv[3];
                    distSample(d, lifeFrame(d, lifeT), 0.5f, sv, 3);
                    sizeW = sv[0];
                    sizeHt = scalarOf(modSizeLife, 0, 0.0f) > 0.0f
                        ? sizeW * scalarOf(modSizeLife, 0, 1.0f) : sv[1];
                    if (sizeHt <= 0.0f) sizeHt = sizeW;
                }
            }
            if (modSizeScale != nullptr) {                  // 18：寿命尺寸缩放（相乘）
                const PssKeyFrame* d = distOf(modSizeScale, 1);
                if (d != nullptr) {
                    float sv[3];
                    distSample(d, lifeFrame(d, lifeT), 0.5f, sv, 3);
                    sizeW *= sv[0];
                    sizeHt *= (sv[1] != 0.0f ? sv[1] : sv[0]);
                }
            }
            // 发射器缩放的跟随（近似：x/y 分别跟随）
            sizeW *= scaleV[0] != 0.0f ? std::fabs(scaleV[0]) : 1.0f;
            sizeHt *= scaleV[1] != 0.0f ? std::fabs(scaleV[1]) : 1.0f;
            sizeW *= launcherSizeUnitW;
            sizeHt *= launcherSizeUnitH;

            // 颜色：初始色 × 寿命颜色
            float rgba[4] = {1.0f, 1.0f, 1.0f, 1.0f};
            if (modColor != nullptr) {
                distSample(distOf(modColor, 0), spawnFrame, rnd, rgba, 4);
            }
            float lifeCol[4] = {1, 1, 1, 1};
            if (modColorLife != nullptr) {
                const PssKeyFrame* d = distOf(modColorLife, 0);
                if (d != nullptr) distSample(d, lifeFrame(d, lifeT), 0.5f, lifeCol, 4);
            }
            for (int c = 0; c < 4; c++) {
                rgba[c] = std::max(0.0f, std::min(1.0f, rgba[c] * lifeCol[c]));
            }
            if (modSaturate != nullptr) {
                const float sat = distScalar(distOf(modSaturate, 0), spawnFrame, rnd, 1.0f);
                const float lum = 0.3f * rgba[0] + 0.59f * rgba[1] + 0.11f * rgba[2];
                rgba[0] = std::max(0.0f, std::min(1.0f, lum + (rgba[0] - lum) * sat));
                rgba[1] = std::max(0.0f, std::min(1.0f, lum + (rgba[1] - lum) * sat));
                rgba[2] = std::max(0.0f, std::min(1.0f, lum + (rgba[2] - lum) * sat));
            }

            // 旋转：ROTATION_LIFETIME 曲线值（近似按度）
            float rot = 0.0f;
            if (modRotLife != nullptr) {
                const PssKeyFrame* d = distOf(modRotLife, 0);
                if (d != nullptr) rot = distScalar(d, lifeFrame(d, lifeT), rnd, 0.0f);
            } else if (modRot != nullptr) {
                rot = distScalar(distOf(modRot, 0), spawnFrame, rnd, 0.0f);
            }

            // 面片朝向（引擎 PARSYS_PARTICLE_FACETYPE，KG3D_ParticleLauncher.cpp:1201-1332）：
            //  · 12/13 FOLLOW_LAUNCHER(_MESH)、14 BB_LAUNCHERDIR：面片随发射器朝向旋转
            //  · 1 VELOCITY、11 BB_VELOCITY：面片 +Y 对齐粒子速度方向
            float velRot = 0.0f;
            float widthScale = 1.0f;
            float heightScale = 1.0f;
            if (e.faceType == 12 || e.faceType == 14) {
                rot += 2.0f * std::atan2(quat[2], quat[3]) * 180.0f / kPi;
            } else if (e.faceType == 1 || e.faceType == 11 || e.faceType == 15) {
                const float sp2 = std::sqrt(vx * vx + vy * vy);
                if (sp2 > 1e-4f) velRot = std::atan2(vy, vx) * 180.0f / kPi - 90.0f;
            } else if (e.faceType == 2) { // LEAVES：引擎按粒子随机种子给面片滚转
                rot += (frand(params.seed, emitterIdx, i, 60) * 2.0f - 1.0f) * 180.0f;
            } else if (e.faceType == 3 || e.faceType == 6) { // LOCK_X / LOCK_NEGATIVE_X
                widthScale = 0.05f; // X 锁定面投影到 2D 时接近侧面
            } else if (e.faceType == 4 || e.faceType == 7) { // LOCK_Y / LOCK_NEGATIVE_Y
                heightScale = 0.05f;
            } else if (e.faceType == 5) { // LOCK_Z
                rot += 180.0f;
            }
            rot += velRot;
            // 特效整体随宿主节点旋转
            rot += params.nodeRotationDeg;

            // 位置：出生点 = 平移(T) + 旋转缩放后的出生偏移
            float posX = trans[0] + sx;
            float posY = trans[1] + sy;
            float posZ = trans[2] + sz;
            if (hasForces) {
                // 受力类模块是 Update 型：按 1/30 秒步长从出生积分到当前时刻。
                // 公式见引擎 KG3D_ParticleModule.cpp 各 Force* 模块的 Update。
                const float dt = 1.0f / 30.0f;
                const int steps = std::min(300, static_cast<int>(std::ceil(age / dt)));
                for (int s = 1; s <= steps; s++) {
                    const float elapsed = std::min(age, s * dt);
                    const float stepDt = std::min(dt, elapsed - (s - 1) * dt);
                    if (stepDt <= 0.0f) continue;
                    const float lt = std::min(1.0f, elapsed / life);
                    const float prevLt = std::min(1.0f, std::max(0.0f, (elapsed - stepDt) / life));
                    // 23 力场：速度 += (强度 + 每轴随机扰动) × dt
                    if (modForce != nullptr) {
                        float st[3] = {0.0f, 0.0f, 0.0f};
                        float prev[3] = {0.0f, 0.0f, 0.0f};
                        const PssKeyFrame* sd = distOf(modForce, 0);
                        if (sd != nullptr) distSample(sd, lifeFrame(sd, lt), rnd, st, 3);
                        if (sd != nullptr) distSample(sd, lifeFrame(sd, prevLt), rnd, prev, 3);
                        const PssKeyFrame* dd = distOf(modForce, 1);
                        const float df = dd != nullptr
                            ? distScalar(dd, lifeFrame(dd, lt), 0.5f, 0.0f) : 0.0f;
                        for (int c = 0; c < 3; c++) {
                            st[c] = (st[c] + prev[c]) * 0.5f
                                + (frand(params.seed, emitterIdx, i, 40 + c + s * 3) * 2.0f - 1.0f) * df;
                        }
                        vx += st[0] * stepDt; vy += st[1] * stepDt; vz += st[2] * stepDt;
                    }
                    // 43 力场新：强度 + normalize(扰动)×range×5×cos(2π·freq/100·t)
                    if (modForceNew != nullptr) {
                        float st[3] = {0.0f, 0.0f, 0.0f};
                        const PssKeyFrame* sd = distOf(modForceNew, 0);
                        float prev[3] = {0.0f, 0.0f, 0.0f};
                        if (sd != nullptr) {
                            distSample(sd, lifeFrame(sd, lt), rnd, st, 3);
                            distSample(sd, lifeFrame(sd, prevLt), rnd, prev, 3);
                        }
                        float d[3];
                        for (int c = 0; c < 3; c++) {
                            const PssKeyFrame* dd = distOf(modForceNew, static_cast<size_t>(1 + c));
                            d[c] = dd != nullptr
                                ? distScalar(dd, lifeFrame(dd, lt), frand(params.seed, emitterIdx, i, 50 + c), 0.0f)
                                : 0.0f;
                        }
                        const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                        if (dl > 1e-6f) { d[0] /= dl; d[1] /= dl; d[2] /= dl; }
                        const PssKeyFrame* fd = distOf(modForceNew, 4);
                        const float freq = fd != nullptr ? distScalar(fd, lifeFrame(fd, lt), 0.5f, 0.0f) : 0.0f;
                        const PssKeyFrame* rd = distOf(modForceNew, 5);
                        const float range = rd != nullptr ? distScalar(rd, lifeFrame(rd, lt), 0.5f, 0.0f) : 0.0f;
                        const float accel = range * 5.0f
                            * std::cos(2.0f * kPi * freq / 100.0f * elapsed);
                        const float prevAccel = range * 5.0f
                            * std::cos(2.0f * kPi * freq / 100.0f * std::max(0.0f, elapsed - stepDt));
                        vx += ((st[0] + prev[0]) * 0.5f + d[0] * (accel + prevAccel) * 0.5f) * stepDt;
                        vy += ((st[1] + prev[1]) * 0.5f + d[1] * (accel + prevAccel) * 0.5f) * stepDt;
                        vz += ((st[2] + prev[2]) * 0.5f + d[2] * (accel + prevAccel) * 0.5f) * stepDt;
                    }
                    // 24 聚合：朝 (x,z) 目标点、强度取 y（仅 XZ 平面）
                    if (modAggregate != nullptr) {
                        float st[3] = {0.0f, 0.0f, 0.0f};
                        const PssKeyFrame* sd = distOf(modAggregate, 0);
                        if (sd != nullptr) distSample(sd, lifeFrame(sd, lt), rnd, st, 3);
                        const float mag = st[1];
                        float dx2 = st[0] - posX, dy2 = st[1] - posY, dz2 = st[2] - posZ;
                        const float dl = std::sqrt(dx2 * dx2 + dy2 * dy2 + dz2 * dz2);
                        if (dl > 1e-6f) { dx2 /= dl; dy2 /= dl; dz2 /= dl; }
                        vx += dx2 * mag * stepDt;
                        vz += dz2 * mag * stepDt;
                    }
                    // 25 龙卷风：绕轴旋转 + 向轴吸引（引擎内部固定 dt=0.032×20=0.64）
                    if (modWhirl != nullptr) {
                        float axis[3] = {0.0f, 1.0f, 0.0f};
                        float center[3] = {0.0f, 0.0f, 0.0f};
                        const PssKeyFrame* ad = distOf(modWhirl, 0);
                        if (ad != nullptr) distSample(ad, lifeFrame(ad, lt), rnd, axis, 3);
                        const PssKeyFrame* cd = distOf(modWhirl, 1);
                        if (cd != nullptr) distSample(cd, lifeFrame(cd, lt), rnd, center, 3);
                        const PssKeyFrame* rdd = distOf(modWhirl, 2);
                        const float rotSpd = rdd != nullptr ? distScalar(rdd, lifeFrame(rdd, lt), 0.5f, 0.0f) : 0.0f;
                        const PssKeyFrame* atd = distOf(modWhirl, 3);
                        const float attract = atd != nullptr ? distScalar(atd, lifeFrame(atd, lt), 0.5f, 0.0f) : 0.0f;
                        const float kdt = 0.64f;   // 引擎固定值
                        const float axLen = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
                        const float angle = rotSpd * kdt;
                        if (axLen > 1e-6f && std::fabs(angle) > 1e-6f) {
                            const float kx = axis[0] / axLen, ky = axis[1] / axLen, kz = axis[2] / axLen;
                            const float c = std::cos(angle), sn = std::sin(angle);
                            auto rotAbout = [&](float& px, float& py, float& pz, float ox, float oy, float oz) {
                                const float dx3 = px - ox, dy3 = py - oy, dz3 = pz - oz;
                                const float dot = dx3 * kx + dy3 * ky + dz3 * kz;
                                const float cx3 = ky * dz3 - kz * dy3;
                                const float cy3 = kz * dx3 - kx * dz3;
                                const float cz3 = kx * dy3 - ky * dx3;
                                const float rx3 = dx3 * c + cx3 * sn + kx * dot * (1.0f - c);
                                const float ry3 = dy3 * c + cy3 * sn + ky * dot * (1.0f - c);
                                const float rz3 = dz3 * c + cz3 * sn + kz * dot * (1.0f - c);
                                px = ox + rx3; py = oy + ry3; pz = oz + rz3;
                            };
                            rotAbout(posX, posY, posZ, center[0], center[1], center[2]);
                            rotAbout(vx, vy, vz, 0.0f, 0.0f, 0.0f);
                        }
                        if (std::fabs(attract) > 1e-6f) {
                            const float px2 = posX - center[0], py2 = posY - center[1], pz2 = posZ - center[2];
                            const float dot = px2 * axis[0] + py2 * axis[1] + pz2 * axis[2];
                            const float l2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
                            const float t3 = l2 > 1e-6f ? dot / l2 : 0.0f;
                            float fx2 = center[0] + axis[0] * t3, fy2 = center[1] + axis[1] * t3, fz2 = center[2] + axis[2] * t3;
                            float dx4 = px2 - (fx2 - center[0]), dy4 = py2 - (fy2 - center[1]), dz4 = pz2 - (fz2 - center[2]);
                            const float dl4 = std::sqrt(dx4 * dx4 + dy4 * dy4 + dz4 * dz4);
                            if (dl4 > 1e-6f) {
                                const float k4 = -attract * kdt / dl4;
                                posX += dx4 * k4; posY += dy4 * k4; posZ += dz4 * k4;
                            }
                        }
                    }
                    // 32 阻力：每轴线性衰减（引擎 fDeltaFrameTime = dt×33）
                    if (modDrag != nullptr) {
                        float dg[3] = {0.0f, 0.0f, 0.0f};
                        const PssKeyFrame* dd = distOf(modDrag, 0);
                        if (dd != nullptr) distSample(dd, lifeFrame(dd, lt), rnd, dg, 3);
                        const float rd = 0.5f * (stepDt * 33.0f);
                        float* vel[3] = {&vx, &vy, &vz};
                        for (int c = 0; c < 3; c++) {
                            const float dr = dg[c] * rd;
                            if (dr > 0.0f) {
                                if (std::fabs(*vel[c]) > dr) *vel[c] += (*vel[c] < 0.0f ? dr : -dr);
                                else *vel[c] = 0.0f;
                            }
                        }
                    }
                    // 35 阻力(JX3)：每轴乘性衰减
                    if (modDragJx3 != nullptr) {
                        float dg[3] = {0.0f, 0.0f, 0.0f};
                        const PssKeyFrame* dd = distOf(modDragJx3, 0);
                        if (dd != nullptr) distSample(dd, lifeFrame(dd, lt), rnd, dg, 3);
                        float* vel[3] = {&vx, &vy, &vz};
                        for (int c = 0; c < 3; c++) {
                            const float k = 1.0f - dg[c] * 0.01f;
                            *vel[c] *= k > 0.0f ? k : 0.0f;
                        }
                    }
                    float bafflePrevSide = 0.0f;
                    float baffleA = 0.0f, baffleB = 1.0f, baffleC = 0.0f, baffleD = 0.0f;
                    if (modBaffle != nullptr && modBaffle->params.size() >= 6) {
                        const float rx = scalarOf(modBaffle, 0, 0.0f) * kPi / 180.0f;
                        const float ry = scalarOf(modBaffle, 1, 0.0f) * kPi / 180.0f;
                        const float rz = scalarOf(modBaffle, 2, 0.0f) * kPi / 180.0f;
                        // 初始挡板法线为 +Y，按引擎 RollPitchYaw 近似旋转到当前法线。
                        float nxB = -std::sin(rx) * std::cos(ry);
                        float nyB = std::cos(rx) * std::cos(ry);
                        float nzB = std::sin(ry);
                        const float nxy = std::cos(rz) * nxB - std::sin(rz) * nyB;
                        const float nyy = std::sin(rz) * nxB + std::cos(rz) * nyB;
                        nxB = nxy; nyB = nyy;
                        baffleA = nxB; baffleB = nyB; baffleC = nzB;
                        const float txB = scalarOf(modBaffle, 3, 0.0f);
                        const float tyB = scalarOf(modBaffle, 4, 0.0f);
                        const float tzB = scalarOf(modBaffle, 5, 0.0f);
                        baffleD = -(baffleA * txB + baffleB * tyB + baffleC * tzB);
                        bafflePrevSide = baffleA * posX + baffleB * posY + baffleC * posZ + baffleD;
                    }
                    posX += vx * stepDt; posY += vy * stepDt; posZ += vz * stepDt;
                    if (modBaffle != nullptr && modBaffle->params.size() >= 8) {
                        const float baffleSide = baffleA * posX + baffleB * posY + baffleC * posZ + baffleD;
                        if (bafflePrevSide * baffleSide <= 0.0f && std::fabs(bafflePrevSide - baffleSide) > 1e-5f) {
                            const float dot = vx * baffleA + vy * baffleB + vz * baffleC;
                            vx -= 2.0f * dot * baffleA;
                            vy -= 2.0f * dot * baffleB;
                            vz -= 2.0f * dot * baffleC;
                            float dir[3] = {0.0f, 1.0f, 0.0f};
                            distSample(distOf(modBaffle, 6), lifeFrame(distOf(modBaffle, 6), lt), rnd, dir, 3);
                            const float speedB = distScalar(distOf(modBaffle, 7), lifeFrame(distOf(modBaffle, 7), lt), rnd, 0.0f);
                            const float dirLen = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
                            if (dirLen > 1e-6f && speedB > 0.0f) {
                                vx = dir[0] / dirLen * speedB;
                                vy = dir[1] / dirLen * speedB;
                                vz = dir[2] / dirLen * speedB;
                            }
                        }
                    }
                }
            } else {
                posX += vx * age;
                posY += vy * age;
            }
            // PICKLAUNCHERPOS：从指定兄弟发射器当前帧的存活粒子中选一个继承位置。
            // 完整引擎会保留粒子指针；解析式预览用同一随机种子选取对应粒子，保证跨帧稳定。
            const PssModule* pickModule = modPick != nullptr ? modPick : modPickNew;
            if (pickModule != nullptr && !pickModule->params.empty()) {
                const bool pickNew = pickModule == modPickNew;
                const uint32_t parentId = static_cast<uint32_t>(std::max(0, intOf(pickModule, 0, -1)));
                const auto parentIt = emitterIdToIndex.find(parentId);
                const int parentIndex = parentIt == emitterIdToIndex.end() ? -1 : parentIt->second;
                std::vector<const SfxParticle*> parents;
                if (parentIndex >= 0) {
                    for (const SfxParticle& candidate : out.particles) {
                        if (candidate.emitterOrder == parentIndex) parents.push_back(&candidate);
                    }
                }
                const bool syncDeath = !pickNew && intOf(pickModule, 7, 0) != 0;
                if (parents.empty() && syncDeath) continue;
                if (!parents.empty()) {
                    const size_t pick = static_cast<size_t>(frand(params.seed, emitterIdx, i, 81)
                        * static_cast<float>(parents.size())) % parents.size();
                    const SfxParticle& parent = *parents[pick];
                    const bool syncPosition = !pickNew && intOf(pickModule, 6, 0) != 0;
                    if (syncPosition) {
                        posX = parent.x;
                        posY = parent.y;
                        posZ = parent.depth - params.zOffset;
                    } else {
                        posX += parent.x;
                        posY += parent.y;
                        posZ += parent.depth - params.zOffset;
                    }
                    const float range = pickNew ? 0.0f : std::max(0.0f, scalarOf(pickModule, 5, 0.0f));
                    if (range > 0.0f) {
                        const float a = frand(params.seed, emitterIdx, i, 82) * 2.0f * kPi;
                        const float r = std::sqrt(frand(params.seed, emitterIdx, i, 83)) * range;
                        posX += std::cos(a) * r;
                        posY += std::sin(a) * r;
                    }
                    if (!pickNew && intOf(pickModule, 1, 0) != 0) {
                        const float velocityScale = scalarOf(pickModule, 2, 1.0f);
                        vx = parent.velocityX * velocityScale;
                        vy = parent.velocityY * velocityScale;
                        vz = parent.velocityZ * velocityScale;
                    }
                    if (!pickNew && intOf(pickModule, 3, 0) != 0) {
                        rot = (parent.rotationDeg - params.nodeRotationDeg) * scalarOf(pickModule, 4, 1.0f);
                    }
                }
            }
            // TRACK / LAUNCHER_TRACK：PSS 内含的静态 TRS 先应用；外部轨迹动画由资源系统负责，
            // 当前 2D 预览无法读取时仍保留静态偏移，避免整层消失。
            auto applyTrack = [&](const PssModule* module) {
                if (module == nullptr || module->params.empty() || pss.tracks.empty()) return;
                const int trackIndex = intOf(module, 0, -1);
                if (trackIndex < 0 || trackIndex >= static_cast<int>(pss.tracks.size())) return;
                const PssTrack& track = pss.tracks[static_cast<size_t>(trackIndex)];
                posX *= track.scale[0];
                posY *= track.scale[1];
                posZ *= track.scale[2];
                const float qx = track.rotation[0], qy = track.rotation[1];
                const float qz = track.rotation[2], qw = track.rotation[3];
                const float tx = 2.0f * (qy * posZ - qz * posY);
                const float ty = 2.0f * (qz * posX - qx * posZ);
                const float tz = 2.0f * (qx * posY - qy * posX);
                posX += qw * tx + (qy * tz - qz * ty);
                posY += qw * ty + (qz * tx - qx * tz);
                posZ += qw * tz + (qx * ty - qy * tx);
                posX += track.translation[0];
                posY += track.translation[1];
                posZ += track.translation[2];
            };
            applyTrack(modLauncherTrack);
            applyTrack(modParticleTrack);
            // 特效整体随宿主节点旋转：绕发射器原点旋转最终位置
            if (params.nodeRotationDeg != 0.0f) {
                const float nr = params.nodeRotationDeg * kPi / 180.0f;
                const float nc = std::cos(nr), ns = std::sin(nr);
                const float rx4 = posX * nc - posY * ns;
                const float ry4 = posX * ns + posY * nc;
                posX = rx4;
                posY = ry4;
            }
            SfxParticle p;
            p.x = posX;
            p.y = posY;
            p.size = sizeW;
            p.sizeH = sizeHt;
            p.rotationDeg = rot;
            p.widthScale = widthScale;
            p.heightScale = heightScale;
            p.materialIndex = e.materialIndex;
            p.particleType = e.particleType;
            p.sortMode = e.sortMode;
            p.emitterOrder = emitterIdx;
            p.age = age;
            p.depth = posZ + params.zOffset;
            p.velocityX = vx;
            p.velocityY = vy;
            p.velocityZ = vz;
            p.meshShape = e.launcherType == 1 ? e.meshShape : -1;
            for (int c = 0; c < 4; c++) p.rgba[c] = rgba[c];

            // ---------------- 子UV / UV 动画 ----------------
            // 引擎口径：网格为发射器的 byHorizontal × byVertical，格子大小 (1/H, 1/V)；
            // 索引 → U = idx % H，V = idx / H（KG3D_ParticleModule.cpp:3065-3080）。
            // UVANI(28) 再在格子上叠加一个 float2 偏移（vUV = vUVBase + ani）。
            {
                const int gridH = e.horizontal > 0 ? static_cast<int>(e.horizontal) : 1;
                const int gridV = e.vertical > 0 ? static_cast<int>(e.vertical) : 1;
                float cellU = 0.0f, cellV = 0.0f;
                if (modSubUV != nullptr || modSubUVLife != nullptr) {
                    int idx = 0;
                    if (modSubUVLife != nullptr) {          // 27：索引随寿命变化
                        const PssKeyFrame* d = distOf(modSubUVLife, 0);
                        if (d != nullptr) {
                            idx = static_cast<int>(distScalar(d, lifeFrame(d, lifeT), 0.5f,
                                                              static_cast<float>(idx)));
                        }
                    } else {                                // 26：出生时索引（随机 + 发射器时间）
                        const PssKeyFrame* d = distOf(modSubUV, 0);
                        if (d != nullptr) {
                            idx = static_cast<int>(distScalar(d, startFrame(d), rnd,
                                                              static_cast<float>(idx)));
                        }
                    }
                    const int total = gridH * gridV;
                    if (total > 0) {
                        idx = ((idx % total) + total) % total;
                        cellU = static_cast<float>(idx % gridH) / gridH;
                        cellV = static_cast<float>(idx / gridH) / gridV;
                    }
                }
                float aniU = 0.0f, aniV = 0.0f;
                if (modUVAni != nullptr) {                  // 28：UV 动画偏移（随寿命）
                    const PssKeyFrame* d = distOf(modUVAni, 0);
                    if (d != nullptr) {
                        float a[2] = {0.0f, 0.0f};
                        distSample(d, lifeFrame(d, lifeT), 0.5f, a, 2);
                        aniU = a[0];
                        aniV = a[1];
                    }
                }
                p.uvU0 = cellU + aniU;
                p.uvV0 = cellV + aniV;
                p.uvU1 = p.uvU0 + 1.0f / gridH;
                p.uvV1 = p.uvV0 + 1.0f / gridV;
            }
            out.particles.push_back(p);
        }
    }
    // 引擎对半透明粒子按发射器指定的顺序排序；2D 预览用深度/年龄字段复现可观察的前后关系。
    std::stable_sort(out.particles.begin(), out.particles.end(), [](const SfxParticle& a, const SfxParticle& b) {
        const uint8_t mode = a.sortMode;
        if (mode != b.sortMode) return a.emitterOrder < b.emitterOrder;
        switch (mode) {
            case 1: // view-projection depth
            case 2: // distance to view
                return a.depth < b.depth;
            case 3: // oldest first
                return a.age > b.age;
            case 4: // newest first
                return a.age < b.age;
            default:
                return a.emitterOrder < b.emitterOrder;
        }
    });
}

} // namespace pr
