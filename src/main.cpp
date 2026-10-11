// main.cpp — CLI 入口：Windows 下按宽字符取 argv 再转 UTF-8，分发给子命令
#include "render_cli.h"
#include "pipeline.h"
#include "state_snapshot.h"
#include "sfx_preview.h"

#include <cstdio>
#include <exception>

#ifdef _WIN32
#include <windows.h>
#endif

static const char* USAGE = R"(prefab_render — Cocos Creator 2.4.9 prefab 静态节点状态裁判工具

用法: prefab_render <子命令> [选项]

subcommands:
  state   <prefab> [--out 输出.json] [--canvas-w N] [--canvas-h N]
          计算该 prefab 的静态节点状态（schema: prefab-preview-static-node-state）。
          输出缩进 JSON（浮点最短往返，与参考实现落盘格式一致）；--out 写入文件。
          画布默认 1600x900，与参考实现 state_diff._prepare_state 一致。
  compare --cocos-state <参考态.json> <prefab> [--out 报告.json] [--pretty]
          与引擎参考态逐字段比较，输出差异分类计数（工具不做通过/失败判定）。
  batch   --cocos-state-root R --prefab-root P --output-root O --report 报告.json
          [--canvas-w N] [--canvas-h N] [--limit N] [--only 相对路径]...
          批量：遍历参考态目录下的 *.state.json，逐个算预览态、落盘并比较。
  render  <prefab> --out 输出.png [--dump-rgba 输出.rgba] [--canvas-w N] [--canvas-h N]
          [--scale F] [--background] [--no-text] [--no-sprites]
          [--lua] [--no-dynamic-overlay] [--hide-conditional]
          [--animation Clip路径或UUID --animation-time 秒]
          渲染整图 PNG（固定 cocos_canvas 视口；对拍口径见 README 的 PNG 二期）。
          --dump-rgba 额外落原始 RGBA，供逐字节对拍（PNG 编码参数会影响文件字节）。
          --lua 先注入 Lua 动态子控件再渲染（默认关闭，故既有基线输出不变）。
  render-sfx <prefab> --out 输出.png [--time 秒] [--sfx-root 覆盖根]
          [--seq N --out-dir 目录 --fps F] [--canvas-w N] [--canvas-h N] [--scale F]
          [--background] [--no-text] [--no-sprites]
          通过独立客户端引擎进程渲染 cc.SFX，需提供兼容客户端及完整资源。
          特效数据根默认由 prefab 路径自动推导，--sfx-root 仅作显式覆盖；
          默认强制显示带 cc.SFX 的节点（此类节点常为 active=false、运行时才激活），
          --no-force-visible 可关闭；
          --seq 导出序列帧（默认单帧）。引擎不可用时明确报错，不替换为近似画面。
  incr-selftest <prefab> [--canvas-w N] [--canvas-h N] [--rects N] [--pretty]
          开发期验证：随机矩形裁剪重渲染与若干属性编辑后的脏矩形局部重绘，
          都必须与全量重绘逐字节一致（详见 tests/README.md）。
  query   <prefab> [--request 请求.json|-] [--canvas-w N] [--canvas-h N] [--scale F]
          [--pretty] [--strict]
          面向 AI 的事实查询入口：输出统一结果外壳（输入身份/画布/坐标空间/执行阶段/
          诊断/未知项/节点事实）。--request 提供 select（all/any 条件）、include（投影组）、
          context（none/ancestors/related）；无 select 时只返回计数摘要。
  search  --index <索引.json> (--query Q | --sprite NAME | --similar PREFAB | --analyze PREFAB)
          [--limit N] [--prefab-root R] [--out 结果.json] [--pretty]
          基于 schema v9 索引的检索（与 Python 原版 search_index.py 打分同构）：
          --query 关键词搜索（默认前 30 条）；--sprite 精灵文件名搜索（默认不截断）；
          --similar 相似度搜索（默认前 20 条）；--analyze 输出单个 prefab 的完整索引条目
          （均需现场解析目标 prefab）。
          默认索引路径：可执行文件同级 ../prefab_preview/prefab_search_index.json
          （可用环境变量 PREFAB_SEARCH_INDEX 覆盖）。
  search  --build-index --prefab-root R --out 索引.json [--pretty]
          全量构建 schema v9 索引（对应 Python build_search_index：扫描 sprite 别名与
          MUI tab 描述）。
  resolve --client-mui R --prefab-root P [--name N]... [--all] [--out 结果.json] [--pretty]
          PrefabID 名 → .prefab 路径（对应 prefab_id_resolver.py）。--all 导出两张映射表
          （names/infos）供对拍；--client-mui 缺省时可由 --prefab-root 自动推导，
          也可用环境变量 PREFAB_CLIENT_MUI 指定。
  lua     (--script PATH | --dir DIR) [--client-mui R] [--context 上下文.json]
          [--limit N] [--pretty]
          Lua 脚本动态子控件分析（对应 lua_analyzer.py）：输出动态控件（prefab_name/
          parent_var/line_number/is_conditional/source）与子脚本调用（child_calls）。
          --context 提供 call_contexts（对象或数组）以复现跨脚本参数传播。
  dynamic <prefab> [--no-lua] [--hide-conditional] [--cocos-canvas]
          [--canvas-w N] [--canvas-h N] [--client-mui R] [--verbose]
          [--out 结果.json] [--pretty]
          Lua 动态子控件注入与元数据（对应 core.collect_preview_metadata）：
          解析 → 布局 → 注入（LuaBind/AddPrefab/PrefabPool 等）→ 输出 dynamic_widgets
          记录与 dynamic_widget_names。
  runs    --input 用例.json [--out 结果.json] [--pretty]
          富文本 runs 解析（对应 slice_exporter._parse_rich_text_runs）：输入

          {raw, style} 列表，输出 runs 与未实现的命名实体（不静默）。
  sig     --rgba 原始RGBA.bin --width W --height H [--pretty]
          RGBA 去重签名（对应 slice_exporter._rgba_signature）。
  manifest <prefab> [--canvas-w N] [--canvas-h N] [--skeleton-only] [--out 结果.json] [--pretty]
          切片 manifest 的节点字段（对应 slice_exporter._collect_node_info）：
          骨架字段（id/kind/bounds/placement/transform/pathIndices 等）+ 文本字段
          （label/richtext，含 outline/shadow）+ 精灵字段（sprite 元数据与 tint）。
          导出相关字段（exportFile 之外的 PNG/九宫格）需落盘，属后续导出子系统。
          --skeleton-only 只输出骨架字段（不做字体查询与精灵解析）。
  fontinfo <prefab> [--out 结果.json] [--pretty]
          文本组件的字体信息（对应 slice_exporter._collect_font_info）。
  export  <prefab> --out-dir DIR [--canvas-w N] [--canvas-h N] [--no-sprites] [--no-text]
          [--text-backend NAME] [--sprite-sampler NAME] [--pretty]
          切片导出（对应 slice_exporter.export_prefab_slices）：写出精灵 PNG（按 RGBA
          SHA-1 去重命名）、九宫格渲染图（_slice9/）、合成图 _full_composite.png、
          manifest.json 与 warnings.json，并清理 stale PNG。布局用 cocos_canvas=False。
  node-export <prefab> --node ID --out-dir DIR [--mode raw|stretched_9slice]
          [--canvas-w N] [--canvas-h N] [--pretty]
          单节点精灵导出（对应 slice_exporter.export_prefab_node_slices）。
  clipboard (--formats | --payload <prefab> --node ID | --bridge <prefab> --node ID [--name N]
          | --copy <prefab> --node ID) [--out 结果.json] [--pretty]
          Cocos 节点剪贴板桥（对应 cocos_clipboard.py）：--formats 列出当前剪贴板格式；
          --payload 输出可粘贴进 Cocos 的节点子树对象；--bridge 写入桥接 payload；
          --copy 用当前剪贴板里的 Cocos 样本格式写回（无样本时明确报错）。
  ocr     <图片.png> [--out 结果.json] [--pretty]
          截图文字识别（对应 screenshot_search.extract_ocr_text）：经 PowerShell 调用
          Windows.Media.Ocr（与参考实现的 Python winrt 投影同一引擎），返回归一化文本。
  imsearch (--ocr-signature | --text-scores | --query-scores | --structure-terms) [选项]
          截图搜图的文本侧（对应 screenshot_search 的 OCR 文本特征与打分）：
          --ocr-signature 由 OCR 文本/图片生成签名；--text-scores 按签名给索引条目打分；
          --query-scores 对应 _collect_text_score_map；--structure-terms 对应
          _make_structure_terms。图像特征与结构推断尚未移植。

通用选项:
  --pretty        输出格式化 JSON
  --help          本帮助

示例:
  prefab_render state Bag/PanelBag.prefab --out out.state.json
  prefab_render state Bag/PanelBag.prefab > out.state.json
  prefab_render compare --cocos-state M:/cocos_state/Bag/PanelBag.state.json Bag/PanelBag.prefab
  prefab_render batch --cocos-state-root M:/cocos_state --prefab-root G:/.../assets/Prefab ^
      --output-root M:/preview_state --report M:/report.json --limit 100

注: 相对路径基于 Prefab 根目录解析；工具只输出事实数据，不做通过/失败判定。
)";

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
    std::vector<std::string> args;
#ifdef _WIN32
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv) {
        for (int i = 1; i < wargc; i++) {
            int wl = lstrlenW(wargv[i]);
            int ul = WideCharToMultiByte(CP_UTF8, 0, wargv[i], wl, nullptr, 0, nullptr, nullptr);
            std::string s((size_t)ul, 0);
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], wl, &s[0], ul, nullptr, nullptr);
            args.push_back(std::move(s));
        }
        LocalFree(wargv);
    }
#else
    for (int i = 1; i < argc; i++) args.push_back(argv[i]);
#endif
    if (args.empty()) { fputs(USAGE, stdout); return 2; }

    const std::string cmd = args[0];
    if (cmd == "--sfx-worker" && args.size() == 2) return pr::runSfxPreviewWorker(args[1]);
    Args a = parseArgs(std::vector<std::string>(args.begin() + 1, args.end()));
    if (a.has("help")) { fputs(USAGE, stdout); return 0; }

    if (a.pos.size() > 0) a.pos[0] = resolvePrefabPath(a.pos[0]).u8string();

    int rc = 2;
    try {
        if      (cmd == "state")   rc = cmdState(a);
        else if (cmd == "compare") rc = cmdCompare(a);
        else if (cmd == "batch")   rc = cmdBatch(a);
        else if (cmd == "render")  rc = cmdRender(a);
        else if (cmd == "render-sfx") rc = cmdRenderSfx(a);
        else if (cmd == "incr-selftest") rc = cmdIncrSelftest(a);
        else if (cmd == "query")   rc = cmdQuery(a);
        else if (cmd == "search")  rc = cmdSearch(a);
        else if (cmd == "resolve") rc = cmdResolve(a);
        else if (cmd == "lua")     rc = cmdLua(a);
        else if (cmd == "dynamic") rc = cmdDynamic(a);
        else if (cmd == "runs")    rc = cmdRuns(a);
        else if (cmd == "sig")     rc = cmdSig(a);
        else if (cmd == "manifest") rc = cmdManifest(a);
        else if (cmd == "fontinfo") rc = cmdFontInfo(a);
        else if (cmd == "export") rc = cmdExport(a);
        else if (cmd == "node-export") rc = cmdNodeExport(a);
        else if (cmd == "clipboard") rc = cmdClipboard(a);
        else if (cmd == "ocr") rc = cmdOcr(a);
        else if (cmd == "imsearch") rc = cmdImSearch(a);
        else if (cmd == "help" || cmd == "--help" || cmd == "-h") { fputs(USAGE, stdout); rc = 0; }
        else { printErr("未知子命令: " + cmd + "（--help 查看用法）"); rc = 2; }
    } catch (const std::exception& e) {
        printErr(std::string("未处理异常: ") + e.what());
        rc = 1;
    } catch (...) {
        printErr("未处理未知异常");
        rc = 1;
    }
    return rc;
}
