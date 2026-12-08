#include "editor_context.h"
#include "directory_monitor.h"
#include "editor_workspace.h"
#include "editor_test_driver.h"
#include "win_process.h"
#include <cstring>
#include <algorithm>
#include <atomic>
#include <shobjidl.h>

namespace editor {

struct PrefabUsageHit {
    std::string file, node, type, script;
};

struct PrefabUsageJob {
    std::atomic<bool> cancel{false}, done{false};
    std::atomic<unsigned> scanned{0};
    std::string query;
    std::string feedback; // GUI thread, after the completed result is published.
    std::vector<PrefabUsageHit> hits;
    std::vector<std::string> errors;
};

PrefabUsagePanel::~PrefabUsagePanel() {
    if (job) job->cancel = true;
}

namespace {
constexpr char title[] = "按 Lua 或组件反查预制";

std::string scriptKey(std::string value) {
    for (auto& c : value) {
        if (c == '\\') c = '/';
        else if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return value;
}

void scanFile(PrefabUsageJob& job, const fs::path& file, const fs::path& root,
              bool byLua, const std::string& needle) {
    const auto qualified = needle.find('.') == std::string::npos ? "cc." + needle : needle;
    PrefabDoc doc;
    const auto rel = file.lexically_relative(root).generic_u8string();
    ++job.scanned;
    if (const auto error = doc.load(file); !error.empty()) {
        job.errors.push_back(rel + "：" + error);
        return;
    }
    for (int node = 0; node < int(doc.arr.size()) && !job.cancel; ++node) {
        if (!isNode(doc.arr[node])) continue;
        for (int id : compIds(doc.arr, node)) {
            if (id < 0 || id >= int(doc.arr.size()) || !doc.arr[id].is_object()) continue;
            const auto& component = doc.arr[id];
            const auto type = pr::strOr(pr::member(component, "__type__"), "");
            if (byLua ? type != "cc.LuaBind" : (type != needle && type != qualified)) continue;
            const auto script = type == "cc.LuaBind" ? pr::strOr(pr::member(component, "scriptPath"), "") : "";
            if (byLua && scriptKey(script).find(needle) == std::string::npos) continue;
            job.hits.push_back({rel, nodePath(doc.arr, node), type, script});
        }
    }
}

void search(PrefabUsageJob& job, const fs::path& root, const fs::path& current, bool byLua) {
    const auto needle = byLua ? scriptKey(job.query) : job.query;
    const auto visit = [&](const fs::path& file) {
        try { scanFile(job, file, root, byLua, needle); }
        catch (const std::exception& ex) { job.errors.push_back(file.u8string() + "：" + ex.what()); }
    };
    if (!current.empty()) { visit(current); return; }
    std::vector<fs::path> pending{root};
    std::set<std::string> visited;
    while (!pending.empty() && !job.cancel) {
        const auto directory = std::move(pending.back());
        pending.pop_back();
        std::error_code ec;
        const auto physical = fs::canonical(directory, ec);
        if (!ec && !visited.insert(DirectoryMonitor::normalizeRoot(physical.u8string())).second) continue;
        for (fs::directory_iterator it(directory, ec), end; !ec && it != end && !job.cancel; it.increment(ec)) {
            if (it->is_directory(ec)) pending.push_back(it->path());
            else if (!ec && scriptKey(it->path().extension().u8string()) == ".prefab") visit(it->path());
        }
        if (ec) job.errors.push_back(directory.u8string() + "：" + ec.message());
    }
    std::stable_sort(job.hits.begin(), job.hits.end(), [](const auto& a, const auto& b) {
        return std::tie(a.file, a.node) < std::tie(b.file, b.node);
    });
}

std::string reportText(const PrefabUsageJob& job) {
    std::string result = "预制\t挂载节点\t组件\tLua 脚本\r\n";
    for (const auto& hit : job.hits)
        result += hit.file + "\t" + hit.node + "\t" + hit.type + "\t" + hit.script + "\r\n";
    for (const auto& error : job.errors) result += "读取失败\t" + error + "\r\n";
    return result;
}

bool copyReport(HWND owner, const PrefabUsageJob& job) {
    const auto text = pr::utf8ToWide(reportText(job));
    if (text.empty()) return false;
    const auto bytes = (text.size() + 1) * sizeof(wchar_t);
    auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return false;
    auto data = GlobalLock(memory);
    if (data) {
        std::memcpy(data, text.c_str(), bytes);
        GlobalUnlock(memory);
        // Clipboard managers can briefly own the clipboard during the click.
        for (int attempt = 0; attempt < 10; ++attempt) {
            if (OpenClipboard(owner)) {
                const bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
                CloseClipboard();
                if (copied) return true; // Windows owns the allocation now.
                break;
            }
            if (attempt < 9) Sleep(10);
        }
    }
    GlobalFree(memory);
    return false;
}

void saveReport(HWND owner, const PrefabUsageJob& job, std::string& status) {
    IFileSaveDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        status = "无法打开保存报告窗口"; return;
    }
    COMDLG_FILTERSPEC filter{L"文本报告", L"*.txt"};
    dialog->SetFileTypes(1, &filter);
    dialog->SetDefaultExtension(L"txt");
    dialog->SetFileName(L"预制引用查询.txt");
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item))) {
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            std::string error;
            status = writeFileAtomic(path, "\xef\xbb\xbf" + reportText(job), error) ? "已保存查询报告" : error;
            CoTaskMemFree(path);
        }
        item->Release();
    }
    dialog->Release();
}
} // namespace

void requestPrefabUsage(Application& app, const WorkspaceState& st) {
    auto& panel = app.prefabUsage;
    const auto paths = pr::detectProjectPaths(documentContextPath(st).empty() ? st.prefabRoot : documentContextPath(st));
    if (panel.root != paths.prefabRoot || panel.current != st.currentAbs) {
        if (panel.job) panel.job->cancel = true;
        panel.job.reset();
    }
    panel.root = paths.prefabRoot;
    panel.current = st.currentAbs;
    if (panel.current.empty()) panel.currentOnly = false;
    panel.requested = true;
}

void drawPrefabUsage(Application& app, WorkspaceState& st) {
    auto& panel = app.prefabUsage;
    if (panel.requested) { ImGui::OpenPopup(title); panel.requested = false; }
    ImGui::SetNextWindowSize(ImVec2(780 * app.theme.scale, 480 * app.theme.scale), ImGuiCond_Appearing);
    bool visible = true;
    if (!ImGui::BeginPopupModal(title, &visible, ImGuiWindowFlags_NoSavedSettings)) {
        if (!visible && panel.job && !panel.job->done.load()) panel.job->cancel = true;
        return;
    }
    const bool running = panel.job && !panel.job->done.load();
    ImGui::BeginDisabled(running);
    if (ImGui::RadioButton("Lua 脚本", panel.byLua)) panel.byLua = true;
    recordUiControl(st, "usage-lua"); ImGui::SameLine();
    if (ImGui::RadioButton("组件类型", !panel.byLua)) panel.byLua = false;
    recordUiControl(st, "usage-component"); ImGui::SameLine();
    ImGui::BeginDisabled(panel.current.empty());
    ImGui::Checkbox("仅当前预制", &panel.currentOnly);
    recordUiControl(st, "usage-current"); ImGui::EndDisabled();
    ImGui::TextWrapped("%s", panel.currentOnly ? panel.current.c_str() : panel.root.c_str());
    ImGui::SetNextItemWidth(-ImGui::GetFrameHeight()*3);
    const bool enter = ImGui::InputTextWithHint("##query", panel.byLua ? "脚本文件名或路径片段" : "组件名，例如 Button 或 cc.Button",
        panel.query, sizeof(panel.query), ImGuiInputTextFlags_EnterReturnsTrue);
    recordUiControl(st, "usage-query"); ImGui::SameLine();
    const std::string input(panel.query);
    const auto start = input.find_first_not_of(" \t\r\n");
    ImGui::BeginDisabled(start == std::string::npos);
    const bool click = ImGui::Button("查询"); recordUiControl(st, "usage-start");
    ImGui::EndDisabled();
    if (!running && start != std::string::npos && (enter || click)) {
        auto job = std::make_shared<PrefabUsageJob>();
        job->query = input.substr(start, input.find_last_not_of(" \t\r\n") - start + 1);
        panel.job = job;
        app.jobs.launch([job, root=u8path(panel.root), current=panel.currentOnly ? u8path(panel.current) : fs::path{}, byLua=panel.byLua] {
            try { search(*job, root, current, byLua); }
            catch (const std::exception& e) { job->errors.push_back(e.what()); }
            job->done.store(true);
        });
    }
    ImGui::EndDisabled();
    auto job = panel.job;
    if (job && !job->done.load()) {
        ImGui::Text("已扫描 %u 个预制", job->scanned.load()); ImGui::SameLine();
        if (ImGui::Button("取消查询")) job->cancel = true;
    } else if (job) {
        ImGui::TextWrapped("%s · %s · 扫描 %u 个预制，命中 %zu 处，读取失败 %zu 项", job->query.c_str(),
            job->cancel ? "已取消" : "已完成", job->scanned.load(), job->hits.size(), job->errors.size());
        if (ImGui::Button("复制报告"))
            job->feedback = copyReport(app.platform.window, *job) ? "已复制报告" : "复制失败，请重试或保存报告";
        recordUiControl(st, "usage-copy"); ImGui::SameLine();
        if (ImGui::Button("保存报告")) saveReport(app.platform.window, *job, job->feedback);
        if (!job->feedback.empty()) {
            ImGui::SameLine(); ImGui::TextUnformatted(job->feedback.c_str());
            if (job->feedback == "已复制报告") recordUiControl(st, "usage-copy-confirmed");
        }
        if (!job->errors.empty() && ImGui::TreeNode("读取失败")) {
            for (const auto& e : job->errors) ImGui::TextWrapped("%s", e.c_str());
            ImGui::TreePop();
        }
        if (ImGui::BeginTable("##hits", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupColumn("预制"); ImGui::TableSetupColumn("挂载节点"); ImGui::TableSetupColumn("Lua 脚本");
            ImGui::TableSetupScrollFreeze(0, 1); ImGui::TableHeadersRow();
            ImGuiListClipper clipper;
            clipper.Begin(int(job->hits.size()));
            while (clipper.Step()) for (int i=clipper.DisplayStart; i<clipper.DisplayEnd; ++i) {
                const auto& hit = job->hits[i];
                ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0); ImGui::PushID(i);
                if (ImGui::Selectable(hit.file.c_str(), false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)
                    && ImGui::IsMouseDoubleClicked(0)) {
                    requestWorkspace(app, "new", st.workspaceId, (u8path(panel.root)/u8path(hit.file)).u8string(), panel.root);
                    ImGui::CloseCurrentPopup();
                }
                recordUiControl(st, "usage-hit:" + std::to_string(i));
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("双击打开预制\n%s\n%s", hit.file.c_str(), hit.node.c_str());
                ImGui::PopID(); ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(hit.node.c_str());
                ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(hit.script.c_str());
            }
            ImGui::EndTable();
        }
    }
    if (!visible || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        if (job && !job->done.load()) job->cancel = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
} // namespace editor
