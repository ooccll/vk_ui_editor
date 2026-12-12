// render_node.cpp — 节点遍历与主渲染流程（对应 renderer.render_preview + _render_node）
#include "render_node.h"

#include "background_blur.h"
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
// SFX 画面由隔离的客户端引擎工作进程提供。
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

BmFontLayoutOptions bmFontOptions(const ordered_json& data, double width, double height, bool unclipped) {
    BmFontLayoutOptions options;
    options.fontSize = firstNumber(data, "_fontSize", "_N$fontSize", 26.0);
    options.lineHeight = firstNumber(data, "_N$lineHeight", "_lineHeight", 0.0);
    options.horizontalAlign = firstInt(data, "_N$horizontalAlign", "_horizontalAlign", 0);
    options.verticalAlign = firstInt(data, "_N$verticalAlign", "_verticalAlign", 0);
    options.overflow = effectiveLabelOverflow(data);
    options.disablePixelClip = unclipped;
    options.enableWrapText = truthy(firstNonNull(data, "_N$enableWrapText", "_enableWrapText"));
    options.spacingX = firstNumber(data, "_spacingX", "_N$spacingX", 0.0);
    options.boxWidth = width;
    options.boxHeight = height;
    applyVerticalBmFontOptions(data, options);
    return options;
}

std::pair<double, double> bmFontGlyphPadding(const Comp* shadow) {
    if (!shadow) return {2, 2};
    const auto& data = shadow->json();
    const auto& offset = member(data, "_offset");
    const double blur = std::ceil(std::max(0.0, numberOr(member(data, "_blur"), 2.0)) * 3) + 1;
    return {2 + std::abs(numberOr(member(offset, "x"), 2.0)) + blur,
            2 + std::abs(numberOr(member(offset, "y"), 2.0)) + blur};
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
    out.hasLinear=node.hasLinear;out.linA=node.linA;out.linB=node.linB;out.linC=node.linC;out.linD=node.linD;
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
CullBox computeCullBoxes(Node& node, const Viewport& vp, const AssetIndex& index,
                         std::unordered_map<const Node*, CullBox>& out);

struct RenderContext {
    const AssetIndex* index = nullptr;
    AtlasCache* atlas = nullptr;
    Viewport viewport;
    bool projectExternalSfx = false;
    bool localTextRaster = false;
    RenderOptions options;
    RenderStats* stats = nullptr;
    // 文本后端：可能是本函数临时新建（局部 unique_ptr 持有），也可能是调用方传入并
    // 复用（RenderOptions::textRaster）。故这里只持裸指针，生命周期由外部管理。
    ITextRaster* raster = nullptr;
    Node* currentNode = nullptr;   // 当前遍历节点（诊断归属用，随递归保存/恢复）
    // 输出像素矩形裁剪（增量重绘用）。active=false 时全幅渲染，行为与历史一致。
    ClipRect clip;
    const BackgroundBlurLevel* blurTarget = nullptr;
    const Mask* blurClip = nullptr;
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
                double inheritedOpacity, std::string& err, bool inheritBlurClip = true);

// renderer._node_is_visible：hidden 一票否决；forcedVisible 可覆盖 active=false。
// 两个集合为空时与既有行为逐位一致。
bool nodeIsVisible(const RenderContext& context, const Node& node) {
    if (node.externalImage && !context.options.showReferenceImages) return false;
    if (!context.options.hiddenNodes.empty()
        && context.options.hiddenNodes.count(node.idx) > 0) {
        return false;
    }
    if (!node.active && context.options.forcedVisibleNodes.count(node.idx) == 0) return false;
    return true;
}

// Interactive preview composites the asynchronous frame; exports request the same native worker.
bool renderNodeSfx(RenderContext& context, Node& node, Image& img, double effectiveOpacity, std::string& err) {
    if (!context.options.sfxEnabled || context.options.sfxRoot.empty()) return true;
    if (!context.options.sfxAllNodes && node.idx != context.options.sfxNodeId) return true;
    Comp* sfxComp = node.getEnabledComponent("cc.SFX");
    if (sfxComp == nullptr) return true;
    const ordered_json& data = sfxComp->json();
    const std::string pssRel = strOr(member(data, "pssPath"), "");
    if (pssRel.empty()) return true;
    if (context.options.sfxExternalFrame) {
        const Image* frame = context.options.sfxFrame;
        if (!frame || frame->empty()) return true;
        int x = 0, y = 0;
        Image projected;
        if (context.projectExternalSfx) {
            // 工作进程帧覆盖设计画布，左上角对应世界坐标 (0, canvasHeight)。
            TransformNode topLeft;
            topLeft.anchorX = 0.0;
            topLeft.anchorY = 1.0;
            topLeft.worldAnchorY = context.options.canvasHeight;
            if (!transformSurface(*frame, topLeft, context.viewport, 0, 0, true,
                                  context.options.canvasWidth, context.options.canvasHeight,
                                  false, projected, x, y)) return true;
            frame = &projected;
        }
        composite(img, *frame, x, y, 1, 771, nullptr, &context.clip);
        return true;
    }
    const Viewport& vp = context.viewport;
    SfxFrameRequest request;
    request.clientRoot = context.options.sfxRoot; request.pssPath = pssRel;
    request.width = img.width; request.height = img.height; request.time = context.options.sfxTime;
    const auto [originX, originY] = sfxWorldOrigin(node);
    request.anchorX = vp.offsetX + originX * vp.scale;
    request.anchorY = vp.offsetY + originY * vp.scale;
    request.scaleX = vp.scale * node.worldScaleX; request.scaleY = vp.scale * node.worldScaleY;
    request.rotation = node.worldRotationZ; request.opacity = effectiveOpacity;
    request.red = node.colorR; request.green = node.colorG; request.blue = node.colorB;
    request.z = numOr(member(data, "z"), 0.5);
    request.perspective = truthy(member(data, "isPerspective"));
    request.loop = member(data, "loop").is_null() || truthy(member(data, "loop"));
    Image frame;
    std::vector<std::string> warnings;
    if (!renderClientSfxFrame(request, frame, warnings, err)) return false;
    if (context.options.sfxWarnings)
        for (const auto& w : warnings) context.options.sfxWarnings->push_back(node.name + ": " + w);
    composite(img, frame, 0, 0, 1, 771, nullptr, &context.clip);
    return true;
}

// renderer._render_node_contents：wireframe / 名字标签 / 动态控件分支未移植（调用方不会开启）
// Bilinear image sampling through the full parent matrix (including skew/reflection).
void renderExternalImage(const Node& node, const Viewport& vp, Image& out,
                         const Mask* mask, double opacity, const ClipRect& clip) {
    if (!node.externalImage || node.externalImage->empty() || node.width <= 0 || node.height <= 0) return;
    const auto& source = *node.externalImage;
    const double a = node.linA * vp.scale, b = -node.linC * vp.scale;
    const double c = -node.linB * vp.scale, d = node.linD * vp.scale;
    const double determinant = a * d - b * c;
    if (!std::isfinite(determinant) || std::fabs(determinant) < 1e-12) return;
    const double ox = -node.anchorX * node.width, oy = (1-node.anchorY) * node.height;
    const double tx = vp.offsetX + (node.worldAnchorX + node.linA*ox + node.linC*oy) * vp.scale;
    const double ty = vp.imgH - vp.offsetY - (node.worldAnchorY + node.linB*ox + node.linD*oy) * vp.scale;
    const int x0 = int(std::clamp(std::floor(vp.offsetX+node.absLeft*vp.scale), 0., double(out.width)));
    const int x1 = int(std::clamp(std::ceil(vp.offsetX+(node.absLeft+node.absWidth)*vp.scale), 0., double(out.width)));
    const int y0 = int(std::clamp(std::floor(vp.imgH-vp.offsetY-(node.absBottom+node.absHeight)*vp.scale), 0., double(out.height)));
    const int y1 = int(std::clamp(std::ceil(vp.imgH-vp.offsetY-node.absBottom*vp.scale), 0., double(out.height)));
    for (int y=y0; y<y1; ++y) for (int x=x0; x<x1; ++x) {
        if (clip.active && (x<clip.x0 || x>=clip.x1 || y<clip.y0 || y>=clip.y1)) continue;
        const double dx=x+.5-tx, dy=y+.5-ty;
        const double lx=(d*dx-b*dy)/determinant, ly=(a*dy-c*dx)/determinant;
        if (lx<0 || ly<0 || lx>=node.width || ly>=node.height) continue;
        const double sx=std::clamp(lx/node.width*source.width-.5, 0., double(source.width-1));
        const double sy=std::clamp(ly/node.height*source.height-.5, 0., double(source.height-1));
        const int ix=int(sx), iy=int(sy), jx=std::min(ix+1,source.width-1), jy=std::min(iy+1,source.height-1);
        const double fx=sx-ix, fy=sy-iy;
        double rgba[4];
        for (int k=0;k<4;++k)
            rgba[k]=(source.at(ix,iy)[k]*(1-fx)+source.at(jx,iy)[k]*fx)*(1-fy)
                   +(source.at(ix,jy)[k]*(1-fx)+source.at(jx,jy)[k]*fx)*fy;
        const double alpha=rgba[3]/255.*std::floor(opacity)/255.*(mask ? mask->at(x,y)/255. : 1.);
        auto* pixel=out.at(x,y);
        const int tint[3]={node.colorR,node.colorG,node.colorB};
        for (int k=0;k<3;++k) pixel[k]=uint8_t(std::clamp(std::lround(rgba[k]*tint[k]/255.*alpha+pixel[k]*(1-alpha)),0l,255l));
        pixel[3]=uint8_t(std::clamp(std::lround(255*alpha+pixel[3]*(1-alpha)),0l,255l));
    }
}

void modulateProbeTextOpacity(Image& image,double opacity) {
    const double factor=std::floor(std::clamp(opacity,0.,255.))/255.;
    if(factor==1)return;
    // GPU text textures already carry glyph/style/color alpha. Node and ancestor
    // opacity tint that texture after sampling; they must not replace color alpha.
    for(size_t i=3;i<image.pixels.size();i+=4)
        image.pixels[i]=uint8_t(std::floor(image.pixels[i]*factor+.5));
}

bool renderNodeContents(RenderContext& context, Node& node, Image& img, const Mask* clip,
                        double inheritedOpacity, std::string& err) {
    if (!nodeIsVisible(context, node)) return true;
    const Viewport& viewport = context.viewport;

    const double nodeOpacity = std::max(0.0, std::min(255.0, node.opacity));
    const double effectiveOpacity = inheritedOpacity * (nodeOpacity / 255.0);
    if (effectiveOpacity <= 0.5) return true;

    // SFX 特效（与节点尺寸无关，故在 sw/sh 判定之前绘制）
    if (!context.options.probeSelfImageOnly && !context.options.probeSelfTextOnly) {
        if (!renderNodeSfx(context, node, img, effectiveOpacity, err)) return false;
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
    if (node.externalImage && !context.options.probeSelfTextOnly)
        renderExternalImage(node, viewport, img, clip, effectiveOpacity, context.clip);
    Comp* spriteComp = node.sprite();
    const auto& override = context.options.previewSpriteFrame;
    const bool hasOverride = override.node == &node;
    if ((spriteComp != nullptr || hasOverride) && context.options.sprites && sw > 0 && sh > 0
        && !context.options.probeSelfTextOnly) {
        const ordered_json emptySprite;
        const auto& spriteData = spriteComp ? spriteComp->json() : emptySprite;
        const auto& ref = member(spriteData, "_spriteFrame");
        const auto sfUuid = hasOverride ? override.uuid : strOr(member(ref, "__uuid__"), "");
        if (!sfUuid.empty()) {
            const int renderW = std::max(1, static_cast<int>(
                std::nearbyint(node.worldRenderWidth * viewport.scale)));
            const int renderH = std::max(1, static_cast<int>(
                std::nearbyint(node.worldRenderHeight * viewport.scale)));
            const double previewScaleX = node.worldScaleX * viewport.scale;
            const double previewScaleY = node.worldScaleY * viewport.scale;
            const bool blurSprite = context.blurTarget && spriteBackgroundBlur(node);
            const int spriteType = intField(spriteData, "_type", 0);
            bool opaqueBackground = false;
            bool nativeSprite = !blurSprite && spriteType == 0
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
                                                   spriteImg, blurSprite && spriteType == 0);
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
                if (blurSprite) {
                    if (auto* ext = node.getEnabledComponent("cc.SpriteExt")) {
                        const auto& flipX = member(ext->json(), "flippedX");
                        const auto& flipY = member(ext->json(), "flippedY");
                        if (flipX.is_boolean() && flipX.get<bool>()) spriteImg = flipLeftRight(spriteImg);
                        if (flipY.is_boolean() && flipY.get<bool>()) spriteImg = flipTopBottom(spriteImg);
                    }
                    Image sampled;
                    int pasteX = 0, pasteY = 0;
                    auto transform = transformNodeOf(node);
                    transform.hasLinear = node.hasLinear;
                    transform.linA = node.linA; transform.linB = node.linB;
                    transform.linC = node.linC; transform.linD = node.linD;
                    if (transformSurface(spriteImg, transform, viewport, 0.0, 0.0,
                                         true, node.width, node.height, false, sampled, pasteX, pasteY)) {
                        ProfAccum _accum(g_spriteCompositeNs);
                        compositeSpriteBackgroundBlur(img, sampled, pasteX, pasteY,
                            context.blurClip, *context.blurTarget);
                    }
                } else if (nativeSprite || opaqueBackground) {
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
        labelComp != nullptr ? resolveLabelFontRefPath(node, labelComp->json(), *context.index) : "";
    const bool bmFontLabel = endsWithLower(labelFontPath, ".fnt");
    const bool verticalBmFont = bmFontLabel && verticalLabelEnabled(labelComp->json());
    const bool transformedEllipsis = bmFontLabel && node.labelEllipsis &&
        (viewport.scale != 1.0 || (node.hasLinear &&
            (node.linA != 1.0 || node.linB != 0.0 || node.linC != 0.0 || node.linD != 1.0)));
    if (context.options.showText && bmFontLabel &&
        ((context.options.probeSemantic && context.options.probeGpuText) ||
         ((verticalBmFont || transformedEllipsis || node.wrapLabelLayout) && !context.localTextRaster))) {
        // Fit and place vertical and shortened text in local coordinates on both backends.
        // Ordinary horizontal CPU rendering keeps the legacy direct-to-screen path.
        Node local = node;
        local.comps.erase(std::remove_if(local.comps.begin(),local.comps.end(),
            [](const Comp& c){return c.type=="cc.RichText";}),local.comps.end());
        Image surface, placed;double left=0,top=0;int px=0,py=0;
        if (!renderLocalText(local,*context.index,*context.atlas,context.raster,surface,left,top,err,&context.options))return false;
        auto transform=transformNodeOf(node);
        transform.hasLinear=node.hasLinear;transform.linA=node.linA;transform.linB=node.linB;
        transform.linC=node.linC;transform.linD=node.linD;
        if (transformSurface(surface,transform,viewport,left,top,false,0,0,false,placed,px,py)) {
            modulateProbeTextOpacity(placed,effectiveOpacity);
            const auto& data=labelComp->json();
            composite(img,placed,px,py,intField(data,"_srcBlendFactor",770),intField(data,"_dstBlendFactor",771),clip,&context.clip);
        }
        labelHandled=true;
    }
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
            if (!node.previewFontFile.empty()) fontFile = node.previewFontFile;
            else if (node.wrapLabelLayout || node.localizedTextFor(*labelComp) ||
                     (context.raster && context.raster->usesEngineCanvas()))
                fontFile = node.labelFontFile;
            else fontFile = acquireFont(resolveTruetypeFontPath(data, *context.index)).file;
        }
        // 探测扩展画布但不重排：同步平移像素笔位和绘制偏移，文档位置保持不变。
        LabelLayout expanded;
        if (context.options.probeUnclippedText) {
            expanded = *layout;
            double l = 0, t = 0, r = layout->canvasWidth, b = layout->canvasHeight;
            const double pad = layout->fontSize * 2 + layout->outlineWidth * 2
                + (layout->hasShadow ? std::abs(layout->shadow.dx) + std::abs(layout->shadow.dy) + layout->shadow.blur * 4 : 0) + 4;
            for (size_t i = 0; i < layout->positions.size(); ++i) {
                const auto& p = layout->positions[i];
                l = std::min(l, p.first - pad); t = std::min(t, p.second - pad);
                r = std::max(r, p.first + (i < layout->widths.size() ? layout->widths[i] : 0) + pad);
                b = std::max(b, p.second + pad);
            }
            l = std::floor(l); t = std::floor(t); r = std::ceil(r); b = std::ceil(b);
            expanded.canvasWidth = r-l; expanded.canvasHeight = b-t;
            expanded.left += l; expanded.top += t;
            for (auto& p : expanded.positions) { p.first -= l; p.second -= t; }
            if (expanded.vertical) {
                expanded.paddingLeft -= l;
                expanded.paddingTop -= t;
                expanded.clipVerticalContent = false;
            }
            layout = &expanded;
        }
        const int cacheMode = firstInt(data, "_N$cacheMode", "_cacheMode", 0);
        const bool gpuProbe=context.options.probeSemantic&&context.options.probeGpuText;
        const double opacity = !gpuProbe&&cacheMode==2 ? effectiveOpacity : 255.0;
        LabelPaintInput input;
        input.font.file = fontFile;
        input.font.systemFontFamily = node.previewFontFile.empty() ? paintSystemFontFamily(data) : "";
        input.font.offsetY = node.previewFontOffsetY;
        const auto color = node.labelColor();
        for (int i = 0; i < 3; ++i) input.color[i] = static_cast<uint8_t>(color[i]);
        input.color[3] = static_cast<uint8_t>(node.colorA);
        input.opacity = opacity;
        input.transparentStroke = context.options.probeTransparentStroke;
        input.glyphOnly = context.options.probeGlyphOnly;
        Image surface;
        std::string paintError;
        if (paintLabel(*layout, input, (*context.raster), surface, paintError)) {
            Image placed;
            int px = 0, py = 0;
            if (transformSurface(surface, transformNodeOf(node), viewport, layout->left,
                                 layout->top, /*hasLocalSize=*/false, 0.0, 0.0,
                                 /*halfGridSprite=*/false, placed, px, py)) {
                if(gpuProbe)modulateProbeTextOpacity(placed,effectiveOpacity);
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
    if (context.options.showText && labelComp != nullptr && !labelHandled &&
        ((verticalBmFont && sw > 0 && sh > 0) || (sw > 5 && sh > 5)
         || ((node.labelEllipsis || node.wrapLabelLayout) && sw > 0 && sh > 0))) {
        const ordered_json& data = labelComp->json();
        const std::string text = node.displayedLabelText(*labelComp);
        if (!text.empty()) {
            auto bmOptions = bmFontOptions(data, verticalBmFont ? node.width : sw,
                                           verticalBmFont ? node.height : sh, context.options.probeUnclippedText);
            bmOptions.inlineLayout = node.wrapLabelLayout.get();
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
            const auto color = node.labelColor();
            uint8_t textColor[4] = {
                static_cast<uint8_t>(toU8(color[0])),
                static_cast<uint8_t>(toU8(color[1])),
                static_cast<uint8_t>(toU8(color[2])),
                static_cast<uint8_t>(toU8(std::min(effectiveOpacity,
                                                   static_cast<double>(node.colorA))))};
            std::string bmError;
            const auto font = loadBmFont(labelFontPath, context.atlas);
            if (!font) bmError = "无法读取位图字体: " + labelFontPath;
            else renderBmFontText(*layer, text, *font, sx, sy, sw, sh, bmOptions, textColor, bmError);
            if (!bmError.empty()) {
                err = "位图字体绘制失败（" + node.name + "）: " + bmError;
                return false;
            }
        }
    }

    // RichText
    bool richHandled=false;
    if(context.options.probeSemantic&&context.options.probeGpuText&&context.options.showText&&richComp&&sw>0&&sh>0) {
        Node local=node;
        local.comps.erase(std::remove_if(local.comps.begin(),local.comps.end(),[](const Comp& c){return c.type=="cc.Label";}),local.comps.end());
        Image surface,placed;double left=0,top=0;int px=0,py=0;
        if(!renderLocalText(local,*context.index,*context.atlas,context.raster,surface,left,top,err,&context.options))return false;
        auto transform=transformNodeOf(node);transform.hasLinear=node.hasLinear;
        transform.linA=node.linA;transform.linB=node.linB;transform.linC=node.linC;transform.linD=node.linD;
        if(transformSurface(surface,transform,viewport,left,top,false,0,0,false,placed,px,py)) {
            modulateProbeTextOpacity(placed,effectiveOpacity);
            alphaCompositeClipped(*layer,placed,px,py);
        }
        richHandled=true;
    }
    if (context.options.showText && richComp != nullptr && sw > 0 && sh > 0 && !richHandled) {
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
            std::string fontFile = node.previewFontFile;
            if (fontFile.empty()) {
                if (const auto* localizedText = node.localizedTextFor(*richComp))
                    fontFile = textComponentFontFile(richComp->json(), *context.index, false, localizedText);
                else fontFile = resolveFontRefPath(richComp->json(), *context.index);
            }
            input.font.file = acquireFont(fontFile).file;
            input.font.systemFontFamily = node.previewFontFile.empty() ? paintSystemFontFamily(richComp->json(),true) : "";
            input.font.offsetY = node.previewFontOffsetY;
            input.textOpacity = 255.0;
            input.imageOpacity = context.options.probeSemantic&&context.options.probeGpuText ? 255.0 : effectiveOpacity;
            input.nativeCanvas = nativeCanvas;
            input.glyphOnly = context.options.probeGlyphOnly;
            const ordered_json& atlas = firstNonNull(richComp->json(), "_N$imageAtlas", "_imageAtlas");
            const std::string atlasUuid = atlas.is_object()
                ? strOr(member(atlas, "__uuid__"), "") : "";
            if (!atlasUuid.empty()) {
                input.imageResolver = [&context, atlasUuid](const std::string& name) {
                    RichPaintImage out;
                    const SpriteMeta* info = context.index->resolveAtlasFrame(atlasUuid, name);
                    if (info == nullptr || info->width <= 0.0 || info->height <= 0.0) return out;
                    const std::string path = spriteTexturePath(*context.index, *info);
                    context.atlas->recordTextureUse(path);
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
                    if(context.options.probeSemantic){err=richError;return false;}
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
                if (placedOk) {
                    if(context.options.probeSemantic&&context.options.probeGpuText)modulateProbeTextOpacity(placed,effectiveOpacity);
                    alphaCompositeClipped(*layer, placed, px, py);
                }
            }
        }
    }

    if (hasText) {
        const Mask* textClip = clip;
        std::optional<Mask> softClip;
        if (labelComp != nullptr && !labelHandled) {
            const ordered_json& data = labelComp->json();
            const int overflow = effectiveLabelOverflow(data);
            if (!context.options.probeUnclippedText && (overflow == 1 || overflow == 2)) {
                const Mask own = nodeMask(maskNodeOf(node), viewport, 0, false, 0.1, nullptr);
                softClip = textClip == nullptr ? own : intersectMasks(*textClip, own);
                textClip = &*softClip;
            }
            Comp* shadow = node.getEnabledComponent("cc.LabelShadow");
            if (shadow != nullptr && !context.options.probeGlyphOnly) {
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
                if (!renderNode(context, *dc.node, img, nullptr, effectiveOpacity, err, false)) return false;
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
                double inheritedOpacity, std::string& err, bool inheritBlurClip) {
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
    std::optional<Mask> blurClipStorage;
    const Mask* previousBlurClip = context.blurClip;
    if (!inheritBlurClip) context.blurClip = nullptr;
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
        Image spriteTexture, blurTexture;
        bool hasSpriteTexture = false;
        const bool softImageMask = context.blurTarget && kind == 2 && threshold == 0.0;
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
                if (softImageMask && hasSpriteTexture)
                    context.resolveSprite(uuid, 0, 0, ordered_json(), false, 1.0, 1.0, blurTexture, true);
            }
        }
        auto maskGeometry=maskNodeOf(node);
        if (kind==1 && context.raster && context.raster->usesEngineCanvas())
            maskGeometry.ellipseSegments=std::clamp(intField(data,"_segments",64),3,10000);
        const Mask own = nodeMask(maskGeometry, context.viewport, kind, inverted, threshold,
                                  hasSpriteTexture ? &spriteTexture : nullptr);
        clipStorage = effectiveClip == nullptr ? own : intersectMasks(*effectiveClip, own);
        effectiveClip = &*clipStorage;
        if (softImageMask || (context.blurTarget && context.blurClip != clip)) {
            blurClipStorage = softImageMask
                ? backgroundBlurImageMask(maskGeometry, context.viewport, inverted, &blurTexture) : own;
            if (context.blurClip) {
                auto& coverage = blurClipStorage->pixels;
                for (size_t i = 0; i < coverage.size(); ++i)
                    coverage[i] = uint8_t((unsigned(coverage[i]) * context.blurClip->pixels[i] + 127) / 255);
            }
            context.blurClip = &*blurClipStorage;
        } else if (context.blurTarget) {
            context.blurClip = effectiveClip;
        }
    }
    const bool ok = renderNodeContents(context, node, img, effectiveClip, inheritedOpacity, err);
    context.blurClip = previousBlurClip;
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

CullBox computeCullBoxes(Node& node, const Viewport& vp, const AssetIndex& index,
                         std::unordered_map<const Node*, CullBox>& out) {
    CullBox box;
    nodeScreenBounds(node, vp, box.x0, box.y0, box.x1, box.y1, &index);
    box.unbounded = nodeHasInvertedMask(node);
    auto merge = [&](const CullBox& c) {
        box.x0 = std::min(box.x0, c.x0); box.y0 = std::min(box.y0, c.y0);
        box.x1 = std::max(box.x1, c.x1); box.y1 = std::max(box.y1, c.y1);
        box.unbounded = box.unbounded || c.unbounded;
    };
    for (Node* child : node.children) merge(computeCullBoxes(*child, vp, index, out));
    for (DynamicChild& dc : node.dynamicChildren)
        if (dc.node != nullptr) merge(computeCullBoxes(*dc.node, vp, index, out));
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

namespace {

bool previewImageSizeSupported(int width, int height) {
    return width > 0 && height > 0 && width <= 16384 && height <= 16384 &&
           int64_t(width) * height <= 64 * 1024 * 1024;
}

void initializePreviewImage(Image& out, const Viewport& viewport, const RenderOptions& options,
                            bool projected, const ClipRect* reuseClip = nullptr) {
    const int imageW = viewport.imgW, imageH = viewport.imgH;
    const bool reuse = reuseClip && reuseClip->active && !out.empty() && out.width == imageW && out.height == imageH;
    const ClipRect reset = reuse ? *reuseClip : ClipRect{true, 0, 0, imageW, imageH};
    const bool solid = options.showBackground && !projected;
    auto fillRect = [&](int l, int t, int r, int b, bool background) {
        const int x0 = std::max({0, reset.x0, l}), x1 = std::min({imageW, reset.x1, r});
        const int y0 = std::max({0, reset.y0, t}), y1 = std::min({imageH, reset.y1, b});
        if (x1 <= x0) return;
        const uint8_t color[4] = {30, 30, 35, 255};
        for (int y = y0; y < y1; ++y) {
            uint8_t* row = out.at(x0, y);
            if (background) {
                for (int x = x0; x < x1; ++x, row += 4) std::memcpy(row, color, sizeof(color));
            } else std::memset(row, 0, size_t(x1 - x0) * 4);
        }
    };
    if (reuse) fillRect(0, 0, imageW, imageH, solid);
    else {
        out.width = imageW;
        out.height = imageH;
        out.pixels.assign(size_t(std::max(0, imageW)) * std::max(0, imageH) * 4, 0);
        if (solid) fillRect(0, 0, imageW, imageH, true);
    }
    if (projected && options.showBackground) {
        // 像素中心落在设计画布内时才显示背景，画布外留给越界节点。
        auto edge = [](double p, int limit) {
            return static_cast<int>(std::clamp(std::ceil(p - .5), 0., double(limit)));
        };
        const double left = viewport.offsetX, bottom = imageH - viewport.offsetY;
        fillRect(edge(left, imageW), edge(bottom - options.canvasHeight * viewport.scale, imageH),
                 edge(left + options.canvasWidth * viewport.scale, imageW), edge(bottom, imageH), true);
    }
}

struct BlurPreviewTile {
    BackgroundBlurRect output;
    BackgroundBlurLevel target;
};

bool planBlurPreviewTiles(const BackgroundBlurView& view, BackgroundBlurRect output,
                          int blurCount, std::vector<BlurPreviewTile>& tiles) {
    auto region = backgroundBlurInputRegion(view.fullSize,
        {view.requested.x0 + output.x0, view.requested.y0 + output.y0,
         view.requested.x0 + output.x1, view.requested.y0 + output.y1}, blurCount);
    // Keep round-to-even placement in earlier draw calls on the full canvas pixel grid.
    region.x0 -= region.x0 % 2;
    region.y0 -= region.y0 % 2;
    if (previewImageSizeSupported(region.width(), region.height())) {
        tiles.push_back({output, {view.fullSize, region}});
        return true;
    }
    if (output.width() == 1 && output.height() == 1) return false;
    auto second = output;
    if (output.width() >= output.height()) {
        second.x0 += output.width() / 2;
        output.x1 = second.x0;
    } else {
        second.y0 += output.height() / 2;
        output.y1 = second.y0;
    }
    return planBlurPreviewTiles(view, output, blurCount, tiles) &&
           planBlurPreviewTiles(view, second, blurCount, tiles);
}

} // namespace

bool renderPreview(Node* root, const AssetIndex& index, AtlasCache& atlas,
                   const RenderOptions& options, Image& out, RenderStats& stats,
                   std::string& err, const Viewport* outputView) {
    if (root == nullptr) {
        err = "根节点为空";
        return false;
    }
    if (!mathMatchReady()) {
        err = "无法从 ucrtbase.dll 解析 sin/cos/tan/atan2（当前为 " + mathMatchSource()
            + "）：三角函数与参考实现无法逐位一致，拒绝出图";
        return false;
    }
    const Viewport requestedView = outputView ? *outputView : Viewport{options.scale, 0, 0,
        static_cast<int>(options.canvasWidth * options.scale),
        static_cast<int>(options.canvasHeight * options.scale)};
    if (outputView && (!previewImageSizeSupported(requestedView.imgW, requestedView.imgH) ||
        !std::isfinite(requestedView.scale) || requestedView.scale <= 0 ||
        !std::isfinite(requestedView.offsetX) || !std::isfinite(requestedView.offsetY))) {
        err = "CPU 预览视区的尺寸或投影无效";
        return false;
    }
    const int imageW = requestedView.imgW, imageH = requestedView.imgH;
    const bool projected = outputView != nullptr;
    BackgroundBlurView blurView{};
    std::vector<BlurPreviewTile> blurTiles;
    if (index.paths().isHd && options.sprites && !options.probeSelfImageOnly && !options.probeSelfTextOnly &&
        imageW > 0 && imageH > 0) {
        BackgroundBlurRect outputRect{0, 0, imageW, imageH};
        if (options.clip.active) {
            outputRect = {std::clamp(options.clip.x0, 0, imageW), std::clamp(options.clip.y0, 0, imageH),
                          std::clamp(options.clip.x1, 0, imageW), std::clamp(options.clip.y1, 0, imageH)};
        }
        const int blurCount = (outputRect.width() > 0 && outputRect.height() > 0)
            ? backgroundBlurCount(*root, options) : 0;
        if (blurCount > 0) {
            const double scaledHeight = options.canvasHeight * requestedView.scale;
            blurView = projected
                ? backgroundBlurView(options.canvasWidth * requestedView.scale, scaledHeight,
                                     -requestedView.offsetX, scaledHeight - imageH + requestedView.offsetY,
                                     imageW, imageH, blurCount, true)
                : backgroundBlurView(imageW, imageH, 0, 0, imageW, imageH, blurCount, false);
            if (!planBlurPreviewTiles(blurView, outputRect, blurCount, blurTiles)) {
                err = "CPU 实时背景模糊的采样区域超过预览内存限制";
                return false;
            }
        }
    }
    initializePreviewImage(out, requestedView, options, projected, options.reuseTarget ? &options.clip : nullptr);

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
    context.viewport = requestedView;
    context.projectExternalSfx = projected;
    bool rendered;
    if (blurTiles.empty()) {
        context.clip = options.clip;
        // 增量重绘：先计算子树保守包围盒，renderNode 跳过脏区外的子树。
        if (context.clip.active) {
            ProfScope _p("render.cullBoxes");
            computeCullBoxes(*root, context.viewport, index, context.cull);
        }
        rendered = renderNode(context, *root, out, nullptr, 255.0, err);
    } else {
        rendered = true;
        Image scratch;
        for (const auto& tile : blurTiles) {
            const auto& region = tile.target.region;
            const int copyX = blurView.requested.x0 - region.x0;
            const int copyY = blurView.requested.y0 - region.y0;
            const bool direct = copyX == 0 && copyY == 0 && region.width() == imageW && region.height() == imageH &&
                tile.output.width() == imageW && tile.output.height() == imageH;
            context.blurTarget = &tile.target;
            if (direct) {
                rendered = renderNode(context, *root, out, nullptr, 255.0, err);
                break;
            }
            context.viewport = {requestedView.scale, requestedView.offsetX + copyX,
                                requestedView.offsetY + region.height() - imageH - copyY,
                                region.width(), region.height()};
            context.projectExternalSfx = true;
            // Render all dependency pixels from the lower layers of this frame, then publish only the requested crop.
            initializePreviewImage(scratch, context.viewport, options, projected);
            rendered = renderNode(context, *root, scratch, nullptr, 255.0, err);
            if (!rendered) break;
            context.stats = nullptr; // Additional tiles traverse the same tree and would duplicate diagnostics.
            for (int y = tile.output.y0; y < tile.output.y1; ++y) {
                std::memcpy(out.at(tile.output.x0, y), scratch.at(tile.output.x0 + copyX, y + copyY),
                            size_t(tile.output.width()) * 4);
            }
        }
    }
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
                      int& y1, const AssetIndex* index) {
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
    if (!index) return;
    const auto enabled = [&](const char* type) -> const Comp* {
        for (const auto& component : node.comps)
            if (component.type == type && (!component.owner || component.owner == &node))
                return component.enabled() ? &component : nullptr;
        return nullptr;
    };
    const auto* label = enabled("cc.Label");
    if (!label || effectiveLabelOverflow(label->json()) != 0) return;
    const auto path = resolveLabelFontRefPath(node, label->json(), *index);
    if (!endsWithLower(path, ".fnt")) return;
    const auto font = loadBmFont(path);
    if (!font) return;

    // 横排坐标相对于对齐点，竖排坐标已相对于节点左上角。
    auto options = bmFontOptions(label->json(), 0, 0, false);
    options.inlineLayout = node.wrapLabelLayout.get();
    if (options.inlineLayout) options.horizontalAlign = options.verticalAlign = 0;
    std::vector<BmFontDrawGlyph> glyphs;
    std::string error;
    if (!layoutBmFontGlyphs(*font, node.displayedLabelText(*label),
                            0, 0, 0, 0, options, glyphs, error) || glyphs.empty()) return;
    int l = glyphs.front().x, r = l, t = glyphs.front().y, b = t;
    for (const auto& glyph : glyphs) {
        l = std::min(l, glyph.x); r = std::max(r, glyph.x + glyph.width);
        t = std::min(t, glyph.y); b = std::max(b, glyph.y + glyph.height);
    }
    const double alignX = options.vertical ? 0. : options.horizontalAlign == 1 ? .5 : options.horizontalAlign == 2 ? 1. : 0.;
    const double alignY = options.vertical || options.verticalAlign == 0 ? 0. : options.verticalAlign == 2 ? 1. : .5;
    // CPU 在屏幕矩形中直接绘字。GPU 先绘局部纹理，再施加节点的旋转、缩放及斜切。
    // 扩两像素包含局部和屏幕两个网格各自的取整。
    const auto include = [&](double x, double y) {
        x0 = std::min(x0, int(std::floor(x))); x1 = std::max(x1, int(std::ceil(x)));
        y0 = std::min(y0, int(std::floor(y))); y1 = std::max(y1, int(std::ceil(y)));
    };
    const auto [padX, padY] = bmFontGlyphPadding(enabled("cc.LabelShadow"));
    for (double dx : {l - padX, r + padX}) {
        for (double dy : {t - padY, b + padY}) {
            if (!options.vertical) include(sx + alignX * sw + dx, sy + alignY * sh + dy);
            const double localX = (alignX - node.anchorX) * node.width + dx;
            const double localY = (1. - alignY - node.anchorY) * node.height - dy;
            double gx, gy;
            worldPointToScreen(node.worldAnchorX + node.linA * localX + node.linC * localY,
                               node.worldAnchorY + node.linB * localX + node.linD * localY,
                               viewport, gx, gy);
            include(gx, gy);
        }
    }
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
    if(probe.probeGpuText&&probe.probeSelfTextOnly)probe.probeSemantic=true;

    const double scale = options.scale > 0.0 ? options.scale : 1.0;
    const double requestedW=options.canvasWidth*(scale+1),requestedH=options.canvasHeight*(scale+1);
    if(!std::isfinite(requestedW)||!std::isfinite(requestedH)||requestedW<1||requestedH<1||
       requestedW>INT_MAX||requestedH>INT_MAX||requestedW*requestedH>64.*1024*1024) {
        err="节点层画布超过 256 MiB 采样预算";return false;
    }
    const int scaledW = static_cast<int>(options.canvasWidth * scale);
    const int scaledH = static_cast<int>(options.canvasHeight * scale);
    // 左右/上下各留半圈余量，避免自身图片略超画布时就被截断
    const int layerW = scaledW + options.canvasWidth;
    const int layerH = scaledH + options.canvasHeight;

    RenderContext context;
    context.index = &index;
    context.atlas = &atlas;
    context.options = probe;
    std::unique_ptr<ITextRaster> ownedRaster;
    context.raster=options.textRaster;
    if(!context.raster){ownedRaster=createTextRaster(probe.textRasterBackend,err);context.raster=ownedRaster.get();}
    if(!context.raster)return false;
    context.stats = nullptr;
    context.clip = ClipRect{};   // 层采集是独立大画布视口，不参与增量裁剪
    context.viewport.imgW = layerW;
    context.viewport.imgH = layerH;
    context.viewport.scale = scale;
    // 把整图的画布居中放进大画布，保证画布之外的自身内容也在采样范围内
    context.viewport.offsetX = static_cast<double>(layerW - scaledW) / 2.0;
    context.viewport.offsetY = static_cast<double>(layerH - scaledH) / 2.0;

    out = Image(layerW, layerH, 0, 0, 0, 0);
    double inherited=255.;
    if(probe.probeGpuText&&probe.probeSelfTextOnly)
        for(auto* parent=node.parent;parent;parent=parent->parent)inherited*=std::clamp(parent->opacity,0.,255.)/255.;
    return renderNode(context, node, out, nullptr, inherited, err);
}

bool probeNodeLayer(Node& node, const AssetIndex& index, AtlasCache& atlas,
                    const RenderOptions& options, NodeLayerProbe& out, std::string& err) {
    out = NodeLayerProbe();
    // Use a bounded local ROI on the document's integer pixel grid, including off-canvas content.
    Viewport vp; vp.imgW = options.canvasWidth; vp.imgH = options.canvasHeight; vp.scale = 1;
    int l=0,t=0,r=0,b=0;
    nodeScreenBounds(node,vp,l,t,r,b);
    double extent = 16;
    if (node.labelLayout) {
        const auto& a=*node.labelLayout;
        extent += a.fontSize*3 + a.outlineWidth*2;
        for(size_t i=0;i<a.positions.size();++i) extent=std::max(extent,
            std::abs(a.positions[i].first)+(i<a.widths.size()?a.widths[i]:0)+std::abs(a.positions[i].second)+a.fontSize*3);
        if(a.hasShadow)extent+=std::abs(a.shadow.dx)+std::abs(a.shadow.dy)+a.shadow.blur*4;
    }
    if(node.richLayout) for(const auto& line:node.richLayout->lines) for(const auto& f:line)
        extent=std::max(extent,node.richLayout->width+node.richLayout->height+f.span.style.size*3
            +std::abs(f.span.offsetX)+std::abs(f.span.offsetY)+f.span.imageHeight+f.span.imageWidth);
    // BMFont overflow may extend beyond its content box; conservatively include advances.
    if(auto* label=node.label()) {
        const auto path=resolveLabelFontRefPath(node,label->json(),index);
        if(endsWithLower(path,".fnt")) {
            const auto font=loadBmFont(path, &atlas);
            if(!font||font->chars.empty()||font->pages.empty()){out.reason="missing_resource";return false;}
            const auto text=node.displayedLabelText(*label);
            double maxAdvance=font->fontSize;
            for(const auto& ch:font->chars)maxAdvance=std::max(maxAdvance,double(std::abs(ch.second.xadvance)+ch.second.width+std::abs(ch.second.xoffset)));
            extent=std::max(extent,(text.size()+2)*maxAdvance*std::max(1.,firstNumber(label->json(),"_fontSize","_N$fontSize",26.)/std::max(1,font->fontSize)));
        }
    }
    extent*=std::max({1.,std::abs(node.linA)+std::abs(node.linC),std::abs(node.linB)+std::abs(node.linD),std::abs(node.worldScaleX),std::abs(node.worldScaleY)});
    if(!std::isfinite(extent)||extent>32000){out.reason="sampling_limit";out.samplingLimited=true;return false;}
    const int padding=int(std::ceil(extent));
    const int64_t w=int64_t(r)-l+1+padding*2, h=int64_t(b)-t+1+padding*2;
    if(w<=0||h<=0||w*h>16000000){out.reason="sampling_limit";out.samplingLimited=true;return false;}
    l-=padding;t-=padding;
    out.offsetX=-l;out.offsetY=-t;
    RenderContext context;
    context.index=&index;context.atlas=&atlas;context.options=options;
    context.options.probeSemantic=true;context.options.probeUnclippedText=true;
    context.options.showText=options.showText&&!options.probeSelfImageOnly;
    context.options.showBackground=false;
    context.viewport.imgW=int(w);context.viewport.imgH=int(h);context.viewport.scale=1;
    context.viewport.offsetX=-l;context.viewport.offsetY=h-options.canvasHeight+t;
    std::unique_ptr<ITextRaster> owned;
    if(options.textRaster)context.raster=options.textRaster;
    else {owned=createTextRaster(options.textRasterBackend,err);context.raster=owned.get();}
    if(!context.raster){out.reason="probe_failed";return false;}
    std::vector<Node*> ancestors;
    for(auto* p=&node;p;p=p->parent)ancestors.push_back(p);
    std::reverse(ancestors.begin(),ancestors.end());
    double inherited=255.;
    for(auto* p:ancestors){if(!nodeIsVisible(context,*p))out.hidden=true;if(p!=&node)inherited*=std::clamp(p->opacity,0.,255.)/255.;}
    if(options.probeSelfImageOnly&&!options.sprites&&!node.externalImage){out.reason="layer_disabled";return false;}
    if(options.probeSelfTextOnly&&!options.showText){out.reason="layer_disabled";return false;}
    Node copy=node;copy.active=true;
    context.options.hiddenNodes.clear();context.options.forcedVisibleNodes.insert(node.idx);
    context.options.showReferenceImages=true;
    RenderStats stats;context.stats=&stats;
    out.before=Image(int(w),int(h));
    if(!renderNodeContents(context,copy,out.before,nullptr,inherited,err)||!err.empty()||stats.missingSpriteFrames) {
        out.reason=stats.missingSpriteFrames||err.rfind("图片片段无法解析",0)==0?"missing_resource":"probe_failed";return false;
    }
    int x0=0,y0=0,x1=0,y1=0;
    if(alphaBounds(out.before,32,x0,y0,x1,y1)&&(x0==0||y0==0||x1==w-1||y1==h-1)) {
        out.samplingLimited=true;out.reason="sampling_limit";return false;
    }
    out.after=Image(int(w),int(h));
    if(out.hidden)return true;
    // Render with the original text texture clipping. Mask application is performed afterwards
    // so the sampling path stays identical with/without a mask (including fused Sprite sampling).
    context.options.probeUnclippedText=false;
    if(!renderNodeContents(context,copy,out.after,nullptr,inherited,err)||!err.empty()) {out.reason="probe_failed";return false;}
    std::optional<Mask> effective;
    for(auto* p:ancestors) if(auto* comp=p->getEnabledComponent("cc.Mask")) {
        const auto& data=comp->json();const int kind=intField(data,"_type",0);
        if(kind<0||kind>2){out.reason="unsupported_mask";return false;}
        const bool inverted=truthy(firstNonNull(data,"_N$inverted","_inverted"));
        const double threshold=numberOr(firstNonNull(data,"_N$alphaThreshold","_alphaThreshold"),.1);
        Image texture;
        if(kind==2) {
            const auto& ref=member(data,"_spriteFrame");const auto uuid=ref.is_object()?strOr(member(ref,"__uuid__"),""):"";
            if(!options.sprites||uuid.empty()||!context.resolveSprite(uuid,
                std::max(1,int(std::nearbyint(std::abs(p->worldScaleX*p->width)))),
                std::max(1,int(std::nearbyint(std::abs(p->worldScaleY*p->height)))),ordered_json(),false,1,1,texture)) {
                out.reason="missing_mask_resource";return false;
            }
        }
        auto maskGeometry=maskNodeOf(*p);
        if(kind==1&&(options.probeGpuText||(context.raster&&context.raster->usesEngineCanvas())))
            maskGeometry.ellipseSegments=std::clamp(intField(data,"_segments",64),3,10000);
        Mask own=nodeMask(maskGeometry,context.viewport,kind,inverted,threshold,kind==2?&texture:nullptr);
        effective=effective?intersectMasks(*effective,own):std::move(own);
        out.maskNodes.push_back(p->idx);
    }
    for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
        auto* pixel=out.after.at(x,y);
        if(x+l<0||y+t<0||x+l>=options.canvasWidth||y+t>=options.canvasHeight)pixel[3]=0;
        else if(effective)pixel[3]=uint8_t((int(pixel[3])*effective->at(x,y)+127)/255);
    }
    return true;
}

bool renderLocalText(Node& source, const AssetIndex& index, AtlasCache& atlas,
                     ITextRaster* raster, Image& out, double& left, double& top,
                     std::string& err, const RenderOptions* probeOptions) {
    if (raster == nullptr) { err = "文字栅格后端不可用"; return false; }
    auto* label=source.label();
    if (raster->usesEngineCanvas() && label && !source.richText() &&
        (!probeOptions || !probeOptions->probeUnclippedText) &&
        !endsWithLower(resolveLabelFontRefPath(source,label->json(),index),".fnt")) {
        const LabelLayout* layout=source.labelLayout.get();
        LabelLayout fresh;std::string fontFile=source.labelFontFile;
        if (!layout || layout->width!=source.width || layout->height!=source.height) {
            TextRefresh refresh;
            if (!labelLayoutForNode(&source,index,refresh,fresh,fontFile) || !fresh.measured) {
                err="Label 局部布局无法计算: "+source.name;return false;
            }
            layout=&fresh;
        }
        LabelPaintInput input;input.font.file=fontFile;
        input.font.systemFontFamily=source.previewFontFile.empty()?paintSystemFontFamily(label->json()):"";
        input.font.offsetY=source.previewFontOffsetY;
        const auto color = source.labelColor();
        for (int i = 0; i < 3; ++i) input.color[i] = uint8_t(color[i]);
        input.color[3] = uint8_t(source.colorA);
        if (probeOptions) {
            input.glyphOnly=probeOptions->probeGlyphOnly;
            input.transparentStroke=probeOptions->probeTransparentStroke;
        }
        left=layout->left;top=layout->top;
        if (paintLabel(*layout,input,*raster,out,err)) return true;
        return err.empty();
    }
    Node node = source;
    // Capture straight glyph colors independently of the destination blend.
    // The GPU applies the original component's factors when drawing this layer.
    std::vector<ordered_json> textComponents;
    textComponents.reserve(node.comps.size());
    for (auto& component : node.comps) {
        if (component.type != "cc.Label" && component.type != "cc.RichText") continue;
        textComponents.push_back(component.json());
        auto& data = textComponents.back();
        data["_srcBlendFactor"] = 770;
        data["_dstBlendFactor"] = 771;
        component.data = &data;
        component.owner = &node;
    }
    node.active = true;
    node.opacity = 255;
    node.worldScaleX = node.worldScaleY = 1;
    node.worldRotationZ = 0;
    node.hasLinear = false;
    node.worldAnchorX = node.worldAnchorY = 0;
    node.absLeft = -node.anchorX * node.width;
    node.absBottom = -node.anchorY * node.height;
    node.absWidth = node.worldRenderWidth = node.width;
    node.absHeight = node.worldRenderHeight = node.height;
    RenderContext context;
    context.index = &index; context.atlas = &atlas; context.raster = raster;
    context.options.probeSelfTextOnly = true;
    context.localTextRaster = true;
    context.options.sprites = false;
    if (probeOptions) {
        context.options.probeUnclippedText=probeOptions->probeUnclippedText;
        context.options.probeGlyphOnly=probeOptions->probeGlyphOnly;
        context.options.probeTransparentStroke=probeOptions->probeTransparentStroke;
    }
    context.viewport.imgW = context.viewport.imgH = 1;
    int x0, y0, x1, y1;
    nodeScreenBounds(node, context.viewport, x0, y0, x1, y1);
    if (label && (context.options.probeUnclippedText ||
                  effectiveLabelOverflow(label->json()) == 0)) {
        const auto path = resolveLabelFontRefPath(source, label->json(), index);
        if (endsWithLower(path, ".fnt")) {
            const auto font = loadBmFont(path, &atlas);
            if (!font || font->chars.empty() || font->pages.empty()) {
                err = "位图字体资源不可用";
                return false;
            }
            // Measure in the original local capture's pixel grid. Expanding by even
            // pixel counts preserves ties-to-even rounding of fractional pen positions.
            Viewport original = context.viewport;
            original.imgW = x1 - x0 + 1; original.imgH = y1 - y0 + 1;
            original.offsetX = -x0; original.offsetY = y1;
            int sx, sy, sw, sh;
            toScreen(node, original, sx, sy, sw, sh);
            const bool vertical = verticalLabelEnabled(label->json());
            auto options = bmFontOptions(label->json(), vertical ? node.width : sw,
                                         vertical ? node.height : sh, context.options.probeUnclippedText);
            options.inlineLayout = node.wrapLabelLayout.get();
            std::vector<BmFontDrawGlyph> glyphs;
            if (!layoutBmFontGlyphs(*font, node.displayedLabelText(*label),
                                   sx, sy, sw, sh, options, glyphs, err)) return false;
            double l = 0, t = 0, r = original.imgW, b = original.imgH;
            const auto [padX, padY] = bmFontGlyphPadding(
                context.options.probeGlyphOnly ? nullptr : node.getEnabledComponent("cc.LabelShadow"));
            for (const auto& glyph : glyphs) {
                l = std::min(l, glyph.x - padX); t = std::min(t, glyph.y - padY);
                r = std::max(r, glyph.x + glyph.width + padX);
                b = std::max(b, glyph.y + glyph.height + padY);
            }
            if (!std::isfinite(l) || !std::isfinite(t) || !std::isfinite(r) || !std::isfinite(b)
                || r - l > 16384 || b - t > 16384) {
                err = "文字局部纹理尺寸超出 GPU 预览限制";
                return false;
            }
            x0 -= int(std::ceil(-l / 2)) * 2;
            y0 -= int(std::ceil(-t / 2)) * 2;
            x1 += int(std::ceil((r - original.imgW) / 2)) * 2;
            y1 += int(std::ceil((b - original.imgH) / 2)) * 2;
        }
    }
    if (context.options.probeUnclippedText) {
        if(node.richLayout) {
            const auto& layout=*node.richLayout;double extent=16;
            for(const auto& line:layout.lines)for(const auto& fragment:line) {
                const auto& span=fragment.span;
                extent=std::max(extent,layout.width+layout.height+fragment.width+span.style.size*3
                    +std::abs(span.offsetX)+std::abs(span.offsetY)+span.imageWidth+span.imageHeight+span.style.outlineWidth*2);
            }
            if(!std::isfinite(extent)||extent>32000){err="富文本探测尺寸超限";return false;}
            const int pad=int(std::ceil(extent));x0-=pad;y0-=pad;x1+=pad;y1+=pad;
        }
    }
    const int w = x1 - x0 + 1, h = y1 - y0 + 1;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || int64_t(w) * h > 64 * 1024 * 1024) {
        err = "文字局部纹理尺寸超出 GPU 预览限制"; return false;
    }
    context.viewport.imgW = w; context.viewport.imgH = h;
    context.viewport.offsetX = -x0; context.viewport.offsetY = y1;
    out = Image(w, h);
    if (!renderNode(context, node, out, nullptr, 255, err)) return false;
    int l, t, r, b;
    if (!alphaBounds(out, 1, l, t, r, b)) { out = Image(); return true; }
    left = x0 + l + node.anchorX * node.width;
    top = y0 + t - 1 + (1 - node.anchorY) * node.height;
    out = cropImage(out, l, t, r + 1, b + 1);
    // CPU composite stores accumulated RGB. Upload straight color so D3D only
    // multiplies coverage once, including glyph edges, outlines and shadows.
    for (size_t i = 0; i < out.pixels.size(); i += 4) {
        const unsigned a = out.pixels[i + 3];
        for (int c = 0; c < 3; ++c)
            out.pixels[i + c] = a ? std::min(255u, (out.pixels[i + c] * 255u + a / 2) / a) : 0;
    }
    return true;
}

void collectSfxNodeIds(Node* root, std::set<int>& out) {
    if (root == nullptr) return;
    if (root->getEnabledComponent("cc.SFX") != nullptr) out.insert(root->idx);
    for (Node* child : root->children) collectSfxNodeIds(child, out);
}

} // namespace pr
