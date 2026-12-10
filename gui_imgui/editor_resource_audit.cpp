#include "editor_resource_audit.h"
#include "build/dx_audit_data.h"
#include "editor_context.h"
#include "editor_platform.h"
#include "editor_test_driver.h"
#include "editor_workspace.h"
#include "sha256.h"
#include "ui_widgets.h"

namespace editor {
namespace {

constexpr char panelTitle[] = "DX UI 资源审计";

struct LocalHandle {
    HANDLE value = nullptr;
    ~LocalHandle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

std::wstring executablePath(const wchar_t* name) {
    std::vector<wchar_t> buffer(32768);
    const auto length = SearchPathW(nullptr, name, nullptr, DWORD(buffer.size()), buffer.data(), nullptr);
    return length && length < buffer.size() ? std::wstring(buffer.data(), length) : std::wstring{};
}

bool regularFile(const fs::path& path) {
    std::error_code error;
    return !path.empty() && fs::is_regular_file(path, error);
}

void startAudit(ResourceAuditState& state) {
    try {
        const auto launcher = executablePath(L"py.exe");
        const auto python = launcher.empty() ? executablePath(L"python.exe") : launcher;
        if (python.empty()) throw std::runtime_error("未找到 Python 3");
        if (!regularFile(state.scanner / "audit.py") || !regularFile(state.scanner / "report.template.html"))
            throw std::runtime_error("当前 DX 工程缺少 UIResourceAudit");

        const auto output = state.report.parent_path();
        fs::create_directories(output);
        const auto runName = "audit-" + std::to_string(GetCurrentProcessId());
        const auto runner = output / (runName + ".py");
        state.log = output / (runName + ".log");
        std::string error;
        if (!writeFileAtomic(runner, kDxAuditSource, error)) throw std::runtime_error(error);

        SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        LocalHandle log{CreateFileW(state.log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &attributes,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)};
        LocalHandle input{CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (log.value == INVALID_HANDLE_VALUE || input.value == INVALID_HANDLE_VALUE)
            throw std::runtime_error("无法打开审计进程日志");

        state.job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!state.job || !SetInformationJobObject(state.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            throw std::runtime_error("无法创建审计进程任务");

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = input.value;
        startup.hStdOutput = startup.hStdError = log.value;
        PROCESS_INFORMATION child{};
        auto command = quoteWindowsArg(python) + (launcher.empty() ? L"" : L" -3") + L" -B -X utf8 " +
            quoteWindowsArg(runner.wstring()) + L" " + quoteWindowsArg(state.scanner.wstring()) + L" " +
            quoteWindowsArg(state.report.wstring());
        if (!CreateProcessW(python.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                            nullptr, state.scanner.c_str(), &startup, &child))
            throw std::runtime_error("无法启动 Python 审计进程（Win32 " + std::to_string(GetLastError()) + "）");
        state.process = child.hProcess;
        LocalHandle thread{child.hThread};
        if (!AssignProcessToJobObject(state.job, state.process)) {
            TerminateProcess(state.process, 1);
            throw std::runtime_error("无法管理审计进程");
        }
        if (ResumeThread(thread.value) == DWORD(-1)) throw std::runtime_error("无法运行审计进程");
        state.status = "正在扫描当前 DX 工程的 UI 资源…";
    } catch (const std::exception& error) {
        state.closeProcess();
        state.status = error.what();
    }
}

void pollAudit(ResourceAuditState& state) {
    if (!state.process || WaitForSingleObject(state.process, 0) == WAIT_TIMEOUT) return;
    DWORD exitCode = 1;
    GetExitCodeProcess(state.process, &exitCode);
    state.closeProcess();
    if (exitCode == 0 && regularFile(state.report)) {
        state.status = "报告已生成";
    } else {
        state.status = "审计失败（退出码 " + std::to_string(exitCode) + "）";
        std::string log, error;
        if (readFileBin(state.log, log, error) && !log.empty()) {
            constexpr size_t displayLimit = 4096;
            if (log.size() > displayLimit) {
                const auto nextLine = log.find('\n', log.size() - displayLimit);
                log.erase(0, nextLine == std::string::npos ? log.size() : nextLine + 1);
            }
            if (!log.empty()) state.status += "\n" + log;
        }
    }
}

} // namespace

ResourceAuditState::~ResourceAuditState() { closeProcess(); }

void ResourceAuditState::closeProcess() {
    if (job) { CloseHandle(job); job = nullptr; }
    if (process) { CloseHandle(process); process = nullptr; }
}

void requestDxResourceAudit(Application& app, const WorkspaceState& st) {
    auto& state = app.resourceAudit;
    if (!state.process) {
        const auto context = documentContextPath(st);
        const auto paths = pr::detectProjectPaths(context.empty() ? st.prefabRoot : context);
        const auto cache = userDataDir();
        state.scanner = paths.isHd ? u8path(paths.projectRoot) / "Tools/UIResourceAudit" : fs::path{};
        state.report.clear();
        state.status.clear();
        state.log.clear();
        if (state.scanner.empty()) state.status = "未找到当前 DX 工程";
        else if (cache.empty()) state.status = "未找到工具的本地数据目录";
        else {
            const auto project = pr::sha256Hex(workspacePathKey(paths.projectRoot)).substr(0, 24);
            state.report = u8path(cache) / "resource-audit" / project / u8path("UI资源占用分析.html");
            if (!regularFile(state.scanner / "audit.py")) state.status = "当前 DX 工程缺少 UIResourceAudit";
        }
    }
    state.requested = true;
}

void drawDxResourceAudit(Application& app, WorkspaceState& st) {
    auto& state = app.resourceAudit;
    pollAudit(state);
    if (state.requested) {
        ImGui::OpenPopup(panelTitle);
        state.requested = false;
    }
    ImGui::SetNextWindowSize(ImVec2(530 * app.theme.scale, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(panelTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    const bool titleClose = ui::modalCloseButton();
    recordUiControl(st, "dx-audit-title-close");
    if (titleClose) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    if (!state.scanner.empty()) ImGui::TextWrapped("%s", state.scanner.parent_path().parent_path().u8string().c_str());
    if (!state.status.empty()) ImGui::TextWrapped("%s", state.status.c_str());
    const auto record = [&](const char* key) { recordUiControl(st, key); };
    const ui::DialogOptions options{-1, ui::DialogEnterPolicy::Disabled, -1};
    bool close = false;
    if (state.process) {
        ImGui::ProgressBar(-float(ImGui::GetTime() + 0.01), ImVec2(-1, 0), "");
        const ui::DialogButton buttons[] = {{"停止扫描", "dx-audit-cancel"}, {"关闭", "dx-audit-close"}};
        const int clicked = ui::dialogButtons(record, buttons, options);
        if (clicked == 0) {
            state.closeProcess();
            state.status = "已停止扫描";
        }
        close = clicked == 1;
    } else {
        const ui::DialogButton buttons[] = {
            {"生成审计报告", "dx-audit-start", nullptr, !state.report.empty() && regularFile(state.scanner / "audit.py")},
            {"打开审计报告", "dx-audit-open", nullptr, regularFile(state.report)},
            {"关闭", "dx-audit-close"},
        };
        const int clicked = ui::dialogButtons(record, buttons, options);
        if (clicked == 0) startAudit(state);
        if (clicked == 1) {
            const auto result = ShellExecuteW(app.platform.window, L"open", state.report.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            if (reinterpret_cast<INT_PTR>(result) <= 32) state.status = "无法打开报告：" + state.report.u8string();
        }
        close = clicked == 2;
    }
    if (close) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

} // namespace editor
