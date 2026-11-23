#pragma once
#include <string_view>

namespace inspector {

struct BuiltinRenderMaterial {
    const char* name;
    const char* uuid;
    const char* components[6];
};

inline constexpr BuiltinRenderMaterial kBuiltinRenderMaterials[] = {
    {"builtin-2d-sprite", "eca5d2f2-8ef6-41c2-bbe6-f9c79d09c432",
     {"cc.Label", "cc.Sprite", "cc.Mask", "cc.MotionStreak", "cc.ParticleSystem", "dragonBones.ArmatureDisplay"}},
    {"builtin-2d-graphics", "a153945d-2511-4c14-be7b-05d242f47d57", {"cc.Graphics"}},
    {"builtin-2d-spine", "7afd064b-113f-480e-b793-8817d19f63c3", {"sp.Skeleton"}},
    {"builtin-unlit", "2a296057-247c-4a1c-bbeb-0548b6c98650", {"cc.MeshRenderer", "cc.SkinnedMeshRenderer"}},
};

inline const char* defaultMaterialUuid(std::string_view componentType) {
    for (const auto& material : kBuiltinRenderMaterials)
        for (const char* type : material.components)
            if (type && componentType == type) return material.uuid;
    return nullptr;
}

inline const char* builtinMaterialName(std::string_view uuid) {
    for (const auto& material : kBuiltinRenderMaterials)
        if (uuid == material.uuid) return material.name;
    return nullptr;
}

} // namespace inspector
