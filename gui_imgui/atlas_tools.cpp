#include "atlas_tools.h"
#include "atlas_jobs.h"
#include "imgui.h"
#include "ui_widgets.h"
#include <shobjidl.h>
#include <shellapi.h>
#include <algorithm>
#include <array>
#include <deque>
#include <future>
#include <mutex>

namespace atlas {
namespace {
struct State {
    Request request;
    bool open = false, openRequested = false, overwriteRequested = false;
    bool notified = true, refreshing = false;
    std::string refreshProject;
    std::string sourceDir, packDir, ktxDir, stage, error;
    std::array<char, 1024> name{};
    ordered_json preview, inputFiles, result, config;
    int done = 0, total = 0, starts = 0;
    std::mutex mutex;
    std::shared_ptr<std::atomic<bool>> cancel;
    std::future<ordered_json> pending;
    std::deque<std::vector<std::string>> choices;
    bool layoutTest = false, layoutRunning = false;
    ordered_json layoutSamples = ordered_json::array();
    ~State() { if (cancel) cancel->store(true); if (pending.valid()) pending.wait(); }
};
State& state() { static State s; return s; }
bool busy() { return state().pending.valid(); }
// Reserve exactly one text row regardless of path length (including embedded newlines).
void pathLine(const char* id, const std::string& text, const Record& record) {
    auto display = text;
    std::replace(display.begin(), display.end(), '\n', ' ');
    std::replace(display.begin(), display.end(), '\r', ' ');
    const auto pos = ImGui::GetCursorScreenPos();
    const ImVec2 size(std::max(1.0f, ImGui::GetContentRegionAvail().x), ImGui::GetTextLineHeight());
    ImGui::GetWindowDrawList()->PushClipRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), true);
    ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), display.c_str());
    ImGui::GetWindowDrawList()->PopClipRect();
    ImGui::Dummy(size); record(id);
    if (ImGui::IsItemHovered()) {
        const auto available = ImGui::GetMainViewport()->WorkSize;
        const float tooltipWidth = std::max(1.0f, std::min(720.0f, available.x - 16));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(tooltipWidth, std::max(1.0f, available.y - 16)));
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(1.0f, tooltipWidth - 2 * ImGui::GetStyle().WindowPadding.x));
        ImGui::TextUnformatted(text.c_str()); record((std::string(id) + "-tooltip").c_str());
        ImGui::PopTextWrapPos(); ImGui::EndTooltip();
    }
}
void poll() {
    auto& s = state();
    if (s.pending.valid() && s.pending.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        s.result = s.pending.get(); s.notified = false;
        s.error = s.result.value("error", std::string());
    }
}
std::vector<std::string> picker(HWND owner, const std::string& initial, bool folder) {
    auto& s = state();
    if (!s.choices.empty()) { auto choice = std::move(s.choices.front()); s.choices.pop_front(); return choice; }
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::vector<std::string> result; IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (SUCCEEDED(hr)) {
        DWORD options = 0; hr = dialog->GetOptions(&options);
        if (SUCCEEDED(hr)) hr = dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
            (folder ? FOS_PICKFOLDERS : FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST));
        const COMDLG_FILTERSPEC filters[] = {{L"PNG图片 (*.png)", L"*.png"}};
        if (!folder && SUCCEEDED(hr)) hr = dialog->SetFileTypes(1, filters);
        dialog->SetTitle(folder ? L"选择目录" : L"选择PNG图片（可多选）");
        if (!initial.empty()) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(u8path(initial).c_str(), nullptr, IID_PPV_ARGS(&item)))) { dialog->SetFolder(item); item->Release(); }
        }
        if (SUCCEEDED(hr)) hr = dialog->Show(owner);
        if (SUCCEEDED(hr)) {
            IShellItemArray* items = nullptr; hr = dialog->GetResults(&items);
            if (SUCCEEDED(hr)) {
                DWORD count = 0; items->GetCount(&count);
                for (DWORD i = 0; i < count; ++i) {
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(items->GetItemAt(i, &item))) {
                        PWSTR path = nullptr;
                        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) { result.push_back(fs::path(path).u8string()); CoTaskMemFree(path); }
                        item->Release();
                    }
                }
                items->Release();
            }
        }
        dialog->Release();
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) s.error = "选择窗口失败（HRESULT " + std::to_string(static_cast<long>(hr)) + "）";
    return result;
}
void refresh() {
    auto& s = state(); s.request.name = s.name.data(); s.inputFiles = inventory(s.request); s.preview = inspect(s.request); s.error.clear();
}
void open(bool pack) {
    auto& s = state();
    if (busy() && s.refreshing) return;
    if (busy() && s.request.pack != pack) return;
    if (!busy()) {
        if (s.refreshing) s.result = {};
        s.refreshing = false;
        if (s.request.pack != pack) { s.request = Request{}; s.request.pack = pack; s.preview = {}; s.result = {}; }
        if (pack) s.request.rightClick = true;
        auto& savedDirectory = pack ? s.packDir : s.ktxDir;
        s.config = configuration(pack, savedDirectory);
        s.request.output = s.config.value("output_directory", std::string());
        savedDirectory = s.request.output;
        refresh();
    }
    s.openRequested = true;
}
void start(bool overwrite) {
    auto& s = state(); if (busy()) return;
    refresh(); if (!s.preview.value("ok", false)) { s.error = s.preview.value("error", "无法开始任务"); return; }
    if (!overwrite && !s.preview["existing"].empty()) { s.overwriteRequested = true; return; }
    auto request = s.request; request.overwrite = overwrite;
    s.cancel = std::make_shared<std::atomic<bool>>(false); auto cancel = s.cancel;
    { std::lock_guard<std::mutex> lock(s.mutex); s.stage = "准备处理"; s.done = 0; s.total = s.preview.value("count", 0); }
    s.result = {}; s.error.clear(); s.notified = true; ++s.starts;
    s.pending = std::async(std::launch::async, [request, cancel] {
        return run(request, *cancel, [](const std::string& stage, int done, int total) {
            auto& s = state(); std::lock_guard<std::mutex> lock(s.mutex); s.stage = stage; s.done = done; s.total = total;
        });
    });
}
void startRefresh(const std::string& projectRoot) {
    auto& s = state();
    // A completed task must notify the UI before another job can replace its result.
    if (busy() || !s.notified) return;
    s.refreshing = true; s.refreshProject = projectRoot;
    s.openRequested = true; s.result = {}; s.error.clear(); s.notified = true;
    s.cancel = std::make_shared<std::atomic<bool>>(false); const auto cancel = s.cancel;
    { std::lock_guard<std::mutex> lock(s.mutex); s.stage = "扫描 Atlas"; s.done = s.total = 0; }
    ++s.starts;
    s.pending = std::async(std::launch::async, [projectRoot, cancel] {
        return refreshAll(projectRoot, *cancel, [](const std::string& stage, int done, int total) {
            auto& s = state(); std::lock_guard<std::mutex> lock(s.mutex);
            s.stage = stage; s.done = done; s.total = total;
        });
    });
}
void add(const std::vector<std::string>& paths) {
    auto& s = state();
    for (const auto& path : paths) {
        if (std::find(s.request.inputs.begin(), s.request.inputs.end(), path) == s.request.inputs.end()) s.request.inputs.push_back(path);
        std::error_code ec; s.sourceDir = fs::is_directory(u8path(path), ec) ? path : u8path(path).parent_path().u8string();
    }
    refresh();
}
}
void menu(const Record& record, const std::string& projectRoot) {
    auto& s = state(); const bool expanded = ImGui::BeginMenu("图集"); record("menu-atlas");
    if (expanded) {
        if (ImGui::MenuItem("刷新所有 Atlas", nullptr, false, !busy() && s.notified)) startRefresh(projectRoot);
        record("menu-atlas-refresh");
        if (ImGui::MenuItem("打包图集", nullptr, false, !busy() || (!s.refreshing && s.request.pack))) open(true);
        record("menu-atlas-pack");
        if (ImGui::MenuItem("PNG转KTX", nullptr, false, !busy() || (!s.refreshing && !s.request.pack))) open(false);
        record("menu-atlas-ktx"); ImGui::EndMenu();
    }
}
void draw(HWND owner, float scale, const Record& record, const Log& log, const std::function<void()>& save,
          const std::function<void()>& resourcesChanged) {
    auto& s = state(); poll();
    if (!s.notified && s.result.is_object()) {
        const auto title = s.refreshing ? "刷新所有 Atlas" : s.request.pack ? "图集打包" : "KTX转换";
        if (s.refreshing) log("刷新项目：" + s.refreshProject);
        log(std::string(title) + (s.result.value("ok", false) ? "完成" : s.result.value("cancelled", false) ? "已取消" : "失败") +
            "：完成 " + std::to_string(s.result.value("completed", 0)) + "，失败 " + std::to_string(s.result.value("failed", 0)) + "，未处理 " + std::to_string(s.result.value("remaining", 0)));
        if (s.result.contains("error")) log(s.result["error"].get<std::string>());
        for (const auto& error : s.result.value("errors", ordered_json::array())) log(error.get<std::string>());
        for (const auto& path : s.result.value("outputs", ordered_json::array())) log("已保存：" + path.get<std::string>());
        if (s.result.contains("index")) log("已更新游戏索引：" + s.result["index"].get<std::string>());
        if (s.refreshing || s.result.value("completed", 0) > 0) {
            resourcesChanged(); log("资源预览已请求更新");
        }
        s.notified = true;
    }
    const char* title = s.refreshing ? "刷新所有 Atlas" : s.request.pack ? "打包图集" : "PNG转KTX";
    if (s.openRequested) { s.openRequested = false; s.open = true; ImGui::OpenPopup(title); }
    const auto* viewport = ImGui::GetMainViewport();
    const float width = std::min(720 * scale, viewport->WorkSize.x - 32 * scale);
    if (s.refreshing) {
        const float marginX = std::min(16 * scale, viewport->WorkSize.x * 0.03f);
        const float marginY = std::min(16 * scale, viewport->WorkSize.y * 0.03f);
        const ImVec2 size(std::max(1.0f, std::min(720 * scale, viewport->WorkSize.x - 2 * marginX)),
                          std::max(1.0f, std::min(420 * scale, viewport->WorkSize.y - 2 * marginY)));
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + (viewport->WorkSize.x - size.x) * 0.5f,
                                     viewport->WorkPos.y + (viewport->WorkSize.y - size.y) * 0.5f), ImGuiCond_Always);
    } else {
        ImGui::SetNextWindowSize(ImVec2(width, 0), ImGuiCond_Appearing);
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(480 * scale, width), 0),
            ImVec2(width, viewport->WorkSize.y - 32 * scale));
    }
    bool openValue = s.open;
    const bool running = busy() || (s.layoutTest && s.layoutRunning);
    const auto flags = ImGuiWindowFlags_NoSavedSettings | (s.refreshing
        ? ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
        : ImGuiWindowFlags_AlwaysAutoResize);
    if (!ImGui::BeginPopupModal(title, running ? nullptr : &openValue, flags)) { s.open = false; return; }
    s.open = openValue; bool changed = false;
    if (s.refreshing) {
        const auto& style = ImGui::GetStyle();
        const bool compact = ImGui::GetContentRegionAvail().y < ImGui::GetTextLineHeight() +
                             2 * ImGui::GetFrameHeight() + 3 * style.ItemSpacing.y;
        if (compact) {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x, std::min(style.ItemSpacing.y, 4 * scale)));
        }
        ordered_json sample = ordered_json::object();
        const Record layoutRecord = [&](const char* id) {
            record(id);
            if (s.layoutTest) {
                const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                sample[id] = {a.x, a.y, b.x, b.y};
            }
        };
        const auto windowPos = ImGui::GetWindowPos(), windowSize = ImGui::GetWindowSize();
        const float footerY = ImGui::GetCursorPosY() + ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeight();
        // On very short windows, preserve the current path, progress and cancel button.
        const float fullHeaderHeight = 2 * ImGui::GetTextLineHeight() + 2 * ImGui::GetFrameHeight() +
                                       4 * ImGui::GetStyle().ItemSpacing.y;
        if (ImGui::GetContentRegionAvail().y >= fullHeaderHeight)
            pathLine("atlas-refresh-project", "项目：" + s.refreshProject, layoutRecord);
        std::string stage; int done, total;
        { std::lock_guard<std::mutex> lock(s.mutex); stage = s.stage; done = s.done; total = s.total; }
        pathLine("atlas-refresh-path", stage, layoutRecord);
        const auto label = total ? std::to_string(done) + " / " + std::to_string(total)
                                 : running ? std::string("扫描中") : std::string("0 / 0");
        ImGui::ProgressBar(total ? std::clamp(float(done) / total, 0.0f, 1.0f) : (!running && s.result.value("ok", false) ? 1.0f : 0.0f),
                          ImVec2(-1, ImGui::GetFrameHeight()), "");
        layoutRecord("atlas-progress");
        // ImGui's default overlay follows the filled edge. Center the counter instead.
        const auto barMin = ImGui::GetItemRectMin(), barMax = ImGui::GetItemRectMax();
        const auto textSize = ImGui::CalcTextSize(label.c_str());
        ImGui::GetWindowDrawList()->PushClipRect(barMin, barMax, true);
        ImGui::GetWindowDrawList()->AddText(ImVec2((barMin.x + barMax.x - textSize.x) * 0.5f,
                                                  (barMin.y + barMax.y - textSize.y) * 0.5f),
                                          ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
        ImGui::GetWindowDrawList()->PopClipRect();
        const float detailsHeight = footerY - ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y;
        if (detailsHeight > 0) {
            ImGui::BeginChild("atlas-refresh-details", ImVec2(0, detailsHeight), ImGuiChildFlags_Borders);
            if (!running && s.result.is_object()) {
                ImGui::TextWrapped("完成 %d，失败 %d，未处理 %d", s.result.value("completed", 0), s.result.value("failed", 0), s.result.value("remaining", 0));
                if (s.result.value("cancelled", false)) ImGui::TextUnformatted("任务已取消");
                if (!s.error.empty()) ImGui::TextWrapped("%s", s.error.c_str());
                for (const auto& error : s.result.value("errors", ordered_json::array())) ImGui::TextWrapped("%s", error.get<std::string>().c_str());
            }
            ImGui::TextWrapped("读取 UIAtlas、UIAtlas2 中现有的元数据，更新图集 JSON 和资源预览。图集重新打包后，请先确保 .plist.meta 已更新。");
            ImGui::EndChild(); layoutRecord("atlas-refresh-details");
        }
        ImGui::SetCursorPosY(footerY);
        if (ImGui::Button(running ? "取消任务" : "关闭", ImVec2(std::min(120 * scale, ImGui::GetContentRegionAvail().x), ImGui::GetFrameHeight()))) {
            if (running) { if (s.cancel) s.cancel->store(true); } else { s.open = false; ImGui::CloseCurrentPopup(); }
        }
        layoutRecord("atlas-close");
        if (s.layoutTest) {
            sample["window"] = {windowPos.x, windowPos.y, windowPos.x + windowSize.x, windowPos.y + windowSize.y};
            sample["stage"] = stage; sample["running"] = running; s.layoutSamples.push_back(std::move(sample));
        }
        if (compact) ImGui::PopStyleVar(2);
        ImGui::EndPopup(); return;
    }
    ImGui::BeginDisabled(busy());
    if (s.request.pack) {
        if (ImGui::Button("选择图集源目录")) {
            const auto paths = picker(owner, s.sourceDir, true);
            if (!paths.empty()) { s.request.inputs = {paths[0]}; s.request.output = paths[0]; s.sourceDir = paths[0]; s.packDir = paths[0]; refresh(); changed = true; }
        } record("atlas-source-folder");
        ImGui::SameLine(); ImGui::TextWrapped("%s", s.request.inputs.empty() ? "尚未选择" : s.request.inputs.front().c_str());
        ImGui::TextDisabled("输出位置、图集名称和参数由右键 AtlasPacker 按源目录决定");
    } else {
        if (ImGui::Button("添加PNG图片")) { auto paths = picker(owner, s.sourceDir, false); if (!paths.empty()) { add(paths); changed = true; } } record("atlas-add-files");
        ImGui::SameLine(); if (ImGui::Button("清空")) { s.request.inputs.clear(); refresh(); changed = true; } record("atlas-clear");
        ImGui::BeginChild("atlas-inputs", ImVec2(0, std::min(130 * scale, viewport->WorkSize.y * 0.15f)), ImGuiChildFlags_Borders);
        for (size_t i = 0; i < s.request.inputs.size(); ++i) {
            ImGui::PushID(int(i));
            if (ImGui::SmallButton("移除")) { s.request.inputs.erase(s.request.inputs.begin() + i); refresh(); changed = true; ImGui::PopID(); break; }
            ImGui::SameLine(); ImGui::TextWrapped("%s", s.request.inputs[i].c_str()); ImGui::PopID();
        }
        if (s.request.inputs.empty()) ImGui::TextDisabled("请选择PNG图片");
        ImGui::EndChild(); record("atlas-input-list");
        ImGui::Spacing();
        if (ImGui::Button("选择保存目录")) {
            const auto paths = picker(owner, s.request.output, true);
            if (!paths.empty()) { s.request.output = paths[0]; s.ktxDir = paths[0]; refresh(); changed = true; }
        } record("atlas-output-folder");
        ImGui::SameLine(); ImGui::TextWrapped("%s", s.request.output.empty() ? "尚未选择" : s.request.output.c_str());
    }
    if (s.preview.value("ok", false)) {
        ImGui::TextWrapped("原PNG保存到：%s", s.preview.value("source_directory", std::string()).c_str());
        if (ImGui::TreeNode("查看成品及切图保存路径")) {
            ImGui::BeginChild("atlas-targets", ImVec2(0, 100 * scale), ImGuiChildFlags_Borders);
            for (const auto& target : s.preview["targets"]) ImGui::TextWrapped("%s", target.get<std::string>().c_str());
            ImGui::EndChild(); ImGui::TreePop();
        }
    }
    ImGui::EndDisabled();
    if (changed) save();
    const int count = s.inputFiles.value("ok", false) ? s.inputFiles.value("count", 0) : 0;
    ImGui::Separator();
    if (busy()) {
        std::string stage; int done, total; { std::lock_guard<std::mutex> lock(s.mutex); stage = s.stage; done = s.done; total = s.total; }
        ImGui::TextWrapped("%s", stage.c_str());
        const auto label = std::to_string(done) + " / " + std::to_string(total);
        ImGui::ProgressBar(total ? float(done) / total : 0, ImVec2(-1, 0), label.c_str()); record("atlas-progress");
    } else {
        if (!s.error.empty()) ImGui::TextWrapped("%s", s.error.c_str());
        else if (!s.preview.value("ok", false)) {
            const auto previewError = s.preview.value("error", std::string());
            if (previewError != "请输入有效的图集名称，不要包含路径或文件扩展名" &&
                previewError != "没有找到待处理的PNG图片") ImGui::TextWrapped("%s", previewError.c_str());
        }
        if (s.result.is_object() && s.result.contains("completed")) ImGui::Text("上次结果：完成 %d，失败 %d，未处理 %d", s.result.value("completed", 0), s.result.value("failed", 0), s.result.value("remaining", 0));
    }
    const ui::DialogButton buttons[] = {
        {s.request.pack ? "打包图集" : "确认生成", "atlas-start", ui::kPrimaryButton, !busy() && count > 0 && s.preview.value("ok", false)},
        {busy() ? "取消任务" : "关闭", "atlas-close", nullptr, true}
    };
    const auto clicked = ui::dialogButtons([&](const char* key) {
        record(key); // Record the button before the tooltip changes the current item.
        if (std::string(key) != "atlas-start" || !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) return;
        if (ImGui::BeginTooltip()) {
            const float tipWidth = std::min(480 * scale,
                std::max(1.0f, viewport->WorkSize.x - 2 * ImGui::GetStyle().WindowPadding.x - 16 * scale));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + tipWidth);
            std::string tip = s.request.pack ?
                "按右键菜单完整流程生成 PNG、plist、JSON、KTX 和 META；请选择右键图集源目录。" :
                "保存范围：游戏Resource及其子目录。输出沿用原图片名称；包含子目录时保留目录层级。ASTC 6×6，沿用原转换质量。";
            if (s.config.value("ok", false))
                for (const auto& root : s.config["allowed_roots"]) tip += "\n" + root.get<std::string>();
            tip += "\n待处理图片：" + std::to_string(count) + " 张";
            ImGui::TextUnformatted(tip.c_str()); record("atlas-start-tooltip");
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }, buttons);
    if (clicked == 0) start(false);
    if (clicked == 1) { if (busy()) s.cancel->store(true); else { s.open = false; ImGui::CloseCurrentPopup(); } }
    if (!busy() && s.result.is_object() && !s.result.value("outputs", ordered_json::array()).empty()) {
        if (ImGui::Button("打开输出目录")) ShellExecuteW(owner, L"open", u8path(s.result.value("output_directory", s.request.output)).c_str(), nullptr, nullptr, SW_SHOWNORMAL); record("atlas-open-output");
    }
    if (s.overwriteRequested) { s.overwriteRequested = false; ImGui::OpenPopup("确认覆盖输出"); }
    if (ImGui::BeginPopupModal("确认覆盖输出", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted("以下文件已存在，是否全部覆盖？");
        ImGui::BeginChild("atlas-overwrite-list", ImVec2(600 * scale, 120 * scale), ImGuiChildFlags_Borders);
        for (const auto& path : s.preview.value("existing", ordered_json::array())) ImGui::TextWrapped("%s", path.get<std::string>().c_str()); ImGui::EndChild();
        const ui::DialogButton confirm[] = {{"覆盖并生成", "atlas-overwrite", ui::kDangerButton}, {"取消", "atlas-overwrite-cancel"}};
        const int choice = ui::dialogButtons(record, confirm);
        if (choice == 0) { start(true); ImGui::CloseCurrentPopup(); }
        if (choice == 1) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::EndPopup();
}
void shutdown() { auto& s = state(); if (s.cancel) s.cancel->store(true); if (s.pending.valid()) { s.pending.wait(); poll(); } }
ordered_json preferences() { auto& s = state(); return {{"source_directory", s.sourceDir}, {"pack_directory", s.packDir}, {"ktx_directory", s.ktxDir}}; }
void loadPreferences(const ordered_json& data) {
    if (!data.is_object()) return;
    auto& s = state(); for (auto pair : {std::make_pair("source_directory", &s.sourceDir), std::make_pair("pack_directory", &s.packDir), std::make_pair("ktx_directory", &s.ktxDir)})
        if (data.contains(pair.first) && data[pair.first].is_string()) *pair.second = data[pair.first].get<std::string>();
}
bool testAction(const ordered_json& action, std::string& error, const std::string& projectRoot) {
    auto& s = state(); const auto op = action.value("op", "");
    if (op == "atlas-layout-state") {
        // --edit-script only: deterministic presentation states, never start a writer.
        if (busy()) { error = "atlas task is busy"; return true; }
        if (!s.layoutTest) { s.openRequested = true; s.layoutSamples = ordered_json::array(); }
        s.layoutTest = s.refreshing = s.notified = true; s.layoutRunning = action.value("running", true);
        s.refreshProject = projectRoot; s.stage = action.value("stage", "扫描 Atlas");
        s.done = action.value("done", 0); s.total = action.value("total", 0);
        s.result = action.value("result", ordered_json::object()); s.error = s.result.value("error", std::string());
    }
    else if (op == "atlas-refresh") startRefresh(projectRoot);
    else if (op == "atlas-choice") s.choices.push_back(action.value("paths", std::vector<std::string>()));
    else if (op == "atlas-setup") {
        if (busy()) { error = "atlas task is busy"; return true; }
        s.refreshing = false;
        s.request = {}; s.request.pack = action.value("pack", true); s.request.inputs = action.value("inputs", std::vector<std::string>());
        s.request.output = action.value("output", ""); s.request.recursive = action.value("recursive", false);
        s.request.rightClick = action.value("rightClick", false);
        std::snprintf(s.name.data(), s.name.size(), "%s", action.value("name", "").c_str());
        s.config = configuration(s.request.pack); s.result = {}; refresh();
    } else if (op == "atlas-start") start(action.value("overwrite", false));
    else if (op == "atlas-cancel") { if (s.cancel) s.cancel->store(true); }
    else if (op == "atlas-wait") {
        if (s.pending.valid() && s.pending.wait_for(std::chrono::seconds(60)) != std::future_status::ready) error = "atlas task wait timed out";
        else poll();
    } else return false;
    return true;
}
ordered_json testState() {
    auto& s = state(); std::lock_guard<std::mutex> lock(s.mutex);
    return {{"busy", busy()}, {"open", s.open}, {"pack", s.request.pack}, {"starts", s.starts}, {"inputs", s.request.inputs},
        {"output", s.request.output}, {"name", s.name.data()}, {"recursive", s.request.recursive}, {"ktx", true},
        {"refreshing", s.refreshing}, {"project", s.refreshProject},
        {"layoutSamples", s.layoutSamples},
        {"preview", s.preview}, {"inventory", s.inputFiles}, {"result", s.result}, {"stage", s.stage}, {"done", s.done}, {"total", s.total}};
}
}
