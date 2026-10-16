#include "editor_context.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_log.h"
#include "editor_reference.h"
#include "editor_ai_controller.h"

namespace editor {

static std::string pickReferenceImageFile(HWND owner, const std::string& initial);
static bool createTempReferenceFromFile(WorkspaceState& st, int parentId, const std::string& path);
static void rejectReferenceDrop(WorkspaceState& st, const char* reason);

TempReferenceNode* tempReference(WorkspaceState& st, int id) {
    auto it = st.reference.references.nodes.find(id);
    return it == st.reference.references.nodes.end() ? nullptr : &it->second;
}

const TempReferenceNode* tempReference(const WorkspaceState& st, int id) {
    auto it = st.reference.references.nodes.find(id);
    return it == st.reference.references.nodes.end() ? nullptr : &it->second;
}

bool isTempReference(const WorkspaceState& st, int id) { return tempReference(st, id) != nullptr; }

uint64_t nodeSelectionToken(const WorkspaceState& st, int id) {
    if (const auto* temp = tempReference(st, id))
        return UINT64_C(0x8000000000000000) ^ static_cast<uint64_t>(-static_cast<int64_t>(temp->id));
    return st.editDocument ? st.editDocument->objectToken(id) : 0;
}

static std::string pickReferenceImageFile(HWND owner, const std::string& initial) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    struct FinishCom { HRESULT result; ~FinishCom() { if (SUCCEEDED(result)) CoUninitialize(); } } cleanup{initialized};
    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dialog));
    if (FAILED(hr)) return {};
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                       FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR);
    const COMDLG_FILTERSPEC filters[] = {
        {L"图片文件", L"*.png;*.jpg;*.jpeg;*.tga;*.dds"},
        {L"所有文件", L"*.*"}
    };
    dialog->SetFileTypes(2, filters);
    dialog->SetTitle(L"选择参考图");
    if (!initial.empty()) {
        IShellItem* folder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(u8path(initial).parent_path().c_str(), nullptr,
                                                   IID_PPV_ARGS(&folder)))) {
            dialog->SetFolder(folder); folder->Release();
        }
    }
    std::string result;
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = fs::path(path).u8string(); CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dialog->Release();
    return result;
}

static bool createTempReferenceFromFile(WorkspaceState& st, int parentId, const std::string& path) {
    if ((!st.editDocument->validObject(parentId) || !isNode(st.editDocument->doc.arr[parentId])) &&
        !isTempReference(st, parentId)) {
        st.logging.status = "创建参考图失败：挂载的目标节点已失效"; logLine(st, st.logging.status); return false;
    }
    if (path.empty()) return false;
    TempReferenceNode node;
    node.id = st.reference.nextTempReferenceId--;
    node.parentId = parentId; node.parentToken = nodeSelectionToken(st, parentId);
    node.path = path;
    node.name = "参考图 · " + u8path(path).filename().u8string();
    std::string error;
    auto decoded = std::make_shared<pr::Image>();
    if (!pr::decodeImage(path, *decoded, error) || decoded->empty()) {
        st.logging.status = "创建参考图失败：" + error; logLine(st, st.logging.status); return false;
    }
    node.image = decoded;
    node.width = float(decoded->width); node.height = float(decoded->height);
    if (!st.preview.previewTree || !st.preview.previewTree->byIdx.count(parentId)) {
        st.logging.status = "创建参考图失败：预览树尚未就绪，请重试"; logLine(st, st.logging.status); return false;
    }
    const auto* parent = st.preview.previewTree->byIdx.at(parentId);
    const double det = parent->linA * parent->linD - parent->linB * parent->linC;
    if (!std::isfinite(det) || std::fabs(det) < 1e-12) {
        st.logging.status = "父节点变换不可逆，无法放置参考图"; logLine(st, st.logging.status); return false;
    }
    const double dx = st.preview.imgW * .5 - parent->worldAnchorX;
    const double dy = st.preview.imgH * .5 - parent->worldAnchorY;
    node.x = float((parent->linD * dx - parent->linC * dy) / det);
    node.y = float((parent->linA * dy - parent->linB * dx) / det);
    st.reference.references.nodes.emplace(node.id, std::move(node));
    st.reference.references.reconcile(*st.editDocument);
    st.panels.treeNodeOpen[node.parentToken] = true; st.panels.revealTreeSelection = true;
    st.selection.selectedNodeId = node.id; st.selection.selectedNodes.clear();
    st.selection.selectedNodes[node.id] = nodeSelectionToken(st, node.id);
    st.selection.selHit = -1; st.selection.selPath.clear(); st.preview.previewInvalidated = true;
    st.logging.status = "已创建临时参考图节点"; logLine(st, st.logging.status + "：" + path);
    return true;
}

bool createTempReference(Application& app, WorkspaceState& st, int parentId) {
    std::string path;
    if (!st.automation.referenceFileChoices.empty()) {
        path = st.automation.referenceFileChoices.front(); st.automation.referenceFileChoices.pop_front();
    } else path = pickReferenceImageFile(app.platform.window, {});

    return createTempReferenceFromFile(st, parentId, path);
}

void removeTempReference(WorkspaceState& st, int id) {
    st.reference.references.remove(id);
    if (st.selection.selectedNodeId == id || (st.selection.selectedNodeId < -1 && !isTempReference(st, st.selection.selectedNodeId))) {
        st.selection.selectedNodeId = -1; st.selection.selectedNodes.clear(); st.selection.selHit = -1; st.selection.selPath.clear();
    }
    if (st.preview.gpuPreview) st.preview.gpuPreview->invalidate();
    st.preview.previewInvalidated = true;
}

void switchTempReferenceDocument(WorkspaceState& st, const std::string& path) {
    if (st.reference.tempReferencePath == path) return;
    if (!st.reference.tempReferencePath.empty())
        st.reference.tempReferencePools[st.reference.tempReferencePath] = std::move(st.reference.references);
    auto it = st.reference.tempReferencePools.find(path);
    if (it != st.reference.tempReferencePools.end()) {
        st.reference.references = std::move(it->second); st.reference.tempReferencePools.erase(it);
    } else st.reference.references = {};
    st.reference.tempReferencePath = path;
    st.selection.selectedNodeId = -1; st.selection.selectedNodes.clear();
}

bool canStepTempReference(const WorkspaceState& st, int id, int direction) {
    return st.reference.references.canStep(*st.editDocument, id, direction);
}

void stepTempReference(WorkspaceState& st, int id, int direction) {
    if (st.reference.references.step(*st.editDocument, id, direction)) {
        st.preview.previewInvalidated = true; st.panels.revealTreeSelection = true;
    }
}

bool previewNodeVisible(const WorkspaceState& st, int id) {
    if (!st.preview.previewTree || !st.preview.previewTree->byIdx.count(id)) return false;
    for (auto* n=st.preview.previewTree->byIdx.at(id);n;n=n->parent)
        if (st.selection.hiddenNodes.count(n->idx) || (!n->active && !st.selection.forcedVisibleNodes.count(n->idx))) return false;
    return true;
}

// The native handler collects paths only. Decoding and scene changes happen on the next GUI frame.
void receiveReferenceDrop(Application& app, HWND window, HDROP drop) {
    struct FinishDrop { HDROP handle; ~FinishDrop() { DragFinish(handle); } } cleanup{drop};
    if (!app.sessionReady || !app.session.startup || !ImGui::GetCurrentContext() ||
        !IsWindowEnabled(window) || IsIconic(window)) return;
    POINT position{};
    if (!DragQueryPoint(drop, &position)) return;
    // DragQueryPoint 返回的是本窗口的客户区坐标（DROPFILES 的 fNC 为 FALSE 时的约定，见 SDK 文档），
    // 与 ImGui 坐标系一致，这里**不能**再 ClientToScreen，否则会和画布矩形相差一个客户区原点。
    auto& st = activeWorkspace(app, *app.session.startup);
    if (workspaceLoading(st)) { logLine(st, "分页仍在加载，请加载完成后再拖入参考图"); return; }
    PendingReferenceDrop request;
    request.workspace = st.workspaceId; request.document = st.editDocument;
    request.clientPoint = position; request.receivedMs = GetTickCount64();
    if (st.editDocument->hasDocument()) {
        request.root = rootId(st.editDocument->doc.arr);
        request.rootToken = st.editDocument->objectToken(request.root);
    }
    const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
    for (UINT i=0;i<count;++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        std::vector<wchar_t> path(size_t(length)+1);
        if (DragQueryFileW(drop, i, path.data(), UINT(path.size())))
            request.paths.push_back(fs::path(path.data()).u8string());
    }
    if (!request.paths.empty()) app.referenceDrops.push_back(std::move(request));
}

// 拖入被拒时给出可见原因：这些分支以前都是静默 continue，用户只看到「拖进去什么都没发生」。

static void rejectReferenceDrop(WorkspaceState& st, const char* reason) {
    st.logging.status = std::string("拖入未生效：") + reason;
    logLine(st, st.logging.status);
}

void processReferenceDrops(Application& app, WorkspaceState& st) {
    while (!app.referenceDrops.empty()) {
        auto request = std::move(app.referenceDrops.front()); app.referenceDrops.pop_front();
        if (!st.editDocument->hasDocument()) {
            st.logging.status = "请先打开或新建 prefab，再拖入参考图"; logLine(st, st.logging.status); continue;
        }
        // WM_DROPFILES may arrive before the first frame has painted the canvas. Keep the
        // request for the next frame instead of treating the missing surface as an outside drop.
        if (app.referenceDropSurface.bounds.z <= app.referenceDropSurface.bounds.x ||
            app.referenceDropSurface.bounds.w <= app.referenceDropSurface.bounds.y) {
            if (GetTickCount64() - request.receivedMs >= kReferenceDropSurfaceWaitMs) {
                rejectReferenceDrop(st, "画布尚未就绪，请重试"); continue;
            }
            app.referenceDrops.push_front(std::move(request)); break;
        }
        // 落点和画布矩形都是客户区坐标（DragQueryPoint 的约定 + ImGui 的坐标系），可直接比较。
        if (request.clientPoint.x < app.referenceDropSurface.bounds.x ||
            request.clientPoint.x >= app.referenceDropSurface.bounds.z ||
            request.clientPoint.y < app.referenceDropSurface.bounds.y ||
            request.clientPoint.y >= app.referenceDropSurface.bounds.w) {
            rejectReferenceDrop(st, "落点不在预览画布内，请拖到画布上"); continue;
        }
        if (request.workspace != st.workspaceId || request.document.lock() != st.editDocument ||
            app.referenceDropSurface.workspace != st.workspaceId ||
            app.referenceDropSurface.document.lock() != st.editDocument ||
            st.editing.pendingAction || app.platform.closeRequested || GImGui->OpenPopupStack.Size ||
            (app.sessionReady && !app.session.requests.empty())) {
            rejectReferenceDrop(st, "请先关闭弹出菜单或结束当前操作，再拖入参考图"); continue;
        }
        if (!request.rootToken || st.editDocument->objectToken(request.root) != request.rootToken) {
            rejectReferenceDrop(st, "文档已变化，请重新拖入参考图"); continue;
        }
        if (aiDocumentBusy(app, st)) { rejectReferenceDrop(st, "AI 正在编辑，请稍后再拖入参考图"); continue; }
        if (st.canvas.moveDrag) { rejectReferenceDrop(st, "请先结束节点拖拽，再拖入参考图"); continue; }
        if (!st.panels.inspectorUi.commitAll(*st.editDocument)) {
            st.logging.status = "创建参考图失败：请先修正无效属性"; logLine(st, st.logging.status); continue;
        }
        if (st.preview.previewInvalidated || st.preview.renderedRevision != st.editDocument->revision)
            if (!renderPrefab(app, st, st.currentAbs, true)) {
                rejectReferenceDrop(st, "预览画布重建失败，请重试"); continue;
            }
        size_t created = 0, failed = 0;
        for (const auto& path : request.paths) {
            if (createTempReferenceFromFile(st, request.root, path)) ++created; else ++failed;
        }
        if (failed) {
            st.logging.status = "参考图：成功 " + std::to_string(created) + " 张，失败 " + std::to_string(failed) + " 张；详情见日志";
            logLine(st, st.logging.status);
        }
    }
}
}
