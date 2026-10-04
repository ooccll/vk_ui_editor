// sfx_render.cpp — SFX 预览资源解析与缓存实现
#include "sfx_render.h"

#include <cstdio>
#include <map>
#include <mutex>
#include <string>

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

std::string joinRoot(const std::string& root, const std::string& rel) {
    if (root.empty()) return rel;
    std::string r = root;
    while (!r.empty() && (r.back() == '/' || r.back() == '\\')) r.pop_back();
    return r + "/" + normalizeRel(rel);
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

void appendWarnings(const PssFile& pss, SfxAssets& a) {
    a.warnings.insert(a.warnings.end(), pss.warnings.begin(), pss.warnings.end());
    if (pss.hasMesh) a.warnings.push_back("特效含网格(MESH)模块，无法近似还原");
    if (pss.hasTrack) a.warnings.push_back("特效含轨迹(TRACK)模块，无法近似还原");
    if (pss.hasCameraShake) a.warnings.push_back("特效含相机震动，已忽略");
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

    // 贴图：取第一个材质的第一张贴图
    std::string texRel;
    for (const PssMaterial& m : assets->pss.materials) {
        if (!m.textureFile.empty()) { texRel = m.textureFile; break; }
    }
    if (texRel.empty()) {
        assets->warnings.push_back("特效未解析出贴图路径");
    } else {
        for (const std::string& cand : textureCandidates(joinRoot(dataRoot, texRel))) {
            std::string derr;
            Image img;
            if (decodeImage(cand, img, derr)) {
                assets->texture = std::move(img);
                assets->textureOk = true;
                assets->texturePath = cand;
                break;
            }
        }
        if (!assets->textureOk) {
            assets->warnings.push_back("贴图未能加载: " + texRel);
        }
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

} // namespace pr