#include "sfx_render.h"
#include "pss_file.h"
#include "asset_index.h"
#include "layout_world.h"
#include <algorithm>
#include <filesystem>
#include <map>
#include <mutex>
#include <cmath>

namespace pr {
namespace {
std::mutex g_cacheMutex;
struct Metadata { double duration = 1.0; std::vector<double> bounds; };
std::map<std::string, Metadata> g_metadata;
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
        const PssModule* burst = e.module(10);
        if (burst != nullptr) {
            for (const PssSpawnBurst& b : burst->bursts) {
                const double burstTotal = e.delayTime + static_cast<double>(b.startTime) + maxLife;
                if (burstTotal > best) best = burstTotal;
            }
        }
    }
    if (best < 0.1) best = 0.1;
    if (best > 30.0) best = 30.0;
    return best;
}

} // namespace

std::pair<double, double> sfxWorldOrigin(const Node& node) {
    const Linear local = localLinear(node.eulerZ, node.effectiveScaleX(), node.effectiveScaleY(), node.skewX, node.skewY);
    const double x0 = -node.anchorX * node.width;
    const double x1 = x0 + node.width;
    const double y0 = -node.anchorY * node.height;
    const double y1 = y0 + node.height;
    // getBoundingBox() takes the extrema after the node-to-parent transform.
    // A rotated parent then carries that corner into world space.
    const double left = std::min(local.a*x0, local.a*x1) + std::min(local.c*y0, local.c*y1);
    const double top = std::max(local.b*x0, local.b*x1) + std::max(local.d*y0, local.d*y1);
    const Node* parent = node.parent;
    if (!parent) return {node.worldAnchorX + left, node.worldAnchorY + top};
    return {node.worldAnchorX + parent->linA*left + parent->linC*top,
            node.worldAnchorY + parent->linB*left + parent->linD*top};
}

static Metadata sfxMetadata(const std::string& root, const std::string& pssPath) {
    std::string rel = pssPath;
    std::replace(rel.begin(), rel.end(), '\\', '/');
    const auto path = (std::filesystem::u8path(root) / std::filesystem::u8path(rel)).lexically_normal();
    const auto key = path.u8string();
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    auto found = g_metadata.find(key);
    if (found != g_metadata.end()) return found->second;
    PssFile pss; std::string error;
    Metadata metadata;
    if (loadPssFile(key, pss, error)) {
        metadata.duration = sfxDurationSeconds(pss);
        bool valid = true;
        for (int i = 0; i < 3; ++i)
            valid &= std::isfinite(pss.aabbMin[i]) && std::isfinite(pss.aabbMax[i]) && pss.aabbMax[i] >= pss.aabbMin[i];
        if (valid && pss.aabbMax[0] > pss.aabbMin[0] && pss.aabbMax[1] > pss.aabbMin[1])
            metadata.bounds = {pss.aabbMin[0], pss.aabbMin[1], pss.aabbMax[0], pss.aabbMax[1]};
    }
    g_metadata[key] = metadata;
    return metadata;
}
double estimateSfxDuration(const std::string& root, const std::string& pssPath) { return sfxMetadata(root, pssPath).duration; }
std::vector<double> sfxReferenceBounds(const std::string& root, const std::string& pssPath) { return sfxMetadata(root, pssPath).bounds; }
void clearSfxCache() {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    g_metadata.clear();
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
    // 命中 <候选>/data/source/other 即为客户端根。
    for (const fs::path& c : candidates) {
        if (fs::is_directory(c / "data" / "source" / "other", ec)) return c.u8string();
    }
    return "";
}

} // namespace pr
