#pragma once
#include "atlas_tool_install.h"
#include <mutex>
#include <thread>

namespace atlas::rightclick {
// ConPTY supplies the real console input used by msvcrt.getch(). Redirected
// stdin alone cannot release PNGToKTX.exe's final "press any key" pause.
struct ConsoleSession {
    using Create = HRESULT (WINAPI*)(COORD, HANDLE, HANDLE, DWORD, HANDLE*);
    using Close = void (WINAPI*)(HANDLE);
    Handle inputRead, inputWrite, outputRead, outputWrite;
    HANDLE console = nullptr;
    Close close = nullptr;
    std::thread reader;
    std::mutex mutex;
    std::string output;
    ConsoleSession() {
        const auto kernel = GetModuleHandleW(L"kernel32.dll");
        const auto create = reinterpret_cast<Create>(GetProcAddress(kernel, "CreatePseudoConsole"));
        close = reinterpret_cast<Close>(GetProcAddress(kernel, "ClosePseudoConsole"));
        if (!create || !close) throw std::runtime_error("运行右键 PNG转KTX 需要 Windows 10 1809 或更高版本的伪控制台支持");
        if (!CreatePipe(&inputRead.value, &inputWrite.value, nullptr, 0) ||
            !CreatePipe(&outputRead.value, &outputWrite.value, nullptr, 0)) throw std::runtime_error("无法创建右键工具控制台管道");
        if (FAILED(create({120, 30}, inputRead.value, outputWrite.value, 0, &console)))
            throw std::runtime_error("无法创建右键工具伪控制台");
        try {
            reader = std::thread([this] {
                char bytes[4096]; DWORD count = 0;
                while (ReadFile(outputRead.value, bytes, sizeof(bytes), &count, nullptr) && count) {
                    std::lock_guard<std::mutex> lock(mutex); output.append(bytes, count);
                    if (output.size() > 2 * 1024 * 1024) output.erase(0, output.size() - 1024 * 1024);
                }
            });
        } catch (...) { close(console); console = nullptr; throw; }
    }
    void closeLocalEnds() {
        if (inputRead.value) { CloseHandle(inputRead.value); inputRead.value = nullptr; }
        if (outputWrite.value) { CloseHandle(outputWrite.value); outputWrite.value = nullptr; }
    }
    void finish() {
        // The reader stays active while conhost flushes its output during close.
        closeLocalEnds();
        if (console) { close(console); console = nullptr; }
        if (reader.joinable()) reader.join();
    }
    ~ConsoleSession() { finish(); }
};
inline std::string consoleProcess(const fs::path& executable, std::wstring command, const fs::path& cwd,
                                   const std::atomic<bool>& cancel) {
    checkCancel(cancel);
    ConsoleSession console;
    SIZE_T bytes = 0; InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    auto attributes = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) throw std::runtime_error("无法初始化右键工具启动属性");
    struct DeleteAttributes { PPROC_THREAD_ATTRIBUTE_LIST value; ~DeleteAttributes() { DeleteProcThreadAttributeList(value); } } cleanup{attributes};
    if (!UpdateProcThreadAttribute(attributes, 0, 0x00020016 /* PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE */,
        console.console, sizeof(HANDLE), nullptr, nullptr)) throw std::runtime_error("无法设置右键工具伪控制台");
    STARTUPINFOEXW startup{}; startup.StartupInfo.cb = sizeof(startup); startup.lpAttributeList = attributes;
    // Null std handles let conhost initialize console handles instead of
    // inheriting the GUI/test host's redirected pipes.
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    Handle job, child, thread;
    job.value = CreateJobObjectW(nullptr, nullptr); JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        throw std::runtime_error("无法创建右键工具进程任务");
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED, nullptr, cwd.c_str(), &startup.StartupInfo, &info))
        throw std::runtime_error("无法启动右键工具（Win32 " + std::to_string(GetLastError()) + "）");
    child.value = info.hProcess; thread.value = info.hThread;
    console.closeLocalEnds();
    if (!AssignProcessToJobObject(job.value, child.value)) {
        TerminateProcess(child.value, 1); WaitForSingleObject(child.value, 5000);
        throw std::runtime_error("无法管理右键工具进程");
    }
    if (ResumeThread(thread.value) == DWORD(-1)) throw std::runtime_error("无法恢复右键工具进程");
    // Queue a real console key, consumed only by the wrapper's final getch().
    DWORD written = 0;
    if (!WriteFile(console.inputWrite.value, "\r", 1, &written, nullptr)) throw std::runtime_error("无法发送右键工具结束按键");
    for (;;) {
        checkCancel(cancel);
        const auto status = WaitForSingleObject(child.value, 20);
        if (status == WAIT_OBJECT_0) break;
        if (status == WAIT_FAILED) throw std::runtime_error("等待右键工具进程失败");
    }
    DWORD code = 1; GetExitCodeProcess(child.value, &code);
    CloseHandle(job.value); job.value = nullptr;
    console.finish();
    std::string output;
    { std::lock_guard<std::mutex> lock(console.mutex); output = console.output; }
    if (code) throw std::runtime_error("右键工具失败（退出码 " + std::to_string(code) + "）：\n" + output);
    return output;
}
} // namespace atlas::rightclick
