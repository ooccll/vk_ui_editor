#include "editor_context.h"
#include "editor_file_actions.h"
#include "editor_workspace.h"
#include "editor_search.h"
#include "editor_directory_refresh.h"
#include "editor_edit_actions.h"
#include "editor_ai_controller.h"
#include "editor_export.h"
#include "editor_preview.h"
#include "editor_persistence.h"
#include "editor_log.h"
#include "editor_test_driver.h"
#include <shobjidl.h>
#include <sherrors.h>

namespace editor {
namespace {
bool within(const std::string& parent, const std::string& path) {
    if (parent.empty() || path.empty()) return false;
    const auto a = workspacePathKey(parent), b = workspacePathKey(path);
    return a == b || (b.size() > a.size() && b.compare(0, a.size(), a) == 0 && b[a.size()] == '/');
}
std::string remap(const std::string& path, const std::string& from, const std::string& to) {
    if (!within(from, path)) return path;
    if (samePrefabPath(path, from)) return to;
    // Relative components retain their original Unicode spelling/case.
    auto p = u8path(path); std::vector<fs::path> suffix;
    while (!samePrefabPath(p.u8string(), from) && p.has_relative_path()) {
        suffix.push_back(p.filename()); p = p.parent_path();
    }
    auto result = u8path(to);
    for (auto i = suffix.rbegin(); i != suffix.rend(); ++i) result /= *i;
    return result.u8string();
}
bool validName(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || name.back() == '.' || name.back() == ' ' ||
        name.find_first_of("/\\:*?\"<>|") != std::string::npos) return false;
    for (unsigned char c : name) if (c < 32) return false;
    if (u8path(name).wstring().size() > 255) return false;
    auto stem = pr::asciiLower(name.substr(0, name.find('.')));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" || stem == "conin$" || stem == "conout$") return false;
    if (stem.size() == 4 && (stem.substr(0, 3) == "com" || stem.substr(0, 3) == "lpt") && stem[3] >= '0' && stem[3] <= '9') return false;
    for (const auto* prefix : {"com", "lpt"})
        for (const auto* digit : {"¹", "²", "³"}) if (stem == std::string(prefix) + digit) return false;
    return true;
}
std::vector<fs::path> pairedPaths(const fs::path& path) {
    std::vector<fs::path> paths{path};
    const auto meta = u8path(path.u8string() + ".meta");
    if (fs::exists(meta)) paths.push_back(meta);
    return paths;
}

std::string recycleError(const char* stage, const fs::path& path, HRESULT hr) {
    wchar_t message[2048]{};
    DWORD count = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(hr), 0, message, static_cast<DWORD>(std::size(message)), nullptr);
    if (!count) {
        DWORD systemCode = HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : 0;
        // Shell copy-engine HRESULTs are absent from the system message table.
        // Preserve the original HRESULT while explaining known Win32 causes.
        switch (hr) {
        case COPYENGINE_E_SHARING_VIOLATION_SRC: case COPYENGINE_E_SHARING_VIOLATION_DEST:
            systemCode = ERROR_SHARING_VIOLATION; break;
        case COPYENGINE_E_ACCESS_DENIED_SRC: case COPYENGINE_E_ACCESS_DENIED_DEST:
            systemCode = ERROR_ACCESS_DENIED; break;
        case COPYENGINE_E_PATH_NOT_FOUND_SRC: case COPYENGINE_E_PATH_NOT_FOUND_DEST:
            systemCode = ERROR_PATH_NOT_FOUND; break;
        }
        if (systemCode) count = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr, systemCode, 0, message, static_cast<DWORD>(std::size(message)), nullptr);
    }
    while (count && (message[count - 1] == L'\r' || message[count - 1] == L'\n' || message[count - 1] == L' ')) --count;
    std::string explanation = "系统未提供错误说明";
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, message, static_cast<int>(count), nullptr, 0, nullptr, nullptr);
    if (bytes > 0) {
        explanation.resize(bytes);
        WideCharToMultiByte(CP_UTF8, 0, message, static_cast<int>(count), explanation.data(), bytes, nullptr, nullptr);
    }
    char code[11];
    std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
    return std::string(stage) + "：" + path.u8string() + "\n错误码 " + code + "：" + explanation;
}

// Never permit the shell's permanent-delete fallback. A callback without the
// recycle flag cancels the entire operation, including oversized/remote items.
class RecycleSink final : public IFileOperationProgressSink {
    LONG refs = 1;
public:
    HRESULT outcome = S_OK;
    fs::path failedPath;
    HRESULT rememberFailure(HRESULT hr, IShellItem* item = nullptr) {
        if (FAILED(hr) && SUCCEEDED(outcome)) {
            outcome = hr;
            PWSTR name = nullptr;
            if (item && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
                failedPath = name;
                CoTaskMemFree(name);
            }
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IFileOperationProgressSink) return E_NOINTERFACE;
        *out = static_cast<IFileOperationProgressSink*>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override { const auto n = InterlockedDecrement(&refs); if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT hr) override { rememberFailure(hr); return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD flags, IShellItem* item) override {
        if (!(flags & TSF_DELETE_RECYCLE_IF_POSSIBLE)) return rememberFailure(E_ABORT, item);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem* item, HRESULT hr, IShellItem*) override { rememberFailure(hr, item); return S_OK; }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return E_ABORT; }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }
};
void recycle(HWND window, const std::vector<fs::path>& paths) {
    if (paths.empty()) return;
    std::vector<fs::path> nativePaths;
    nativePaths.reserve(paths.size());
    for (const auto& path : paths) {
        if (inspector::isReadOnlyProjectDestination(path)) throw std::runtime_error(inspector::kReadOnlyProjectError);
        // std::filesystem accepts '/', but Shell parsing rejects it with
        // E_INVALIDARG. Normalize only this boundary, including .meta sidecars.
        std::error_code ec;
        auto native = fs::absolute(path, ec);
        if (ec) throw std::runtime_error(recycleError("解析目标路径失败", path, HRESULT_FROM_WIN32(ec.value())));
        native = native.lexically_normal();
        native.make_preferred();
        nativePaths.push_back(std::move(native));
    }
    auto failedPath = nativePaths.front();
    const char* stage = "初始化回收操作失败";
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) throw std::runtime_error(recycleError(stage, failedPath, init));
    IFileOperation* operation = nullptr;
    auto* sink = new RecycleSink;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation));
    if (SUCCEEDED(hr)) hr = operation->SetOwnerWindow(window);
    // FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE; numeric flags also work with older SDK headers.
    if (SUCCEEDED(hr)) hr = operation->SetOperationFlags(FOF_NOERRORUI | FOF_SILENT | FOF_NOCONFIRMATION | 0x00080000 | 0x00100000);
    for (const auto& path : nativePaths) {
        if (FAILED(hr)) break;
        failedPath = path;
        IShellItem* item = nullptr;
        stage = "解析目标路径失败";
        hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
        if (SUCCEEDED(hr)) { stage = "准备回收失败"; hr = operation->DeleteItem(item, sink); item->Release(); }
    }
    if (SUCCEEDED(hr)) { stage = "执行回收失败"; failedPath = nativePaths.front(); hr = operation->PerformOperations(); }
    BOOL aborted = FALSE;
    if (operation) {
        const HRESULT status = operation->GetAnyOperationsAborted(&aborted);
        if (SUCCEEDED(hr) && FAILED(status)) { stage = "查询回收结果失败"; hr = status; }
        operation->Release();
    }
    if (FAILED(sink->outcome)) {
        hr = sink->outcome; stage = "执行回收失败";
        if (!sink->failedPath.empty()) failedPath = sink->failedPath;
    }
    sink->Release();
    if (SUCCEEDED(init)) CoUninitialize();
    if (aborted && SUCCEEDED(hr)) hr = HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (FAILED(hr)) throw std::runtime_error(recycleError(stage, failedPath, hr));
    for (const auto& path : nativePaths) if (fs::exists(path))
        throw std::runtime_error(recycleError("未完成回收", path, HRESULT_FROM_WIN32(ERROR_GEN_FAILURE)));
}

bool ready(Application& app, WorkspaceState& st) {
    auto& a = st.search.fileAction;
    if (inspector::isReadOnlyProjectDestination(u8path(a.path))) {
        a.error = inspector::kReadOnlyProjectError;
        return false;
    }
    if (ccreatorExportBusy(app)) { a.error = "正在生成资源，请稍后重试"; return false; }
    for (const auto& view : app.session.workspaces) {
        const bool affected = within(a.path, documentContextPath(*view));
        if ((affected || within(view->prefabRoot, a.path) || within(a.path, view->prefabRoot)) &&
            (workspaceLoading(*view) || view->editing.pendingAction || (affected && aiDocumentBusy(app, *view)))) {
            a.error = "相关分页正在加载或编辑，请稍后重试"; return false;
        }
    }
    if (a.kind != "create") for (const auto& view : app.session.workspaces)
        if (within(a.path, view->prefabRoot)) { a.error = "不能删除或改名当前分页使用的预制根目录"; return false; }
    if (!within(st.prefabRoot, a.path) || (a.kind != "create" && samePrefabPath(st.prefabRoot, a.path))) {
        a.error = "目标不在预制根目录内，或目标是根目录"; return false;
    }
    return true;
}

void selectDirectory(WorkspaceState& st, const std::string& path) {
    st.search.selectedDirectoryAbs = path;
    st.search.selDirectory = toSlashPath(u8path(path).lexically_relative(u8path(st.prefabRoot)).u8string());
    st.search.selResult = st.search.keyboardSelectionAnchor = -1;
    st.search.scrollDirectoryTarget = st.search.selDirectory;
    st.search.directoryRevealFrames = 0;
    for (auto p = u8path(st.search.selDirectory).parent_path(); !p.empty(); p = p.parent_path())
        st.search.expandedDirectories.insert(p.generic_u8string());
}

void renamed(Application& app, const std::string& oldPath, const std::string& newPath) {
    std::set<inspector::EditDocument*> documents;
    for (const auto& view : app.session.workspaces) {
        auto& v = *view;
        if (documents.insert(v.editDocument.get()).second && within(oldPath, v.editDocument->doc.path.u8string()))
            v.editDocument->doc.path = u8path(remap(v.editDocument->doc.path.u8string(), oldPath, newPath));
        const bool current = within(oldPath, v.currentAbs);
        for (auto* path : {&v.currentAbs, &v.pendingRestore, &v.editing.pendingOpenPath, &v.canvas.movePlacementPath,
                &v.search.similarSource, &v.search.pendingPrefabRevealPath, &v.search.pendingPrefabSelectionPath})
            *path = remap(*path, oldPath, newPath);
        if (current) {
            v.currentName = u8path(v.currentAbs).stem().u8string();
            v.currentRel = u8path(v.currentAbs).lexically_relative(u8path(v.prefabRoot)).u8string();
        }
        for (auto& row : v.search.results) if (within(oldPath, row.path)) {
            auto relativeRoot = u8path(row.path);
            for (const auto& component : u8path(row.relPath)) { (void)component; relativeRoot = relativeRoot.parent_path(); }
            row.path = remap(row.path, oldPath, newPath);
            row.relPath = u8path(row.path).lexically_relative(relativeRoot).generic_u8string();
            row.name = row.fileName = u8path(row.path).stem().u8string(); row.relShow = row.relPath;
        }
        v.search.rebuildResultPaths();
        for (auto& path : v.search.directories) path = remap(path, oldPath, newPath);
        std::set<std::string> expanded;
        for (const auto& rel : v.search.expandedDirectories) {
            const auto abs = (u8path(v.prefabRoot) / u8path(rel)).u8string();
            expanded.insert(u8path(remap(abs, oldPath, newPath)).lexically_relative(u8path(v.prefabRoot)).generic_u8string());
        }
        v.search.expandedDirectories = std::move(expanded);
        if (within(oldPath, v.search.selectedDirectoryAbs)) selectDirectory(v, remap(v.search.selectedDirectoryAbs, oldPath, newPath));
    }
    decltype(app.session.documents) docs;
    for (const auto& entry : app.session.documents) docs[workspacePathKey(remap(entry.first, oldPath, newPath))] = entry.second;
    app.session.documents = std::move(docs);
    decltype(app.session.prefabGuides) guides;
    for (const auto& entry : app.session.prefabGuides) guides[workspacePathKey(remap(entry.first, oldPath, newPath))] = entry.second;
    app.session.prefabGuides = std::move(guides);
    for (auto& entry : app.session.recentModified) entry.path = remap(entry.path, oldPath, newPath);
    for (auto& request : app.session.requests) request.path = remap(request.path, oldPath, newPath);
}

void renamePair(const fs::path& source, const fs::path& target) {
    if (source == target) return;
    const bool caseOnly = samePrefabPath(source.u8string(), target.u8string());
    for (const auto& path : {target, u8path(target.u8string() + ".meta")}) {
        if (inspector::isReadOnlyProjectDestination(path)) throw std::runtime_error(inspector::kReadOnlyProjectError);
        if (fs::exists(path) && !caseOnly) throw std::runtime_error("目标名称已存在：" + path.u8string());
    }
    const auto sources = pairedPaths(source);
    for (const auto& path : sources)
        if (inspector::isReadOnlyProjectDestination(path)) throw std::runtime_error(inspector::kReadOnlyProjectError);
    std::vector<std::pair<fs::path, fs::path>> completed;
    try {
        for (const auto& file : sources) {
            const auto destination = file == source ? target : u8path(target.u8string() + ".meta");
            if (caseOnly) {
                auto temporary = file; temporary += L".rename-" + std::to_wstring(GetTickCount64());
                while (fs::exists(temporary)) temporary += L"_";
                fs::rename(file, temporary); completed.emplace_back(file, temporary);
                fs::rename(temporary, destination); completed.emplace_back(temporary, destination);
            } else { fs::rename(file, destination); completed.emplace_back(file, destination); }
        }
    } catch (...) {
        std::string rollback;
        for (auto i = completed.rbegin(); i != completed.rend(); ++i) {
            std::error_code ec; fs::rename(i->second, i->first, ec);
            if (ec) rollback += "；恢复失败：" + i->second.u8string() + "（" + std::to_string(ec.value()) + "）";
        }
        if (!rollback.empty()) throw std::runtime_error("改名失败" + rollback);
        throw;
    }
}
void perform(Application& app, WorkspaceState& st) {
    auto& a = st.search.fileAction;
    if (!ready(app, st)) return;
    try {
        if (!fs::exists(u8path(a.path))) throw std::runtime_error("目标已不存在：" + a.path);
        if (a.kind == "delete") {
            recycle(app.platform.window, pairedPaths(u8path(a.path)));
            // Closing is queued until the next frame: st may itself be deleted.
            for (const auto& view : app.session.workspaces) if (within(a.path, documentContextPath(*view)))
                requestWorkspace(app, "close-deleted", view->workspaceId);
            for (auto i = app.session.recentModified.begin(); i != app.session.recentModified.end();)
                if (within(a.path, i->path)) i = app.session.recentModified.erase(i); else ++i;
            for (auto& view : app.session.workspaces) {
                auto& s = view->search;
                auto rows = s.results;
                rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto& row) { return within(a.path, row.path); }), rows.end());
                applyRefreshedRows(*view, std::move(rows), s.resultMode, s.resultInfo);
                s.directories.erase(std::remove_if(s.directories.begin(), s.directories.end(), [&](const auto& p) { return within(a.path, p); }), s.directories.end());
                if (within(a.path, s.selectedDirectoryAbs)) { s.selDirectory.clear(); s.selectedDirectoryAbs.clear(); }
            }
            for (auto i = app.session.documents.begin(); i != app.session.documents.end();)
                if (within(a.path, i->first)) i = app.session.documents.erase(i); else ++i;
            for (auto i = app.session.prefabGuides.begin(); i != app.session.prefabGuides.end();)
                if (within(a.path, i->first)) i = app.session.prefabGuides.erase(i); else ++i;
        } else {
            const std::string name = a.name.data();
            if (!validName(name)) throw std::runtime_error("名称无效，请输入有效的 Windows 文件名");
            const auto source = u8path(a.path);
            if (a.kind == "create") {
                const auto target = source / u8path(name);
                if (inspector::isReadOnlyProjectDestination(target)) throw std::runtime_error(inspector::kReadOnlyProjectError);
                if (fs::exists(u8path(target.u8string() + ".meta")) || !fs::create_directory(target))
                    throw std::runtime_error("目标名称已存在");
                st.search.resultMode = "directory"; st.search.executedQuery.clear(); st.search.similarSource.clear();
                st.search.selStructure.clear(); st.search.selFunction.clear();
                // The new directory is visible immediately; the worker reconciles the full snapshot.
                st.search.directories.push_back(target.u8string());
                selectDirectory(st, target.u8string());
            } else {
                const auto target = source.parent_path() / u8path(name + (fs::is_directory(source) ? "" : source.extension().u8string()));
                renamePair(source, target);
                renamed(app, a.path, target.u8string());
            }
        }
        const auto message = a.kind == "create" ? "已新建文件夹" : a.kind == "rename" ? "已改名" : "已移入回收站";
        logLine(st, std::string(message) + "：" + a.path); st.logging.status = message;
        a = {};
    } catch (const fs::filesystem_error& e) { a.error = "文件操作失败，错误码 " + std::to_string(e.code().value()); }
      catch (const std::exception& e) { a.error = e.what(); }
    // Shell operations may partially succeed (e.g. the prefab was recycled but
    // its sidecar was locked). Never leave a deleted document able to recreate it.
    if (a.kind == "delete" && !a.error.empty()) for (const auto& view : app.session.workspaces) {
        const auto path = documentContextPath(*view);
        std::error_code ec;
        if (within(a.path, path) && !fs::exists(u8path(path), ec) && !ec)
            requestWorkspace(app, "close-deleted", view->workspaceId);
    }
    invalidatePrefabFileOperations(app);
    invalidateResourcePreviews(app, st);
    saveGuiState(app, st);
}
}

void requestListFileAction(WorkspaceState& st, const std::string& kind, const std::string& path) {
    auto& a = st.search.fileAction; a = {};
    if (inspector::isReadOnlyProjectDestination(u8path(path))) {
        st.logging.status = inspector::kReadOnlyProjectError;
        logLine(st, st.logging.status);
        return;
    }
    a.kind = kind; a.path = path; a.focus = true; a.open = kind != "rename";
    a.startedFrame = ImGui::GetFrameCount();
    std::string name;
    if (kind == "rename") {
        std::error_code ec;
        name = fs::is_directory(u8path(path), ec) ? u8path(path).filename().u8string() : u8path(path).stem().u8string();
    } else if (kind == "create") {
        name = "新建文件夹";
        std::error_code ec;
        for (int n = 2; fs::exists(u8path(path) / u8path(name), ec) || fs::exists(u8path((u8path(path) / u8path(name)).u8string() + ".meta"), ec); ++n)
            name = "新建文件夹 (" + std::to_string(n) + ")";
    }
    std::snprintf(a.name.data(), a.name.size(), "%s", name.c_str());
}
void requestSelectedListFileAction(WorkspaceState& st, const std::string& kind) {
    if (!st.search.selDirectory.empty() && !st.search.selectedDirectoryAbs.empty())
        requestListFileAction(st, kind, st.search.selectedDirectoryAbs);
    else if (st.search.selResult >= 0 && st.search.selResult < static_cast<int>(st.search.results.size()))
        requestListFileAction(st, kind, st.search.results[st.search.selResult].path);
}
void drawListFileMenu(WorkspaceState& st, const std::string& path, bool directory, bool separator) {
    const bool writable = !inspector::isReadOnlyProjectDestination(u8path(path));
    if (separator) { ImGui::Separator(); recordUiControl(st, "result-menu-file-separator"); }
    if (st.search.directoryView) {
        if (ImGui::MenuItem("新建文件夹", nullptr, false, writable)) requestListFileAction(st, "create", directory ? path : u8path(path).parent_path().u8string());
        recordUiControl(st, "result-menu-new-folder");
    }
    if (ImGui::MenuItem("删除", "Delete", false, writable)) requestListFileAction(st, "delete", path);
    recordUiControl(st, "result-menu-delete");
    if (ImGui::MenuItem("改名", "F2", false, writable)) requestListFileAction(st, "rename", path);
    recordUiControl(st, "result-menu-rename");
}
bool drawListFileRename(WorkspaceState& st, const std::string& path, ImVec2 position, float width) {
    auto& a = st.search.fileAction;
    if (a.kind != "rename" || a.path != path) return false;
    a.drawnFrame = ImGui::GetFrameCount();
    const auto cursor = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(position); ImGui::SetNextItemWidth(std::max(40.0f, width));
    const bool focus = a.focus && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    if (focus) { ImGui::SetKeyboardFocusHere(); a.focus = false; }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
    if (ImGui::InputText("##file-rename", a.name.data(), a.name.size(), ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_EnterReturnsTrue)) a.submit = true;
    ImGui::PopStyleVar(); recordUiControl(st, "result-rename-input");
    if (ImGui::IsItemEdited()) a.error.clear();
    if (!a.error.empty()) ImGui::SetTooltip("%s", a.error.c_str());
    if (ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) a = {};
    else if (!a.submit && !a.focus && !focus && ImGui::IsItemDeactivated()) a = {};
    ImGui::SetCursorScreenPos(cursor);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::PopStyleVar();
    return true;
}
void processListFileActions(Application& app, WorkspaceState& st) {
    auto& a = st.search.fileAction;
    if (a.kind.empty()) return;
    if (a.kind == "rename") {
        if (!a.submit && a.startedFrame < ImGui::GetFrameCount() && a.drawnFrame != ImGui::GetFrameCount()) { a = {}; return; }
        if (a.submit) { a.submit = false; perform(app, st); if (!a.kind.empty()) a.focus = true; }
        if (!a.error.empty()) { st.logging.status = a.error; }
        return;
    }
    const char* title = a.kind == "create" ? "新建文件夹" : "删除预制资源";
    if (a.open) { ImGui::OpenPopup(title); a.open = false; }
    ImGui::SetNextWindowSize(ImVec2(500 * app.theme.scale, 0), ImGuiCond_Appearing);
    ui::centerNextModal(title);
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    ui::updateModalCenterState(title);
    ImGui::TextWrapped("%s", a.path.c_str());
    if (a.kind == "create") {
        if (a.focus) { ImGui::SetKeyboardFocusHere(); a.focus = false; }
        ImGui::InputText("名称", a.name.data(), a.name.size(), ImGuiInputTextFlags_AutoSelectAll);
        recordUiControl(st, "result-new-folder-name");
    } else {
        std::error_code ec;
        ImGui::TextWrapped("%s", fs::is_directory(u8path(a.path), ec) ? "将文件夹及其中全部内容移入回收站？" : "将此预制及已有的 .meta 文件移入回收站？");
    }
    if (!a.error.empty()) ImGui::TextWrapped("%s", a.error.c_str());
    WorkspaceState* dirty = nullptr;
    if (a.kind == "delete" && a.confirmed) {
        for (const auto& view : app.session.workspaces) {
            if (within(a.path, documentContextPath(*view)) && !a.approvedDiscard.count(view->workspaceId) &&
                (view->editDocument->dirty() || view->panels.inspectorUi.hasDrafts())) { dirty = view.get(); break; }
        }
    }
    if (dirty) {
        ImGui::Separator(); ImGui::TextWrapped("未保存修改：%s", documentContextPath(*dirty).c_str());
        const ui::DialogButton buttons[] = {{"保存", "result-delete-save", ui::kPrimaryButton}, {"放弃", "result-delete-discard"}, {"取消", "result-file-cancel"}};
        const int choice = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons, {0, ui::DialogEnterPolicy::RespectInput, 2});
        if (choice == 0) { if (!saveEditedPrefab(app, *dirty)) a.error = dirty->editing.saveError; }
        if (choice == 1) a.approvedDiscard.insert(dirty->workspaceId); // Discard only after successful recycling.
        if (choice == 2) { a = {}; ImGui::CloseCurrentPopup(); }
    } else {
        const ui::DialogButton buttons[] = {{"确定", "result-file-confirm", ui::kPrimaryButton}, {"取消", "result-file-cancel"}};
        const int choice = ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons,
            {0, a.kind == "create" ? ui::DialogEnterPolicy::ConfirmSingleLine : ui::DialogEnterPolicy::RespectInput, 1});
        if (choice == 1) { a = {}; ImGui::CloseCurrentPopup(); }
        else if (choice == 0 || a.submit || a.confirmed) {
            a.submit = false;
            if (a.kind == "delete" && !a.confirmed) a.confirmed = true;
            else { perform(app, st); if (a.kind.empty()) ImGui::CloseCurrentPopup(); else a.confirmed = false; }
        }
    }
    ImGui::EndPopup();
}
}
