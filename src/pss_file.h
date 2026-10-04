#pragma once
// pss_file.h — JX3 粒子特效文件（.pss / PARSYS）解析器
//
// 仅供 SFX 近似预览使用：把 .pss 二进制按引擎口径（KG3D_ParticleFileData）拆成
// 「通用信息 / 材质 / 发射器 + 模块参数」，供 particle_sim 做近似模拟。
//
// 字节布局依据怀旧版 DX11 引擎（KG3D_* 模块集）：
//   - KG3D_ParticleFileData.cpp（头/元素表/GENERAL/MATERIAL/LAUNCHER）
//   - KG3D_ParticleModule.cpp（模块参数化序列化）
//   - KG3D_ParticleDistribution.cpp / KG3D_KeyFrame.h（关键帧分布）
//   - KG3D_MaterialInstancePack.cpp / KG3D_MaterialFileInfo.h（材质实例包）
//
// 说明：本文件是**独立重实现**，不链接也不包含任何引擎源码；对无法确证或引擎自身
// 都不支持的模块（如 UIBOUND）只做「标记 + 跳过」，不猜测布局。
#include <cstdint>
#include <string>
#include <vector>

namespace pr {

// 引擎 PARSYS_PARTICLE_PARAM_TYPE（模块参数类型）
enum PssParamType : uint32_t {
    kPssParamDistribution = 0,
    kPssParamFloat = 1,
    kPssParamBool = 2,
    kPssParamInt = 3,
    kPssParamDword = 4,
    kPssParamFloat2 = 5,
    kPssParamFloat3 = 6,
    kPssParamFloat4 = 7,
    kPssParamString = 8,
};

// 一条关键帧分布（PARSYS_DISTRIBUTION_*）。值统一按最多 4 个 float 存，
// 标量类分布只用 values[0]。
struct PssKeyFrame {
    int classId = -1;              // PARSYS_DISTRIBUTION_DATA_TYPE
    int startFrame = 0;
    int endFrame = 0;
    bool readLine = false;
    int stride = 4;                // 每帧 float 槽位数（>= 该分布的通道数，至少 4）
    std::vector<float> values;     // 长度 = frameCount * stride
    std::vector<uint8_t> lines;    // 每帧 1 字节插值标志（readLine 时）

    int frameCount() const { return endFrame - startFrame + 1; }
    // 按帧号取最多 n 个通道（范围内线性插值；越界取端点）。n 上限为 stride。
    void sampleN(float frame, float* out, int n) const;
    // 按帧号取 4 通道值（范围内线性插值；越界取端点）
    void sample(float frame, float out[4]) const { sampleN(frame, out, 4); }
    // 取标量（取 values[0] 通道）
    float scalarAt(float frame) const {
        float v[4];
        sample(frame, v);
        return v[0];
    }
};

// 一个模块参数
struct PssParam {
    uint32_t type = kPssParamDistribution;
    PssKeyFrame dist;              // type == kPssParamDistribution 时有效
    float scalar = 0.0f;           // FLOAT / BOOL / INT / DWORD（浮点解释）
    int32_t intValue = 0;          // INT / DWORD / BOOL 的整数原值
    std::string str;               // STRING
};

struct PssSpawnBurst {
    float startTime = 0.0f;
    int32_t countLow = 0;
    int32_t countHigh = 0;
};

// 一个模块（发射器参数项）。type 为 PARSYS_CLASS_TYPE。
struct PssModule {
    uint32_t type = 0;
    std::vector<PssParam> params;
    std::vector<PssSpawnBurst> bursts; // SPAWN_BURST 的自定义数据
};

// 发射器（LAUNCHER 元素）
struct PssEmitter {
    std::string name;
    uint32_t id = 0;
    uint8_t launcherType = 0;      // PARSYS_LAUNCHER_TYPE（0=普通粒子）
    uint8_t motionType = 0;
    uint8_t spawnMode = 0;
    uint8_t horizontal = 1;        // byHorizontal：子UV 网格列数（引擎保证 >0）
    uint8_t vertical = 1;          // byVertical：子UV 网格行数
    uint8_t faceType = 0;          // PARSYS_PARTICLE_FACETYPE
    uint8_t particleType = 0;      // PARSYS_PARTICLE_TYPE
    uint8_t sortMode = 0;
    int32_t materialIndex = -1;
    uint32_t numModules = 0;
    int32_t numPlay = 0;
    float durationTime = 0.0f;
    float delayTime = 0.0f;
    // mesh 粒子（launcherType==1）的自有几何数据（来自元素扩展尾部 KG3D_PARSYS_MESH_DATA）
    bool hasMeshData = false;
    int meshShape = -1;            // PARSYS_PARTICLE_MESH_SHAPE
    float meshRadius1 = 0.0f;      // PANEL/PANEL_XY/BOX/… 的宽
    float meshRadius2 = 0.0f;      // 深/高
    float meshHeight = 0.0f;
    std::string meshName;
    std::vector<PssModule> modules;

    // 便捷取模块（无则 nullptr）
    const PssModule* module(uint32_t type) const;
};

// 材质（MATERIAL 元素）。approximate 预览只需要「贴图 + 混合」。
struct PssMaterial {
    std::string defineName;        // 材质定义路径（szDefineName）
    std::string textureFile;       // 第一张贴图（颜色层）资源路径
    // 该材质的全部贴图层，按实例包内的顺序（颜色贴图在前，通道贴图在后）
    std::vector<std::string> textureFiles;
    int blendModeOverride = -1;    // RS dwBlendMode（仅 bOverWriteRS 时，否则 -1）
    int renderStateFlags = 0;
};

struct PssTrack {
    std::string path;
    float translation[3] = {0.0f, 0.0f, 0.0f};
    float scale[3] = {1.0f, 1.0f, 1.0f};
    float rotation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float timeScale = 1.0f;
};

struct PssFile {
    uint32_t version = 0;
    bool ok = false;
    // GENERAL
    bool noPostRender = false;
    uint32_t maxParticle = 0;
    float aabbMin[3] = {0.0f, 0.0f, 0.0f};
    float aabbMax[3] = {0.0f, 0.0f, 0.0f};
    // 其它元素存在性（近似预览无法还原，仅用于提示）
    bool hasTrack = false;
    bool hasCameraShake = false;
    bool hasMesh = false;
    bool hasParticleKindExt = false;
    std::vector<PssTrack> tracks;

    std::vector<PssMaterial> materials;
    std::vector<PssEmitter> emitters;
    std::vector<std::string> warnings;
};

// 读取并解析 .pss；ok=false 时 err 给出原因（文件损坏 / 不支持的模块等）。
bool loadPssFile(const std::string& path, PssFile& out, std::string& err);

} // namespace pr
