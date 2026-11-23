#pragma once
#include "font_resolve.h"
#include "json_util.h"
#include "prefab_edit.h"
#include <algorithm>
#include <initializer_list>
#include <string_view>

namespace inspector {

// Read the same key, aliases and default as the control being drawn.
inline ordered_json inspectorFieldValue(const ordered_json& object, const std::vector<Property>& fields,
                                        const char* name) {
    for (const auto& field : fields)
        if (field.name == name) return propertyValue(object, field);
    return nullptr;
}

inline bool particleCustomEnabled(const ordered_json& custom) {
    // Creator evaluates !!custom. Old prefabs can contain an object here.
    return custom.is_structured() || pr::truthy(custom);
}

// Creator 2.4.9 Inspector visibility and editability apply to the current frame.
inline void filterInspectorFields(std::vector<Property>& fields, const ordered_json& object,
                                  const ordered_json& objects, const std::string& type, bool bitmapFont) {
    const auto value = [&](const char* name) { return inspectorFieldValue(object, fields, name); };
    const auto hide = [&](std::initializer_list<std::string_view> names) {
        fields.erase(std::remove_if(fields.begin(), fields.end(), [&](const Property& field) {
            return std::find(names.begin(), names.end(), field.name) != names.end();
        }), fields.end());
    };
    if (type == "cc.Label" || type == "cc.RichText") {
        if (!pr::textUsesSystemFont(object)) hide({"fontFamily"});
        if (type == "cc.RichText") return;
        const auto overflow = labelOverflowForWritingMode(object, value("overflow"));
        if (overflow != 2) hide({"actualFontSize"}); // SHRINK
        if (overflow == 0 || overflow == 3) hide({"enableWrapText"}); // NONE, RESIZE_HEIGHT
        if (bitmapFont) {
            hide({"enableBold", "enableItalic", "enableUnderline", "underlineHeight", "cacheMode"});
        } else {
            hide({"_bmFontOriginalSize", "spacingX"});
            if (value("enableUnderline") != true) hide({"underlineHeight"});
        }
    } else if (type == "cc.Sprite") {
        const auto spriteType = value("type");
        if (spriteType != 0) hide({"trim"}); // SIMPLE
        if (spriteType != 3) { // FILLED
            hide({"fillType", "fillCenter", "fillStart", "fillRange"});
        } else if (value("fillType") != 2) { // RADIAL
            for (auto& field : fields)
                if (field.name == "fillCenter") field.readOnly = true;
        }
    } else if (type == "cc.Mask") {
        const auto maskType = value("type");
        if (maskType != 1) hide({"segements"}); // Creator spells the ELLIPSE field this way.
        if (maskType != 2) hide({"alphaThreshold", "spriteFrame"}); // IMAGE_STENCIL
    } else if (type == "cc.ButtonExt") {
        if (value("spriteTransTarget").is_null()) hide({"clickeSpriteFrame", "hoverSpriteFrame", "diableSpriteFrame"});
        if (value("labelTransTarget").is_null()) hide({"normalColor", "clickColor", "hoverColor", "disableColor"});
    } else if (type == "cc.VideoPlayer") {
        hide({value("resourceType") == 1 ? "remoteURL" : "clip"}); // LOCAL, REMOTE
    } else if (type == "cc.Camera") {
        const int owner = refId(pr::member(object, object.contains("node") ? "node" : "_node"));
        const bool is3D = owner >= 0 && static_cast<size_t>(owner) < objects.size() && isNode(objects[owner]) &&
                          pr::truthy(pr::member(objects[owner], "_is3DNode"));
        const bool ortho = pr::truthy(value("ortho"));
        const bool aligned = pr::truthy(value("alignWithScreen"));
        if (!is3D) hide({"renderStages", "nearClip", "farClip", "ortho"});
        if (!is3D || ortho || aligned) hide({"fov"});
        if (!ortho || aligned) hide({"orthoSize"});
    } else if (type == "cc.Light") {
        const auto lightType = value("type");
        const bool shadow = value("shadowType") != 0;
        if (lightType == 0 || lightType == 3) hide({"range"}); // DIRECTIONAL, AMBIENT
        if (lightType != 2) hide({"spotAngle", "spotExp"}); // SPOT
        if (lightType == 3) hide({"shadowType"});
        if (!shadow) hide({"shadowResolution", "shadowDarkness", "shadowMinDepth", "shadowMaxDepth"});
        if (!shadow || lightType != 0) hide({"shadowFrustumSize"});
    } else if (type == "cc.ParticleSystem") {
        const bool showCustom = particleCustomEnabled(value("custom"));
        const auto mode = value("emitterMode");
        // Private/legacy storage in the engine declaration, absent from the particle Inspector.
        hide({"sourcePos", "_texture", "_stopped"});
        if (!showCustom) {
            hide({"spriteFrame", "duration", "emissionRate", "life", "lifeVar", "totalParticles", "startColor",
                  "startColorVar", "endColor", "endColorVar", "angle", "angleVar", "startSize", "startSizeVar",
                  "endSize", "endSizeVar", "startSpin", "startSpinVar", "endSpin", "endSpinVar", "posVar",
                  "positionType", "emitterMode", "srcBlendFactor", "dstBlendFactor"});
        }
        if (!showCustom || mode != 0)
            hide({"gravity", "speed", "speedVar", "tangentialAccel", "tangentialAccelVar",
                  "radialAccel", "radialAccelVar", "rotationIsDir"});
        if (!showCustom || mode != 1)
            hide({"startRadius", "startRadiusVar", "endRadius", "endRadiusVar", "rotatePerS", "rotatePerSVar"});
    }
}

} // namespace inspector
