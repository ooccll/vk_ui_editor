// slice_sprite_info.cpp — 对应 slice_exporter._collect_sprite_info
#include "slice_sprite_info.h"

#include "json_util.h"
#include "py_semantics.h"

#include <cmath>
#include <string>

namespace pr {
namespace {

// os.path.splitext 的"去掉扩展名"部分（basename 以点开头时视为无扩展名）
std::string splitextStemOf(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    const size_t baseStart = (slash == std::string::npos) ? 0 : slash + 1;
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || dot <= baseStart) return path;
    return path.substr(0, dot);
}

// Python int(double_or_0)
int intTrunc(double value) {
    return static_cast<int>(std::trunc(value));
}

} // namespace

ordered_json collectSpriteInfo(const ordered_json& compData, const AssetIndex& index) {
    const ordered_json& spriteRef = member(compData, "_spriteFrame");
    if (!spriteRef.is_object()) return ordered_json();
    const ordered_json& uuidNode = member(spriteRef, "__uuid__");
    const std::string spriteUuid = uuidNode.is_string() ? uuidNode.get<std::string>() : "";
    if (spriteUuid.empty()) return ordered_json();

    const SpriteMeta* info = index.resolveSpriteFrame(spriteUuid);
    if (info == nullptr) {
        ordered_json unresolved = ordered_json::object();
        unresolved["spriteFrameUuid"] = spriteUuid;
        unresolved["resolved"] = false;
        return unresolved;
    }

    const std::string rawTextureUuid = info->rawTextureUuid;
    std::string texturePath = index.resolveTexturePath(rawTextureUuid);
    const std::string atlasPath = info->plist;
    if (texturePath.empty() && !atlasPath.empty()) {
        texturePath = splitextStemOf(atlasPath) + ".png";
    }

    ordered_json borders = ordered_json::object();
    borders["top"] = intTrunc(info->borderTop);
    borders["bottom"] = intTrunc(info->borderBottom);
    borders["left"] = intTrunc(info->borderLeft);
    borders["right"] = intTrunc(info->borderRight);

    ordered_json sourceRect = ordered_json::object();
    sourceRect["trimX"] = intTrunc(info->trimX);
    sourceRect["trimY"] = intTrunc(info->trimY);
    sourceRect["width"] = intTrunc(info->width);
    sourceRect["height"] = intTrunc(info->height);
    sourceRect["rotated"] = info->rotated;

    ordered_json rawSize = ordered_json::object();
    rawSize["width"] = intTrunc(info->width);
    rawSize["height"] = intTrunc(info->height);

    // fillCenter：取第一个存在且非 null 的值；非空对象原样透传，否则用默认值
    const ordered_json& fillCenterRaw = firstNonNull(compData, "_fillCenter", "_N$fillCenter");
    ordered_json fillCenter;
    if (fillCenterRaw.is_object() && !fillCenterRaw.empty()) {
        fillCenter = fillCenterRaw;
    } else {
        fillCenter = ordered_json::object();
        fillCenter["x"] = 0.5;
        fillCenter["y"] = 0.5;
    }

    ordered_json out = ordered_json::object();
    out["spriteFrameUuid"] = spriteUuid;
    out["resolved"] = true;
    out["atlasPath"] = nativePathSlashes(atlasPath);
    out["texturePath"] = nativePathSlashes(texturePath);
    out["spriteName"] = info->sprite;
    out["rawTextureUuid"] = rawTextureUuid;
    out["spriteType"] = intFieldOr(compData, "_type", "_N$type", 0);
    out["fillType"] = intFieldOr(compData, "_fillType", "_N$fillType", 0);
    out["fillStart"] = numFieldOr(compData, "_fillStart", "_N$fillStart", 0.0);
    out["fillRange"] = numFieldOr(compData, "_fillRange", "_N$fillRange", 1.0);
    out["fillCenter"] = std::move(fillCenter);
    out["flipX"] = boolField(compData, "_flippedX", "_N$flippedX");
    out["flipY"] = boolField(compData, "_flippedY", "_N$flippedY");
    out["borders"] = std::move(borders);
    out["sourceRect"] = std::move(sourceRect);
    out["rawSize"] = std::move(rawSize);
    return out;
}

} // namespace pr