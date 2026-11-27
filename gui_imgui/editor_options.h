#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace editor {
struct ApplicationOptions {
    std::string selftestPrefab;
    std::string selftestOut;
    std::string rootOverride;
    std::string autoOpen;
    uint32_t mcpLauncherPid = 0;
    bool mcpAllowEdit = false;
    bool mcpListen = false;
    std::string shotPath;
    bool startupShot = false; // 测试：复用交互启动排队路径，并记录首帧状态。
    std::string shotSearch;
    std::string indexOverride;
    std::vector<int> preHidden;
    bool findSimilar = false;
    bool devExportSlices = false;
    bool devLua = false;
    bool devBackground = false;
    bool devNoSprites = false;
    bool devNoText = false;
    bool devSfx = false;
    bool devSfxAutoPlay = false;    // --sfx-play：选中特效节点后自动起播（自动化验证用）
    std::string animationBenchmark;
    bool devAnimationAutoPlay = false; // --animation-play：选中节点后自动播放第一个有效 Clip
    std::string devSfxRoot;
    double devSfxTime = 0.0;
    bool devNoDynamicOverlay = false;
    bool devWireframe = false;
    bool devNames = false;
    bool devNoAutoIndex = false;   // --no-auto-index：关闭启动时的后台索引重建
    std::string devPreviewState;
    std::string spawnProbePath;
    std::string probeDumpPath;
    std::string devMouseKind;       // --hover / --click / --rclick 的动作种类
    std::string devMouse;           // 屏幕点列表，形如 "1000,700;2100,700"（';' 串多个点）
    int devWheelTicks = 0;          // --shift-wheel：先按住 Shift 滚这么多帧（横向滚动）再点击
    int devCtrlWheelTicks = 0;      // --ctrl-wheel：先按住 Ctrl 滚这么多帧（画布缩放）再悬停/点击
    std::string hoverBatch;         // --hover-batch：一批屏幕点，逐点核对默认悬停项
    std::string devMouseMove;       // --hover-move：最后一帧把鼠标移开（核对悬停态被清掉）
    int devLaunchDyn = -1;
    float uiScaleOverride = 0.0f;   // >0 时强制界面缩放（0 = 按显示器 DPI 自动）
    std::string devDumpRgba;
    std::string devKey;
    int devInspectNode = -1;
    std::string devEditScript, devEditReport;
    int devFocus = -1;
    std::string statePathOverride;
    std::string nodeClipboardPathOverride;
    bool devNoState = false;
    bool devPrintState = false;
    bool devSaveStateNow = false;
    bool devStressThreads = false;
    std::string devStructKw;
    std::string devFuncKw;
    int devExportNodeIdx = -1;
    int devCopyNodeIdx = -1;
    int shotFrames = 3;
    bool gpuPreviewEnabled = true;
    std::string previewTextBackend = "native";
    std::string gameFontStyle, gameFontDirectory;
};

// 保留 Windows 宽字符参数与 argc 的原有边界判定。
int parseApplicationOptions(int argc, const std::vector<std::string>& args, ApplicationOptions& options);
std::string resolveOptionText(const std::string& raw);
}
