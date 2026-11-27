#include "editor_common.h"
#include "editor_options.h"
#include "editor_platform.h"
#include "editor_game_font.h"
#include "editor_external_mcp.h"

namespace editor {
#ifndef EDITOR_ENABLE_GUI_TESTS
static bool isGuiTestOption(const std::string& option) {
    static const char* const kTestOptions[] = {
        "--selftest", "--selftest-out", "--print-state", "--inspect-node",
        "--edit-script", "--edit-report", "--node-clipboard-file", "--save-state-now",
        "--stress-threads", "--search", "--find-similar", "--export-slices", "--lua",
        "--background", "--no-sprites", "--no-text", "--sfx", "--sfx-root", "--sfx-time",
        "--sfx-play", "--animation-play", "--animation-benchmark", "--sfx-backend",
        "--no-dynamic-overlay", "--wireframe", "--names", "--preview-state", "--spawn-probe",
        "--probe-dump", "--hover", "--click", "--rclick", "--hover-batch", "--hover-move",
        "--shift-wheel", "--ctrl-wheel", "--dump-rgba", "--key", "--focus", "--struct-kw",
        "--func-kw", "--export-node", "--copy-node", "--shot", "--shot-frames", "--hide",
        "--launch-dyn", "--startup-shot"
    };
    for (const char* candidate : kTestOptions) if (option == candidate) return true;
    return false;
}
#endif

std::string resolveOptionText(const std::string& raw) {
    if (raw.empty() || raw[0] != '@') return raw;
    std::string text;
    std::string err;
    if (!readFileBin(u8path(raw.substr(1)), text, err)) {
        std::fprintf(stderr, "读取参数文件失败: %s\n", err.c_str());
        return std::string();
    }
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
        text.pop_back();
    }
    return text;
}

int parseApplicationOptions(int argc, const std::vector<std::string>& args, ApplicationOptions& options) {
    const int argCount = static_cast<int>(args.size());
    for (int i = 1; i < argCount; i++) {
        const std::string a = args[i];
#ifndef EDITOR_ENABLE_GUI_TESTS
        if (isGuiTestOption(a)) {
            std::fprintf(stderr, "当前发布版不包含 GUI 测试功能，请使用 vk_ui_editor_debug.exe\n");
            return 2;
        }
#endif
        if (a == "--selftest" && i + 1 < argc) options.selftestPrefab = args[++i];
        else if (a == "--selftest-out" && i + 1 < argc) options.selftestOut = args[++i];
        else if (a == "--print-state") options.devPrintState = true;
        else if (a == "--startup-shot") options.startupShot = true;
        else if (a == "--inspect-node" && i + 1 < argCount) options.devInspectNode = std::atoi(args[++i].c_str());
        else if (a == "--edit-script" && i + 1 < argCount) options.devEditScript = args[++i];
        else if (a == "--edit-report" && i + 1 < argCount) options.devEditReport = args[++i];
        else if (a == "--node-clipboard-file" && i + 1 < argCount) options.nodeClipboardPathOverride = args[++i];
        else if (a == "--save-state-now") options.devSaveStateNow = true;
        else if (a == "--stress-threads") options.devStressThreads = true;
        else if (a == "--mcp-host") {
            if (i + 1 >= argCount || !(options.mcpLauncherPid = parseMcpPid(args[++i]))) return 2;
        }
        else if (a == "--mcp-host-edit") options.mcpAllowEdit = true;
        else if (a == "--external-mcp") options.mcpListen = true;
        else if (a == "--prefab-root" && i + 1 < argc) options.rootOverride = args[++i];
        else if (a == "--index" && i + 1 < argc) options.indexOverride = args[++i];
        else if (a == "--search" && i + 1 < argc) options.shotSearch = args[++i];
        else if (a == "--find-similar") options.findSimilar = true;
        else if (a == "--export-slices") options.devExportSlices = true;
        else if (a == "--lua") options.devLua = true;
        else if (a == "--background") options.devBackground = true;
        else if (a == "--no-sprites") options.devNoSprites = true;
        else if (a == "--no-text") options.devNoText = true;
        else if (a == "--sfx") options.devSfx = true;
        else if (a == "--sfx-root" && i + 1 < argc) options.devSfxRoot = args[++i];
        else if (a == "--sfx-time" && i + 1 < argc) options.devSfxTime = std::atof(args[++i].c_str());
        else if (a == "--sfx-play") options.devSfxAutoPlay = true;
        else if (a == "--preview-renderer") {
            if (i+1>=argCount || (args[i+1]!="gpu" && args[i+1]!="cpu")) {
                std::fprintf(stderr,"--preview-renderer requires gpu or cpu\n");return 2;
            }
            options.gpuPreviewEnabled=args[++i]=="gpu";
        }
        else if (a == "--preview-text-backend") {
            if (i+1>=argCount || (args[i+1]!="native" && args[i+1]!="freetype" && args[i+1]!="skia" && args[i+1]!="cocos")) {
                std::fprintf(stderr,"--preview-text-backend requires native, freetype, skia or cocos\n");return 2;
            }
            options.previewTextBackend=args[++i];
        }
        else if (a == "--game-font") {
            if (i+1>=argCount || !validGameFontStyle(args[i+1])) {
                std::fprintf(stderr,"--game-font requires prefab, beiwei, heiti or misans\n"); return 2;
            }
            options.gameFontStyle=args[++i];
        }
        else if (a == "--game-font-directory" && i+1<argCount) options.gameFontDirectory=args[++i];
        else if (a == "--animation-play") options.devAnimationAutoPlay = true;
        else if (a == "--animation-benchmark" && i+1<argCount) { options.animationBenchmark=args[++i];options.devAnimationAutoPlay=true; }
        else if (a == "--sfx-backend") {
            if (i + 1 >= argCount || args[++i] != "client") {
                std::fprintf(stderr, "Only the client engine SFX backend is supported.\n");
                return 2;
            }
        }
        else if (a == "--no-dynamic-overlay") options.devNoDynamicOverlay = true;
        else if (a == "--wireframe") options.devWireframe = true;
        else if (a == "--names") options.devNames = true;
        else if (a == "--preview-state" && i + 1 < argCount) options.devPreviewState = args[++i];
        else if (a == "--spawn-probe" && i + 1 < argCount) options.spawnProbePath = args[++i];
        else if (a == "--probe-dump" && i + 1 < argCount) options.probeDumpPath = args[++i];
        else if (a == "--launch-dyn" && i + 1 < argCount) options.devLaunchDyn = std::atoi(args[++i].c_str());
        else if (a == "--ui-scale" && i + 1 < argCount) options.uiScaleOverride = static_cast<float>(std::atof(args[++i].c_str()));
        else if (a == "--hover" && i + 1 < argCount) { options.devMouseKind = "hover"; options.devMouse = args[++i]; }
        else if (a == "--click" && i + 1 < argCount) { options.devMouseKind = "click"; options.devMouse = args[++i]; }
        else if (a == "--rclick" && i + 1 < argCount) { options.devMouseKind = "rclick"; options.devMouse = args[++i]; }
        else if (a == "--hover-batch" && i + 1 < argCount) options.hoverBatch = args[++i];
        else if (a == "--hover-move" && i + 1 < argCount) options.devMouseMove = args[++i];
        else if (a == "--shift-wheel" && i + 1 < argCount) options.devWheelTicks = std::atoi(args[++i].c_str());
        else if (a == "--ctrl-wheel" && i + 1 < argCount) options.devCtrlWheelTicks = std::atoi(args[++i].c_str());

        else if (a == "--dump-rgba" && i + 1 < argc) options.devDumpRgba = args[++i];
        else if (a == "--key" && i + 1 < argc) options.devKey = args[++i];
        else if (a == "--focus" && i + 1 < argc) options.devFocus = std::atoi(args[++i].c_str());
        else if (a == "--state-file" && i + 1 < argc) options.statePathOverride = args[++i];
        else if (a == "--no-state") options.devNoState = true;
        else if (a == "--no-auto-index") options.devNoAutoIndex = true;
        else if (a == "--struct-kw" && i + 1 < argc) options.devStructKw = args[++i];
        else if (a == "--func-kw" && i + 1 < argc) options.devFuncKw = args[++i];
        else if (a == "--export-node" && i + 1 < argc) options.devExportNodeIdx = std::atoi(args[++i].c_str());
        else if (a == "--copy-node" && i + 1 < argc) options.devCopyNodeIdx = std::atoi(args[++i].c_str());
        else if (a == "--open" && i + 1 < argc) options.autoOpen = args[++i];
        else if (a == "--shot" && i + 1 < argc) options.shotPath = args[++i];
        else if (a == "--shot-frames" && i + 1 < argc) options.shotFrames = std::atoi(args[++i].c_str());
        else if (a == "--hide" && i + 1 < argc) options.preHidden.push_back(std::atoi(args[++i].c_str()));
    }

    if ((options.mcpAllowEdit && !options.mcpLauncherPid) || (options.mcpListen && options.mcpLauncherPid)) return 2;
    options.shotSearch = resolveOptionText(options.shotSearch);
    options.devStructKw = resolveOptionText(options.devStructKw);
    options.devFuncKw = resolveOptionText(options.devFuncKw);

    if (options.startupShot && options.shotPath.empty()) {
        std::fprintf(stderr, "--startup-shot requires --shot\n");
        return 2;
    }
    if (!options.animationBenchmark.empty() && (options.shotPath.empty() || options.devInspectNode < 0)) {
        std::fprintf(stderr,"--animation-benchmark requires --shot and --inspect-node\n");
        return 2;
    }
    return 0;
}
}
