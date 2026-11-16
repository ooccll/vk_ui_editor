#include "sfx_preview.h"
#include "win_process.h"
#include "sfx_render.h"
#include "sfx_native.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace pr {

const char* sfxPreviewStateName(SfxPreviewState s) {
    switch (s) {
        case SfxPreviewState::idle: return "idle";
        case SfxPreviewState::starting: return "starting";
        case SfxPreviewState::caching: return "caching";
        case SfxPreviewState::preparing: return "preparing";
        case SfxPreviewState::rendering: return "rendering";
        case SfxPreviewState::ready: return "ready";
        case SfxPreviewState::failed: return "failed";
    }
    return "failed";
}

nlohmann::json sfxRequestJson(const SfxFrameRequest& r) {
    return {{"target", r.target}, {"operation", r.operation}, {"workspace", r.workspace}, {"generation", r.generation}, {"node", r.node}, {"clientRoot", r.clientRoot}, {"pssPath", r.pssPath}, {"backend", r.backend},
        {"width", r.width}, {"height", r.height}, {"time", r.time},
        {"anchorX", r.anchorX}, {"anchorY", r.anchorY}, {"scaleX", r.scaleX},
        {"scaleY", r.scaleY}, {"rotation", r.rotation}, {"opacity", r.opacity},
        {"z", r.z}, {"red", r.red}, {"green", r.green}, {"blue", r.blue},
        {"perspective", r.perspective}, {"loop", r.loop}};
}

bool parseSfxRequest(const nlohmann::json& j, SfxFrameRequest& r, std::string& error) {
    try {
        r.target = j.at("target").get<uint64_t>();
        r.operation = j.at("operation").get<std::string>();
        r.workspace = j.at("workspace").get<uint64_t>(); r.generation = j.at("generation").get<uint64_t>();
        r.node = j.at("node").get<int>();
        r.clientRoot = j.at("clientRoot").get<std::string>();
        r.pssPath = j.at("pssPath").get<std::string>();
        r.backend = j.at("backend").get<std::string>();
        r.width = j.at("width").get<int>(); r.height = j.at("height").get<int>();
        r.time = j.at("time").get<double>();
        r.anchorX = j.at("anchorX").get<double>(); r.anchorY = j.at("anchorY").get<double>();
        r.scaleX = j.at("scaleX").get<double>(); r.scaleY = j.at("scaleY").get<double>();
        r.rotation = j.at("rotation").get<double>(); r.opacity = j.at("opacity").get<double>();
        r.z = j.at("z").get<double>();
        r.red = j.at("red").get<int>(); r.green = j.at("green").get<int>(); r.blue = j.at("blue").get<int>();
        r.perspective = j.at("perspective").get<bool>(); r.loop = j.at("loop").get<bool>();
        const double numbers[] = {r.time, r.anchorX, r.anchorY, r.scaleX, r.scaleY, r.rotation, r.opacity, r.z};
        for (double n : numbers) if (!std::isfinite(n)) throw std::runtime_error("non-finite value");
        if (r.width <= 0 || r.height <= 0 || r.width > 8192 || r.height > 8192
            || uint64_t(r.width) * r.height > 16 * 1024 * 1024
            || r.time < 0 || r.time > 3600 || r.clientRoot.empty()
            || ((r.operation == "render" || r.operation == "prepare") && r.pssPath.empty())
            || (r.operation != "render" && r.operation != "warmup" && r.operation != "prepare" && r.operation != "cancel")
            || r.backend != "client")
            throw std::runtime_error("invalid frame request");
        return true;
    } catch (const std::exception& e) {
        error = std::string("特效请求无效: ") + e.what();
        return false;
    }
}

namespace {
std::string sfxPathKey(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    auto normalized = std::filesystem::u8path(path).lexically_normal();
#ifdef _WIN32
    auto wide = normalized.wstring();
    if (!wide.empty()) CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
    return std::filesystem::path(wide).generic_u8string();
#else
    return normalized.generic_u8string();
#endif
}

bool activePhase(SfxPreviewState phase) {
    return phase >= SfxPreviewState::starting && phase <= SfxPreviewState::rendering;
}

const char* phaseLabel(SfxPreviewState phase) {
    switch (phase) {
        case SfxPreviewState::starting: return "引擎初始化";
        case SfxPreviewState::caching: return "DLL 缓存准备";
        case SfxPreviewState::preparing: return "特效素材准备";
        case SfxPreviewState::rendering: return "特效出帧";
        case SfxPreviewState::ready: return "就绪";
        case SfxPreviewState::failed: return "失败";
        default: return "未启动";
    }
}

int phaseTimeout(const SfxPreviewTimeouts& timeouts, SfxPreviewState phase) {
    switch (phase) {
        case SfxPreviewState::starting: return timeouts.startupMs;
        case SfxPreviewState::caching: return timeouts.cacheMs;
        case SfxPreviewState::preparing: return timeouts.prepareMs;
        default: return timeouts.renderMs;
    }
}

int totalTimeout(const SfxPreviewTimeouts& timeouts) {
    return timeouts.startupMs + timeouts.cacheMs + timeouts.prepareMs + timeouts.renderMs;
}

#ifdef _WIN32
constexpr uint32_t kMagic = 0x50584653, kVersion = 2;
constexpr size_t kJsonCapacity = 256 * 1024, kPixelsCapacity = 64 * 1024 * 1024;
struct SharedFrame {
    uint32_t magic, version, jsonBytes, pixelBytes;
    uint64_t serial;
    volatile LONG cancelTicket;
    LONG requestTicket;
    volatile LONG phase;
    volatile LONG phaseSequence;
    alignas(8) volatile LONG64 phaseStarted;
    volatile LONG64 phaseElapsed[4];
    char json[kJsonCapacity];
    uint8_t pixels[kPixelsCapacity];
};

struct PhaseClock {
    SfxPreviewState phase = SfxPreviewState::starting;
    uint64_t started = 0;
    std::array<uint64_t, 4> elapsed{};
};

size_t phaseIndex(SfxPreviewState phase) {
    return static_cast<size_t>(phase) - static_cast<size_t>(SfxPreviewState::starting);
}

void beginPhaseClock(SharedFrame& frame, SfxPreviewState phase) {
    InterlockedExchange(&frame.phaseSequence, 0);
    InterlockedExchange(&frame.phase, static_cast<LONG>(phase));
    InterlockedExchange64(&frame.phaseStarted, GetTickCount64());
    for (auto& value : frame.phaseElapsed) InterlockedExchange64(&value, 0);
}

void reportPhase(SharedFrame& frame, SfxPreviewState phase) {
    if (!activePhase(phase)) return;
    const auto previous = static_cast<SfxPreviewState>(InterlockedCompareExchange(&frame.phase, 0, 0));
    if (previous == phase) return; // Repeated progress never extends the deadline.
    InterlockedIncrement(&frame.phaseSequence);
    const auto now = GetTickCount64();
    const auto started = InterlockedExchange64(&frame.phaseStarted, now);
    InterlockedExchangeAdd64(&frame.phaseElapsed[phaseIndex(previous)], now - started);
    InterlockedExchange(&frame.phase, static_cast<LONG>(phase));
    InterlockedIncrement(&frame.phaseSequence);
}

// A bounded seqlock read: a worker stuck halfway through publishing must not stall the host.
bool readPhaseClock(SharedFrame& frame, PhaseClock& clock) {
    const LONG sequence = InterlockedCompareExchange(&frame.phaseSequence, 0, 0);
    if (sequence & 1) return false;
    PhaseClock snapshot;
    snapshot.phase = static_cast<SfxPreviewState>(InterlockedCompareExchange(&frame.phase, 0, 0));
    snapshot.started = InterlockedCompareExchange64(&frame.phaseStarted, 0, 0);
    for (size_t i = 0; i < snapshot.elapsed.size(); ++i)
        snapshot.elapsed[i] = InterlockedCompareExchange64(&frame.phaseElapsed[i], 0, 0);
    if (!activePhase(snapshot.phase) || sequence != InterlockedCompareExchange(&frame.phaseSequence, 0, 0)) return false;
    clock = snapshot;
    return true;
}

struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    void reset(HANDLE h = nullptr) { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); value = h; }
};

struct Channel {
    Handle mapping, request, response, shutdown;
    SharedFrame* frame = nullptr;
    ~Channel() { if (frame) UnmapViewOfFile(frame); }
    bool open(const std::wstring& name, bool create) {
        const size_t bytes = sizeof(SharedFrame);
        mapping.value = create ? CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
            0, static_cast<DWORD>(bytes), name.c_str()) : OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
        request.value = create ? CreateEventW(nullptr, FALSE, FALSE, (name + L"-request").c_str())
            : OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, (name + L"-request").c_str());
        response.value = create ? CreateEventW(nullptr, FALSE, FALSE, (name + L"-response").c_str())
            : OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, (name + L"-response").c_str());
        shutdown.value = create ? CreateEventW(nullptr, TRUE, FALSE, (name + L"-shutdown").c_str())
            : OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, (name + L"-shutdown").c_str());
        if (!mapping.value || !request.value || !response.value || !shutdown.value) return false;
        frame = static_cast<SharedFrame*>(MapViewOfFile(mapping.value, FILE_MAP_ALL_ACCESS, 0, 0, bytes));
        return frame != nullptr;
    }
};

std::string windowsError(DWORD code) {
    return "Windows 错误 " + std::to_string(code);
}

// Keep failure evidence outside the disposable worker directory, including after retry/exit.
void saveTimeoutDiagnostic(SfxFrameResult& result, const std::wstring& workerDirectory,
                           DWORD workerPid) {
    try {
        wchar_t local[32768];
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 32768);
        if (!length || length >= 32768) throw std::runtime_error("无法取得 LOCALAPPDATA");
        const auto directory = std::filesystem::path(local) / "vk_ui_editor/logs/sfx";
        std::filesystem::create_directories(directory);
        const auto path = directory / (std::filesystem::path(workerDirectory).filename().wstring() +
            L"-" + std::to_wstring(result.serial) + L".json");
        SYSTEMTIME utc{}; GetSystemTime(&utc);
        char stamp[32]; std::snprintf(stamp, sizeof(stamp), "%04u-%02u-%02uT%02u:%02u:%02uZ",
            utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, utc.wSecond);
        auto diagnostic = result.timings;
        diagnostic["timestampUtc"] = stamp;
        diagnostic["request"] = sfxRequestJson(result.request);
        diagnostic["error"] = result.error;
        diagnostic["workerPid"] = workerPid;
        diagnostic["workerDirectory"] = std::filesystem::path(workerDirectory).u8string();
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << diagnostic.dump(2) << '\n'; file.close();
        if (!file) throw std::runtime_error("写入诊断文件失败");
        result.timings["diagnosticLog"] = path.u8string();
        result.error += "；诊断日志：" + path.u8string();
    } catch (const std::exception& e) {
        result.timings["diagnosticError"] = e.what();
        result.error += "；诊断日志保存失败：" + std::string(e.what());
    }
}

bool sourcesChanged(const nlohmann::json& files) {
    for (const auto& file : files) {
        const auto path = std::filesystem::u8path(file.at("path").get<std::string>());
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) ||
            (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            ((uint64_t(a.nFileSizeHigh)<<32)|a.nFileSizeLow) != file.at("size").get<uint64_t>() ||
            ((uint64_t(a.ftLastWriteTime.dwHighDateTime)<<32)|a.ftLastWriteTime.dwLowDateTime) != file.at("time").get<uint64_t>()) return true;
    }
    return false;
}

std::wstring quote(const std::wstring& value) {
    std::wstring out = L"\"";
    size_t slash = 0;
    for (wchar_t c : value) {
        if (c == L'\\') { ++slash; continue; }
        out.append(slash * (c == L'\"' ? 2 : 1), L'\\');
        slash = 0;
        if (c == L'\"') out += L'\\';
        out += c;
    }
    out.append(slash * 2, L'\\');
    return out + L'\"';
}

#endif
}

struct SfxPreview::Impl {
    mutable std::mutex mutex;
    std::condition_variable wake;
    std::thread thread;
    bool quitting = false, restarting = false, pending = false, completed = false;
    bool warmupPending = false;
    std::vector<SfxFrameRequest> preloadQueue;
    std::atomic<bool> preloading{false}, preloadPreempted{false};
    std::chrono::steady_clock::time_point lastForeground = std::chrono::steady_clock::now();
    SfxFrameRequest warmupRequest;
    std::atomic<bool> engineReady{false};
    uint64_t serial = 0;
    SfxFrameRequest next;
    SfxFrameResult result;
    std::atomic<SfxPreviewState> state{SfxPreviewState::idle};
    std::atomic<uint64_t> launches{0};
    SfxPreviewTimeouts timeouts;
    std::atomic<uint64_t> phaseElapsedMs{0};
#ifdef _WIN32
    std::mutex channelMutex;
    HANDLE stopEvent = nullptr;
    volatile LONG* cancelTicket = nullptr;
#endif

    void run() {
#ifdef _WIN32
        static std::atomic<uint64_t> counter{0};
        const std::wstring name = L"Local\\PrefabSfx-" + std::to_wstring(GetCurrentProcessId()) + L"-"
            + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++counter);
        Channel channel;
        Handle process, job;
        std::wstring workerDirectory;
        bool workerDirectoryCreated = false;
        std::string startupError;
        nlohmann::json failureTimings = nlohmann::json::object();
        nlohmann::json watchedSources = nlohmann::json::array();
        bool changed = false, workerStopped = false;
        if (!channel.open(name, true)) startupError = "创建特效通信通道失败: " + windowsError(GetLastError());
        {
            std::lock_guard<std::mutex> lock(channelMutex);
            stopEvent = channel.shutdown.value;
            cancelTicket = channel.frame ? &channel.frame->cancelTicket : nullptr;
        }
        if (startupError.empty()) {
            wchar_t temp[32768];
            const DWORD tempLength = GetTempPathW(32768, temp);
            if (tempLength == 0 || tempLength >= 32768) {
                startupError = "读取特效临时目录失败: " + windowsError(GetLastError());
            } else {
                workerDirectory = std::wstring(temp, tempLength) + name.substr(6);
                workerDirectoryCreated = CreateDirectoryW(workerDirectory.c_str(), nullptr) != FALSE;
                if (!workerDirectoryCreated)
                    startupError = "创建特效临时目录失败: " + windowsError(GetLastError());
            }
        }
        if (startupError.empty()) {
            wchar_t path[32768];
            const DWORD len = GetModuleFileNameW(nullptr, path, 32768);
            std::wstring command = quote(std::wstring(path, len)) + L" --sfx-worker " + quote(name);
            STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi{};
            job.value = CreateJobObjectW(nullptr, nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
            limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limit, sizeof(limit))) {
                startupError = "创建特效进程隔离失败: " + windowsError(GetLastError());
            } else if (!CreateProcessW(path, command.data(), nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, workerDirectory.c_str(), &si, &pi)) {
                startupError = "启动特效工作进程失败: " + windowsError(GetLastError());
            } else {
                process.value = pi.hProcess;
                if (!AssignProcessToJobObject(job.value, pi.hProcess)) {
                    startupError = "绑定特效进程隔离失败: " + windowsError(GetLastError());
                    TerminateProcess(pi.hProcess, 1);
                } else {
                    ++launches;
                    ResumeThread(pi.hThread);
                }
                CloseHandle(pi.hThread);
            }
        }
#else
        std::string startupError = "特效工作进程仅支持 Windows";
#endif
        while (true) {
            SfxFrameRequest request;
            uint64_t current;
            bool idleCheck = false, background = false, backgroundInterrupted = false;
#ifdef _WIN32
            LONG requestTicket = 0;
#endif
            {
                std::unique_lock<std::mutex> lock(mutex);
                const auto preloadReady = [&] {
                    return engineReady && !preloadQueue.empty() &&
                        std::chrono::steady_clock::now() - lastForeground >= std::chrono::milliseconds(750);
                };
                auto waitMs = std::chrono::milliseconds(2000);
                if (engineReady && !preloadQueue.empty()) waitMs = std::max(std::chrono::milliseconds(0),
                    std::chrono::duration_cast<std::chrono::milliseconds>(lastForeground + std::chrono::milliseconds(750) -
                                                                        std::chrono::steady_clock::now()));
                // A new candidate list must wake us even before its quiet-period deadline,
                // so the next iteration can recompute that deadline instead of sleeping 2 s.
                if (!quitting && !restarting && !pending && !warmupPending && !preloadReady())
                    wake.wait_for(lock, waitMs);
                if (quitting || restarting) break;
                idleCheck = !pending && !warmupPending && !preloadReady();
                if (warmupPending) {
                    // Engine initialization is session-owned, not part of the replaceable node queue.
                    // A quick selection change/stop must not erase startup warmup before dispatch.
                    request = warmupRequest; current = serial; warmupPending = false;
                    if (next.operation == "warmup") pending = false;
                } else if (!pending && preloadReady()) {
                    request = preloadQueue.front(); preloadQueue.erase(preloadQueue.begin());
                    current = serial; background = true;
                    preloading = true; preloadPreempted = false;
                } else {
                    request = next; current = serial; pending = false;
                }
#ifdef _WIN32
                if (channel.frame) requestTicket = InterlockedCompareExchange(&channel.frame->cancelTicket, 0, 0);
#endif
            }
#ifdef _WIN32
            bool newChange = false;
            if (!changed && !watchedSources.empty() && sourcesChanged(watchedSources)) {
                changed = newChange = true;
                startupError = "客户端引擎已更新，更新完成后点击播放重载";
                TerminateJobObject(job.value, 1);
                WaitForSingleObject(process.value, 1000);
                workerStopped = true; engineReady = false;
            }
            if (idleCheck && !newChange) continue;
#else
            if (idleCheck) continue;
#endif
            const auto started = std::chrono::steady_clock::now();
            SfxFrameResult output; output.serial = current; output.request = request; output.error = startupError;
#ifdef _WIN32
            if (!startupError.empty()) output.timings = failureTimings;
#endif
            if (output.error.empty()) {
#ifdef _WIN32
                const std::string json = sfxRequestJson(request).dump();
                SharedFrame& frame = *channel.frame;
                frame.magic = kMagic; frame.version = kVersion; frame.serial = current;
                frame.requestTicket = requestTicket;
                const auto initialPhase = !engineReady ? SfxPreviewState::starting :
                    request.operation == "prepare" ? SfxPreviewState::preparing : SfxPreviewState::rendering;
                beginPhaseClock(frame, initialPhase);
                frame.jsonBytes = static_cast<uint32_t>(json.size()); frame.pixelBytes = 0;
                if (json.size() > kJsonCapacity) {
                    output.error = "特效请求超过通信容量";
                } else {
                    std::memcpy(frame.json, json.data(), json.size());
                    if (!background) { phaseElapsedMs = 0; state = initialPhase; }
                    PhaseClock clock;
                    readPhaseClock(frame, clock); // Snapshot before the worker can start publishing.
                    SetEvent(channel.request.value);
                    HANDLE events[] = {channel.shutdown.value, process.value, channel.response.value};
                    // Budgets belong to actual worker phases, even for a cold render request.
                    // Accumulate time per phase: repeated progress or phase re-entry cannot renew it.
                    auto phase = initialPhase;
                    std::array<uint64_t, 4> elapsed{};
                    const auto overallStart = GetTickCount64();
                    uint64_t preemptAt = 0;
                    DWORD wait;
                    for (;;) {
                        wait = WaitForMultipleObjects(3, events, FALSE, 50);
                        if (wait != WAIT_TIMEOUT) break;
                        if (background) {
                            const auto now = GetTickCount64();
                            if (preloadPreempted && !preemptAt) preemptAt = now;
                            // A synchronous engine resource call may ignore cancellation. Bound optional
                            // work and recycle its worker instead of delaying the user's new selection.
                            if ((preemptAt && now - preemptAt >= 150) || now - overallStart >= 2000) {
                                backgroundInterrupted = true; break;
                            }
                        }
                        readPhaseClock(frame, clock);
                        const auto now = GetTickCount64();
                        phase = clock.phase;
                        elapsed = clock.elapsed;
                        elapsed[phaseIndex(phase)] += now - clock.started;
                        if (!background) { phaseElapsedMs = elapsed[phaseIndex(phase)]; state = phase; }
                        bool timedOut = false;
                        for (auto p : {SfxPreviewState::starting, SfxPreviewState::caching,
                                       SfxPreviewState::preparing, SfxPreviewState::rendering}) {
                            if (elapsed[phaseIndex(p)] >= unsigned(phaseTimeout(timeouts, p))) {
                                phase = p; timedOut = true; break;
                            }
                        }
                        if (timedOut || now - overallStart >= unsigned(totalTimeout(timeouts))) break;
                    }
                    if (wait == WAIT_OBJECT_0) break;
                    if (wait == WAIT_OBJECT_0 + 1) {
                        DWORD exit = 0; GetExitCodeProcess(process.value, &exit);
                        output.error = "特效工作进程异常退出: " + std::to_string(exit);
                    } else if (backgroundInterrupted) {
                        output.error = "后台素材准备已让位于前台请求";
                    } else if (wait == WAIT_TIMEOUT) {
                        output.error = std::string(phaseLabel(phase)) + "超时（已等待 " +
                            std::to_string((elapsed[phaseIndex(phase)] + 999) / 1000) + " 秒，上限 " +
                            std::to_string((phaseTimeout(timeouts, phase) + 999) / 1000) + " 秒），已停止工作进程";
                        output.timings = {{"timeoutPhase", sfxPreviewStateName(phase)},
                            {"phaseElapsedMs", elapsed[phaseIndex(phase)]},
                            {"phaseTimeoutMs", phaseTimeout(timeouts, phase)},
                            {"requestElapsedMs", GetTickCount64() - overallStart}};
                        for (auto p : {SfxPreviewState::starting, SfxPreviewState::caching,
                                       SfxPreviewState::preparing, SfxPreviewState::rendering}) {
                            output.timings["phaseElapsed"][sfxPreviewStateName(p)] = elapsed[phaseIndex(p)];
                            output.timings["phaseBudgets"][sfxPreviewStateName(p)] = phaseTimeout(timeouts, p);
                        }
                    } else if (wait != WAIT_OBJECT_0 + 2) {
                        output.error = "等待特效结果失败: " + windowsError(GetLastError());
                    } else {
                        try {
                            if (frame.magic != kMagic || frame.version != kVersion || frame.serial != current
                                || frame.jsonBytes > kJsonCapacity || frame.pixelBytes > kPixelsCapacity)
                                throw std::runtime_error("invalid response header");
                            const auto answer = nlohmann::json::parse(frame.json, frame.json + frame.jsonBytes);
                            output.error = answer.value("error", std::string());
                            output.timings = answer.value("timings", nlohmann::json::object());
                            if (output.timings.contains("sourceFiles")) watchedSources = output.timings["sourceFiles"];
                            output.duration = answer.value("duration", 1.0);
                            output.referenceBounds = answer.at("referenceBounds").get<std::vector<double>>();
                            if (!output.referenceBounds.empty() && (output.referenceBounds.size() != 4 ||
                                !std::all_of(output.referenceBounds.begin(), output.referenceBounds.end(), [](double v) { return std::isfinite(v); }) ||
                                output.referenceBounds[2] <= output.referenceBounds[0] || output.referenceBounds[3] <= output.referenceBounds[1]))
                                throw std::runtime_error("invalid reference bounds");
                            output.warnings = answer.value("warnings", std::vector<std::string>());
                            if (output.error.empty()) {
                                const size_t expected = request.operation == "render" ? static_cast<size_t>(request.width) * request.height * 4 : 0;
                                if (frame.pixelBytes != expected) throw std::runtime_error("invalid frame size");
                                if (request.operation == "render") {
                                    output.image = Image(request.width, request.height);
                                    std::memcpy(output.image.pixels.data(), frame.pixels, expected);
                                }
                            }
                        } catch (const std::exception& e) { output.error = std::string("特效返回数据无效: ") + e.what(); }
                    }
                    if (!output.error.empty() && wait != WAIT_OBJECT_0 + 2) {
                        TerminateJobObject(job.value, 1);
                        WaitForSingleObject(process.value, 1000); workerStopped = true;
                        if (wait == WAIT_TIMEOUT && !backgroundInterrupted) saveTimeoutDiagnostic(output, workerDirectory, GetProcessId(process.value));
                        startupError = output.error;
                        failureTimings = output.timings;
                    }
                    if (output.timings.value("fatal", false)) {
                        TerminateJobObject(job.value, 1);
                        WaitForSingleObject(process.value, 1000); workerStopped = true;
                        startupError = output.error;
                        failureTimings = output.timings;
                    }
                }
#endif
            }
            output.elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
#ifdef _WIN32
            output.sourceChanged = changed;
            output.workerStopped = workerStopped;
#endif
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (background) {
                    preloading = false;
                    // Speculation must never replace the selected frame, timings, warnings or error.
                    // Only a genuine client update remains a session-wide failure.
                    if (!output.sourceChanged) {
                        if (backgroundInterrupted || output.workerStopped ||
                            (!output.error.empty() && output.error != "特效请求已取消")) {
                            preloadQueue.clear(); engineReady = false; restarting = true;
                        }
                        continue;
                    }
                } else lastForeground = std::chrono::steady_clock::now();
                if (!restarting && request.operation != "cancel") {
                    if (output.error.empty() || output.error == "特效请求已取消") engineReady = true;
                    else engineReady = false;
                }
                auto finishedIdentity = sfxRequestJson(request);
                auto currentIdentity = sfxRequestJson(next);
                finishedIdentity.erase("time"); currentIdentity.erase("time");
                if (!quitting && !restarting && (output.sourceChanged || output.workerStopped || finishedIdentity == currentIdentity)) {
                    state = output.error.empty() ? SfxPreviewState::ready : SfxPreviewState::failed;
                    result = std::move(output); completed = true;
                }
            }
        }
#ifdef _WIN32
        if (channel.shutdown.value) SetEvent(channel.shutdown.value);
        if (process.value && WaitForSingleObject(process.value, 50) == WAIT_TIMEOUT) TerminateJobObject(job.value, 1);
        if (process.value) WaitForSingleObject(process.value, 1000);
        if (workerDirectoryCreated) {
            // The engine's Python runtime and logs are private to this generated directory.
            // Check the absolute parent and generated basename before recursive cleanup.
            wchar_t temp[32768];
            const DWORD length = GetTempPathW(32768, temp);
            std::error_code ec;
            const auto target = std::filesystem::absolute(workerDirectory, ec).lexically_normal();
            const bool parentMatches = !ec && length && length < 32768
                && std::filesystem::equivalent(target.parent_path(), std::filesystem::path(temp), ec);
            if (!ec && parentMatches
                && target.filename().wstring().find(L"PrefabSfx-") == 0)
                std::filesystem::remove_all(target, ec);
        }
        std::lock_guard<std::mutex> lock(channelMutex);
        preloading = false;
        stopEvent = nullptr; cancelTicket = nullptr;
#endif
    }
};

SfxPreview::SfxPreview(int timeoutMs) : SfxPreview(SfxPreviewTimeouts{120000, 120000, 60000, timeoutMs}) {}
SfxPreview::SfxPreview(SfxPreviewTimeouts timeouts) : impl_(new Impl) {
    timeouts.startupMs = std::clamp(timeouts.startupMs, 100, 120000);
    timeouts.cacheMs = std::clamp(timeouts.cacheMs, 100, 120000);
    timeouts.prepareMs = std::clamp(timeouts.prepareMs, 100, 60000);
    timeouts.renderMs = std::clamp(timeouts.renderMs, 100, 60000);
    impl_->timeouts = timeouts;
}
SfxPreview::~SfxPreview() { stop(); }
void SfxPreview::request(const SfxFrameRequest& request) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    SfxFrameRequest validated;
    std::string error;
    if (!parseSfxRequest(sfxRequestJson(request), validated, error)) {
        impl_->next = request; ++impl_->serial; impl_->pending = false;
        impl_->result = SfxFrameResult(); impl_->result.request = request;
        impl_->result.serial = impl_->serial;
        impl_->result.error = error; impl_->completed = true;
        impl_->state = SfxPreviewState::failed;
        return;
    }
    impl_->lastForeground = std::chrono::steady_clock::now();
    impl_->preloadQueue.clear();
    if (impl_->preloading) {
        impl_->preloadPreempted = true;
#ifdef _WIN32
        std::lock_guard<std::mutex> channelLock(impl_->channelMutex);
        if (impl_->cancelTicket) InterlockedIncrement(impl_->cancelTicket);
#endif
    }
    std::error_code pathError;
    const auto root = std::filesystem::absolute(std::filesystem::u8path(validated.clientRoot), pathError);
    if (!pathError) validated.clientRoot = root.u8string();
    if (validated.operation == "warmup") {
        impl_->warmupRequest = validated;
        impl_->warmupPending = true;
    }
#ifdef _WIN32
    const bool continuePreparation = impl_->next.operation == "prepare" && validated.operation == "render" &&
        validated.target == impl_->next.target && validated.workspace == impl_->next.workspace && validated.node == impl_->next.node &&
        validated.clientRoot == impl_->next.clientRoot && validated.pssPath == impl_->next.pssPath &&
        validated.width == impl_->next.width && validated.height == impl_->next.height;
    if (!continuePreparation && (validated.operation == "cancel" || validated.target != impl_->next.target || validated.workspace != impl_->next.workspace ||
        validated.node != impl_->next.node || validated.generation != impl_->next.generation || validated.pssPath != impl_->next.pssPath)) {
        std::lock_guard<std::mutex> channelLock(impl_->channelMutex);
        if (impl_->cancelTicket) InterlockedIncrement(impl_->cancelTicket);
    }
#endif
    impl_->next = std::move(validated); ++impl_->serial; impl_->pending = true; impl_->completed = false;
    if (!impl_->thread.joinable()) {
        impl_->quitting = false; impl_->state = SfxPreviewState::starting;
        impl_->thread = std::thread([this] {
            for (;;) {
                impl_->run();
                std::lock_guard<std::mutex> lock(impl_->mutex);
                if (impl_->quitting || !impl_->restarting) break;
                impl_->restarting = false; impl_->engineReady = false;
            }
        });
    }
    impl_->wake.notify_one();
}
void SfxPreview::preload(const std::vector<SfxFrameRequest>& candidates) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->preloadQueue.clear();
    if (impl_->preloading) {
        impl_->preloadPreempted = true;
#ifdef _WIN32
        std::lock_guard<std::mutex> channelLock(impl_->channelMutex);
        if (impl_->cancelTicket) InterlockedIncrement(impl_->cancelTicket);
#endif
    }
    if (!impl_->thread.joinable() || impl_->quitting || impl_->restarting || impl_->state == SfxPreviewState::failed) return;
    for (auto candidate : candidates) {
        candidate.operation = "prepare";
        SfxFrameRequest validated; std::string error;
        if (!parseSfxRequest(sfxRequestJson(candidate), validated, error) || validated.perspective) continue;
        std::error_code ec;
        const auto root = std::filesystem::absolute(std::filesystem::u8path(validated.clientRoot), ec);
        if (ec) continue;
        validated.clientRoot = root.u8string();
        if (sfxPathKey(validated.clientRoot) != sfxPathKey(impl_->next.clientRoot) ||
            sfxPathKey(validated.pssPath) == sfxPathKey(impl_->next.pssPath)) continue;
        if (std::any_of(impl_->preloadQueue.begin(), impl_->preloadQueue.end(), [&](const auto& queued) {
            return sfxPathKey(queued.pssPath) == sfxPathKey(validated.pssPath);
        })) continue;
        impl_->preloadQueue.push_back(std::move(validated));
        if (impl_->preloadQueue.size() == 2) break;
    }
    impl_->wake.notify_one();
}
void SfxPreview::cancel(uint64_t workspace, uint64_t generation, uint64_t target) {
    SfxFrameRequest r;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->thread.joinable() || impl_->next.workspace != workspace || impl_->next.target != target) return;
        r = impl_->next;
    }
    r.operation = "cancel"; r.generation = generation; request(r);
}
void SfxPreview::retry(const SfxFrameRequest& r) {
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->thread.joinable()) {
            impl_->restarting = true; impl_->engineReady = false;
#ifdef _WIN32
            std::lock_guard<std::mutex> channelLock(impl_->channelMutex);
            if (impl_->stopEvent) SetEvent(impl_->stopEvent);
#endif
        }
    }
    request(r);
}
bool SfxPreview::engineReady() const { return impl_->engineReady.load(); }
bool SfxPreview::poll(SfxFrameResult& result) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->completed) return false;
    result = std::move(impl_->result); impl_->completed = false;
    return true;
}
void SfxPreview::stop() {
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->quitting = true; impl_->pending = false; impl_->warmupPending = false; ++impl_->serial; impl_->completed = false;
        impl_->preloadQueue.clear();
    }
#ifdef _WIN32
    {
        std::lock_guard<std::mutex> lock(impl_->channelMutex);
        if (impl_->stopEvent) SetEvent(impl_->stopEvent);
    }
#endif
    impl_->wake.notify_one();
    if (impl_->thread.joinable()) impl_->thread.join();
    impl_->engineReady = false;
    impl_->state = SfxPreviewState::idle;
}
SfxPreviewState SfxPreview::state() const { return impl_->state.load(); }
std::string SfxPreview::statusText() const {
    const auto phase = impl_->state.load();
    std::string text = phaseLabel(phase);
    if (activePhase(phase)) text += "（已等待 " + std::to_string(impl_->phaseElapsedMs.load() / 1000) +
        " 秒，最多 " + std::to_string((phaseTimeout(impl_->timeouts, phase) + 999) / 1000) + " 秒）";
    return text;
}
uint64_t SfxPreview::launches() const { return impl_->launches.load(); }

bool renderClientSfxFrame(const SfxFrameRequest& request, Image& image,
                         std::vector<std::string>& warnings, std::string& error) {
    // Reuse the engine across resources, transforms and sizes in an exported sequence.
    static thread_local std::unique_ptr<SfxPreview> service;
    static thread_local std::string identity;
    const auto key = request.clientRoot;
    if (!service || key != identity) { service = std::make_unique<SfxPreview>(); identity = key; }
    service->request(request);
    SfxFrameResult result;
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(totalTimeout(SfxPreviewTimeouts{}) + 5000);
    while (!service->poll(result)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            service.reset(); image = Image(); error = "客户端特效导出等待超时"; return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    image = std::move(result.image); warnings = std::move(result.warnings); error = result.error;
    if (!error.empty()) { service.reset(); return false; }
    return true;
}

int runSfxPreviewWorker(const std::string& name) {
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    Channel channel;
    if (!channel.open(utf8ToWide(name), false)) return 2;
    HANDLE events[] = {channel.shutdown.value, channel.request.value};
    std::unique_ptr<NativeSfxRenderer> native;
    while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        SharedFrame& frame = *channel.frame;
        if (frame.magic != kMagic || frame.version != kVersion || frame.jsonBytes > kJsonCapacity) return 3;
        std::string error;
        std::vector<std::string> warnings;
        Image image;
        double duration = 1.0;
        std::vector<double> referenceBounds;
        nlohmann::json timings = nlohmann::json::object();
        try {
            SfxFrameRequest request;
            const auto json = nlohmann::json::parse(frame.json, frame.json + frame.jsonBytes);
            if (parseSfxRequest(json, request, error)) {
                SetPriorityClass(GetCurrentProcess(), request.operation == "warmup" || request.operation == "prepare"
                    ? BELOW_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
                if (!native) native = std::make_unique<NativeSfxRenderer>();
                // Snapshot belongs to the dispatched request, not the worker's later receive time.
                const LONG ticket = frame.requestTicket;
                native->render(request, image, warnings, error, [&] {
                    return WaitForSingleObject(channel.shutdown.value, 0) == WAIT_OBJECT_0 ||
                        InterlockedCompareExchange(&frame.cancelTicket, 0, 0) != ticket;
                }, [&](SfxPreviewState phase) {
                    reportPhase(frame, phase);
                    return WaitForSingleObject(channel.shutdown.value, 0) == WAIT_OBJECT_0;
                });
                timings = native->timings();
                if (error.empty() && (request.operation == "render" || request.operation == "prepare")) {
                    duration = estimateSfxDuration(request.clientRoot, request.pssPath);
                    referenceBounds = sfxReferenceBounds(request.clientRoot, request.pssPath);
                }
            }
        } catch (const std::exception& e) { error = std::string("特效工作进程错误: ") + e.what(); }
        const std::string answer = nlohmann::json{{"error", error}, {"warnings", warnings}, {"duration", duration},
            {"referenceBounds", referenceBounds}, {"timings", timings}}.dump();
        if (answer.size() > kJsonCapacity || image.pixels.size() > kPixelsCapacity) return 4;
        frame.jsonBytes = static_cast<uint32_t>(answer.size());
        frame.pixelBytes = static_cast<uint32_t>(image.pixels.size());
        std::memcpy(frame.json, answer.data(), answer.size());
        if (!image.pixels.empty()) std::memcpy(frame.pixels, image.pixels.data(), image.pixels.size());
        SetEvent(channel.response.value);
    }
    return 0;
#else
    (void)name;
    return 2;
#endif
}

} // namespace pr
