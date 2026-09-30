// slice_manifest.cpp — 对应 slice_exporter 的 manifest 骨架字段
#include "slice_manifest.h"

#include "prof.h"
#include "rich_text_runs.h"
#include "slice_sprite_info.h"
#include "slice_text_info.h"

#include <atomic>

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace pr {

// 骨架收集的各段累计耗时（PREFAB_PROFILE=1 时在 collectSliceSkeleton 末尾汇总输出）
namespace {
std::atomic<uint64_t> g_skeletonFieldsNs{0};   // bounds/transform/placement/kind 等字段
std::atomic<uint64_t> g_skeletonLabelNs{0};    // collectLabelTextInfo
std::atomic<uint64_t> g_skeletonRichNs{0};     // collectRichTextInfo
std::atomic<uint64_t> g_skeletonSpriteNs{0};   // collectSpriteInfo
} // namespace

// Python round(x, n)（正确舍入到 n 位小数）
double roundDigits(double value, int digits) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", digits, value);
    return std::strtod(buf, nullptr);
}

ordered_json boundsToManifest(Node* node, double canvasH) {
    const double left = node->absLeft;
    const double top = canvasH - (node->absBottom + node->absHeight);
    const double right = left + node->absWidth;
    const double bottom = top + node->absHeight;
    ordered_json out = ordered_json::object();
    out["left"] = roundDigits(left, 3);
    out["top"] = roundDigits(top, 3);
    out["right"] = roundDigits(right, 3);
    out["bottom"] = roundDigits(bottom, 3);
    out["width"] = roundDigits(node->absWidth, 3);
    out["height"] = roundDigits(node->absHeight, 3);
    return out;
}

ordered_json placementToManifest(Node* node, double canvasH) {
    const double scaleX = node->worldScaleX;
    const double scaleY = node->worldScaleY;
    const double renderW = std::fabs(node->worldRenderWidth);
    const double renderH = std::fabs(node->worldRenderHeight);
    const double anchorDocX = node->worldAnchorX;
    const double anchorDocY = canvasH - node->worldAnchorY;
    const double pivotX = renderW * (scaleX >= 0 ? node->anchorX : (1.0 - node->anchorX));
    const double pivotY = renderH * (scaleY >= 0 ? (1.0 - node->anchorY) : node->anchorY);

    ordered_json anchor = ordered_json::object();
    anchor["x"] = roundDigits(anchorDocX, 3);
    anchor["y"] = roundDigits(anchorDocY, 3);
    ordered_json pivot = ordered_json::object();
    pivot["x"] = roundDigits(pivotX, 3);
    pivot["y"] = roundDigits(pivotY, 3);
    ordered_json renderSize = ordered_json::object();
    renderSize["width"] = roundDigits(renderW, 3);
    renderSize["height"] = roundDigits(renderH, 3);
    ordered_json topLeft = ordered_json::object();
    topLeft["x"] = roundDigits(anchorDocX - pivotX, 3);
    topLeft["y"] = roundDigits(anchorDocY - pivotY, 3);

    ordered_json out = ordered_json::object();
    out["anchorDocument"] = anchor;
    out["pivotOffset"] = pivot;
    out["renderSize"] = renderSize;
    out["topLeftDocument"] = topLeft;
    return out;
}

ordered_json transformToManifest(Node* node, double canvasH) {
    const ordered_json placement = placementToManifest(node, canvasH);
    ordered_json out = ordered_json::object();
    out["rotation"] = roundDigits(node->worldRotationZ, 3);
    out["scaleX"] = roundDigits(node->worldScaleX, 4);
    out["scaleY"] = roundDigits(node->worldScaleY, 4);
    out["anchorX"] = roundDigits(node->anchorX, 4);
    out["anchorY"] = roundDigits(node->anchorY, 4);
    out["anchorWorldX"] = roundDigits(node->worldAnchorX, 3);
    out["anchorWorldY"] = roundDigits(node->worldAnchorY, 3);
    out["anchorDocumentX"] = placement["anchorDocument"]["x"];
    out["anchorDocumentY"] = placement["anchorDocument"]["y"];
    out["pivotOffsetX"] = placement["pivotOffset"]["x"];
    out["pivotOffsetY"] = placement["pivotOffset"]["y"];
    out["renderWidth"] = placement["renderSize"]["width"];
    out["renderHeight"] = placement["renderSize"]["height"];
    out["mirroredX"] = node->worldScaleX < 0;
    out["mirroredY"] = node->worldScaleY < 0;
    return out;
}

std::string detectNodeKind(Node* node) {
    if (node->getEnabledComponent("cc.Sprite") != nullptr) return "sprite";
    if (node->getComponent("cc.RichText") != nullptr) return "richtext";
    if (node->getEnabledComponent("cc.Label") != nullptr) return "label";
    if (node->getComponent("cc.Button") != nullptr) return "button";
    if (node->getComponent("cc.Toggle") != nullptr) return "toggle";
    if (node->getComponent("cc.ScrollView") != nullptr) return "scrollview";
    if (!node->children.empty()) return "group";
    return "node";
}

std::string alignmentToText(int value) {
    switch (value) {
        case 0: return "left/top";
        case 1: return "center";
        case 2: return "right/bottom";
        default: return std::to_string(value);
    }
}

bool hasMaskAncestor(Node* node) {
    for (Node* current = node; current != nullptr; current = current->parent) {
        if (current->getComponent("cc.Mask") != nullptr) return true;
    }
    return false;
}

ordered_json sliceNodeEntry(Node* node, const std::vector<int>& pathIndices, int siblingIndex,
                            double canvasH, const AssetIndex* index, const std::string& nodeId,
                            bool visibleInOutput, double localOpacity, double effectiveOpacity) {
    const bool localVisible = node->active;
    ProfAccum _accumFields(g_skeletonFieldsNs);
    const ordered_json bounds = boundsToManifest(node, canvasH);
    const bool hasRich = node->getComponent("cc.RichText") != nullptr;
    const bool isGroup = !node->children.empty() && node->getEnabledComponent("cc.Sprite") == nullptr
                         && node->getEnabledComponent("cc.Label") == nullptr && !hasRich;

    ordered_json entry = ordered_json::object();
    entry["id"] = nodeId;
    entry["name"] = node->name;
    entry["type"] = isGroup ? "group" : "layer";
    entry["kind"] = detectNodeKind(node);
    entry["visible"] = localVisible;
    entry["active"] = localVisible;
    entry["effectiveVisible"] = visibleInOutput;
    entry["opacity"] = roundDigits(localOpacity, 3);
    entry["effectiveOpacity"] = roundDigits(effectiveOpacity, 3);
    entry["blendMode"] = "";
    entry["bounds"] = bounds;
    entry["boundsNoEffects"] = bounds;
    entry["pathIndices"] = pathIndices;
    entry["stackIndexTopFirst"] = siblingIndex;
    entry["itemIndex"] = node->idx;
    entry["allLocked"] = false;
    entry["exportFile"] = nullptr;
    entry["transform"] = transformToManifest(node, canvasH);
    entry["placement"] = placementToManifest(node, canvasH);
    ordered_json components = ordered_json::array();
    for (const Comp& comp : node->comps) components.push_back(comp.type);
    entry["components"] = std::move(components);

    if (index != nullptr) {
        // 对应 _collect_node_info：先 label（enabled）后 RichText（任意），后者覆盖
        Comp* labelComp = node->getEnabledComponent("cc.Label");
        if (labelComp != nullptr) {
            ProfAccum _accum(g_skeletonLabelNs);
            entry["text"] = collectLabelTextInfo(node, labelComp->json(), canvasH, *index);
        }
        Comp* richComp = node->getComponent("cc.RichText");
        if (richComp != nullptr) {
            ProfAccum _accum(g_skeletonRichNs);
            entry["text"] = collectRichTextInfo(node, richComp->json(), canvasH, *index);
        }
        Comp* spriteComp = node->getEnabledComponent("cc.Sprite");
        if (spriteComp != nullptr) {
            ProfAccum _accum(g_skeletonSpriteNs);
            entry["sprite"] = collectSpriteInfo(spriteComp->json(), *index);
            entry["tint"] = rgbaToColorObject(node->colorR, node->colorG, node->colorB, node->colorA);
        }
    }
    return entry;
}

ordered_json collectSliceSkeleton(Node* root, double canvasH, const AssetIndex* index) {
    int nodeCounter = 0;
    // 递归实现（对应 _collect_node_info）
    std::function<ordered_json(Node*, std::vector<int>, int, double, bool)> visit =
        [&](Node* node, std::vector<int> pathIndices, int siblingIndex,
            double inheritedOpacity, bool parentVisible) -> ordered_json {
        nodeCounter += 1;
        const bool effectiveVis = parentVisible && node->active;
        const double localOpacity = std::max(0.0, std::min(255.0, node->opacity));
        const double effectiveOpacity = inheritedOpacity * (localOpacity / 255.0);
        const bool visibleInOutput = effectiveVis && effectiveOpacity > 0.5;

        ordered_json entry = sliceNodeEntry(node, pathIndices, siblingIndex, canvasH, index,
                                            "node_" + std::to_string(nodeCounter),
                                            visibleInOutput, localOpacity, effectiveOpacity);

        ordered_json children = ordered_json::array();
        for (size_t childIndex = 0; childIndex < node->children.size(); childIndex++) {
            std::vector<int> childPath = pathIndices;
            childPath.push_back(static_cast<int>(childIndex));
            children.push_back(visit(node->children[childIndex], std::move(childPath),
                                     static_cast<int>(childIndex), effectiveOpacity, effectiveVis));
        }
        if (!children.empty()) entry["children"] = std::move(children);
        return entry;
    };
    ordered_json result = visit(root, {0}, 0, 255.0, true);
    profReportAccum("skeleton.fields", g_skeletonFieldsNs);
    profReportAccum("skeleton.labelText", g_skeletonLabelNs);
    profReportAccum("skeleton.richText", g_skeletonRichNs);
    profReportAccum("skeleton.spriteInfo", g_skeletonSpriteNs);
    return result;
}

} // namespace pr