#include "ccreator_export.h"
#include "inspector_schema_data.h"
#include "build/ccreator_worker_data.h"
#include "build/dx_font_catalog_data.h"
#include "sha256.h"
#include <windows.h>
#include <algorithm>
#include <cstdlib>
#include <vector>

namespace ccreator {
namespace {
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
std::wstring quote(const std::wstring& arg) {
    std::wstring out = L"\""; size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(slashes * (c == L'\"' ? 2 : 1), L'\\'); slashes = 0;
        if (c == L'\"') out += L'\\'; out += c;
    }
    out.append(slashes * 2, L'\\'); return out + L"\"";
}
std::wstring nodePath() {
    std::vector<wchar_t> result(32768);
    const auto configured = GetEnvironmentVariableW(L"PREFAB_PREVIEW_NODE", result.data(), DWORD(result.size()));
    if (configured && configured < result.size()) return std::wstring(result.data(), configured);
    const auto length = SearchPathW(nullptr, L"node.exe", nullptr, DWORD(result.size()), result.data(), nullptr);
    return length && length < result.size() ? std::wstring(result.data(), length) : std::wstring();
}
bool capture(const std::wstring& executable, const std::wstring& arguments, int timeoutMs, size_t maxOutput,
             std::string& output, std::string& error) {
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle read, write, process, thread, job;
    if (!CreatePipe(&read.value, &write.value, &attributes, 0)) { error = "无法创建 Node.js 进程管道"; return false; }
    SetHandleInformation(read.value, HANDLE_FLAG_INHERIT, 0);
    job.value = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{}; limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limit, sizeof(limit))) {
        error = "无法创建 Node.js 进程任务"; return false;
    }
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = startup.hStdError = write.value; startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION info{}; std::wstring command = quote(executable) + L" " + arguments;
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup, &info)) {
        error = "无法启动 Node.js 进程（Win32 " + std::to_string(GetLastError()) + "）"; return false;
    }
    process.value = info.hProcess; thread.value = info.hThread;
    if (!AssignProcessToJobObject(job.value, process.value)) { TerminateProcess(process.value, 1); error = "无法管理 Node.js 进程"; return false; }
    CloseHandle(write.value); write.value = nullptr; ResumeThread(thread.value);
    const auto started = GetTickCount64();
    while (true) {
        if (GetTickCount64() - started >= static_cast<ULONGLONG>(std::max(1, timeoutMs))) {
            error = "Node.js 工程工具执行超时"; return false;
        }
        DWORD available = 0;
        if (PeekNamedPipe(read.value, nullptr, 0, nullptr, &available, nullptr) && available) {
            char buffer[4096]; DWORD length = 0;
            if (ReadFile(read.value, buffer, DWORD(std::min<size_t>(sizeof(buffer), available)), &length, nullptr)) output.append(buffer, length);
            if (output.size() > maxOutput) { error = "Node.js 工程工具输出超过限制"; return false; }
            continue;
        }
        if (WaitForSingleObject(process.value, 10) == WAIT_OBJECT_0) {
            // The worker can finish between PeekNamedPipe and the wait; drain its final response.
            if (PeekNamedPipe(read.value, nullptr, 0, nullptr, &available, nullptr) && available) continue;
            break;
        }
    }
    DWORD code = 1; GetExitCodeProcess(process.value, &code);
    if (output.empty()) { error = "Node.js 工程工具未返回结果（退出码 " + std::to_string(code) + "）"; return false; }
    return true; // The structured worker response contains conversion failures too.
}
ordered_json runWorker(const char* source, const char* dataDirectory, ordered_json input, int timeoutMs,
                       size_t maxOutput = 1024 * 1024) {
    fs::path task;
    try {
        const auto node = nodePath();
        if (node.empty()) return {{"ok", false}, {"error", "未找到 Node.js；请安装 Node.js 或设置 PREFAB_PREVIEW_NODE"}};
        const auto dataRoot = userDataDir();
        if (dataRoot.empty()) throw std::runtime_error("无法取得工具缓存目录");
        const auto root = u8path(dataRoot) / dataDirectory;
        fs::create_directories(root);
        if (input.contains("cache_dir")) input["cache_dir"] = root.u8string();
        // Include PID and a random UUID suffix so simultaneous GUI instances cannot share request files.
        task = root / u8path("task-" + std::to_string(GetCurrentProcessId()) + "-" + pr::sha256Hex(genFileId()).substr(0, 16));
        fs::create_directory(task);
        const auto worker = task / "worker.js", request = task / "request.json";
        std::string error, output;
        if (!writeFileBin(worker, source, error) || !writeFileBin(request, input.dump(), error))
            throw std::runtime_error(error);
        if (!capture(node, quote(worker.wstring()) + L" " + quote(request.wstring()), timeoutMs, maxOutput, output, error))
            throw std::runtime_error(error);
        auto result = ordered_json::parse(output);
        if (!result.is_object() || !result.contains("ok") || !result["ok"].is_boolean())
            throw std::runtime_error("Node.js 工程工具返回结果格式无效");
        std::error_code ec; fs::remove_all(task, ec);
        return result;
    } catch (const std::exception& e) {
        if (!task.empty()) { std::error_code ec; fs::remove_all(task, ec); }
        return {{"ok", false}, {"error", e.what()}};
    }
}
}

ordered_json generate(const std::string& prefab, const std::string& sourceHash, int timeoutMs) {
    return runWorker(kCcreatorWorkerSource, "ccreator", {{"prefab", prefab}, {"source_hash", sourceHash}, {"cache_dir", ""},
        {"defaults", ordered_json::parse(kInspectorComponentsJson)}}, timeoutMs);
}

ordered_json updateDxFontCatalog(ordered_json request) {
    const auto name = L"Local\\PrefabPreview-DxFontCatalog-" +
        u8path(pr::sha256Hex(request.value("resource_key", ""))).wstring();
    Handle mutex{CreateMutexW(nullptr, FALSE, name.c_str())};
    if (!mutex.value) return {{"ok", false}, {"error", "无法锁定 DX 字体配置"}};
    const auto result = WaitForSingleObject(mutex.value, 30000);
    if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED)
        return {{"ok", false}, {"error", "有其他工具正在操作当前 DX 字体配置，请重试"}};
    auto response = runWorker(kDxFontCatalogSource, "dx-font-catalog", std::move(request), 120000, 32 * 1024 * 1024);
    ReleaseMutex(mutex.value);
    return response;
}
}
