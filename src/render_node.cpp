// render_node.cpp — 节点遍历与主渲染流程（对应 renderer.render_preview + _render_node）
#include "render_node.h"

#include "bmfont.h"
#include "draw_primitive.h"
#include "json_util.h"
#include "label_paint.h"
#include "math_match.h"
#include "prof.h"
#include "raster_image.h"
#include "rich_paint.h"
#include "sprite_frame.h"
#include "text_rich.h"
// SFX 特效近似预览（默认不启用；仅当 RenderOptions.sfxEnabled 且给出数据根时参与）
#include "particle_sim.h"
#include "sfx_render.h"
#include "sfx_preview.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <cstring>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>

namespace pr {

namespace {

constexpr double kPiRender = 3.14159265358979323846;

// 精灵绘制三段累计耗时（PREFAB_PROFILE=1 时由 renderPreview 汇总输出）。
// 这段以前完全没有打点，只能靠总耗时反推。
std::atomic<uint64_t> g_spriteResolveNs{0};
std::atomic<uint64_t> g_spriteTintNs{0};
std::atomic<uint64_t> g_spriteCompositeNs{0};

// renderer._to_u8：max(0, min(255, int(round(float(v)))))（Python round 平局取偶）
int toU8(double value) {
    return static_cast<int>(std::nearbyint(std::max(0.0, std::min(255.0, value))));
}

bool endsWithLower(const std::string& text, const std::string& suffix) {
    if (text.size() < suffix.size()) return false;
    for (size_t i = 0; i < suffix.size(); i++) {
        const char c = text[text.size() - suffix.size() + i];
        const char lower = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        if (lower != suffix[i]) return false;
    }
    return true;
}

double numberOr(const ordered_json& o, double fallback) {
    return o.is_number() ? o.get<double>() : fallback;
}

// renderer 的 int(data.get(key, default))
int intField(const ordered_json& data, const char* key, int fallback) {
    const ordered_json& value = member(data, key);
    return value.is_number() ? static_cast<int>(value.get<double>()) : fallback;
}

// renderer._first_non_none(data, keys..., default) 后取字符串
std::string firstString(const ordered_json& data, const char* primary, const char* secondary,
                        const std::string& fallback) {
    const ordered_json& value = firstNonNull(data, primary, secondary);
    return value.is_null() ? fallback : strOr(value, fallback);
}

int firstInt(const ordered_json& data, const char* primary, const char* secondary, int fallback) {
    const ordered_json& value = firstNonNull(data, primary, secondary);
    if (value.is_null()) return fallback;
    return value.is_number() ? static_cast<int>(value.get<double>()) : fallback;
}

double firstNumber(const ordered_json& data, const char* primary, const char* secondary,
                   double fallback) {
    const ordered_json& value = firstNonNull(data, primary, secondary);
    return value.is_number() ? value.get<double>() : fallback;
}

// renderer._world_point_to_screen
void worldPointToScreen(double worldX, double worldY, const Viewport& viewport, double& outX,
                        double& outY) {
    outX = viewport.offsetX + worldX * viewport.scale;
    outY = viewport.imgH - (viewport.offsetY + worldY * viewport.scale);
}

// renderer._to_screen（round 为 Python 平局取偶）
void toScreen(const Node& node, const Viewport& viewport, int& sx, int& sy, int& sw, int& sh) {
    sx = static_cast<int>(std::nearbyint(viewport.offsetX + node.absLeft * viewport.scale));
    sy = static_cast<int>(std::nearbyint(viewport.imgH
        - (viewport.offsetY + (node.absBottom + node.absHeight) * viewport.scale)));
    sw = static_cast<int>(std::nearbyint(node.absWidth * viewport.scale));
    sh = static_cast<int>(std::nearbyint(node.absHeight * viewport.scale));
}

// 单像素「over」混合（预乘 alpha 域，最后才反预乘；对应 PIL Image.alpha_composite 的语义）
void blendPixelOver(Image& img, int x, int y, int r, int g, int b, int a) {
    if (x < 0 || y < 0 || x >= img.width || y >= img.height) return;
    if (a <= 0) return;
    uint8_t* dp = img.at(x, y);
    const float sa = static_cast<float>(a) / 255.0f;
    const float da = static_cast<float>(dp[3]) / 255.0f;
    const float outA = sa + da * (1.0f - sa);
    const float src[3] = {static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f,
                          static_cast<float>(b) / 255.0f};
    if (outA <= 0.0f) {
        dp[0] = dp[1] = dp[2] = dp[3] = 0;
        return;
    }
    for (int i = 0; i < 3; i++) {
        const float dst = static_cast<float>(dp[i]) / 255.0f;
        const float out = (src[i] * sa + dst * da * (1.0f - sa)) / outA;
        dp[i] = static_cast<uint8_t>(std::floor(out * 255.0f + 0.5f));
    }
    dp[3] = static_cast<uint8_t>(std::floor(outA * 255.0f + 0.5f));
}

// PIL ImageDraw.rectangle(outline=...) 在 RGBA 上默认是**直接覆盖**（不做 alpha 混合）
void setPixel(Image& img, int x, int y, int r, int g, int b, int a) {
    if (x < 0 || y < 0 || x >= img.width || y >= img.height) return;
    uint8_t* dp = img.at(x, y);
    dp[0] = static_cast<uint8_t>(std::max(0, std::min(255, r)));
    dp[1] = static_cast<uint8_t>(std::max(0, std::min(255, g)));
    dp[2] = static_cast<uint8_t>(std::max(0, std::min(255, b)));
    dp[3] = static_cast<uint8_t>(std::max(0, std::min(255, a)));
}

// renderer._blend_rect：半透明实心矩形（[x1,x2)×[y1,y2)）
void blendSolidRect(Image& img, int x1, int y1, int x2, int y2, int r, int g, int b, int a,
                    const ClipRect* rect = nullptr) {
    int left = std::max(0, x1);
    int top = std::max(0, y1);
    int right = std::min(img.width, x2);
    int bottom = std::min(img.height, y2);
    if (rect != nullptr && rect->active) {
        left = std::max(left, rect->x0);
        top = std::max(top, rect->y0);
        right = std::min(right, rect->x1);
        bottom = std::min(bottom, rect->y1);
    }
    for (int y = top; y < bottom; y++) {
        for (int x = left; x < right; x++) blendPixelOver(img, x, y, r, g, b, a);
    }
}

// PIL ImageDraw.rectangle([x0,y0,x1,y1], outline=...) 的 1px 边框（覆盖写）
void drawRectOutline(Image& img, int x0, int y0, int x1, int y1, int r, int g, int b, int a,
                     const ClipRect* rect = nullptr) {
    if (x1 < x0 || y1 < y0) return;
    auto inClip = [&](int x, int y) {
        return rect == nullptr || !rect->active ||
               (x >= rect->x0 && x < rect->x1 && y >= rect->y0 && y < rect->y1);
    };
    for (int x = x0; x <= x1; x++) {
        if (inClip(x, y0)) setPixel(img, x, y0, r, g, b, a);
        if (y1 != y0 && inClip(x, y1)) setPixel(img, x, y1, r, g, b, a);
    }
    for (int y = y0 + 1; y < y1; y++) {
        if (inClip(x0, y)) setPixel(img, x0, y, r, g, b, a);
        if (x1 != x0 && inClip(x1, y)) setPixel(img, x1, y, r, g, b, a);
    }
}

// renderer._rotate_image_vec
void rotateImageVec(double x, double y, double degrees, double& outX, double& outY) {
    if (std::fabs(degrees) <= 0.0001) {
        outX = x;
        outY = y;
        return;
    }
    const double rad = degrees * (kPiRender / 180.0);
    const double cosV = msCos(rad);
    const double sinV = msSin(rad);
    outX = x * cosV + y * sinV;
    outY = -x * sinV + y * cosV;
}

TransformNode transformNodeOf(const Node& node) {
    TransformNode out;
    out.worldScaleX = node.worldScaleX;
    out.worldScaleY = node.worldScaleY;
    out.worldRotationZ = node.worldRotationZ;
    out.width = node.width;
    out.height = node.height;
    out.anchorX = node.anchorX;
    out.anchorY = node.anchorY;
    out.worldAnchorX = node.worldAnchorX;
    out.worldAnchorY = node.worldAnchorY;
    return out;
}

MaskNode maskNodeOf(const Node& node) {
    MaskNode out;
    out.worldScaleX = node.worldScaleX;
    out.worldScaleY = node.worldScaleY;
    out.worldRotationZ = node.worldRotationZ;
    out.width = node.width;
    out.height = node.height;
    out.anchorX = node.anchorX;
    out.anchorY = node.anchorY;
    out.worldAnchorX = node.worldAnchorX;
    out.worldAnchorY = node.worldAnchorY;
    out.absLeft = node.absLeft;
    out.absBottom = node.absBottom;
    out.absWidth = node.absWidth;
    out.absHeight = node.absHeight;
    return out;
}

// renderer._compute_sprite_anchor_px
void computeSpriteAnchorPx(const Node& node, int renderW, int renderH, double& anchorPxX,
                           double& anchorPxY) {
    const double scaleX = node.worldScaleX;
    const double scaleY = node.worldScaleY;
    anchorPxX = scaleX >= 0.0 ? renderW * node.anchorX : renderW * (1.0 - node.anchorX);
    anchorPxY = scaleY >= 0.0 ? renderH * (1.0 - node.anchorY) : renderH * node.anchorY;
}

// renderer._pad_sprite_to_anchor_center（Image.paste 无掩码＝原样拷贝，越界裁剪）
void padSpriteToAnchorCenter(const Image& sprite, double anchorPxX, double anchorPxY, Image& out,
                             double& centerX, double& centerY) {
    const double halfW = std::max(anchorPxX, sprite.width - anchorPxX);
    const double halfH = std::max(anchorPxY, sprite.height - anchorPxY);
    const int canvasW = std::max(1, static_cast<int>(std::ceil(halfW * 2.0)));
    const int canvasH = std::max(1, static_cast<int>(std::ceil(halfH * 2.0)));
    centerX = canvasW / 2.0;
    centerY = canvasH / 2.0;
    const int pasteX = static_cast<int>(std::nearbyint(centerX - anchorPxX));
    const int pasteY = static_cast<int>(std::nearbyint(centerY - anchorPxY));
    out = Image(canvasW, canvasH, 0, 0, 0, 0);
    for (int y = 0; y < sprite.height; y++) {
        const int destY = y + pasteY;
        if (destY < 0 || destY >= canvasH) continue;
        for (int x = 0; x < sprite.width; x++) {
            const int destX = x + pasteX;
            if (destX < 0 || destX >= canvasW) continue;
            std::memcpy(out.at(destX, destY), sprite.at(x, y), 4);
        }
    }
}

// renderer._place_text_surface
bool placeTextSurface(const Image& surface, const Node& node, const Viewport& viewport,
                      double left, double top, Image& out, int& px, int& py) {
    const double scaleX = std::fabs(node.worldScaleX) * viewport.scale;
    const double scaleY = std::fabs(node.worldScaleY) * viewport.scale;
    Image image = resizeBilinear(
        surface, std::max(1, static_cast<int>(std::nearbyint(surface.width * scaleX))),
        std::max(1, static_cast<int>(std::nearbyint(surface.height * scaleY))));
    double anchorX = (node.width * node.anchorX - left) * scaleX;
    double anchorY = (node.height * (1.0 - node.anchorY) - top) * scaleY;
    if (node.worldScaleX < 0.0) {
        image = flipLeftRight(image);
        anchorX = image.width - anchorX;
    }
    if (node.worldScaleY < 0.0) {
        image = flipTopBottom(image);
        anchorY = image.height - anchorY;
    }
    double x = 0.0, y = 0.0;
    worldPointToScreen(node.worldAnchorX, node.worldAnchorY, viewport, x, y);
    if (std::fabs(node.worldRotationZ) > 0.01) {
        Image padded;
        double centerX = 0.0, centerY = 0.0;
        padSpriteToAnchorCenter(image, anchorX, anchorY, padded, centerX, centerY);
        image = rotateTexture(padded, node.worldRotationZ, centerX, centerY);
        anchorX = image.width / 2.0;
        anchorY = image.height / 2.0;
    }
    if (image.empty()) return false;
    out = std::move(image);
    px = static_cast<int>(std::nearbyint(x - anchorX));
    py = static_cast<int>(std::nearbyint(y - anchorY));
    return true;
}

// PIL Image.getbbox()：非零区域的外包盒（任一通道非 0）；全零返回 false
bool getBBox(const Image& image, int& left, int& top, int& right, int& bottom) {
    int minX = image.width, minY = image.height, maxX = -1, maxY = -1;
    for (int y = 0; y < image.height; y++) {
        for (int x = 0; x < image.width; x++) {
            const uint8_t* pixel = image.at(x, y);
            if (pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 0 && pixel[3] == 0) continue;
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
        }
    }
    if (maxX < 0) return false;
    left = minX;
    top = minY;
    right = maxX + 1;
    bottom = maxY + 1;
    return true;
}

// PIL getchannel("A").getextrema() == (255, 255)
bool alphaIsOpaque(const Image& image) {
    if (image.empty()) return false;
    for (size_t i = 3; i < image.pixels.size(); i += 4) {
        if (image.pixels[i] != 255) return false;
    }
    return true;
}

// 子树裁剪用：节点（含其后代）的保守屏幕包围盒。unbounded 表示子树内存在无法界定
// 边界的绘制（目前只有反相 cc.Mask 覆盖整个视口），这类节点一律不裁剪。
struct CullBox {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool unbounded = false;
};

// 是否带启用的反相 cc.Mask（反相遮罩覆盖整个视口，其子树无法用包围盒界定）。
bool nodeHasInvertedMask(Node& node);

// 子树包围盒（2px 外扩）与裁剪区是否可能的相交；不相交即可整棵跳过。
bool cullBoxMissesClip(const CullBox& b, const ClipRect& clip);

// 后序计算子树保守包围盒并写入 out（含 dynamicChildren；后者是 Lua 注入的独立子树，
// 用 Node* 作键以避免与主树 idx 撞号）。
CullBox computeCullBoxes(Node& node, const Viewport& vp,
                         std::unordered_map<const Node*, CullBox>& out);

struct RenderContext {
    const AssetIndex* index = nullptr;
    AtlasCache* atlas = nullptr;
    Viewport viewport;
    RenderOptions options;
    RenderStats* stats = nullptr;
    // 文本后端：可能是本函数临时新建（局部 unique_ptr 持有），也可能是调用方传入并
    // 复用（RenderOptions::textRaster）。故这里只持裸指针，生命周期由外部管理。
    ITextRaster* raster = nullptr;
    Node* currentNode = nullptr;   // 当前遍历节点（诊断归属用，随递归保存/恢复）
    // 输出像素矩形裁剪（增量重绘用）。active=false 时全幅渲染，行为与历史一致。
    ClipRect clip;
    // 脏区外子树裁剪表（仅 clip.active 时构建）：Node* → 子树保守包围盒。
    std::unordered_map<const Node*, CullBox> cull;

    // atlas_reader.render_sprite_frame 的调用口径（settings 来自组件数据 + 渲染层注入）
    bool resolveSprite(const std::string& uuid, int targetW, int targetH,
                       const ordered_json& data, bool previewNativeTexture, double previewScaleX,
                       double previewScaleY, Image& out, bool noResize = false) {
        if (!options.sprites || index == nullptr || atlas == nullptr) return false;
        const SpriteMeta* info = index->resolveSpriteFrame(uuid);
        if (info == nullptr) {
            if (stats != nullptr) {
                stats->missingSpriteFrames++;
                Diagnostic d("warning", "sprite-frame-unresolved", "resource",
                             "[Resource] 缺失 SpriteFrame 或贴图: " + uuid);
                if (currentNode != nullptr) d.sourceObjectIndex = currentNode->idx;
                d.details = ordered_json::object();
                d.details["uuid"] = uuid;
                stats->diagnostics.push_back(d);
            }
            return false;
        }
        SpriteSettings settings;
        settings.type = intField(data, "_type", 0);
        const ordered_json& trimmed = member(data, "_isTrimmedMode");
        settings.trimmedMode = trimmed.is_null() ? true : truthy(trimmed);
        settings.previewScaleX = previewScaleX;
        settings.previewScaleY = previewScaleY;
        settings.previewNativeTexture = previewNativeTexture;
        settings.fillType = intField(data, "_fillType", 0);
        settings.fillStart = numberOr(member(data, "_fillStart"), 0.0);
        settings.fillRange = numberOr(member(data, "_fillRange"), 1.0);
        const ordered_json& center = member(data, "_fillCenter");
        settings.fillCenterX = center.is_object() ? numberOr(member(center, "x"), 0.5) : 0.5;
        settings.fillCenterY = center.is_object() ? numberOr(member(center, "y"), 0.5) : 0.5;
        settings.samplerModel = -1;   // pillow
        if (options.spriteSampler == "engine") settings.samplerModel = 0;
        else if (options.spriteSampler == "engine-premul") settings.samplerModel = 1;
        else if (options.spriteSampler == "engine-mip") settings.samplerModel = 2;
        else if (options.spriteSampler == "engine-trunc") settings.samplerModel = 3;
        else if (options.spriteSampler == "engine-fused") settings.samplerModel = 0;
        else if (options.spriteSampler == "engine-quad") settings.samplerModel = 0;
        settings.noResize = noResize;
        return renderSpriteFrame(*atlas, *info, targetW, targetH, settings, out);
    }
};

bool renderNode(RenderContext& context, Node& node, Image& img, const Mask* clip,
                double inheritedOpacity, std::string& err);

// renderer._node_is_visible：hidden 一票否决；forcedVisible 可覆盖 active=false。
// 两个集合为空时与既有行为逐位一致。
bool nodeIsVisible(const RenderContext& context, const Node& node) {
    if (!context.options.hiddenNodes.empty()
        && context.options.hiddenNodes.count(node.idx) > 0) {
        return false;
    }
    if (!node.active && context.options.forcedVisibleNodes.count(node.idx) == 0) return false;
    return true;
}

// SFX 近似预览：把节点 cc.SFX 引用的 .pss 在当前采样时间下模拟并按公告板绘制。
// 关闭（sfxEnabled=false）或未配置数据根时直接返回，既有渲染路径完全不受影响。
void renderNodeSfx(RenderContext& context, Node& node, Image& img, double effectiveOpacity) {
    if (!context.options.sfxEnabled || context.options.sfxRoot.empty()) return;
    // 只画选中的特效节点（或 --sfx 时的全部节点）
    if (!context.options.sfxAllNodes && node.idx != context.options.sfxNodeId) return;
    Comp* sfxComp = node.getEnabledComponent("cc.SFX");
    if (sfxComp == nullptr) return;
    const ordered_json& data = sfxComp->json();
    const std::string pssRel = strOr(member(data, "pssPath"), "");
    if (pssRel.empty()) return;

    if (context.options.sfxExternalFrame) {
        if (context.options.sfxFrame != nullptr && !context.options.sfxFrame->empty()) {
            composite(img, *context.options.sfxFrame, 0, 0, 1, 771, nullptr, &context.clip);
        }
        return;
    }

    std::shared_ptr<const SfxAssets> assets;
    std::string sfxErr;
    if (!loadSfxAssets(context.options.sfxRoot, pssRel, assets, sfxErr)) {
        if (context.options.sfxWarnings != nullptr) {
            context.options.sfxWarnings->push_back(sfxErr);
        }
        return;
    }
    if (assets == nullptr || !assets->pssOk) return;
    if (context.options.sfxWarnings != nullptr) {
        for (const std::string& w : assets->warnings) {
            context.options.sfxWarnings->push_back(node.name + ": " + w);
        }
    }
    if (assets->materialSlots.empty()) return;

    SfxSimParams sp;
    sp.timeSeconds = static_cast<float>(context.options.sfxTime);
    sp.nodeRotationDeg = static_cast<float>(node.worldRotationZ * 180.0 / kPiRender);
    sp.zOffset = static_cast<float>(numOr(member(data, "z"), 0.5));
    sp.perspective = truthy(member(data, "isPerspective"));
    if (sp.perspective && context.options.sfxWarnings != nullptr) {
        context.options.sfxWarnings->push_back(node.name + ": cc.SFX.isPerspective=true，当前采用 2D 预览投影");
    }
    SfxSimResult sim;
    simulatePss(assets->pss, sp, sim);
    if (context.options.sfxWarnings != nullptr) {
        for (uint32_t t : sim.unsupportedModules) {
            context.options.sfxWarnings->push_back(
                node.name + ": 含不可近似还原的模块 type=" + std::to_string(t));
        }
    }
    if (sim.particles.empty()) return;

    const Viewport& vp = context.viewport;
    double ax = 0.0, ay = 0.0;
    worldPointToScreen(node.worldAnchorX, node.worldAnchorY, vp, ax, ay);
    const double scaleX = vp.scale * node.worldScaleX;
    const double scaleY = vp.scale * node.worldScaleY;
    if (std::fabs(scaleX) <= 1e-9 || std::fabs(scaleY) <= 1e-9) return;
    if (std::getenv("PREFAB_SFX_DEBUG") != nullptr) {
        const char* uv = assets->materialSlots.empty() ? "-"
            : (assets->materialSlots[0].hasUv ? "uv" : "nouv");
        std::fprintf(stderr,
                     "[sfx] node=%s anchor=(%.1f,%.1f) scale=(%.3f,%.3f) parts=%zu slots=%zu blend=%d/%d %s\n",
                     node.name.c_str(), ax, ay, scaleX, scaleY, sim.particles.size(),
                     assets->materialSlots.size(), assets->srcFactor, assets->dstFactor, uv);
    }

    constexpr double kDeg2Rad = kPiRender / 180.0;
    std::unordered_map<size_t, Image> animatedTextures;
    for (const SfxParticle& p : sim.particles) {
        // 按发射器的 materialIndex 选择该层的贴图与混合（超出范围回退到第 0 个材质）
        size_t slotIdx = static_cast<size_t>(std::max(0, p.materialIndex));
        if (assets->materialSlots.empty()) break;
        if (slotIdx >= assets->materialSlots.size()) slotIdx = 0;
        const SfxMaterialSlot& slot = assets->materialSlots[slotIdx];
        if (!slot.textureOk || slot.texture.empty()) continue;
        const Image* texPtr = &slot.texture;
        if (slot.hasLayerAnimation) {
            auto it = animatedTextures.find(slotIdx);
            if (it == animatedTextures.end()) {
                it = animatedTextures.emplace(slotIdx,
                    composeSfxMaterialFrame(slot, context.options.sfxTime)).first;
            }
            if (!it->second.empty()) texPtr = &it->second;
        }
        const Image& tex = *texPtr;
        const double sizeX = p.size * std::fabs(scaleX) * p.widthScale;
        const double sizeY = (p.sizeH > 0.0f ? p.sizeH : p.size) * std::fabs(scaleY) * p.heightScale;
        if (sizeX < 0.5 && sizeY < 0.5) continue;
        const double cx = ax + p.x * scaleX;
        const double cy = ay - p.y * scaleY;   // pss 的 y 轴向上，输出屏幕 y 向下
        // 引擎 UV 空间原点在左下（vUV 向上增大），采样器原点在左上 → 垂直翻转
        const double u0 = p.uvU0;
        const double u1 = p.uvU1;
        const double v0 = 1.0 - p.uvV1;
        const double v1 = 1.0 - p.uvV0;
        const int cr = static_cast<int>(std::lround(node.colorR * p.rgba[0]));
        const int cg = static_cast<int>(std::lround(node.colorG * p.rgba[1]));
        const int cb = static_cast<int>(std::lround(node.colorB * p.rgba[2]));
        const double alpha = (effectiveOpacity / 255.0) * p.rgba[3];
        // 材质 UV 动画：颜色层的 UV 速度/偏移/旋转（随时间推进）；无则不动
        const double uvOffU = slot.hasLayerAnimation ? 0.0
            : slot.uvOffU + (slot.hasUv ? context.options.sfxTime * slot.uvSpeedU : 0.0);
        const double uvOffV = slot.hasLayerAnimation ? 0.0
            : slot.uvOffV + (slot.hasUv ? context.options.sfxTime * slot.uvSpeedV : 0.0);
        auto drawParticle = [&](double rotationDeg, double extraWidth, double extraHeight) {
            drawTexturedQuad(img, tex, cx, cy, sizeX * extraWidth, sizeY * extraHeight,
                             -rotationDeg * kDeg2Rad, u0, v0, u1, v1, cr, cg, cb, alpha,
                             slot.srcFactor, slot.dstFactor, &context.clip, uvOffU, uvOffV,
                             slot.hasLayerAnimation ? false : slot.hasUv,
                             slot.hasLayerAnimation ? 0.0 : slot.uvRotDeg,
                             p.meshShape == 9 ? 2 : ((p.meshShape >= 4 && p.meshShape <= 8) ? 1 : 0));
        };
        drawParticle(p.rotationDeg, 1.0, 1.0);
        // 粒子类型的 2D 近似：蝴蝶/交叉面片需要多张相交公告板，菱形使用 45° 面片。
        if (p.particleType == 1) {
            drawParticle(p.rotationDeg + 90.0, 1.0, 1.0);
        } else if (p.particleType == 2) {
            drawParticle(p.rotationDeg + 45.0, 1.0, 1.0);
            drawParticle(p.rotationDeg - 45.0, 1.0, 1.0);
        } else if (p.particleType == 3) {
            drawParticle(p.rotationDeg + 45.0, 1.0, 1.0);
        }
    }
}

// renderer._render_node_contents：wireframe / 名字标签 / 动态控件分支未移植（调用方不会开启）
bool renderNodeContents(RenderContext& context, Node& node, Image& img, const Mask* clip,
                        double inheritedOpacity, std::string& err) {
    if (!nodeIsVisible(context, node)) return true;
    const Viewport& viewport = context.viewport;

    const double nodeOpacity = std::max(0.0, std::min(255.0, node.opacity));
    const double effectiveOpacity = inheritedOpacity * (nodeOpacity / 255.0);
    if (effectiveOpacity <= 0.5) return true;

    // SFX 特效（与节点尺寸无关，故在 sw/sh 判定之前绘制）
    if (!context.options.probeSelfImageOnly && !context.options.probeSelfTextOnly) {
        renderNodeSfx(context, node, img, effectiveOpacity);
    }

    int sx = 0, sy = 0, sw = 0, sh = 0;
    toScreen(node, viewport, sx, sy, sw, sh);
    if (sw < 1 || sh < 1) {
        if (context.options.probeSelfImageOnly || context.options.probeSelfTextOnly) return true;
        for (Node* child : node.children) {
            if (!renderNode(context, *child, img, clip, effectiveOpacity, err)) return false;
        }
        return true;
    }

    bool hasSpriteTexture = false;
    Comp* spriteComp = node.sprite();
    if (spriteComp != nullptr && context.options.sprites && sw > 0 && sh > 0
        && !context.options.probeSelfTextOnly) {
        const ordered_json& spriteData = spriteComp->json();
        const ordered_json& ref = member(spriteData, "_spriteFrame");
        const std::string sfUuid = ref.is_object() ? strOr(member(ref, "__uuid__"), "") : "";
        if (!sfUuid.empty()) {
            const int renderW = std::max(1, static_cast<int>(
                std::nearbyint(node.worldRenderWidth * viewport.scale)));
            const int renderH = std::max(1, static_cast<int>(
                std::nearbyint(node.worldRenderHeight * viewport.scale)));
            const double previewScaleX = node.worldScaleX * viewport.scale;
            const double previewScaleY = node.worldScaleY * viewport.scale;
            bool opaqueBackground = false;
            bool nativeSprite = intField(spriteData, "_type", 0) == 0
                && (member(spriteData, "_isTrimmedMode").is_null()
                        ? true : truthy(member(spriteData, "_isTrimmedMode")))
                && intField(spriteData, "_srcBlendFactor", 770) == 770
                && intField(spriteData, "_dstBlendFactor", 771) == 771
                && std::fabs(node.worldRotationZ) < 1e-9
                && previewScaleX > 0.0 && previewScaleY > 0.0
                && effectiveOpacity == 255.0;

            Image spriteImg;
            bool haveSprite = false;
            {
                ProfAccum _accum(g_spriteResolveNs);
                haveSprite = context.resolveSprite(sfUuid, renderW, renderH, spriteData,
                                                   nativeSprite, previewScaleX, previewScaleY,
                                                   spriteImg);
            }
            if (nativeSprite && haveSprite) {
                double ax = 0.0, ay = 0.0;
                worldPointToScreen(node.worldAnchorX, node.worldAnchorY, viewport, ax, ay);
                const double bw = node.worldRenderWidth * viewport.scale;
                const double bh = node.worldRenderHeight * viewport.scale;
                const double bx = ax - bw * node.anchorX;
                const double by = ay - bh * (1.0 - node.anchorY);
                opaqueBackground = clip == nullptr
                    && node.colorR == 255 && node.colorG == 255 && node.colorB == 255
                    && bx <= 0.0 && by <= 0.0
                    && bx + bw >= viewport.imgW && by + bh >= viewport.imgH
                    && alphaIsOpaque(spriteImg);
                nativeSprite =
                    std::fabs(node.worldRenderWidth * viewport.scale - spriteImg.width) < 1e-9
                    && std::fabs(node.worldRenderHeight * viewport.scale - spriteImg.height) < 1e-9;
                if (nativeSprite) {
                    const double left = ax - spriteImg.width * node.anchorX;
                    const double top = ay - spriteImg.height * (1.0 - node.anchorY);
                    nativeSprite = std::fabs(left * 2.0 - std::nearbyint(left * 2.0)) < 1e-9
                        && std::fabs(top * 2.0 - std::nearbyint(top * 2.0)) < 1e-9;
                }
                if (!(nativeSprite || opaqueBackground)) {
                    ProfAccum _accum(g_spriteResolveNs);
                    haveSprite = context.resolveSprite(sfUuid, renderW, renderH, spriteData, false,
                                                       previewScaleX, previewScaleY, spriteImg);
                }
            }
            if (haveSprite && !spriteImg.empty()) {
                const int srcFactor = intField(spriteData, "_srcBlendFactor", 770);
                const int dstFactor = intField(spriteData, "_dstBlendFactor", 771);
                if (nativeSprite || opaqueBackground) {
                    Image sampled;
                    int pasteX = 0, pasteY = 0;
                    if (transformSurface(spriteImg, transformNodeOf(node), viewport, 0.0, 0.0,
                                         /*hasLocalSize=*/true, node.width, node.height,
                                         /*halfGridSprite=*/nativeSprite, sampled, pasteX,
                                         pasteY)) {
                        {
                            ProfAccum _accum(g_spriteTintNs);
                            applyTintInPlace(sampled, node.colorR, node.colorG, node.colorB,
                                             effectiveOpacity);
                        }
                        {
                            ProfAccum _accum(g_spriteCompositeNs);
                            composite(img, sampled, pasteX, pasteY, srcFactor, dstFactor, clip,
                                      &context.clip);
                        }
                    }
                } else {
                    // 引擎口径：按屏幕空间四边形直接采样，跳过"整数尺寸图像 + 整数落位"。
                    // engine-quad 用**未取整**的四边形几何（实测与引擎 alpha 一致）；
                    // engine-fused 保留取整几何作对照。
                    const bool quadMode = context.options.spriteSampler == "engine-quad";
                    bool fusedDone = false;
                    // 只对 SIMPLE 生效：九宫格/平铺/填充由引擎按多个四边形绘制，
                    // 把已拼好的整图再过一次单四边形采样会引入多余重采样。
                    // 何时需要按非整数四边形逐像素采样：
                    //  1) 尺寸非整数（引擎保留非整数几何，实测已验证）；
                    //  2) 尺寸为整数但两轴都足够大——此时引擎仍按四边形绘制；
                    //  细条（任一轴 < 8px）且尺寸为整数时，实测引擎会吸附到像素网格
                    //  （见 doc/DIAGNOSIS_sprite_resample.md 第 10 节），故退回原路径。
                    const double sizeW = node.worldRenderWidth * viewport.scale;
                    const double sizeH = node.worldRenderHeight * viewport.scale;
                    const bool fracSize = std::fabs(sizeW - std::nearbyint(sizeW)) > 1e-6
                        || std::fabs(sizeH - std::nearbyint(sizeH)) > 1e-6;
                    const bool thickEnough = sizeW >= 8.0 && sizeH >= 8.0;
                    const bool wantQuad = fracSize || thickEnough;
                    // 只对 SIMPLE 生效：九宫格/平铺/填充由引擎按多个四边形绘制，
                    // 把它们再过一次单四边形采样会引入多余重采样（实测整体变差，
                    // 见 doc/DIAGNOSIS_sprite_resample.md 第 11 节）。
                    const int spriteType = intField(spriteData, "_type", 0);
                    const bool quadEligible = spriteType == 0;
                    if ((quadMode || context.options.spriteSampler == "engine-fused")
                        && wantQuad
                        && quadEligible
                        && std::fabs(node.worldRotationZ) < 1e-9 && clip == nullptr
                        && srcFactor == 770 && dstFactor == 771
                        && node.worldScaleX >= 0.0 && node.worldScaleY >= 0.0) {
                        Image frame;
                        if (context.resolveSprite(sfUuid, renderW, renderH, spriteData, false,
                                                  previewScaleX, previewScaleY, frame, true)
                            && !frame.empty()) {
                            double anchorScreenX = 0.0, anchorScreenY = 0.0;
                            worldPointToScreen(node.worldAnchorX, node.worldAnchorY, viewport,
                                               anchorScreenX, anchorScreenY);
                            double quadLeft = 0.0, quadTop = 0.0, quadW = 0.0, quadH = 0.0;
                            if (quadMode) {
                                quadW = node.worldRenderWidth * viewport.scale;
                                quadH = node.worldRenderHeight * viewport.scale;
                                quadLeft = anchorScreenX - quadW * node.anchorX;
                                quadTop = anchorScreenY - quadH * (1.0 - node.anchorY);
                            } else {
                                double anchorPxX = 0.0, anchorPxY = 0.0;
                                computeSpriteAnchorPx(node, renderW, renderH, anchorPxX, anchorPxY);
                                quadLeft = std::nearbyint(anchorScreenX - anchorPxX);
                                quadTop = std::nearbyint(anchorScreenY - anchorPxY);
                                quadW = renderW;
                                quadH = renderH;
                            }
                            {
                                ProfAccum _accum(g_spriteCompositeNs);
                                drawSpriteFused(img, frame, quadLeft, quadTop, quadW, quadH,
                                                node.colorR, node.colorG, node.colorB,
                                                effectiveOpacity, &context.clip);
                            }
                            fusedDone = true;
                        }
                    }
                    if (!fusedDone) {
                        // spriteImg 是本次 resolveSprite 新建的独占位图，翻转与着色都在原地做，
                        // 省掉原先的三次整图拷贝（翻转一份、着色一份、placed 再一份）。
                        if (node.worldScaleX < 0.0) spriteImg = flipLeftRight(spriteImg);
                        if (node.worldScaleY < 0.0) spriteImg = flipTopBottom(spriteImg);
                        {
                            ProfAccum _accum(g_spriteTintNs);
                            applyTintInPlace(spriteImg, node.colorR, node.colorG, node.colorB,
                                             effectiveOpacity);
                        }
                        double anchorPxX = 0.0, anchorPxY = 0.0;
                        computeSpriteAnchorPx(node, spriteImg.width, spriteImg.height, anchorPxX,
                                              anchorPxY);
                        double anchorScreenX = 0.0, anchorScreenY = 0.0;
                        worldPointToScreen(node.worldAnchorX, node.worldAnchorY, viewport,
                                           anchorScreenX, anchorScreenY);
                        ProfAccum _accumComposite(g_spriteCompositeNs);
                        if (std::fabs(node.worldRotationZ) > 0.01) {
                            Image padded;
                            double centerX = 0.0, centerY = 0.0;
                            padSpriteToAnchorCenter(spriteImg, anchorPxX, anchorPxY, padded, centerX,
                                                    centerY);
                            const Image placed =
                                rotateTexture(padded, node.worldRotationZ, centerX, centerY);
                            const int pasteX = static_cast<int>(std::nearbyint(
                                anchorScreenX - placed.width / 2.0));
                            const int pasteY = static_cast<int>(std::nearbyint(
                                anchorScreenY - placed.height / 2.0));
                            composite(img, placed, pasteX, pasteY, srcFactor, dstFactor, clip, &context.clip);
                        } else {
                            const int pasteX =
                                static_cast<int>(std::nearbyint(anchorScreenX - anchorPxX));
                            const int pasteY =
                                static_cast<int>(std::nearbyint(anchorScreenY - anchorPxY));
                            composite(img, spriteImg, pasteX, pasteY, srcFactor, dstFactor, clip, &context.clip);
                        }
                    }   // if (!fusedDone)
                }
                hasSpriteTexture = true;
            }
        }
    }
    (void)hasSpriteTexture;   // 只被 wireframe/名字分支使用，本实现未移植

    // ---------------- Label（非 .fnt：paint_label 整链） ----------------
    bool labelHandled = false;
    Comp* labelComp = node.label();
    const std::string labelFontPath =
        labelComp != nullptr ? resolveFontRefPath(labelComp->json(), *context.index) : "";
    const bool bmFontLabel = endsWithLower(labelFontPath, ".fnt");
    if (context.options.showText && labelComp != nullptr && !bmFontLabel) {
        const ordered_json& data = labelComp->json();
        const LabelLayout* layout = node.labelLayout.get();
        std::string fontFile;
        std::shared_ptr<LabelLayout> recomputed;
        if (layout == nullptr || layout->width != node.width || layout->height != node.height) {
            LabelLayout fresh;
            std::string freshFile;
            TextRefresh refresh;
            refresh.diagnostics = context.stats == nullptr ? nullptr : &context.stats->diagnostics;
            if (!labelLayoutForNode(&node, *context.index, refresh, fresh, freshFile)
                || !fresh.measured) {
                labelHandled = true;   // 参考实现在这里会抛，本实现记为"未绘制并报错"
                err = "Label 布局无法计算: " + node.name;
                return true;
            }
            recomputed = std::make_shared<LabelLayout>(std::move(fresh));
            layout = recomputed.get();
            fontFile = freshFile;
        } else {
            // 复用已存 layout 时参考实现只调 _resolve_truetype_font_path（**不走**系统字体族
            // 回退）：系统字体的 Label 在这里会落到 _get_font 的默认链（本机是 msyh），
            // 于是"布局按 fontFamily 量、字形按默认链画"。这一点与重算分支不同，必须照抄。
            fontFile = acquireFont(resolveTruetypeFontPath(data, *context.index)).file;
        }
        const int cacheMode = firstInt(data, "_N$cacheMode", "_cacheMode", 0);
        const double opacity = cacheMode != 2 ? 255.0 : effectiveOpacity;   // reference_capture 恒为真
        LabelPaintInput input;
        input.font.file = fontFile;
        input.color[0] = static_cast<uint8_t>(node.colorR);
        input.color[1] = static_cast<uint8_t>(node.colorG);
        input.color[2] = static_cast<uint8_t>(node.colorB);
        input.color[3] = static_cast<uint8_t>(node.colorA);
        input.opacity = opacity;
        input.transparentStroke = context.options.probeTransparentStroke;
        Image surface;
        std::string paintError;
        if (paintLabel(*layout, input, (*context.raster), surface, paintError)) {
            Image placed;
            int px = 0, py = 0;
            if (transformSurface(surface, transformNodeOf(node), viewport, layout->left,
                                 layout->top, /*hasLocalSize=*/false, 0.0, 0.0,
                                 /*halfGridSprite=*/false, placed, px, py)) {
                composite(img, placed, px, py, intField(data, "_srcBlendFactor", 770),
                          intField(data, "_dstBlendFactor", 771), clip, &context.clip);
            }
        } else if (!paintError.empty()) {
            err = "Label 纹理绘制失败（" + node.name + "）: " + paintError;
            return false;
        }
        labelHandled = true;
    }

    // ---------------- 文本层 ----------------
    Comp* richComp = node.richText();
    const bool hasText = context.options.showText
        && ((labelComp != nullptr && !labelHandled) || richComp != nullptr);
    Image textLayer;
    Image* layer = &img;
    if (hasText) {
        textLayer = Image(img.width, img.height, 0, 0, 0, 0);
        layer = &textLayer;
    }

    // .fnt：renderer._render_bmfont_text（直接画在文本层上）
    if (context.options.showText && labelComp != nullptr && !labelHandled && sw > 5 && sh > 5) {
        const ordered_json& data = labelComp->json();
        const std::string text = firstString(data, "_N$string", "_string", "");
        if (!text.empty()) {
            BmFontLayoutOptions bmOptions;
            bmOptions.fontSize = firstNumber(data, "_fontSize", "_N$fontSize", 26.0);
            bmOptions.lineHeight = firstNumber(data, "_N$lineHeight", "_lineHeight", 0.0);
            bmOptions.horizontalAlign = firstInt(data, "_N$horizontalAlign", "_horizontalAlign", 0);
            bmOptions.verticalAlign = firstInt(data, "_N$verticalAlign", "_verticalAlign", 0);
            bmOptions.overflow = firstInt(data, "_N$overflow", "_overflow", 0);
            bmOptions.enableWrapText = truthy(firstNonNull(data, "_N$enableWrapText",
                                                            "_enableWrapText"));
            bmOptions.spacingX = firstNumber(data, "_spacingX", "_N$spacingX", 0.0);
            bmOptions.boxWidth = sw;
            bmOptions.boxHeight = sh;
            Comp* outlineComp = node.getComponent("cc.LabelOutline");
            double outlineWidth = 0.0;
            if (outlineComp != nullptr) {
                const ordered_json& od = outlineComp->json();
                const ordered_json& enabled = member(od, "_enabled");
                if (enabled.is_null() ? true : truthy(enabled)) {
                    outlineWidth = numberOr(member(od, "_width"), 0.0) * viewport.scale;
                }
            }
            (void)outlineWidth;   // 位图字体分支不使用描边
            uint8_t textColor[4] = {
                static_cast<uint8_t>(toU8(node.colorR)),
                static_cast<uint8_t>(toU8(node.colorG)),
                static_cast<uint8_t>(toU8(node.colorB)),
                static_cast<uint8_t>(toU8(std::min(effectiveOpacity,
                                                   static_cast<double>(node.colorA))))};
            std::string bmError;
            if (!renderBmFontText(*layer, text, labelFontPath, sx, sy, sw, sh, bmOptions,
                                  textColor, bmError) && !bmError.empty()) {
                err = "位图字体绘制失败（" + node.name + "）: " + bmError;
                return false;
            }
        }
    }

    // RichText
    if (context.options.showText && richComp != nullptr && sw > 0 && sh > 0) {
        const RichLayout* layout = node.richLayout.get();
        if (layout != nullptr) {
            const bool singlePlain = isSinglePlainCanvas(*layout);
            const bool nativeCanvas = singlePlain
                && std::fabs(viewport.scale - 1.0) < 1e-9
                && std::fabs(node.worldScaleX - 1.0) < 1e-9
                && std::fabs(node.worldScaleY - 1.0) < 1e-9
                && std::fabs(node.worldRotationZ) < 1e-9;
            RichPaintInput input;
            // 参考实现这里是 `loader = lambda size: _get_font(size, _resolve_font_path(data))`：
            // 解析不到文件时由 _get_font 落到默认字体链，所以必须过 acquireFont（直接用空路径
            // 会让 loadFontTables 失败并整图报错）
            input.font.file =
                acquireFont(resolveFontRefPath(richComp->json(), *context.index)).file;
            input.textOpacity = 255.0;      // reference_capture 恒为真
            input.imageOpacity = effectiveOpacity;
            input.nativeCanvas = nativeCanvas;
            const ordered_json& atlas = firstNonNull(richComp->json(), "_N$imageAtlas", "_imageAtlas");
            const std::string atlasUuid = atlas.is_object()
                ? strOr(member(atlas, "__uuid__"), "") : "";
            if (!atlasUuid.empty()) {
                input.imageResolver = [&context, atlasUuid](const std::string& name) {
                    RichPaintImage out;
                    const SpriteMeta* info = context.index->resolveAtlasFrame(atlasUuid, name);
                    if (info == nullptr || info->width <= 0.0 || info->height <= 0.0) return out;
                    std::string path = context.index->resolveTexturePath(info->rawTextureUuid);
                    if (path.empty()) {
                        const size_t dot = info->plist.find_last_of('.');
                        path = (dot == std::string::npos ? info->plist : info->plist.substr(0, dot))
                             + ".png";
                    }
                    Image image;
                    std::string decodeError;
                    if (!decodePng(path, image, decodeError)) return out;
                    // 图集帧是 rotated 裁剪后的帧：宽高互换，按 rotate90 还原
                    if (info->rotated) image = rotate90(image);
                    out.found = true;
                    out.image = std::move(image);
                    return out;
                };
            }
            RichPaintResult painted;
            std::string richError;
            if (!paintRichText(*layout, input, (*context.raster), painted, richError)) {
                if (richError.rfind("图片片段无法解析", 0) == 0) {
                    // 参考实现在 layout 阶段就会跳过解析不到的图片片段，这里视为同一事实
                    painted = RichPaintResult();
                } else {
                    err = "RichText 绘制失败（" + node.name + "）: " + richError;
                    return false;
                }
            }
            if (!painted.image.empty()) {
                const double left = painted.left + (node.width - layout->width) / 2.0;
                const double top = painted.top + (node.height - layout->height) / 2.0;
                Image placed;
                int px = 0, py = 0;
                bool placedOk = false;
                if (nativeCanvas) {
                    placedOk = transformSurface(painted.image, transformNodeOf(node), viewport, left,
                                                top, /*hasLocalSize=*/false, 0.0, 0.0,
                                                /*halfGridSprite=*/false, placed, px, py);
                } else {
                    placedOk = placeTextSurface(painted.image, node, viewport, left, top, placed,
                                                px, py);
                }
                if (placedOk) alphaCompositeClipped(*layer, placed, px, py);
            }
        }
    }

    if (hasText) {
        const Mask* textClip = clip;
        std::optional<Mask> softClip;
        if (labelComp != nullptr && !labelHandled) {
            const ordered_json& data = labelComp->json();
            const int overflow = firstInt(data, "_N$overflow", "_overflow", 0);
            if (overflow == 1 || overflow == 2) {
                const Mask own = nodeMask(maskNodeOf(node), viewport, 0, false, 0.1, nullptr);
                softClip = textClip == nullptr ? own : intersectMasks(*textClip, own);
                textClip = &*softClip;
            }
            Comp* shadow = node.getEnabledComponent("cc.LabelShadow");
            if (shadow != nullptr) {
                const ordered_json& sd = shadow->json();
                const ordered_json& offset = member(sd, "_offset");
                const double offsetX = offset.is_object() ? numberOr(member(offset, "x"), 2.0) : 2.0;
                const double offsetY = offset.is_object() ? numberOr(member(offset, "y"), 2.0) : 2.0;
                const ordered_json& color = member(sd, "_color");
                const int colorR = color.is_object() ? toU8(numberOr(member(color, "r"), 0.0)) : 0;
                const int colorG = color.is_object() ? toU8(numberOr(member(color, "g"), 0.0)) : 0;
                const int colorB = color.is_object() ? toU8(numberOr(member(color, "b"), 0.0)) : 0;
                const int colorA = color.is_object() ? toU8(numberOr(member(color, "a"), 255.0))
                                                     : 255;
                int bl = 0, bt = 0, br = 0, bb = 0;
                if (getBBox(*layer, bl, bt, br, bb)) {
                    const double radius = std::max(0.0, numberOr(member(sd, "_blur"), 2.0)
                                                             * viewport.scale);
                    const int pad = static_cast<int>(std::ceil(radius * 3.0)) + 1;
                    const int boxLeft = bl - pad, boxTop = bt - pad;
                    const int boxRight = br + pad, boxBottom = bb + pad;
                    const Mask cropped = channelOf(cropImage(*layer, boxLeft, boxTop, boxRight,
                                                             boxBottom), 3);
                    const Mask blurred = gaussianBlurL(cropped, static_cast<float>(radius));
                    const Mask alpha = maskPointRound(blurred, colorA, 255);
                    Image shadowLayer(alpha.width, alpha.height,
                                      static_cast<uint8_t>(colorR),
                                      static_cast<uint8_t>(colorG),
                                      static_cast<uint8_t>(colorB), 0);
                    shadowLayer = putAlpha(shadowLayer, alpha);
                    composite(img, shadowLayer,
                              boxLeft + static_cast<int>(std::nearbyint(offsetX * viewport.scale)),
                              boxTop - static_cast<int>(std::nearbyint(offsetY * viewport.scale)),
                              770, 771, textClip, &context.clip);
                }
            }
        }
        Comp* component = labelHandled ? richComp : (labelComp != nullptr ? labelComp : richComp);
        const int srcFactor = component != nullptr
            ? intField(component->json(), "_srcBlendFactor", 770) : 770;
        const int dstFactor = component != nullptr
            ? intField(component->json(), "_dstBlendFactor", 771) : 771;
        int bl = 0, bt = 0, br = 0, bb = 0;
        if (getBBox(*layer, bl, bt, br, bb)) {
            const Image cropped = cropImage(*layer, bl, bt, br, bb);
            composite(img, cropped, bl, bt, srcFactor, dstFactor, textClip, &context.clip);
        }
    }

    if (!context.options.probeSelfImageOnly && !context.options.probeSelfTextOnly) {
        for (Node* child : node.children) {
            if (!renderNode(context, *child, img, clip, effectiveOpacity, err)) return false;
        }
        if (context.options.lua) {
            for (DynamicChild& dc : node.dynamicChildren) {
                if (dc.node == nullptr) continue;
                const bool conditional = dc.conditional;
                const int fillR = conditional ? 180 : 255;
                const int fillG = conditional ? 120 : 180;
                const int fillB = conditional ? 220 : 50;
                const int fillA = conditional ? 20 : 30;
                const int borderA = conditional ? 200 : 220;
                int sx = 0, sy = 0, sw = 0, sh = 0;
                toScreen(*dc.node, viewport, sx, sy, sw, sh);
                if (context.options.dynamicOverlay) {
                    blendSolidRect(img, sx, sy, sx + sw, sy + sh, fillR, fillG, fillB, fillA, &context.clip);
                }
                if (!renderNode(context, *dc.node, img, nullptr, effectiveOpacity, err)) return false;
                if (context.options.dynamicOverlay && sw > 0 && sh > 0) {
                    drawRectOutline(img, sx, sy, sx + sw - 1, sy + sh - 1, fillR, fillG, fillB, borderA,
                                    &context.clip);
                }
            }
        }
    }
    return true;
}

bool renderNode(RenderContext& context, Node& node, Image& img, const Mask* clip,
                double inheritedOpacity, std::string& err) {
    if (!nodeIsVisible(context, node)) return true;
    // 增量重绘：与裁剪区不相交的子树整棵跳过（含其 Mask 构建与全部子节点）。
    if (context.clip.active && !context.cull.empty()
        && !context.options.probeSelfImageOnly && !context.options.probeSelfTextOnly) {
        const auto cullIt = context.cull.find(&node);
        if (cullIt != context.cull.end() && !cullIt->second.unbounded
            && cullBoxMissesClip(cullIt->second, context.clip)) {
            return true;
        }
    }
    Node* previousCurrent = context.currentNode;
    context.currentNode = &node;
    std::optional<Mask> clipStorage;
    const Mask* effectiveClip = clip;
    Comp* maskComp = node.getEnabledComponent("cc.Mask");
    if (maskComp != nullptr && !context.options.probeSelfImageOnly
        && !context.options.probeSelfTextOnly) {
        const ordered_json& data = maskComp->json();
        const int kind = intField(data, "_type", 0);
        const ordered_json& invertedValue = member(data, "_N$inverted");
        const bool inverted = invertedValue.is_null() ? truthy(member(data, "_inverted"))
                                                     : truthy(invertedValue);
        const ordered_json& thresholdValue = member(data, "_N$alphaThreshold");
        const double threshold = thresholdValue.is_null()
            ? numberOr(member(data, "_alphaThreshold"), 0.1)
            : numberOr(thresholdValue, 0.1);
        Image spriteTexture;
        bool hasSpriteTexture = false;
        if (kind == 2 && context.options.sprites) {
            const ordered_json& ref = member(data, "_spriteFrame");
            const std::string uuid = ref.is_object() ? strOr(member(ref, "__uuid__"), "") : "";
            if (!uuid.empty()) {
                const double sx = node.worldScaleX * node.width * context.viewport.scale;
                const double sy = node.worldScaleY * node.height * context.viewport.scale;
                hasSpriteTexture = context.resolveSprite(
                    uuid, std::max(1, static_cast<int>(std::nearbyint(std::fabs(sx)))),
                    std::max(1, static_cast<int>(std::nearbyint(std::fabs(sy)))), ordered_json(),
                    false, 1.0, 1.0, spriteTexture);
            }
        }
        const Mask own = nodeMask(maskNodeOf(node), context.viewport, kind, inverted, threshold,
                                  hasSpriteTexture ? &spriteTexture : nullptr);
        clipStorage = effectiveClip == nullptr ? own : intersectMasks(*effectiveClip, own);
        effectiveClip = &*clipStorage;
    }
    const bool ok = renderNodeContents(context, node, img, effectiveClip, inheritedOpacity, err);
    context.currentNode = previousCurrent;
    return ok;
}

bool nodeHasInvertedMask(Node& node) {
    Comp* mask = node.getEnabledComponent("cc.Mask");
    if (mask == nullptr) return false;
    const ordered_json& data = mask->json();
    const ordered_json& invertedValue = member(data, "_N$inverted");
    return invertedValue.is_null() ? truthy(member(data, "_inverted")) : truthy(invertedValue);
}

bool cullBoxMissesClip(const CullBox& b, const ClipRect& clip) {
    return b.x1 + 2 < clip.x0 || b.x0 - 2 >= clip.x1 || b.y1 + 2 < clip.y0 || b.y0 - 2 >= clip.y1;
}

CullBox computeCullBoxes(Node& node, const Viewport& vp,
                         std::unordered_map<const Node*, CullBox>& out) {
    CullBox box;
    nodeScreenBounds(node, vp, box.x0, box.y0, box.x1, box.y1);
    box.unbounded = nodeHasInvertedMask(node);
    auto merge = [&](const CullBox& c) {
        box.x0 = std::min(box.x0, c.x0); box.y0 = std::min(box.y0, c.y0);
        box.x1 = std::max(box.x1, c.x1); box.y1 = std::max(box.y1, c.y1);
        box.unbounded = box.unbounded || c.unbounded;
    };
    for (Node* child : node.children) merge(computeCullBoxes(*child, vp, out));
    for (DynamicChild& dc : node.dynamicChildren)
        if (dc.node != nullptr) merge(computeCullBoxes(*dc.node, vp, out));
    out[&node] = box;
    return box;
}

} // namespace

// 图集 plist 的兄弟 .png（与 getSpriteImage 的回落口径一致）
std::string atlasTexturePath(const AssetIndex& index, const std::string& atlasUuid) {
    const std::string plist = index.resolveAtlasPath(atlasUuid);
    if (plist.empty()) return "";
    const size_t dot = plist.find_last_of('.');
    return (dot == std::string::npos ? plist : plist.substr(0, dot)) + ".png";
}

// 整棵树用到的贴图文件（去重）：cc.Sprite 直接引用的帧 + RichText 图集的整张纹理
// （RichText 的帧在绘制时按名字解析，但纹理只有一张）。动态注入的精灵不在其中，
// 它们仍走按需解码，行为不变。
std::vector<std::string> collectSpriteTexturePaths(Node* root, const AssetIndex& index) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    const auto add = [&](const std::string& path) {
        if (!path.empty() && seen.insert(path).second) out.push_back(path);
    };
    std::function<void(Node*)> walk = [&](Node* node) {
        if (node == nullptr) return;
        Comp* sprite = node->sprite();
        if (sprite != nullptr) {
            const ordered_json& data = sprite->json();
            const ordered_json& ref = member(data, "_spriteFrame");
            const std::string uuid = ref.is_object() ? strOr(member(ref, "__uuid__"), "") : "";
            if (!uuid.empty()) {
                const SpriteMeta* info = index.resolveSpriteFrame(uuid);
                if (info != nullptr) add(spriteTexturePath(index, *info));
            }
        }
        Comp* rich = node->richText();
        if (rich != nullptr) {
            const ordered_json& atlas =
                firstNonNull(rich->json(), "_N$imageAtlas", "_imageAtlas");
            const std::string atlasUuid =
                atlas.is_object() ? strOr(member(atlas, "__uuid__"), "") : "";
            if (!atlasUuid.empty()) add(atlasTexturePath(index, atlasUuid));
        }
        for (Node* child : node->children) walk(child);
    };
    walk(root);
    return out;
}

bool renderPreview(Node* root, const AssetIndex& index, AtlasCache& atlas,
                   const RenderOptions& options, Image& out, RenderStats& stats,
                   std::string& err) {
    if (root == nullptr) {
        err = "根节点为空";
        return false;
    }
    if (!mathMatchReady()) {
        err = "无法从 ucrtbase.dll 解析 sin/cos/tan/atan2（当前为 " + mathMatchSource()
            + "）：三角函数与参考实现无法逐位一致，拒绝出图";
        return false;
    }
    // cocos_canvas=True 的视口：img 尺寸 × scale，零偏移
    const int imageW = static_cast<int>(options.canvasWidth * options.scale);
    const int imageH = static_cast<int>(options.canvasHeight * options.scale);
    const uint8_t bgR = options.showBackground ? 30 : 0;
    const uint8_t bgG = options.showBackground ? 30 : 0;
    const uint8_t bgB = options.showBackground ? 35 : 0;
    const uint8_t bgA = options.showBackground ? 255 : 0;
    const bool reuse = options.reuseTarget && options.clip.active && !out.empty() &&
                       out.width == imageW && out.height == imageH;
    if (reuse) {
        // 增量重绘：保留上一帧整图，只把裁剪区重置为背景，随后按裁剪区重放整棵渲染树。
        // 矩形外像素依赖的节点都不会写入该区之外，故原值即正确结果。
        const ClipRect& r = options.clip;
        const int y0 = std::max(0, r.y0), y1 = std::min(imageH, r.y1);
        const int x0 = std::max(0, r.x0), x1 = std::min(imageW, r.x1);
        for (int y = y0; y < y1; y++) {
            uint8_t* row = out.at(x0, y);
            for (int x = x0; x < x1; x++) {
                row[0] = bgR; row[1] = bgG; row[2] = bgB; row[3] = bgA;
                row += 4;
            }
        }
    } else {
        out = options.showBackground ? Image(imageW, imageH, 30, 30, 35, 255)
                                     : Image(imageW, imageH, 0, 0, 0, 0);
    }

    if (options.sprites) {
        // 先把本次要用的贴图并行解码好：单张 PNG 的解码是串行的，逐张按需解码时
        // 大图会一张接一张地串起来（实测 100ms 量级）。解码结果与按需解码完全相同。
        ProfScope _p("render.prefetchTextures");
        atlas.prefetch(collectSpriteTexturePaths(root, index));
    }

    RenderContext context;
    context.index = &index;
    context.atlas = &atlas;
    context.options = options;
    // 文本后端可跨帧复用（options.textRaster 非空时沿用调用方的实例，避免每次渲染
    // 重开 FreeType 库与字体句柄）；为空时维持历史行为，临时新建、本函数结束即销毁。
    std::unique_ptr<ITextRaster> ownedRaster;
    ITextRaster* raster = options.textRaster;
    if (raster == nullptr) {
        ownedRaster = createTextRaster(options.textRasterBackend, err);
        raster = ownedRaster.get();
    }
    if (raster == nullptr) return false;
    context.raster = raster;
    context.stats = &stats;
    context.clip = options.clip;
    context.viewport.imgW = imageW;
    context.viewport.imgH = imageH;
    context.viewport.scale = options.scale;
    context.viewport.offsetX = 0.0;
    context.viewport.offsetY = 0.0;
    // 增量重绘：先把每个节点的子树保守包围盒算好，脏区外的子树在 renderNode 里整棵跳过，
    // 省掉与之无关的逐节点准备（精灵九宫格/缩放/着色、文本栅格、遮罩构建）与像素工作。
    if (options.clip.active) {
        ProfScope _p("render.cullBoxes");
        computeCullBoxes(*root, context.viewport, context.cull);
    }

    const bool rendered = renderNode(context, *root, out, nullptr, 255.0, err);
    profReportAccum("render.spriteResolve", g_spriteResolveNs);
    reportSpriteFrameProfile();
    profReportAccum("render.spriteTint", g_spriteTintNs);
    profReportAccum("render.spriteComposite", g_spriteCompositeNs);
    return rendered;
}

bool alphaBounds(const Image& img, int threshold, int& x0, int& y0, int& x1, int& y1) {
    if (img.width <= 0 || img.height <= 0) return false;
    int minX = img.width, minY = img.height, maxX = -1, maxY = -1;
    for (int y = 0; y < img.height; y++) {
        for (int x = 0; x < img.width; x++) {
            if (img.at(x, y)[3] < threshold) continue;
            if (x < minX) minX = x;
            if (x > maxX) maxX = x;
            if (y < minY) minY = y;
            if (y > maxY) maxY = y;
        }
    }
    if (maxX < 0) return false;
    x0 = minX;
    y0 = minY;
    x1 = maxX;
    y1 = maxY;
    return true;
}

void nodeScreenBounds(const Node& node, const Viewport& viewport, int& x0, int& y0, int& x1,
                      int& y1) {
    int sx = 0, sy = 0, sw = 0, sh = 0;
    toScreen(node, viewport, sx, sy, sw, sh);
    double left = sx, top = sy, right = sx + sw, bottom = sy + sh;
    // 文本画布（含 padding/描边）可能比节点尺寸大；按两侧对称外扩，保证覆盖真实绘制范围。
    double excessW = 0.0, excessH = 0.0;
    if (node.hasLabelLayout && node.labelLayout) {
        const LabelLayout& l = *node.labelLayout;
        excessW = std::max(0.0, l.canvasWidth - node.width) + l.outlineWidth * 2.0;
        excessH = std::max(0.0, l.canvasHeight - node.height) + l.outlineWidth * 2.0;
        if (l.hasShadow) {
            const double pad = std::ceil(std::max(0.0, l.shadow.blur) * 3.0) + 1.0;
            excessW += std::fabs(l.shadow.dx) + pad * 2.0;
            excessH += std::fabs(l.shadow.dy) + pad * 2.0;
        }
    }
    if (node.richLayout) {
        excessW = std::max(excessW, std::max(0.0, node.richLayout->width - node.width));
        excessH = std::max(excessH, std::max(0.0, node.richLayout->height - node.height));
    }
    const double growX = std::ceil(excessW * std::fabs(node.worldScaleX) * viewport.scale);
    const double growY = std::ceil(excessH * std::fabs(node.worldScaleY) * viewport.scale);
    // 再留 2px 兜住旋转/落位的整数取整误差（旋转已由 absWidth/absHeight 的 AABB 覆盖）。
    x0 = static_cast<int>(std::floor(left - growX - 2.0));
    y0 = static_cast<int>(std::floor(top - growY - 2.0));
    x1 = static_cast<int>(std::ceil(right + growX + 2.0));
    y1 = static_cast<int>(std::ceil(bottom + growY + 2.0));
}

bool renderNodeLayer(Node& node, const AssetIndex& index, AtlasCache& atlas,
                     const RenderOptions& options, Image& out, std::string& err) {
    RenderOptions probe = options;
    probe.showBackground = false;
    if (options.probeSelfImageOnly) {
        probe.showText = false;
        probe.sprites = true;
    } else {
        probe.showText = true;       // 文字层：只画文字
        probe.sprites = false;
    }

    const double scale = options.scale > 0.0 ? options.scale : 1.0;
    const int scaledW = static_cast<int>(options.canvasWidth * scale);
    const int scaledH = static_cast<int>(options.canvasHeight * scale);
    // 左右/上下各留半圈余量，避免自身图片略超画布时就被截断
    const int layerW = scaledW + options.canvasWidth;
    const int layerH = scaledH + options.canvasHeight;

    RenderContext context;
    context.index = &index;
    context.atlas = &atlas;
    context.options = probe;
    std::unique_ptr<ITextRaster> ownedRaster = createTextRaster(probe.textRasterBackend, err);
    if (ownedRaster == nullptr) return false;
    context.raster = ownedRaster.get();
    context.stats = nullptr;
    context.clip = ClipRect{};   // 层采集是独立大画布视口，不参与增量裁剪
    context.viewport.imgW = layerW;
    context.viewport.imgH = layerH;
    context.viewport.scale = scale;
    // 把整图的画布居中放进大画布，保证画布之外的自身内容也在采样范围内
    context.viewport.offsetX = static_cast<double>(layerW - scaledW) / 2.0;
    context.viewport.offsetY = static_cast<double>(layerH - scaledH) / 2.0;

    out = Image(layerW, layerH, 0, 0, 0, 0);
    return renderNode(context, node, out, nullptr, 255.0, err);
}

void collectSfxNodeIds(Node* root, std::set<int>& out) {
    if (root == nullptr) return;
    if (root->getEnabledComponent("cc.SFX") != nullptr) out.insert(root->idx);
    for (Node* child : root->children) collectSfxNodeIds(child, out);
}

bool renderApproximateSfxFrame(const SfxFrameRequest& request, Image& image,
                              std::vector<std::string>& warnings, std::string& error) {
    std::shared_ptr<const SfxAssets> assets;
    if (!loadSfxAssets(request.clientRoot, request.pssPath, assets, error)) return false;
    Node node;
    node.idx = 0; node.name = "SFX";
    node.worldAnchorX = request.anchorX; node.worldAnchorY = request.anchorY;
    node.worldScaleX = request.scaleX; node.worldScaleY = request.scaleY;
    node.worldRotationZ = request.rotation;
    node.colorR = request.red; node.colorG = request.green; node.colorB = request.blue;
    ordered_json component = {{"pssPath", request.pssPath}, {"z", request.z},
                             {"loop", request.loop}, {"isPerspective", request.perspective}};
    Comp comp;
    comp.type = "cc.SFX"; comp.data = &component; comp.owner = &node;
    node.comps.push_back(comp);
    RenderContext context;
    context.options.sfxEnabled = true; context.options.sfxAllNodes = true;
    context.options.sfxRoot = request.clientRoot; context.options.sfxTime = request.time;
    context.options.sfxWarnings = &warnings;
    context.viewport.imgW = request.width; context.viewport.imgH = request.height;
    image = Image(request.width, request.height, 0, 0, 0, 0);
    renderNodeSfx(context, node, image, request.opacity);
    return true;
}

} // namespace pr
