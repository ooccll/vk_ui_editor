// sfx_render.cpp — SFX 预览资源解析与缓存实现
#include "sfx_render.h"

#include "asset_index.h"
#include "third_party/nlohmann/json.hpp"

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {

namespace {

std::mutex g_cacheMutex;
std::map<std::string, std::shared_ptr<const SfxAssets>> g_cache;

std::string normalizeRel(const std::string& rel) {
    std::string s = rel;
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    while (!s.empty() && (s.front() == '/' || s.front() == ' ')) s.erase(s.begin());
    return s;
}

bool equalsIgnoreCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

std::string joinRoot(const std::string& root, const std::string& rel) {
    if (root.empty()) return rel;
    const std::string r = normalizeRel(root);
    const std::string s = normalizeRel(rel);
    if (r.empty()) return s;
    // 常见误用兜底：数据根填成了 .../client/data（末段 data），而 .pss 内的路径已以 data/ 开头，
    // 直接拼接会得到 .../data/data/...。若数据根末段与相对路径首段同名，去掉重复的一段。
    const size_t rootSlash = r.find_last_of('/');
    const std::string lastSeg = rootSlash == std::string::npos ? r : r.substr(rootSlash + 1);
    const size_t relSlash = s.find('/');
    const std::string firstSeg = relSlash == std::string::npos ? s : s.substr(0, relSlash);
    if (!lastSeg.empty() && equalsIgnoreCase(lastSeg, firstSeg)) {
        return r + "/" + (relSlash == std::string::npos ? std::string() : s.substr(relSlash + 1));
    }
    return r + "/" + s;
}

bool endsWithLower(const std::string& s, const char* ext) {
    const size_t n = std::char_traits<char>::length(ext);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; i++) {
        char a = s[s.size() - n + i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (a != ext[i]) return false;
    }
    return true;
}

// 贴图引用多为 .tga（源名），客户端实际是编译后的 .dds；按序尝试。
std::vector<std::string> textureCandidates(const std::string& full) {
    std::vector<std::string> out;
    out.push_back(full);
    if (endsWithLower(full, ".tga")) {
        out.push_back(full.substr(0, full.size() - 4) + ".dds");
        out.push_back(full.substr(0, full.size() - 4) + ".DDS");
    }
    return out;
}

// 把 mask 的 alpha 逐像素乘进 base 的 alpha（尺寸不符时先双线性缩放到 base 尺寸）。
// 用于近似材质的「通道贴图提供形状/透明度」：final.a = 颜色.a × 通道.a（× 通道2.a …）。
void multiplyAlpha(Image& base, const Image& mask) {
    const Image* m = &mask;
    Image scaled;
    if (mask.width != base.width || mask.height != base.height) {
        if (base.width <= 0 || base.height <= 0) return;
        scaled = resizeBilinear(mask, base.width, base.height);
        m = &scaled;
    }
    for (int y = 0; y < base.height; y++) {
        const uint8_t* sp = m->at(0, y);
        uint8_t* dp = base.at(0, y);
        for (int x = 0; x < base.width; x++) {
            const int ma = sp[x * 4 + 3];
            dp[x * 4 + 3] = static_cast<uint8_t>((dp[x * 4 + 3] * ma + 127) / 255);
        }
    }
}

// 按材质定义应用着色（UI_标准*.fx5 的 PS：饱和度→亮度→BaseColor→ColorGrayScale）。
// 标准 UI 材质默认中性（sat=0/亮度=1/灰度=0/白），此时直接返回、零开销。
void applyMaterialShading(Image& img, double sat, double bright, double gray, double br, double bg,
                          double bb) {
    const bool neutral = sat == 0.0 && bright == 1.0 && gray == 0.0 && br == 1.0 && bg == 1.0
        && bb == 1.0;
    if (neutral || img.empty()) return;
    auto lum = [](float r, float g, float b) { return 0.3f * r + 0.59f * g + 0.11f * b; };
    auto clamp01 = [](float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); };
    for (size_t i = 0; i + 3 < img.pixels.size(); i += 4) {
        float r = img.pixels[i] / 255.0f, g = img.pixels[i + 1] / 255.0f,
              b = img.pixels[i + 2] / 255.0f;
        const float l = lum(r, g, b);
        r += (l - r) * static_cast<float>(sat);
        g += (l - g) * static_cast<float>(sat);
        b += (l - b) * static_cast<float>(sat);
        r = clamp01(r * static_cast<float>(bright) * static_cast<float>(br));
        g = clamp01(g * static_cast<float>(bright) * static_cast<float>(bg));
        b = clamp01(b * static_cast<float>(bright) * static_cast<float>(bb));
        const float l2 = lum(r, g, b);
        r += (l2 - r) * static_cast<float>(gray);
        g += (l2 - g) * static_cast<float>(gray);
        b += (l2 - b) * static_cast<float>(gray);
        img.pixels[i] = static_cast<uint8_t>(clamp01(r) * 255.0f + 0.5f);
        img.pixels[i + 1] = static_cast<uint8_t>(clamp01(g) * 255.0f + 0.5f);
        img.pixels[i + 2] = static_cast<uint8_t>(clamp01(b) * 255.0f + 0.5f);
    }
}

void appendWarnings(const PssFile& pss, SfxAssets& a) {
    a.warnings.insert(a.warnings.end(), pss.warnings.begin(), pss.warnings.end());
    if (pss.hasMesh) a.warnings.push_back("特效含网格(MESH)模块，无法近似还原");
    if (pss.hasTrack) {
        if (pss.tracks.empty()) {
            a.warnings.push_back("特效含轨迹(TRACK)模块，但轨迹块无法解析");
        } else {
            a.warnings.push_back("特效含轨迹(TRACK)模块，已应用 PSS 静态变换；外部轨迹动画未还原");
        }
    }
    if (pss.hasCameraShake) a.warnings.push_back("特效含相机震动，已忽略");
    // mesh 粒子：几何形态无法还原，按公告板近似（尺寸已尽量取真实网格尺寸）
    const char* kMeshShapeNames[] = {"PANEL", "PANEL_XY", "BOX", "PYRAMID", "CIRQUE", "HEMISPHERE",
                                     "HEMISPHERE_UV", "SPHERE", "CYLINDER", "TORUS", "TUBULAR",
                                     "CUSTOM"};
    for (const PssEmitter& e : pss.emitters) {
        if (e.launcherType != 1) continue;
        const char* shape = (e.meshShape >= 0 && e.meshShape < 12) ? kMeshShapeNames[e.meshShape]
                                                                    : "未知";
        a.warnings.push_back("发射器「" + e.name + "」为 mesh 粒子（形状 " + shape
                             + "），几何形态未还原");
    }
}

bool readTextFile(const std::string& utf8Path, std::string& out) {
    FILE* f = nullptr;
#ifdef _WIN32
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(),
                                         static_cast<int>(utf8Path.size()), nullptr, 0);
    if (wlen > 0) {
        std::wstring wide(static_cast<size_t>(wlen), 0);
        MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), static_cast<int>(utf8Path.size()),
                            &wide[0], wlen);
        f = _wfopen(wide.c_str(), L"rb");
    }
#else
    f = std::fopen(utf8Path.c_str(), "rb");
#endif
    if (f == nullptr) return false;
    out.clear();
    char buf[16 * 1024];
    size_t got;
    while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, got);
    std::fclose(f);
    return true;
}

// 引擎材质 BlendMode（KG3D_MaterialConfig_DX11_Classic.h）→ D3D 混合因子
// （取值用于 raster_image 的 blendFactor）。0=Opaque 1=Masked 2=Translucent 3=Additive
// 4=Modulate 5=SoftMasked 6=AlphaCompositeAdd 7=AlphaCompositeBlend 8/9=半透类。
void blendFactorsFor(int blendMode, int& src, int& dst) {
    switch (blendMode) {
        case 3:   // Additive
        case 6:   // AlphaCompositeAdd
            src = 1; dst = 1; break;          // ONE / ONE
        case 4:   // Modulate
            src = 0; dst = 768; break;        // ZERO / SRCCOLOR
        default:  // 其余按标准 alpha
            src = 770; dst = 771; break;      // SRCALPHA / INVSRCALPHA
    }
}

// 材质定义（.JsonDef）是 GBK 编码的 JSON；先转 UTF-8 再解析（直接按 UTF-8 解析会失败）。
std::string gbkToUtf8(const std::string& raw) {
#ifdef _WIN32
    if (raw.empty()) return raw;
    const int wlen = MultiByteToWideChar(936, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wlen <= 0) return raw;
    std::wstring wide(static_cast<size_t>(wlen), 0);
    MultiByteToWideChar(936, 0, raw.data(), static_cast<int>(raw.size()), &wide[0], wlen);
    const int u8 = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, nullptr, 0, nullptr, nullptr);
    if (u8 <= 0) return raw;
    std::string out(static_cast<size_t>(u8), 0);
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, &out[0], u8, nullptr, nullptr);
    return out;
#else
    return raw;
#endif
}

std::string lowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool containsName(const std::string& name, const char* kw) {
    return name.find(kw) != std::string::npos;
}

// 材质定义的渲染相关信息：混合模式 + 颜色层的 UV 动画参数（速度/旋转/偏移）
struct MaterialDefInfo {
    int blendMode = -1;
    bool hasUv = false;
    double uvSpeedU = 0.0, uvSpeedV = 0.0;   // 归一化 UV / 秒
    double uvRotDeg = 0.0;                   // 度/秒
    double uvOffU = 0.0, uvOffV = 0.0;
    // 着色（标准 UI 材质默认中性）
    double saturation = 0.0;
    double brightness = 1.0;
    double grayScale = 0.0;
    double baseR = 1.0, baseG = 1.0, baseB = 1.0;
};

bool readMaterialDef(const std::string& jsonDefPath, MaterialDefInfo& out) {
    std::string text;
    if (!readTextFile(jsonDefPath, text)) return false;
    std::string utf8 = gbkToUtf8(text);
    if (utf8.size() >= 3 && static_cast<unsigned char>(utf8[0]) == 0xEF
        && static_cast<unsigned char>(utf8[1]) == 0xBB && static_cast<unsigned char>(utf8[2]) == 0xBF) {
        utf8.erase(0, 3);   // 去 BOM
    }
    const nlohmann::json j = nlohmann::json::parse(utf8, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    auto rs = j.find("RenderState");
    if (rs != j.end() && rs->is_object()) {
        auto bm = rs->find("BlendMode");
        if (bm != rs->end() && bm->is_number_integer()) out.blendMode = bm->get<int>();
    }
    auto params = j.find("Param");
    if (params == j.end() || !params->is_array()) return true;
    for (const auto& it : *params) {
        if (!it.is_object()) continue;
        auto nmIt = it.find("Name");
        if (nmIt == it.end() || !nmIt->is_string()) continue;
        const std::string name = lowerAscii(nmIt->get<std::string>());
        auto val = it.find("Value");
        if (val == it.end()) continue;
        auto num2 = [&](double& a, double& b) {
            if (val->is_array() && val->size() >= 2) {
                a = val->at(0).get<double>();
                b = val->at(1).get<double>();
                out.hasUv = true;
            }
        };
        auto num1 = [&](double& a) {
            if (val->is_number()) { a = val->get<double>(); out.hasUv = true; }
        };
        // 颜色层（主漫反射）的 UV 参数
        if (containsName(name, "颜色uv速度")) num2(out.uvSpeedU, out.uvSpeedV);
        else if (containsName(name, "颜色uv旋转")) num1(out.uvRotDeg);
        else if (containsName(name, "颜色uv偏移")) num2(out.uvOffU, out.uvOffV);
        // 着色参数（标准 UI 材质默认中性）
        else if (containsName(name, "颜色饱和度")) num1(out.saturation);
        else if (containsName(name, "亮度")) num1(out.brightness);
        else if (containsName(name, "colorgrayscale")) num1(out.grayScale);
        else if (containsName(name, "basecolor") && val->is_array() && val->size() >= 3) {
            out.baseR = val->at(0).get<double>();
            out.baseG = val->at(1).get<double>();
            out.baseB = val->at(2).get<double>();
        }
    }
    return true;
}

} // namespace

bool loadSfxAssets(const std::string& dataRoot, const std::string& pssRelPath,
                   std::shared_ptr<const SfxAssets>& out, std::string& err) {
    const std::string key = dataRoot + "|" + normalizeRel(pssRelPath);
    {
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        auto it = g_cache.find(key);
        if (it != g_cache.end()) {
            out = it->second;
            return true;
        }
    }

    auto assets = std::make_shared<SfxAssets>();
    assets->pssPath = joinRoot(dataRoot, pssRelPath);
    std::string perr;
    if (!loadPssFile(assets->pssPath, assets->pss, perr)) {
        // 给出更明确的上下文
        err = "SFX 解析失败: " + pssRelPath + " (" + perr + ")";
        out = assets;
        return false;
    }
    assets->pssOk = true;
    appendWarnings(assets->pss, *assets);

    // 逐个材质：解析贴图（.tga 缺省回退 .dds）与混合模式；发射器按 materialIndex 取用。
    assets->materialSlots.resize(assets->pss.materials.size());
    for (size_t mi = 0; mi < assets->pss.materials.size(); mi++) {
        const PssMaterial& m = assets->pss.materials[mi];
        SfxMaterialSlot& slot = assets->materialSlots[mi];
        // 逐层加载该材质的贴图并合成：颜色层取 RGB，通道层的 alpha 依次相乘作为形状/透明度。
        std::vector<Image> layers;
        for (const std::string& rel : m.textureFiles) {
            for (const std::string& cand : textureCandidates(joinRoot(dataRoot, rel))) {
                std::string derr;
                Image img;
                if (decodeImage(cand, img, derr)) {
                    layers.push_back(std::move(img));
                    break;
                }
            }
        }
        if (layers.empty()) {
            if (m.textureFile.empty()) {
                assets->warnings.push_back("材质[" + std::to_string(mi) + "]未解析出贴图路径");
            } else {
                assets->warnings.push_back("材质[" + std::to_string(mi) + "]贴图未能加载: "
                                           + m.textureFile);
            }
        } else {
            slot.texture = std::move(layers[0]);
            for (size_t li = 1; li < layers.size(); li++) multiplyAlpha(slot.texture, layers[li]);
            slot.textureOk = true;
            slot.texturePath = joinRoot(dataRoot, m.textureFiles.front());
            if (layers.size() > 1) {
                assets->warnings.push_back("材质[" + std::to_string(mi) + "]为多层("
                                           + std::to_string(layers.size()) + "层)，按颜色层+通道alpha合成");
            }
        }
        if (!m.defineName.empty()) {
            MaterialDefInfo info;
            if (readMaterialDef(joinRoot(dataRoot, m.defineName), info)) {
                if (info.blendMode >= 0) blendFactorsFor(info.blendMode, slot.srcFactor, slot.dstFactor);
                slot.hasUv = info.hasUv;
                slot.uvSpeedU = info.uvSpeedU;
                slot.uvSpeedV = info.uvSpeedV;
                slot.uvRotDeg = info.uvRotDeg;
                slot.uvOffU = info.uvOffU;
                slot.uvOffV = info.uvOffV;
                slot.saturation = info.saturation;
                slot.brightness = info.brightness;
                slot.grayScale = info.grayScale;
                slot.baseColorR = info.baseR;
                slot.baseColorG = info.baseG;
                slot.baseColorB = info.baseB;
                if (!slot.texture.empty()) {
                    applyMaterialShading(slot.texture, slot.saturation, slot.brightness,
                                         slot.grayScale, slot.baseColorR, slot.baseColorG,
                                         slot.baseColorB);
                }
            }
        }
    }
    if (!assets->materialSlots.empty()) {
        assets->texture = assets->materialSlots[0].texture;
        assets->textureOk = assets->materialSlots[0].textureOk;
        assets->texturePath = assets->materialSlots[0].texturePath;
        assets->srcFactor = assets->materialSlots[0].srcFactor;
        assets->dstFactor = assets->materialSlots[0].dstFactor;
    }

    {
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        g_cache[key] = assets;
    }
    out = assets;
    return true;
}

void clearSfxCache() {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    g_cache.clear();
}

double sfxDurationSeconds(const PssFile& pss) {
    double best = 0.0;
    for (const PssEmitter& e : pss.emitters) {
        double emitEnd = e.durationTime > 0.0f ? e.durationTime : 1.0;
        // SPAWN_AMOUNT 的结束时间（参数 1，FLOAT）
        const PssModule* amt = e.module(9);
        if (amt != nullptr && amt->params.size() >= 2) {
            const PssParam& p = amt->params[1];
            const double end = p.type == kPssParamFloat ? p.scalar : static_cast<double>(p.intValue);
            if (end > emitEnd) emitEnd = end;
        }
        // 最长粒子寿命：LIFETIME 模块参数 0 分布的取值上界（value + offset）
        double maxLife = 1.0;
        const PssModule* life = e.module(13);
        if (life != nullptr && !life->params.empty()
            && life->params[0].type == kPssParamDistribution) {
            const PssKeyFrame& d = life->params[0].dist;
            float v[2] = {0.0f, 0.0f};
            d.sampleN(static_cast<float>(d.startFrame), v, 2);
            maxLife = (d.classId == 6 || d.classId == 10) ? v[0] + v[1] : v[0];
        }
        if (maxLife < 0.05) maxLife = 0.05;
        const double total = e.delayTime + emitEnd + maxLife;
        if (total > best) best = total;
    }
    if (best < 0.1) best = 0.1;
    if (best > 30.0) best = 30.0;
    return best;
}

std::string detectSfxRootFromPrefab(const std::string& prefabPath) {
    std::error_code ec;
    std::vector<fs::path> candidates;
    // 1) 复用项目路径推导：clientMui = <产品根>/client/mui，其父目录即客户端根。
    const ProjectPaths paths = detectProjectPaths(prefabPath);
    if (!paths.clientMui.empty()) {
        candidates.push_back(fs::path(u8path(paths.clientMui)).parent_path());
    }
    // 2) 兜底：沿 prefab 所在目录逐级向上，尝试 <祖先>/client 与 <祖先>（以及 client/data）。
    fs::path dir = fs::absolute(u8path(prefabPath), ec).parent_path();
    for (int i = 0; i < 12 && !dir.empty(); i++) {
        candidates.push_back(dir / "client");
        candidates.push_back(dir);
        candidates.push_back(dir / "client" / "data");
        const fs::path parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    // 数据根必须能容纳 .pss 里的 "data/source/other/..."：
    // 命中 <候选>/data/source/other 即为客户端根（若候选已是 .../data，则由 joinRoot 去重兜底）。
    for (const fs::path& c : candidates) {
        if (fs::is_directory(c / "data" / "source" / "other", ec)) return c.u8string();
    }
    return "";
}

} // namespace pr
