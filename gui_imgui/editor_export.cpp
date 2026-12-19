#include "editor_context.h"
#include "editor_directory_refresh.h"
#include "editor_search.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_log.h"
#include "editor_selection.h"
#include "editor_export.h"
#include "editor_preview.h"
#include "editor_edit_actions.h"
#include "editor_ai_controller.h"
#include "editor_reference.h"
#include <shlobj.h>

namespace editor {

static std::string sliceOutputDir(const WorkspaceState& st);
static std::string prefabFileNameFromNode(const std::string& name);

// ---------------- 输出（保存 PNG / 导出节点 / 打开目录）----------------
std::string outputDir() {
    wchar_t exePath[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path dir = (n > 0) ? std::filesystem::path(exePath).parent_path()
                                        : std::filesystem::current_path();
    dir /= "out";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir.u8string();
}

void savePng(Application& app, WorkspaceState& st) {
    if (!st.preview.hasImage) { logLine(st, "还没有可保存的渲染结果"); return; }
    std::string name = st.currentName.empty() ? std::string("preview") : st.currentName;
    name += ".png";
    const std::string path = outputDir() + "/" + name;
    std::string err;
    if(savePreviewPng(app,st,path,err))logLine(st,"已保存 "+path);else logLine(st,"保存失败："+err);
}
bool savePreviewPng(Application& app, WorkspaceState& st, const std::string& path, std::string& err) {
    if (st.editDocument->hasDocument() && !refreshCurrentPreview(app,st)) { err="最新预览渲染失败"; return false; }
    if(!st.preview.hasImage){err="还没有可保存的渲染结果";return false;}
    const bool tiled = st.preview.gpuFrame && GpuPreview::needsViewport(st.preview.previewRenderOptions);
    const bool redraw = !st.reference.references.nodes.empty() || (st.preview.gpuFrame && !displaysFullCanvas(st.preview));
    if ((tiled || redraw) && (!st.preview.previewTree || !st.preview.previewTree->root ||
        !st.preview.visualProbeIndex || !st.preview.visualProbeAtlas || st.preview.previewInvalidated)) {
        err = "文档预览正在刷新，请稍后再导出"; return false;
    }
    if (tiled) {
        auto options=st.preview.previewRenderOptions;
        options.showReferenceImages=false;options.reuseTarget=false;options.clip={};
        struct Progress {
            HRESULT apartment=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
            IProgressDialog* dialog=nullptr;
            ~Progress(){if(dialog){dialog->StopProgressDialog();dialog->Release();}if(SUCCEEDED(apartment))CoUninitialize();}
        } progress;
        if(SUCCEEDED(CoCreateInstance(CLSID_ProgressDialog,nullptr,CLSCTX_INPROC_SERVER,
            IID_IProgressDialog,reinterpret_cast<void**>(&progress.dialog)))) {
            progress.dialog->SetTitle(L"导出界面截图");
            progress.dialog->SetLine(1,L"正在按原始尺寸分块导出 PNG…",FALSE,nullptr);
            progress.dialog->StartProgressDialog(app.platform.window,nullptr,PROGDLG_AUTOTIME|PROGDLG_MODAL,nullptr);
        }
        return st.preview.gpuPreview->writePng(st.preview.previewTree->root,*st.preview.visualProbeIndex,*st.preview.visualProbeAtlas,
            options,path,err,[&](int done,int total){
                if(!progress.dialog)return true;
                progress.dialog->SetProgress64(done,total);return !progress.dialog->HasUserCancelled();
            });
    }
    pr::Image exportImage;
    if (redraw) {
        auto options = st.preview.previewRenderOptions;
        options.showReferenceImages = false; options.reuseTarget = false; options.clip = {};
        pr::RenderStats stats;
        bool ok = false;
        if (st.preview.gpuFrame) {
            GpuPreview exporter(app.platform.device, app.platform.context);
            ok = exporter.render(st.preview.previewTree->root, *st.preview.visualProbeIndex, *st.preview.visualProbeAtlas, options, stats, err) &&
                exporter.readback(exportImage, err, true);
        } else ok = pr::renderPreview(st.preview.previewTree->root, *st.preview.visualProbeIndex, *st.preview.visualProbeAtlas, options, exportImage, stats, err);
        if (!ok) return false;
    } else if (st.preview.gpuFrame) {
        if (!st.preview.gpuPreview->readback(exportImage, err, true)) return false;
    } else exportImage=st.preview.lastImage;
    if (!st.preview.gpuFrame && st.preview.hasBackgroundBlur) pr::toStraightAlpha(exportImage);
    return pr::writePngRgba(path, exportImage, err);
}

// 切图导出目录：out/<prefab 基名>_png

static std::string sliceOutputDir(const WorkspaceState& st) {
    return outputDir() + "/" + (st.currentName.empty() ? "prefab" : st.currentName) + "_png";
}

// 节点 PNG 导出目录（对应 gui.py：PNG_DIR/<prefab 基名>_node_png）
std::string nodePngOutputDir() { return outputDir() + "/node_png"; }

// 对应 export_prefab_node_slices（mode: raw | stretched_9slice）
void exportNodePng(WorkspaceState& st, const std::vector<int>& path, const std::string& mode) {
    if (!st.editDocument->hasDocument()) { logLine(st, "请先加载一个 prefab"); return; }
    const int itemIndex = nodeItemIndexOf(st, path);
    if (itemIndex < 0) { logLine(st, "该节点没有 itemIndex，无法导出"); return; }
    pr::SliceExportOptions opt;
    opt.prefabPath = documentContextPath(st);
    opt.document = st.editDocument->snapshot();
    opt.outputDir = nodePngOutputDir();
    ordered_json res;
    try {
        res = pr::exportPrefabNodeSlices(opt, std::to_string(itemIndex), mode);
    } catch (const std::exception& e) {
        logLine(st, std::string("导出失败：") + e.what());
        return;
    }
    if (res.value("ok", false)) {
        logLine(st, "节点 PNG 导出到 " + res.value("output_dir", std::string()) + "（文件数 " +
                        std::to_string(res.value("exported_files", 0)) + "，模式 " + mode + "）");
    } else {
        logLine(st, "导出失败：" + res.value("error", std::string()));
    }
}

SliceExportState& sliceExportState(Application& app) {
    return *app.jobs.slices;
}

void startSliceExport(Application& app, WorkspaceState& st) {
    if (!st.editDocument->hasDocument()) { logLine(st, "请先加载一个 prefab，再导出切图"); return; }
    SliceExportState& ss = sliceExportState(app);
    if (ss.running.load() || ss.done.load()) { logLine(st, "切图导出进行中，请稍候…"); return; }
    pr::SliceExportOptions opt;
    opt.prefabPath = documentContextPath(st);
    opt.document = st.editDocument->snapshot();
    opt.outputDir = sliceOutputDir(st);   // 同原版：用后端默认 1600x900 / show_text=true
    // GUI 零外部依赖：文本后端用内核内已编译的 freetype（skia 需 libSkiaSharp.dll）
    opt.textRasterBackend = "freetype";
    st.logging.status = "切图导出中...";
    logLine(st, "开始导出切图 → " + opt.outputDir);
    ss.ok.store(false);
    ss.ownerId = st.workspaceId;
    ss.done.store(false);
    ss.running.store(true);
    app.jobs.launch([state = app.jobs.slices, opt]() {
        ordered_json res;
        try {
            res = pr::exportPrefabSlices(opt);
        } catch (const std::exception& e) {
            res = ordered_json::object();
            res["ok"] = false;
            res["error"] = e.what();
        }
        SliceExportState& s = *state;
        {
            std::lock_guard<std::mutex> lk(s.m);
            if (res.value("ok", false)) {
                char buf[200];
                std::snprintf(buf, sizeof(buf), "切图完成: 唯一 %d / 复用 %d",
                              pr::intOr(pr::member(res, "unique_files"), 0),
                              pr::intOr(pr::member(res, "duplicate_files"), 0));
                s.msg = buf;
            } else {
                s.msg = "切图失败：" + res.value("error", std::string("unknown"));
            }
        }
        s.ok.store(res.value("ok", false));
        s.done.store(true);
        s.running.store(false);
    });
}

void pollSliceExport(Application& app, WorkspaceState& st) {
    SliceExportState& ss = sliceExportState(app);
    if (ss.ownerId != st.workspaceId) return;
    if (!ss.done.exchange(false)) return;
    std::string msg;
    {
        std::lock_guard<std::mutex> lk(ss.m);
        msg = ss.msg;
    }
    st.logging.status = msg;
    logLine(st, ss.ok.load() ? msg : ("[错误] " + msg));
}

CcreatorExportState& ccreatorExportState(Application& app) {
    return app.jobs.ccreator;
}

bool ccreatorExportBusy(Application& app) { return ccreatorExportState(app).pending.valid(); }

void pollCcreatorExport(Application& app, WorkspaceState& st) {
    auto& job = ccreatorExportState(app);
    if (!job.pending.valid() || job.pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
    job.lastResult = job.pending.get();
    // 退出时也收取结果；日志面板销毁后仍可查看最后一次界面保存的生成结果。
    const auto dataRoot = userDataDir();
    std::error_code recordEc;
    if (!dataRoot.empty()) fs::create_directories(u8path(dataRoot) / "ccreator", recordEc);
    std::string recordError;
    const ordered_json record{{"prefab", job.prefab}, {"result", job.lastResult}};
    if (recordEc) recordError = recordEc.message();
    if (dataRoot.empty() || recordEc || !writeFileBin(u8path(dataRoot) / "ccreator" / "last-gui-result.json", record.dump(2), recordError)) {
        const auto message = "无法记录 ccreator 生成结果：" + (dataRoot.empty() ? std::string("工具缓存目录不可用") : recordError);
        logLine(st, message);
        std::fprintf(stderr, "%s\n", message.c_str());
    }
    if (job.lastResult.value("ok", false)) {
        st.logging.status = "已生成 ccreator：" + job.lastResult.value("binary_path", std::string());
        logLine(st, "配套 JSON：" + job.lastResult.value("json_path", std::string()));
        logLine(st, st.logging.status);
        for (const auto& warning : job.lastResult.value("warnings", ordered_json::array())) logLine(st, warning.get<std::string>());
    } else {
        const std::string detail = job.lastResult.value("error", std::string("未知错误"));
        const std::string message = "预制已保存，ccreator 生成失败：" + job.prefab + "；原因：" + detail;
        if (auto* owner = workspaceById(app, job.ownerId)) {
            reportSaveFailure(*owner, message);
            if (owner != &st) reportSaveFailure(st, message);
        } else reportSaveFailure(st, message);
    }
}

static std::string prefabFileNameFromNode(const std::string& name) {
    std::string result;
    result.reserve(name.size());
    for (unsigned char c : name) {
        if (c < 32 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' ||
            c == '\\' || c == '|' || c == '?' || c == '*') result += '_';
        else result += static_cast<char>(c);
    }
    while (!result.empty() && (result.back() == ' ' || result.back() == '.')) result.pop_back();
    if (result.empty()) result = "Node";
    return result + ".prefab";
}

static void saveNodePrefab(Application& app, WorkspaceState& st, int nodeId, const std::string& directory = {}) {
    if (aiDocumentBusy(app, st)) {
        reportSaveFailure(st, "另存节点失败：AI 正在编辑，请先停止任务再保存");
        return;
    }
    if (!st.editDocument->validObject(nodeId) || !isNode(st.editDocument->doc.arr[nodeId])) {
        reportSaveFailure(st, "另存节点失败：请选择有效节点");
        return;
    }
    if (!st.panels.inspectorUi.commitAll(*st.editDocument)) {
        reportSaveFailure(st, "另存节点失败：请先修正无效属性");
        return;
    }
    std::error_code ec;
    std::string initialDir = directory.empty() ? st.prefabRoot : directory;
    if (directory.empty() && !st.currentAbs.empty()) {
        const auto source = fs::absolute(u8path(st.currentAbs), ec);
        if (!ec) initialDir = source.parent_path().u8string();
    }
    const std::string nodeName = st.editDocument->doc.arr[nodeId].value("_name", "");
    const std::string fileName = prefabFileNameFromNode(nodeName);
    PrefabSaveChoice choice;
    bool showDialog = directory.empty();
    if (!showDialog) {
        if (!fs::is_directory(u8path(directory), ec)) {
            reportSaveFailure(st, "另存节点失败：" + (ec ? ec.message() : std::string("保存目录不存在")));
            return;
        }
        choice.path = (u8path(directory) / u8path(fileName)).u8string();
        choice.overwrite = false;
        showDialog = fs::exists(u8path(choice.path), ec);
        if (ec) { reportSaveFailure(st, "另存节点失败：无法检查保存路径：" + ec.message()); return; }
    }
    if (showDialog) choice = pickPrefabSaveDialog(app, app.platform.window, st, fileName, initialDir,
                                                L"另存节点为 prefab");
    if (!choice.error.empty()) {
        reportSaveFailure(st, "另存节点失败：" + choice.error);
        return;
    }
    if (choice.path.empty()) return;
    auto path = u8path(choice.path);
    if (path.extension().empty()) path += L".prefab";
    auto extension = path.extension().u8string();
    for (auto& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (extension != ".prefab") {
        reportSaveFailure(st, "另存节点失败：请选择 .prefab 文件");
        return;
    }
    const auto key = workspacePathKey(path.u8string());
    if (app.sessionReady) for (const auto& view : app.session.workspaces) {
        const auto existing = view->currentAbs.empty() ? view->pendingRestore : view->currentAbs;
        if (!existing.empty() && workspacePathKey(existing) == key) {
            reportSaveFailure(st, "另存节点失败：目标 prefab 已在工具中打开，请选择其他文件名");
            return;
        }
    }
    const std::string error = st.editDocument->saveNodeAsPrefab(nodeId, path, choice.overwrite);
    if (!error.empty()) {
        reportSaveFailure(st, "另存节点失败：" + error);
        return;
    }
    st.editing.saveError.clear();
    st.editing.saveErrorPopup = false;
    const auto savedPath = fs::absolute(path, ec).lexically_normal().u8string();
    requestPrefabDirectoryRefresh(app, savedPath);
    st.logging.status = "已另存节点 prefab：" + savedPath;
    logLine(st, st.logging.status);
    if (requestPrefabReveal(st, savedPath, !directory.empty())) refreshList(st);
}

void saveNodeAsPrefab(Application& app, WorkspaceState& st, const std::vector<int>& nodePath) {
    saveNodePrefab(app, st, nodeItemIndexOf(st, nodePath));
}

void performNodeSaveDrop(Application& app, WorkspaceState& st) {
    const auto source = st.editing.nodeSaveSource;
    const auto directory = std::move(st.editing.nodeSaveDirectory);
    st.editing.nodeSaveSource = {};
    st.editing.nodeSaveDirectory.clear();
    if (directory.empty() || !validNodeDrag(st, source) || isTempReference(st, source.node)) return;
    saveNodePrefab(app, st, source.node, directory);
}

static bool savePrefabAndMaybeGenerate(Application& app, WorkspaceState& st, bool generateForHd) {
    if (ccreatorExportBusy(app)) {
        reportSaveFailure(st, "保存并生成 ccreator 失败：已有生成任务正在进行");
        return false;
    }
    if (!saveEditedPrefab(app, st)) return false;
    if (!generateForHd && !pr::hdProjectRoot(st.currentAbs).empty()) return true;
    auto& job = ccreatorExportState(app);
    job.ownerId = st.workspaceId; job.prefab = st.currentAbs; job.lastResult = ordered_json(); ++job.starts;
    const auto prefab = job.prefab, sourceHash = pr::sha256Hex(st.editDocument->sourceBytes);
    st.logging.status = "预制已保存，正在生成 ccreator：" + prefab;
    logLine(st, st.logging.status);
    job.pending = std::async(std::launch::async, [prefab, sourceHash] { return ccreator::generate(prefab, sourceHash); });
    return true;
}

bool saveWorkspacePrefab(Application& app, WorkspaceState& st) {
    return savePrefabAndMaybeGenerate(app, st, false);
}

bool saveAndGenerateCcreator(Application& app, WorkspaceState& st) {
    return savePrefabAndMaybeGenerate(app, st, true);
}
}
