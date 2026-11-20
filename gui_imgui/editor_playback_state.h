#pragma once
#include "editor_common.h"

namespace editor {

struct AnimationClipEntry {
    std::string ref;
    std::string name;
    std::string error;
    std::string path;
    pr::AnimationClipInfo info;
    ordered_json clip;
    bool available = false;
};

struct PlaybackState {

    // ---------------- SFX 独立进程预览 ----------------
    // 选中带 cc.SFX 的节点时自动开启预览（每个节点各自的时间轴）；默认不播放、停在 t=0。
    bool sfxEnabled = false;                    // 准备预览树时按选中节点的 SFX 组件推导
    std::map<int, float> sfxNodeTimes;          // 各 SFX 节点的时间（缺省 0）
    int sfxSelectedId = -1;                     // 当前选中且带 SFX 的节点 idx
    int sfxLastSelected = -1;                   // 用于感知「选中节点变化」
    bool sfxPlaying = false;                    // 是否正在播放
    bool sfxLoop = true;                        // 当前 cc.SFX.loop
    bool sfxRequested = false;
    bool sfxRetry = false;
    bool sfxRequestDirty = false;               // 播放时钟或时间轴需要提交新的采样时间
    bool sfxPixelsDirty = false;                // 回图或播放状态变化，需要用现有预览树重绘
    int sfxOwnerNode = -1;
    std::string sfxOwnerDocument;
    uint64_t sfxGeneration = 0;
    bool sfxWasRequested = false, sfxPreparePending = false, sfxPrepared = false;
    ULONGLONG sfxPrepareAt = 0;
    pr::SfxFrameRequest sfxCandidate;
    double sfxLastRequestMs = 0;
    std::shared_ptr<pr::SfxPreview> sfxService;
    pr::Image sfxFrame;
    std::string sfxRequestKey;
    std::string sfxIdentityKey;
    std::string sfxBackendError;
    std::vector<std::string> sfxBackendWarnings;
    std::vector<double> sfxReferenceBounds;
    std::string sfxBoundsDocument, sfxBoundsRoot, sfxBoundsPath;
    int sfxBoundsNode = -1;
    float sfxPlayAccum = 0.0f;                  // 播放节流累加
    float sfxDuration = 1.0f;                   // 当前选中特效的时长（inspector 滑块上限）
    bool sfxDevForceAll = false;                // --sfx：渲染全部 SFX 节点（截图/脚本用）
    float sfxDevTime = 0.0f;                    // --sfx-time
    std::string sfxRoot;                        // 特效数据根（含 data 目录的客户端根，自动推导）
    std::string sfxRootAbs;                     // 推导时所依据的 prefab 绝对路径（变化时重推导）
    bool sfxRootOverride = false;               // --sfx-root 显式覆盖时置位，跳过自动推导
    std::vector<std::string> sfxWarnings;       // 最近一次渲染收集到的提示
    std::set<std::string> sfxLoggedWarnings;    // 已写进日志的提示（去重）
    std::string sfxForcedAbs;                   // 已收集「强制显示 SFX 节点」的文档
    std::set<int> sfxForcedNodes;               // 带 cc.SFX 的节点 idx（按文档缓存，--sfx 全量用）

    // ---------------- AnimationClip 列表播放 ----------------
    std::vector<AnimationClipEntry> animationClips;
    std::string animationClipListKey;
    std::map<int, float> animationNodeTimes;
    int animationNode = -1;
    bool animationPlaying = false;
    std::chrono::steady_clock::time_point animationLastTick = std::chrono::steady_clock::now();
    bool animationEnabled = false;
    std::string animationRef;
    std::string animationPath;
    std::string animationError;
    pr::AnimationClipInfo animationInfo;
    ordered_json animationClip;
};

struct SfxSessionEngine {
    std::shared_ptr<pr::SfxPreview> service;
    std::string error;
    double warmupMs = 0;
};

}
