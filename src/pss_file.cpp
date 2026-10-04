// pss_file.cpp — .pss（PARSYS）粒子文件解析实现
#include "pss_file.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {

namespace {

// ---------------- 字节读取 ----------------
struct Reader {
    const uint8_t* p = nullptr;
    size_t n = 0;
    size_t pos = 0;
    bool bad = false;

    bool need(size_t k) {
        if (bad || pos + k > n) { bad = true; return false; }
        return true;
    }
    uint32_t u32() {
        if (!need(4)) return 0;
        uint32_t v = static_cast<uint32_t>(p[pos]) | (static_cast<uint32_t>(p[pos + 1]) << 8)
            | (static_cast<uint32_t>(p[pos + 2]) << 16) | (static_cast<uint32_t>(p[pos + 3]) << 24);
        pos += 4;
        return v;
    }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    float f32() {
        uint32_t v = u32();
        float f = 0.0f;
        std::memcpy(&f, &v, 4);
        return f;
    }
    uint8_t u8() {
        if (!need(1)) return 0;
        return p[pos++];
    }
    void skip(size_t k) { if (need(k)) pos += k; }
    bool bytes(size_t k, const uint8_t*& out) {
        if (!need(k)) return false;
        out = p + pos;
        pos += k;
        return true;
    }
};

// ---------------- 编码转换 ----------------
// .pss 内的路径串是 GBK（与 prefab 的 UTF-8 不同），需转成 UTF-8 才能用于文件访问。
std::string gbkToUtf8(const char* data, size_t len) {
    std::string raw(data, len);
    // 去掉 NUL 及其后内容
    const size_t nul = raw.find('\0');
    if (nul != std::string::npos) raw.resize(nul);
#ifdef _WIN32
    if (raw.empty()) return raw;
    const int wlen = MultiByteToWideChar(936, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wlen <= 0) return raw;
    std::wstring wide(static_cast<size_t>(wlen), 0);
    MultiByteToWideChar(936, 0, raw.data(), static_cast<int>(raw.size()), &wide[0], wlen);
    const int u8len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, nullptr, 0, nullptr, nullptr);
    if (u8len <= 0) return raw;
    std::string out(static_cast<size_t>(u8len), 0);
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, &out[0], u8len, nullptr, nullptr);
    return out;
#else
    return raw;
#endif
}

std::string trimFixed(const char* data, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && data[len] != '\0') len++;
    return gbkToUtf8(data, len);
}

// ---------------- 分布（关键帧） ----------------
int distributionComponents(int classId) {
    switch (classId) {
        case 0: return 1;    // FLOAT
        case 1: return 1;    // DWORD
        case 2: return 2;    // VECTOR2
        case 3: return 3;    // VECTOR3
        case 4: return 4;    // QUATERNION
        case 5: return 4;    // COLOR
        case 6: return 2;    // RANDOM_FLOAT
        case 7: return 4;    // RANDOM_VECTOR2
        case 8: return 6;    // RANDOM_VECTOR3
        case 9: return 8;    // RANDOM_COLOR
        case 10: return 2;   // RANDOM_DWORD
        case 11: return 8;   // RANDOM_QUATERNION
        default: return -1;  // 未知
    }
}

bool readDistribution(Reader& r, PssKeyFrame& d) {
    d.classId = r.i32();
    d.readLine = r.i32() != 0;
    d.startFrame = r.i32();
    d.endFrame = r.i32();
    if (r.bad) return false;
    const int comps = distributionComponents(d.classId);
    if (comps < 0) return false;
    const int count = d.frameCount();
    if (count <= 0 || count > 200000) return false;
    d.stride = std::max(4, comps);
    d.values.assign(static_cast<size_t>(count) * static_cast<size_t>(d.stride), 0.0f);
    for (int i = 0; i < count; i++) {
        for (int c = 0; c < comps; c++) {
            d.values[static_cast<size_t>(i) * static_cast<size_t>(d.stride) + c] = r.f32();
        }
    }
    if (r.bad) return false;
    if (d.readLine) {
        d.lines.resize(static_cast<size_t>(count));
        for (int i = 0; i < count; i++) d.lines[static_cast<size_t>(i)] = r.u8();
    }
    return !r.bad;
}

// PARSYS_CLASS_TYPE::PARSYS_CT_LAUNCHER_SPAWN_BURST —— 唯一不走通用参数化编码的模块
constexpr uint32_t kPssModuleSpawnBurst = 10;

bool readModule(Reader& r, PssModule& m) {
    m.type = r.u32();
    if (r.bad) return false;
    if (m.type == kPssModuleSpawnBurst) {
        const uint32_t count = r.u32();
        if (r.bad || count > 200000) return false;
        m.bursts.reserve(count);
        for (uint32_t i = 0; i < count; i++) {
            PssSpawnBurst burst;
            burst.startTime = r.f32();
            burst.countLow = r.i32();
            burst.countHigh = r.i32();
            if (r.bad) return false;
            m.bursts.push_back(burst);
        }
        return !r.bad;
    }
    const uint32_t numElems = r.u32();
    if (r.bad || numElems > 4096) return false;
    for (uint32_t i = 0; i < numElems; i++) {
        const uint32_t pt = r.u32();
        PssParam p;
        p.type = pt;
        if (pt == kPssParamDistribution) {
            if (!readDistribution(r, p.dist)) return false;
        } else if (pt >= kPssParamFloat && pt <= kPssParamDword) {
            p.scalar = r.f32();
            std::memcpy(&p.intValue, &p.scalar, 4);
            p.scalar = p.type == kPssParamFloat ? p.scalar : static_cast<float>(p.intValue);
        } else if (pt == kPssParamString) {
            const uint32_t len = r.u32();
            if (r.bad || len > 100000) return false;
            const uint8_t* b = nullptr;
            if (!r.bytes(len, b)) return false;
            p.str.assign(reinterpret_cast<const char*>(b), len);
        } else {
            return false;   // FLOAT2/3/4 不在模块参数编码中出现
        }
        m.params.push_back(std::move(p));
    }
    return !r.bad;
}

// ---------------- 元素块 ----------------
bool readGeneral(Reader& r, uint32_t offset, PssFile& out) {
    r.pos = offset;
    r.skip(5 * 4);              // float fLodDistance[5]
    r.skip(4);                  // int nNumLodLevel
    r.skip(5);                  // 5 个 BYTE 标志
    out.maxParticle = r.u32();
    for (int i = 0; i < 3; i++) out.aabbMax[i] = r.f32();
    for (int i = 0; i < 3; i++) out.aabbMin[i] = r.f32();
    const int32_t noPost = r.i32();
    out.noPostRender = noPost != 0;
    return !r.bad;
}

bool readTrack(const Reader& file, uint32_t offset, uint32_t length, PssFile& out) {
    // KG3D_PARSYS_TRACK_BLOCK：固定路径 128 字节、元素数、静态 TRS、interval、timeScale。
    constexpr uint32_t kTrackBlockSize = 220;
    if (length < kTrackBlockSize || static_cast<size_t>(offset) + kTrackBlockSize > file.n) {
        out.warnings.push_back("轨迹块长度异常，已跳过");
        return false;
    }
    const uint8_t* base = file.p + offset;
    PssTrack track;
    track.path = trimFixed(reinterpret_cast<const char*>(base), 128);
    Reader r = file;
    r.pos = offset + 128;
    r.u32(); // dwElementNum；外部轨迹文件的子元素不在 PSS 中展开
    for (int i = 0; i < 3; i++) track.translation[i] = r.f32();
    r.skip(3 * 4); // scaling center
    r.skip(4 * 4); // scaling rotation
    for (int i = 0; i < 3; i++) track.scale[i] = r.f32();
    r.skip(3 * 4); // rotation center
    for (int i = 0; i < 4; i++) track.rotation[i] = r.f32();
    r.skip(4); // interval
    track.timeScale = r.f32();
    if (r.bad) return false;
    out.tracks.push_back(std::move(track));
    return true;
}

// 在一段内存里扫描字符串：返回所有「看起来像资源路径」的候选（GBK→UTF-8）。
bool isImagePath(const std::string& s) {
    auto ends = [&](const char* ext) {
        const size_t n = std::strlen(ext);
        if (s.size() < n) return false;
        for (size_t i = 0; i < n; i++) {
            const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(s[s.size() - n + i])));
            if (a != ext[i]) return false;
        }
        return true;
    };
    return ends(".tga") || ends(".dds") || ends(".png") || ends(".tif") || ends(".jpg")
        || ends(".bmp");
}

// 收集实例包内所有「贴图资源」路径，按出现顺序（颜色贴图在前、通道贴图在后）。
void scanStrings(const uint8_t* data, size_t len, std::vector<std::string>& textures,
                 std::string& defineName) {
    size_t i = 0;
    while (i < len) {
        // 字符串起点：可打印且非 NUL
        if (data[i] == 0 || data[i] < 0x20) { i++; continue; }
        size_t j = i;
        while (j < len && data[j] != 0 && data[j] >= 0x20) j++;
        const size_t slen = j - i;
        if (slen >= 5 && slen < 512) {
            std::string s = gbkToUtf8(reinterpret_cast<const char*>(data + i), slen);
            const bool hasSep = s.find('\\') != std::string::npos || s.find('/') != std::string::npos;
            if (hasSep && isImagePath(s)) {
                if (std::find(textures.begin(), textures.end(), s) == textures.end()) {
                    textures.push_back(s);
                }
            } else if (hasSep && defineName.empty()) {
                auto lowerEnds = [&](const char* ext) {
                    std::string t = s;
                    for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    const size_t n = std::strlen(ext);
                    return t.size() >= n && t.compare(t.size() - n, n, ext) == 0;
                };
                if (lowerEnds(".json") || lowerEnds(".jsondef") || lowerEnds(".mtl")
                    || lowerEnds(".fx") || lowerEnds(".fx5")) {
                    defineName = s;
                }
            }
        }
        i = j + 1;
    }
}

bool readMaterial(const Reader& file, uint32_t version, uint32_t offset, uint32_t length,
                  PssFile& out) {
    PssMaterial mat;
    const bool hasMtlHead = version >= 0x00010001u;
    uint32_t inspackOff = offset;
    uint32_t inspackLen = length;
    if (hasMtlHead) {
        Reader h = file;
        h.pos = offset;
        const uint32_t mtlBufferOffset = h.u32();
        const uint32_t mtlDistSizeOffset = h.u32();
        h.u32();   // reserve
        if (!h.bad && mtlDistSizeOffset > mtlBufferOffset
            && mtlBufferOffset <= length && mtlDistSizeOffset <= length) {
            inspackOff = offset + mtlBufferOffset;
            inspackLen = mtlDistSizeOffset - mtlBufferOffset;
        }
    }
    const uint8_t* base = file.p;
    if (inspackLen > 0 && static_cast<size_t>(inspackOff) + inspackLen <= file.n) {
        std::vector<std::string> textures;
        scanStrings(base + inspackOff, inspackLen, textures, mat.defineName);
        mat.textureFiles = std::move(textures);
        if (!mat.textureFiles.empty()) mat.textureFile = mat.textureFiles.front();
    }
    if (mat.textureFiles.empty() && mat.defineName.empty()) {
        out.warnings.push_back("材质块未解析出贴图/材质名");
    }
    out.materials.push_back(std::move(mat));
    return true;
}

bool readLauncher(const Reader& file, uint32_t offset, uint32_t length, PssFile& out,
                  std::string& err) {
    (void)length;
    constexpr uint32_t kLauncherBlockSize = 396;
    if (static_cast<size_t>(offset) + kLauncherBlockSize > file.n) {
        err = "launcher 块越界";
        return false;
    }
    const uint8_t* base = file.p + offset;
    PssEmitter e;
    e.name = trimFixed(reinterpret_cast<const char*>(base), 260);
    Reader r = file;
    r.pos = offset + 260;
    e.id = r.u32();
    e.launcherType = r.u8();
    e.motionType = r.u8();
    e.spawnMode = r.u8();
    e.horizontal = r.u8();   // byHorizontal（子UV 网格列数）
    e.vertical = r.u8();     // byVertical（子UV 网格行数）
    e.faceType = r.u8();
    e.particleType = r.u8();
    e.sortMode = r.u8();
    r.skip(5 * 4);   // fLod[5]
    e.materialIndex = r.i32();
    e.numModules = r.u32();
    r.u32();         // bPreCompute
    e.numPlay = r.i32();
    e.durationTime = r.f32();
    e.delayTime = r.f32();
    r.skip(8);       // JX3_HD_DATA union
    r.u8();          // byParticleScaleType
    r.u8();          // byParticleEvent
    r.u8();          // byMobileLauncher
    r.u8();          // reserved
    r.skip(4 * 4);   // fMoblieLod[4]
    r.skip(13 * 4);  // dwReserved[13]
    if (r.bad) {
        err = "launcher 块读取失败";
        return false;
    }
    bool modulesOk = true;
    for (uint32_t i = 0; i < e.numModules; i++) {
        PssModule m;
        if (!readModule(r, m)) {
            out.warnings.push_back("发射器「" + e.name + "」的模块解析中断（不支持的模块类型）");
            modulesOk = false;
            break;
        }
        e.modules.push_back(std::move(m));
    }
    // mesh 粒子：扩展尾部是 KG3D_PARSYS_MESH_DATA（引擎 KG3D_ParticleLauncher.cpp:1053-1058
    // 把 dwExLength/pByte 交给 launcher 的 ReadData）。仅在模块解析完整时位置才可信。
    if (modulesOk && e.launcherType == 1) {
        constexpr size_t kMeshDataSize = 628;   // 260+260+4*7+4+4*3+64
        const size_t tailStart = r.pos;
        const size_t elemEnd = static_cast<size_t>(offset) + length;
        if (tailStart + kMeshDataSize <= elemEnd && elemEnd <= file.n) {
            const uint8_t* t = file.p + tailStart;
            e.meshName = trimFixed(reinterpret_cast<const char*>(t), 260);
            const uint8_t* f = t + 520;
            auto rd32 = [](const uint8_t* p) {
                return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8)
                    | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
            };
            auto rdf = [&](const uint8_t* p) {
                const uint32_t v = rd32(p);
                float o = 0.0f;
                std::memcpy(&o, &v, 4);
                return o;
            };
            e.meshShape = static_cast<int>(rd32(f));       // eType
            e.meshRadius1 = rdf(f + 12);                 // fRadius1（跳过 nSlices/nStacks）
            e.meshRadius2 = rdf(f + 16);                 // fRadius2
            e.meshHeight = rdf(f + 20);                  // fHeight
            e.hasMeshData = true;
        }
    }
    out.emitters.push_back(std::move(e));
    return true;
}

} // namespace

void PssKeyFrame::sampleN(float frame, float* out, int n) const {
    for (int c = 0; c < n; c++) out[c] = 0.0f;
    const int count = frameCount();
    if (count <= 0 || values.empty() || n <= 0) return;
    const size_t stride = static_cast<size_t>(std::max(4, this->stride));
    const int chans = std::min(n, static_cast<int>(stride));
    const float f = frame - static_cast<float>(startFrame);
    size_t i0 = 0;
    size_t i1 = 0;
    float t = 0.0f;
    if (f <= 0.0f || count == 1) {
        i0 = i1 = 0;
    } else if (f >= static_cast<float>(count - 1)) {
        i0 = i1 = static_cast<size_t>(count - 1);
    } else {
        const int a = static_cast<int>(std::floor(f));
        i0 = static_cast<size_t>(a);
        i1 = static_cast<size_t>(std::min(a + 1, count - 1));
        t = f - static_cast<float>(a);
    }
    // 引擎的每帧 liner 标记决定当前段是否插值；标记为 0 时保持起始帧。
    if (readLine && !lines.empty() && i0 < lines.size() && lines[i0] == 0) t = 0.0f;
    // Quaternion 关键帧使用球面插值，而不是逐通道线性插值。
    if (classId == 4 && chans >= 4 && i0 != i1 && t > 0.0f) {
        float a[4], b[4];
        for (int c = 0; c < 4; c++) {
            a[c] = values[i0 * stride + c];
            b[c] = values[i1 * stride + c];
        }
        float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
        if (dot < 0.0f) {
            dot = -dot;
            for (float& v : b) v = -v;
        }
        float q[4];
        if (dot > 0.9995f) {
            for (int c = 0; c < 4; c++) q[c] = a[c] + (b[c] - a[c]) * t;
        } else {
            const float theta = std::acos(std::max(-1.0f, std::min(1.0f, dot)));
            const float sinTheta = std::sin(theta);
            const float wa = std::sin((1.0f - t) * theta) / sinTheta;
            const float wb = std::sin(t * theta) / sinTheta;
            for (int c = 0; c < 4; c++) q[c] = a[c] * wa + b[c] * wb;
        }
        const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        for (int c = 0; c < 4; c++) out[c] = len > 1e-6f ? q[c] / len : q[c];
        for (int c = 4; c < chans; c++) {
            out[c] = values[i0 * stride + c] * (1.0f - t) + values[i1 * stride + c] * t;
        }
        return;
    }
    for (int c = 0; c < chans; c++) {
        out[c] = values[i0 * stride + c] * (1.0f - t) + values[i1 * stride + c] * t;
    }
}

const PssModule* PssEmitter::module(uint32_t type) const {
    for (const PssModule& m : modules) {
        if (m.type == type) return &m;
    }
    return nullptr;
}

bool loadPssFile(const std::string& path, PssFile& out, std::string& err) {
    FILE* f = nullptr;
#ifdef _WIN32
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), static_cast<int>(path.size()),
                                         nullptr, 0);
    if (wlen > 0) {
        std::wstring wide(static_cast<size_t>(wlen), 0);
        MultiByteToWideChar(CP_UTF8, 0, path.c_str(), static_cast<int>(path.size()), &wide[0], wlen);
        f = _wfopen(wide.c_str(), L"rb");
    }
#else
    f = std::fopen(path.c_str(), "rb");
#endif
    if (f == nullptr) {
        err = "无法打开 .pss: " + path;
        return false;
    }
    std::vector<uint8_t> data;
    {
        std::fseek(f, 0, SEEK_END);
        const long size = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (size <= 0 || size > 64 * 1024 * 1024) {
            std::fclose(f);
            err = "pss 文件大小异常";
            return false;
        }
        data.resize(static_cast<size_t>(size));
        const size_t got = std::fread(data.data(), 1, data.size(), f);
        std::fclose(f);
        if (got != data.size()) {
            err = "pss 读取不完整";
            return false;
        }
    }

    Reader file{data.data(), data.size(), 0, false};
    const uint32_t id = file.u32();
    const uint32_t version = file.u32();
    file.u32();   // dwFileLength
    const uint32_t elementNum = file.u32();
    if (id != 0x00524150u /* 'P','A','R','\0' */) {
        err = "不是有效的 pss（魔数不符）";
        return false;
    }
    if (file.bad || elementNum > 4096) {
        err = "pss 头损坏";
        return false;
    }
    out.version = version;

    struct Elem { uint32_t id, offset, length; };
    std::vector<Elem> elems;
    for (uint32_t i = 0; i < elementNum; i++) {
        Elem e;
        e.id = file.u32();
        e.offset = file.u32();
        e.length = file.u32();
        if (file.bad) { err = "pss 元素表损坏"; return false; }
        elems.push_back(e);
    }

    for (const Elem& e : elems) {
        if (static_cast<size_t>(e.offset) + e.length > data.size()) {
            out.warnings.push_back("元素越界，已跳过");
            continue;
        }
        switch (e.id) {
            case 0: readGeneral(file, e.offset, out); break;
            case 1: readMaterial(file, version, e.offset, e.length, out); break;
            case 2:
                if (!readLauncher(file, e.offset, e.length, out, err)) return false;
                break;
            case 3:
                out.hasTrack = true;
                readTrack(file, e.offset, e.length, out);
                break;
            case 4: out.hasCameraShake = true; break;
            case 5: out.hasMesh = true; break;
            case 6: out.hasParticleKindExt = true; break;
            default: break;
        }
    }
    out.ok = true;
    return true;
}

} // namespace pr
