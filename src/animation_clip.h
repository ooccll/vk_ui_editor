#pragma once

// animation_clip.h — Cocos Creator 2.4 AnimationClip 解析与静态采样
//
// 该模块只修改内存中的 prefab JSON，供 CLI 和 GUI 在现有渲染管线前应用
// 曲线值。它不执行动画事件、Lua 或其他运行时副作用。

#include "asset_index.h"
#include "prefab_cli.h"

namespace pr {

struct PrefabTree;
struct Bounds;

struct AnimationClipInfo {
    std::string path;
    std::string name;
    double duration = 0.0;
    double sample = 60.0;
    double speed = 1.0;
    int wrapMode = 1;
};

struct AnimationApplyReport {
    int curvesSeen = 0;
    int curvesApplied = 0;
    int missingTargets = 0;
    int unsupportedCurves = 0;
    std::vector<std::string> warnings;

    struct Override {
        int nodeId = -1;
        int componentId = -1;
        std::string property;
        ordered_json value;
    };
    std::vector<Override> overrides;
};

// ref 可以是 .anim 路径或 AnimationClip 的 UUID。相对路径优先按 prefab 所在
// 工程的 assets 目录解析；UUID 会扫描对应工程的 assets/*.anim.meta。
bool loadAnimationClip(const std::string& prefabPath, const std::string& ref,
                       ordered_json& clip, AnimationClipInfo& info, std::string& err);

// 按 elapsedSeconds 采样 clip，并把结果应用到 prefab 数组。time 已按 clip 的
// speed 和 wrapMode 处理；传入负数会按 0 处理。prefab 原对象不会被写回磁盘。
bool applyAnimationClip(ordered_json& prefab, const ordered_json& clip,
                        double elapsedSeconds, const AnimationClipInfo& info,
                        AnimationApplyReport& report, std::string& err,
                        int animationRootId = -1);

// 将采样后的动画属性应用到已完成 Widget/Layout 的渲染树。Cocos Creator
// 在布局完成后驱动 Animation，因此这里必须覆盖布局阶段可能重写的局部变换。
bool applyAnimationOverrides(PrefabTree& tree, const AnimationApplyReport& report,
                             std::string& err, const Bounds* dxWidgetCanvas = nullptr);

// 从节点的 cc.Animation 组件取得默认 Clip UUID；没有默认 Clip 时返回空串。
std::string defaultAnimationClipRef(const ordered_json& prefab, int nodeId);

} // namespace pr
