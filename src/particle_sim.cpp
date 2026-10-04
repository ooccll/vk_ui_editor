// particle_sim.cpp — .pss 发射器/模块的近似 CPU 模拟实现
#include "particle_sim.h"

#include <algorithm>
#include <cmath>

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

// 采样一个分布到 out[0..outN-1]；RANDOM_* 类按 value + offset*rand 合成，其余原样。
void distSample(const PssKeyFrame* d, float frame, float rnd, float* out, int outN) {
    for (int c = 0; c < outN; c++) out[c] = 0.0f;
    if (d == nullptr) return;
    float v[8];
    d->sampleN(frame, v, 8);
    switch (d->classId) {
        case 6:   // RANDOM_FLOAT: value, offset
        case 10:  // RANDOM_DWORD
        case 2:   // VECTOR2
            if (outN > 0) out[0] = (d->classId == 6 || d->classId == 10) ? v[0] + v[1] * rnd : v[0];
            if (outN > 1) out[1] = v[1];
            break;
        case 7:   // RANDOM_VECTOR2: value2, offset2
            if (outN > 0) out[0] = v[0] + v[2] * rnd;
            if (outN > 1) out[1] = v[1] + v[3] * rnd;
            break;
        case 8:   // RANDOM_VECTOR3: value3, offset3
            if (outN > 0) out[0] = v[0] + v[3] * rnd;
            if (outN > 1) out[1] = v[1] + v[4] * rnd;
            if (outN > 2) out[2] = v[2] + v[5] * rnd;
            break;
        case 9:   // RANDOM_COLOR: value4, offset4
            for (int c = 0; c < outN && c < 4; c++) out[c] = v[c] + v[4 + c] * rnd;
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
        case kPssModRotationZ:
        case kPssModRotationLifetime:
        case kPssModSubUV:
        case kPssModSubUVLifetime:
        case kPssModUVAni:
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

// 从四元数提取绕 Z 的旋转角（近似：仅用于把 2D 发射方向转正）
float quatZAngle(const PssKeyFrame* d, float rnd) {
    if (d == nullptr) return 0.0f;
    float v[4];
    distSample(d, static_cast<float>(d->startFrame), rnd, v, 4);
    // v = (x, y, z, w)
    return 2.0f * std::atan2(v[2], v[3]);
}

} // namespace

void simulatePss(const PssFile& pss, const SfxSimParams& params, SfxSimResult& out) {
    const float t = std::max(0.0f, params.timeSeconds);
    for (size_t ei = 0; ei < pss.emitters.size(); ei++) {
        const PssEmitter& e = pss.emitters[ei];
        const int emitterIdx = static_cast<int>(ei);

        // 非普通粒子（mesh/beam/trail/meteor/decal/pointlight…）无法用公告板近似
        if (e.launcherType != 0) {
            addUnsupported(out, 0xFFFF0000u | e.launcherType);
            continue;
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
        const PssModule* modRot = e.module(kPssModRotationZ);
        const PssModule* modRotLife = e.module(kPssModRotationLifetime);
        const PssModule* modShape = nullptr;
        for (uint32_t shapeType : {kPssModShapeSphere, kPssModShapeRectangle, kPssModShapeCirque,
                                   kPssModShapeCylinder, kPssModShapePoint}) {
            if (e.module(shapeType) != nullptr) { modShape = e.module(shapeType); break; }
        }
        const PssModule* modTrans = e.module(kPssModTranslation);
        const PssModule* modRotL = e.module(kPssModRotation);
        const PssModule* modScale = e.module(kPssModScale);
        const PssModule* modSubUV = e.module(kPssModSubUV);
        const PssModule* modSubUVLife = e.module(kPssModSubUVLifetime);

        // 发射速率（粒子/秒）
        float rate = 0.0f;
        if (modSpawnRate != nullptr) {
            rate = distScalar(distOf(modSpawnRate, 0), static_cast<float>(distOf(modSpawnRate, 0)
                ? distOf(modSpawnRate, 0)->startFrame : 0), frand(params.seed, emitterIdx, 0, 1), 0.0f);
        }
        float emitEnd = e.durationTime;
        if (modSpawnAmount != nullptr) {
            const float start = scalarOf(modSpawnAmount, 0, 0.0f);
            const float end = scalarOf(modSpawnAmount, 1, e.durationTime);
            const int amount = intOf(modSpawnAmount, 2, 0);
            const float span = std::max(0.001f, end - start);
            rate = static_cast<float>(amount) / span;
            emitEnd = end;
        }
        if (emitEnd <= 0.0f) emitEnd = 1.0f;
        rate = std::max(0.0f, std::min(rate, kMaxRate));
        if (rate <= 0.0f) continue;

        // 发射器偏移/旋转/缩放（近似：取分布常量值）
        float trans[4] = {0, 0, 0, 0};
        if (modTrans != nullptr) {
            distSample(distOf(modTrans, 0), static_cast<float>(distOf(modTrans, 0)
                ? distOf(modTrans, 0)->startFrame : 0), 0.5f, trans, 3);
        }
        float scaleV[4] = {1, 1, 1, 1};
        if (modScale != nullptr) {
            distSample(distOf(modScale, 0), static_cast<float>(distOf(modScale, 0)
                ? distOf(modScale, 0)->startFrame : 0), 0.5f, scaleV, 3);
        }
        const float yaw = quatZAngle(distOf(modRotL, 0), 0.5f);
        const float cosY = std::cos(yaw);
        const float sinY = std::sin(yaw);
        (void)modShape;
        (void)modSizeLife;

        const int count = static_cast<int>(std::ceil(rate * emitEnd)) + 1;
        const int cap = std::min(count, kMaxParticles);
        for (int i = 0; i < cap; i++) {
            const float birth = static_cast<float>(i) / rate;
            const float rnd = frand(params.seed, emitterIdx, i, 7);
            const float life = std::max(0.001f,
                std::min(kMaxLife, distScalar(distOf(modLife, 0), static_cast<float>(
                    distOf(modLife, 0) ? distOf(modLife, 0)->startFrame : 0), rnd, 1.0f)));
            const float age = t - birth - e.delayTime;
            if (age < 0.0f || age >= life) continue;
            const float lifeT = age / life;

            // 尺寸：SIZE 的 m_vSize（vector3，取 x）；再乘寿命缩放曲线
            float size = 20.0f;
            if (modSize != nullptr) {
                const PssKeyFrame* d = distOf(modSize, 1);
                size = distScalar(d, static_cast<float>(d ? d->startFrame : 0), rnd, size);
                if (size <= 0.0f) size = 20.0f;
            }
            float sizeMul = 1.0f;
            if (modSizeScale != nullptr) {
                const PssKeyFrame* d = distOf(modSizeScale, 1);
                if (d != nullptr) {
                    const float frame = static_cast<float>(d->startFrame)
                        + (d->endFrame - d->startFrame) * lifeT;
                    sizeMul = distScalar(d, frame, 0.5f, 1.0f);
                }
            }
            size *= sizeMul;

            // 颜色：初始色 × 寿命颜色
            float rgba[4] = {1.0f, 1.0f, 1.0f, 1.0f};
            if (modColor != nullptr) {
                distSample(distOf(modColor, 0), static_cast<float>(distOf(modColor, 0)
                    ? distOf(modColor, 0)->startFrame : 0), rnd, rgba, 4);
            }
            float lifeCol[4] = {1, 1, 1, 1};
            if (modColorLife != nullptr) {
                const PssKeyFrame* d = distOf(modColorLife, 0);
                if (d != nullptr) {
                    const float frame = static_cast<float>(d->startFrame)
                        + (d->endFrame - d->startFrame) * lifeT;
                    distSample(d, frame, 0.5f, lifeCol, 4);
                }
            }
            for (int c = 0; c < 4; c++) {
                rgba[c] = std::max(0.0f, std::min(1.0f, rgba[c] * lifeCol[c]));
            }

            // 速度：速度大小 ± 偏移；方向近似取随机单位向量
            float speed = 0.0f;
            if (modVel != nullptr) {
                const PssKeyFrame* d = distOf(modVel, 1);
                speed = distScalar(d, static_cast<float>(d ? d->startFrame : 0), rnd,
                                   scalarOf(modVel, 1, 0.0f));
            }
            const float theta = frand(params.seed, emitterIdx, i, 11) * 2.0f * kPi;
            const float phi = (frand(params.seed, emitterIdx, i, 12) - 0.5f) * kPi;
            float vx = std::cos(phi) * std::cos(theta) * speed;
            float vy = std::sin(phi) * speed;
            float vz = std::cos(phi) * std::sin(theta) * speed;
            (void)vz;

            // 旋转：ROTATION_LIFETIME 曲线值（近似按度）
            float rot = 0.0f;
            if (modRotLife != nullptr) {
                const PssKeyFrame* d = distOf(modRotLife, 0);
                if (d != nullptr) {
                    const float frame = static_cast<float>(d->startFrame)
                        + (d->endFrame - d->startFrame) * lifeT;
                    rot = distScalar(d, frame, rnd, 0.0f);
                }
            } else if (modRot != nullptr) {
                rot = distScalar(distOf(modRot, 0), static_cast<float>(distOf(modRot, 0)
                    ? distOf(modRot, 0)->startFrame : 0), rnd, 0.0f);
            }

            // 起始位置：发射器偏移 + 形状随机
            float px = trans[0] * scaleV[0];
            float py = trans[1] * scaleV[1];
            if (modShape != nullptr) {
                if (modShape->type == kPssModShapeSphere) {
                    const float radius = scalarOf(modShape, 2, 0.0f);
                    const float r = radius * std::cbrt(frand(params.seed, emitterIdx, i, 3));
                    px += r * std::cos(phi) * std::cos(theta);
                    py += r * std::sin(phi);
                } else if (modShape->type == kPssModShapeRectangle) {
                    px += (frand(params.seed, emitterIdx, i, 4) - 0.5f) * scalarOf(modShape, 0, 0.0f);
                    py += (frand(params.seed, emitterIdx, i, 5) - 0.5f) * scalarOf(modShape, 1, 0.0f);
                } else if (modShape->type == kPssModShapeCirque) {
                    const float rr = scalarOf(modShape, 1, 0.0f);
                    px += rr * std::cos(theta);
                    py += rr * std::sin(theta);
                }
            }
            // 发射器旋转（绕 Z）
            const float rx = px * cosY - py * sinY;
            const float ry = px * sinY + py * cosY;
            // 位置 = 起点 + 速度 × 存活时间
            SfxParticle p;
            p.x = rx + vx * age;
            p.y = ry + vy * age;
            p.size = size;
            p.rotationDeg = rot;
            for (int c = 0; c < 4; c++) p.rgba[c] = rgba[c];

            // 子 UV（若给出总数则按方阵切分）
            if (modSubUV != nullptr) {
                const int total = std::max(1, intOf(modSubUV, 0, 1));
                int cols = std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(total)))));
                p.subCols = cols;
                p.subRows = std::max(1, (total + cols - 1) / cols);
                int idx = 0;
                if (modSubUVLife != nullptr) {
                    const PssKeyFrame* d = distOf(modSubUVLife, 0);
                    if (d != nullptr) {
                        const float frame = static_cast<float>(d->startFrame)
                            + (d->endFrame - d->startFrame) * lifeT;
                        idx = std::max(0, std::min(total - 1,
                            static_cast<int>(distScalar(d, frame, 0.5f, 0.0f))));
                    }
                }
                p.subU = idx % cols;
                p.subV = idx / cols;
            }
            out.particles.push_back(p);
        }
    }
}

} // namespace pr