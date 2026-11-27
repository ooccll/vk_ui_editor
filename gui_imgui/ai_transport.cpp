#include "ai_transport.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <algorithm>
#include <chrono>
#include <functional>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>

namespace prefab_ai {
namespace {
constexpr size_t kMessageLimit = 32 * 1024 * 1024;
constexpr size_t kOutputLimit = 64 * 1024 * 1024;
constexpr size_t kQueuedLineLimit = 65536;
constexpr size_t kStderrLimit = 1024 * 1024;
#ifdef PREFAB_AI_TEST_BRIDGE_TIMEOUT_MS
constexpr DWORD kBridgeTimeout = PREFAB_AI_TEST_BRIDGE_TIMEOUT_MS;
#else
constexpr DWORD kBridgeTimeout = 60000;
#endif
constexpr DWORD kBridgeHeartbeat = kBridgeTimeout < 4000 ? kBridgeTimeout / 4 : 1000;
constexpr DWORD kInputWriteTimeout = 3000;

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE h) : value(h) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    bool valid() const { return value && value != INVALID_HANDLE_VALUE; }
    void reset(HANDLE h = INVALID_HANDLE_VALUE) { if (valid()) CloseHandle(value); value = h; }
};

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!n) throw std::runtime_error("Invalid UTF-8 in process configuration");
    std::wstring result(n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), n);
    return result;
}

std::string winError(const char* action, DWORD code = GetLastError()) {
    return std::string(action) + " (Windows error " + std::to_string(code) + ")";
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!n) return {};
    std::string result(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), n, nullptr, nullptr);
    return result;
}

std::wstring lowerExtension(const std::wstring& path) {
    auto dot = path.find_last_of(L'.');
    auto slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return {};
    std::wstring extension = path.substr(dot);
    for (auto& c : extension) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    return extension;
}

#ifndef PROCESSOR_ARCHITECTURE_ARM64
#define PROCESSOR_ARCHITECTURE_ARM64 12
#endif

WORD hostMachine() {
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    switch (info.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_INTEL: return 0x014c;
    case PROCESSOR_ARCHITECTURE_ARM: return 0x01c4;
    case PROCESSOR_ARCHITECTURE_ARM64: return 0xAA64;
    default: return 0x8664;
    }
}

const char* machineName(WORD machine) {
    switch (machine) {
    case 0x8664: return "x64";
    case 0x014c: return "x86";
    case 0xAA64: return "ARM64";
    case 0x01c4: return "ARM";
    case 0x0200: return "IA64";
    default: return "未知架构";
    }
}

WORD readWord(const unsigned char* p) { return WORD(p[0]) | WORD(p[1]) << 8; }
DWORD readDword(const unsigned char* p) { return DWORD(p[0]) | DWORD(p[1]) << 8 | DWORD(p[2]) << 16 | DWORD(p[3]) << 24; }

// CreateProcessW only reports ERROR_BAD_EXE_FORMAT long after the file was
// resolved. Inspecting the image first turns a bare 193 into an actionable
// reason, which matters when the CLI was installed from the wrong platform or
// its download was blocked by a proxy or antivirus.
struct PeImage {
    bool readable = false, headerValid = false;
    unsigned long long size = 0;
    unsigned char leading[8]{};
    DWORD peOffset = 0;
    WORD machine = 0, characteristics = 0, optionalSize = 0, sections = 0;
    DWORD sizeOfImage = 0, sizeOfHeaders = 0;
    WORD magic = 0, subsystem = 0;
    bool truncated = false;
};

PeImage readPeImage(const std::wstring& path) {
    PeImage image;
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file.valid()) return image;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size)) return image;
    image.readable = true;
    image.size = static_cast<unsigned long long>(size.QuadPart);
    if (!image.size) return image;
    unsigned char dos[64]{};
    DWORD read = 0;
    if (!ReadFile(file.value, dos, sizeof(dos), &read, nullptr) || read < 8) return image;
    for (int i = 0; i < 8 && i < static_cast<int>(read); ++i) image.leading[i] = dos[i];
    if (dos[0] != 'M' || dos[1] != 'Z' || read < 64) return image;
    image.peOffset = readDword(dos + 0x3c);
    LARGE_INTEGER position{}; position.QuadPart = image.peOffset;
    unsigned char coff[24]{};
    if (!SetFilePointerEx(file.value, position, nullptr, FILE_BEGIN) ||
        !ReadFile(file.value, coff, sizeof(coff), &read, nullptr) || read < sizeof(coff)) return image;
    if (coff[0] != 'P' || coff[1] != 'E' || coff[2] != 0 || coff[3] != 0) return image;
    image.machine = readWord(coff + 4);
    image.sections = readWord(coff + 6);
    image.optionalSize = readWord(coff + 20);
    image.characteristics = readWord(coff + 22);
    if (image.optionalSize < 72) return image;
    position.QuadPart = image.peOffset + 24;
    unsigned char optional[72]{};
    if (!SetFilePointerEx(file.value, position, nullptr, FILE_BEGIN) ||
        !ReadFile(file.value, optional, sizeof(optional), &read, nullptr) || read < sizeof(optional)) return image;
    image.magic = readWord(optional);
    image.sizeOfImage = readDword(optional + 56);
    image.sizeOfHeaders = readDword(optional + 60);
    image.subsystem = readWord(optional + 68);
    image.headerValid = true;
    // A blocked or interrupted download keeps the headers but loses the body.
    // Compare every raw section against the real file size before letting the
    // loader fail with a message that cannot name the problem.
    if (!image.sections || image.sections > 96) {
        image.truncated = true;
        return image;
    }
    position.QuadPart = image.peOffset + 24 + image.optionalSize;
    if (!SetFilePointerEx(file.value, position, nullptr, FILE_BEGIN)) { image.truncated = true; return image; }
    for (WORD i = 0; i < image.sections; ++i) {
        unsigned char section[40]{};
        if (!ReadFile(file.value, section, sizeof(section), &read, nullptr) || read < sizeof(section)) { image.truncated = true; break; }
        const DWORD rawSize = readDword(section + 16), rawOffset = readDword(section + 20);
        if (rawSize && static_cast<unsigned long long>(rawOffset) + rawSize > image.size) { image.truncated = true; break; }
    }
    if (image.sizeOfHeaders > image.size) image.truncated = true;
    return image;
}

bool machineRunnable(WORD host, WORD machine) {
    if (host == 0x8664) return machine == 0x8664 || machine == 0x014c;
    if (host == 0x014c) return machine == 0x014c;
    if (host == 0xAA64) return machine == 0xAA64 || machine == 0xA641 || machine == 0x8664 || machine == 0x014c;
    if (host == 0x01c4) return machine == 0x01c4;
    return false;
}

std::string executableProblem(const std::wstring& path) {
    const auto extension = lowerExtension(path);
    if (extension == L".cmd" || extension == L".bat") return {};
    const auto image = readPeImage(path);
    if (!image.readable) return {};
    const std::string location = "（" + narrow(path) + "）";
    if (!image.size) return "文件大小为 0 字节，安装或下载没有完成" + location;
    if (image.leading[0] != 'M' || image.leading[1] != 'Z') {
        if (image.leading[0] == 0x7f && image.leading[1] == 'E' && image.leading[2] == 'L' && image.leading[3] == 'F')
            return "这是 Linux ELF 程序，Windows 无法直接运行" + location;
        if (image.leading[0] == '#' && image.leading[1] == '!')
            return "这是脚本文件，不是 Windows 可执行程序" + location;
        if (extension == L".ps1" || extension == L".psm1")
            return "这是 PowerShell 脚本，不能直接启动；请改选同目录的 .cmd 启动器或原生 .exe" + location;
        if (image.leading[0] == '<')
            return "文件内容是网页而不是可执行程序，下载可能被代理或安全软件拦截" + location;
        return "文件头不是 MZ，不是有效的 Windows 可执行文件（可能损坏或未完整下载）" + location;
    }
    if (!image.headerValid) return "PE 文件头不完整或损坏" + location;
    if (image.magic != 0x10b && image.magic != 0x20b) return "PE 可选头格式不受支持，文件已损坏" + location;
    if (image.characteristics & 0x2000) return "这是 DLL 而不是可执行程序（文件名可能被改成了 .exe）" + location;
    if (!machineRunnable(hostMachine(), image.machine))
        return std::string("这是 ") + machineName(image.machine) + " 程序，当前是 " + machineName(hostMachine()) + " 系统，无法运行" + location;
    if (image.truncated)
        return "文件被截断或不完整：实际 " + std::to_string(image.size) + " 字节，小于 PE 头声明的映像大小（安装或下载未完成）" + location;
    return {};
}

std::string executableFacts(const std::wstring& path) {
    const auto image = readPeImage(path);
    if (!image.readable) return {};
    std::string facts = std::to_string(image.size) + " 字节";
    if (!image.headerValid) return facts + "，PE 头无效";
    facts += std::string("，") + machineName(image.machine);
    facts += "，子系统 " + std::to_string(image.subsystem);
    facts += "，" + std::to_string(image.sections) + " 个节";
    facts += "，映像声明 " + std::to_string(image.sizeOfImage) + " 字节";
    if (image.characteristics & 0x2000) facts += "，带 DLL 标记";
    return facts;
}

// Inverse of the Windows C runtime command-line parser, including final slashes.
std::wstring quote(const std::wstring& arg) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(slashes * (c == L'\"' ? 2 : 1), L'\\');
        slashes = 0;
        if (c == L'\"') out += L'\\';
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L'\"';
}

struct InsensitiveLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const { return _wcsicmp(a.c_str(), b.c_str()) < 0; }
};
std::vector<wchar_t> environment(const std::map<std::string, std::string>& overrides) {
    std::map<std::wstring, std::wstring, InsensitiveLess> vars;
    LPWCH original = GetEnvironmentStringsW();
    if (!original) throw std::runtime_error(winError("Read environment"));
    for (const wchar_t* p = original; *p; p += wcslen(p) + 1) {
        std::wstring entry(p);
        auto split = entry.find(L'=', entry[0] == L'=' ? 1 : 0);
        if (split != std::wstring::npos) vars[entry.substr(0, split)] = entry.substr(split + 1);
    }
    FreeEnvironmentStringsW(original);
    for (const auto& kv : overrides) {
        if (kv.first.empty() || kv.first.find_first_of("=\0", 0, 2) != std::string::npos || kv.second.find('\0') != std::string::npos)
            throw std::runtime_error("Invalid environment override");
        vars[wide(kv.first)] = wide(kv.second);
    }
    std::vector<wchar_t> block;
    for (const auto& kv : vars) {
        auto entry = kv.first + L"=" + kv.second;
        block.insert(block.end(), entry.begin(), entry.end()); block.push_back(0);
    }
    block.push_back(0);
    if (block.size() == 1) block.push_back(0);
    return block;
}

std::string randomHex() {
    using Random = BOOLEAN (WINAPI*)(PVOID, ULONG);
    HMODULE module = GetModuleHandleW(L"advapi32.dll");
    auto random = reinterpret_cast<Random>(module ? GetProcAddress(module, "SystemFunction036") : nullptr);
    unsigned char bytes[32];
    if (!random || !random(bytes, sizeof(bytes))) throw std::runtime_error("Cannot generate bridge authentication token");
    static const char digits[] = "0123456789abcdef";
    std::string result;
    for (auto byte : bytes) { result += digits[byte >> 4]; result += digits[byte & 15]; }
    return result;
}

bool sameSecret(const std::string& a, const std::string& b) {
    unsigned diff = static_cast<unsigned>(a.size() ^ b.size());
    for (size_t i = 0; i < b.size(); ++i) diff |= static_cast<unsigned char>(b[i]) ^ (i < a.size() ? static_cast<unsigned char>(a[i]) : 0);
    return diff == 0;
}

Json rpcError(const Json& id, int code, const std::string& message) {
    return Json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}
Json rpcResult(const Json& id, Json result) {
    return Json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}

// CancelIoEx must be followed by completion before the OVERLAPPED can leave scope.
bool finishIo(HANDLE file, OVERLAPPED& overlapped, HANDLE stop, DWORD timeout, DWORD& transferred) {
    HANDLE events[2] = {overlapped.hEvent, stop};
    DWORD wait = WaitForMultipleObjects(stop ? 2 : 1, events, FALSE, timeout);
    if (wait != WAIT_OBJECT_0) {
        CancelIoEx(file, &overlapped);
        GetOverlappedResult(file, &overlapped, &transferred, TRUE);
        SetLastError(wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_OPERATION_ABORTED);
        return false;
    }
    return GetOverlappedResult(file, &overlapped, &transferred, FALSE) != FALSE;
}

bool transfer(HANDLE file, void* data, size_t size, bool writing, HANDLE stop, ULONGLONG deadline) {
    size_t offset = 0;
    while (offset < size) {
        if (stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) { SetLastError(ERROR_OPERATION_ABORTED); return false; }
        if (GetTickCount64() >= deadline) { SetLastError(ERROR_TIMEOUT); return false; }
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event.valid()) return false;
        OVERLAPPED ov{}; ov.hEvent = event.value;
        DWORD count = 0, request = static_cast<DWORD>(std::min<size_t>(size - offset, 65536));
        BOOL ok = writing ? WriteFile(file, static_cast<char*>(data) + offset, request, &count, &ov)
                          : ReadFile(file, static_cast<char*>(data) + offset, request, &count, &ov);
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
            const auto now = GetTickCount64();
            ok = finishIo(file, ov, stop, now < deadline ? static_cast<DWORD>(deadline - now) : 0, count);
        }
        if (!ok || !count) return false;
        offset += count;
    }
    return true;
}

bool receiveFrame(HANDLE file, Json& value, HANDLE stop, ULONGLONG deadline) {
    uint32_t size = 0;
    if (!transfer(file, &size, sizeof(size), false, stop, deadline) || !size || size > kMessageLimit) return false;
    std::string data(size, '\0');
    if (!transfer(file, data.data(), data.size(), false, stop, deadline)) return false;
    value = Json::parse(data, nullptr, false);
    return !value.is_discarded();
}
bool sendFrame(HANDLE file, const Json& value, HANDLE stop, ULONGLONG deadline) {
    std::string data = value.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (data.size() > kMessageLimit) return false;
    uint32_t size = static_cast<uint32_t>(data.size());
    return transfer(file, &size, sizeof(size), true, stop, deadline) && transfer(file, data.data(), data.size(), true, stop, deadline);
}

Json bridgeCall(const std::string& pipe, const std::string& token, uint32_t editorPid,
                const Json& request, HANDLE stop, const std::function<bool(const Json&)>& deliver) {
    auto path = wide(pipe);
    const auto deadline = GetTickCount64() + kBridgeTimeout;
    Handle connection;
    while (!connection.valid()) {
        if (stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) throw std::runtime_error("Editor request cancelled");
        connection.reset(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        if (connection.valid()) break;
        auto error = GetLastError();
        if (error != ERROR_PIPE_BUSY || GetTickCount64() >= deadline) throw std::runtime_error(winError("Connect to editor", error));
        WaitNamedPipeW(path.c_str(), 50);
    }
    ULONG serverPid = 0;
    if (editorPid && (!GetNamedPipeServerProcessId(connection.value, &serverPid) || serverPid != editorPid))
        throw std::runtime_error("The local MCP pipe does not belong to the selected editor");
    if (!sendFrame(connection.value, Json{{"token", token}, {"request", request}}, stop, deadline)) throw std::runtime_error("Editor request write failed or timed out");
    Json response;
    for (;;) {
        if (!receiveFrame(connection.value, response, stop, GetTickCount64() + kBridgeTimeout)) throw std::runtime_error("Editor request failed or timed out");
        // Internal liveness frames never become tool results or expose secrets.
        if (response.is_object() && response.value("bridge_waiting_for_user", false)) continue;
        break;
    }
    if (!response.is_object()) throw std::runtime_error("Invalid editor response");
    if (response.contains("bridge_error")) throw std::runtime_error(response.at("bridge_error").get<std::string>());
    if (!deliver(response)) throw std::runtime_error("MCP result delivery failed or cancelled");
    unsigned char acknowledgement = 1;
    // Acknowledgement failure after delivery must not emit a second RPC result.
    transfer(connection.value, &acknowledgement, 1, true, stop, GetTickCount64() + 5000);
    return response;
}
} // namespace

std::string executableProblem(const std::string& path) {
    if (path.empty()) return {};
    try {
        return executableProblem(wide(path));
    } catch (const std::exception&) {
        return {};
    }
}

struct HiddenProcess::Impl {
    Handle process, job, input, output, errors, stopEvent;
    std::thread stdoutThread, stderrThread;
    mutable std::mutex mutex;
    std::mutex writeMutex;
    std::condition_variable ready;
    std::deque<std::string> lines;
    std::string stderrText;
    size_t outputBytes = 0;
    bool closed = true;

    void appendError(const std::string& text) {
        std::lock_guard<std::mutex> lock(mutex);
        stderrText += text;
        if (stderrText.size() > kStderrLimit) stderrText.erase(0, stderrText.size() - kStderrLimit);
    }
    bool enqueue(std::string line) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::lock_guard<std::mutex> lock(mutex);
        if (line.size() > kMessageLimit || outputBytes + line.size() + 1 > kOutputLimit || lines.size() >= kQueuedLineLimit) return false;
        outputBytes += line.size() + 1;
        lines.emplace_back(std::move(line)); ready.notify_all(); return true;
    }
    void drainOutput() {
        char buffer[16384]; DWORD count = 0; std::string partial; bool overflow = false;
        while (ReadFile(output.value, buffer, sizeof(buffer), &count, nullptr) && count) {
            partial.append(buffer, count);
            size_t from = 0, end;
            while ((end = partial.find('\n', from)) != std::string::npos) {
                if (!enqueue(partial.substr(from, end - from))) { overflow = true; break; }
                from = end + 1;
            }
            if (from) partial.erase(0, from);
            if (overflow || partial.size() > kMessageLimit) { overflow = true; break; }
        }
        if (overflow) {
            appendError("\nAI protocol stdout size or queued-line limit exceeded; process terminated.\n");
            if (job.valid()) TerminateJobObject(job.value, 1);
        } else if (!partial.empty()) enqueue(std::move(partial));
        std::lock_guard<std::mutex> lock(mutex); closed = true; ready.notify_all();
    }
    void drainError() {
        char buffer[8192]; DWORD count = 0;
        while (ReadFile(errors.value, buffer, sizeof(buffer), &count, nullptr) && count) appendError(std::string(buffer, count));
    }
};

HiddenProcess::HiddenProcess() : impl_(new Impl) {}
HiddenProcess::~HiddenProcess() { terminate(); }
bool HiddenProcess::start(const std::string& exe, const std::vector<std::string>& args,
                          const std::string& cwd, const std::map<std::string, std::string>& env, std::string& error) {
    terminate(); error.clear();
    auto& p = *impl_;
    p.process.reset();
    { std::lock_guard<std::mutex> lock(p.mutex); p.lines.clear(); p.stderrText.clear(); p.outputBytes = 0; p.closed = true; }
    try {
        if (exe.empty() || cwd.empty() || exe.find('\0') != std::string::npos || cwd.find('\0') != std::string::npos)
            throw std::runtime_error("CLI executable and working directory must be specified");
        std::wstring application = wide(exe), command = quote(application), directory = wide(cwd);
        for (const auto& arg : args) {
            if (arg.find('\0') != std::string::npos) throw std::runtime_error("CLI argument contains NUL");
            command += L" " + quote(wide(arg));
        }
        std::wstring extension = lowerExtension(application);
        if (extension == L".cmd" || extension == L".bat") {
            // cmd.exe expands metacharacters even in quoted strings. Reject them;
            // arbitrary model prompts must always be sent through stdin instead.
            auto safe = [](const std::wstring& s) { return s.find_first_of(L"\"&|<>^%!\r\n") == std::wstring::npos; };
            if (!safe(application)) throw std::runtime_error("Unsafe shell characters in CLI wrapper path; select its node.exe entrypoint");
            std::wstring inner = L"\"" + application + L"\"";
            for (const auto& arg : args) {
                auto value = wide(arg);
                if (!safe(value)) throw std::runtime_error("Unsafe shell characters in CLI wrapper argument; select its node.exe entrypoint");
                inner += L" \"" + value + L"\"";
            }
            wchar_t system[MAX_PATH]; UINT size = GetSystemDirectoryW(system, MAX_PATH);
            if (!size || size >= MAX_PATH) throw std::runtime_error(winError("Locate cmd.exe"));
            application = std::wstring(system) + L"\\cmd.exe";
            command = quote(application) + L" /d /s /c \"" + inner + L"\"";
        } else {
            auto problem = executableProblem(application);
            if (!problem.empty()) throw std::runtime_error("CLI 可执行文件无效：" + problem);
        }
        auto block = environment(env);
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        Handle childInput, childOutput, childErrors;
        p.stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!p.stopEvent.valid()) throw std::runtime_error(winError("Create CLI cancellation event"));
        // Anonymous pipes cannot perform overlapped writes. A private named
        // pipe gives the parent a cancellable writer and the child ordinary
        // synchronous stdin, without changing the CLI's stdio contract.
        const auto inputName = wide("\\\\.\\pipe\\prefab-ai-stdin-" + std::to_string(GetCurrentProcessId()) + "-" + randomHex());
        p.input.reset(CreateNamedPipeW(inputName.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                      1, 65536, 65536, kInputWriteTimeout, nullptr));
        if (!p.input.valid()) throw std::runtime_error(winError("Create CLI stdin pipe"));
        childInput.reset(CreateFileW(inputName.c_str(), GENERIC_READ, 0, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!childInput.valid()) throw std::runtime_error(winError("Open CLI stdin pipe"));
        Handle inputConnected(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!inputConnected.valid()) throw std::runtime_error(winError("Create CLI stdin connection event"));
        OVERLAPPED inputConnection{}; inputConnection.hEvent = inputConnected.value;
        if (!ConnectNamedPipe(p.input.value, &inputConnection)) {
            const DWORD connectionError = GetLastError(); DWORD unused = 0;
            if (connectionError != ERROR_PIPE_CONNECTED &&
                (connectionError != ERROR_IO_PENDING || !finishIo(p.input.value, inputConnection, p.stopEvent.value, kInputWriteTimeout, unused)))
                throw std::runtime_error(winError("Connect CLI stdin pipe"));
        }
        if (!CreatePipe(&p.output.value, &childOutput.value, &sa, 0) ||
            !CreatePipe(&p.errors.value, &childErrors.value, &sa, 0)) throw std::runtime_error(winError("Create process pipes"));
        if (!SetHandleInformation(p.input.value, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(p.output.value, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(p.errors.value, HANDLE_FLAG_INHERIT, 0)) throw std::runtime_error(winError("Protect process pipe handles"));
        p.job.reset(CreateJobObjectW(nullptr, nullptr));
        if (!p.job.valid()) throw std::runtime_error(winError("Create CLI job"));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(p.job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            throw std::runtime_error(winError("Configure CLI job"));
        STARTUPINFOEXW startup{}; startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        startup.StartupInfo.wShowWindow = SW_HIDE;
        startup.StartupInfo.hStdInput = childInput.value; startup.StartupInfo.hStdOutput = childOutput.value; startup.StartupInfo.hStdError = childErrors.value;
        SIZE_T attributeSize = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
        std::vector<unsigned char> attributeBytes(attributeSize);
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeBytes.data());
        if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attributeSize)) throw std::runtime_error(winError("Initialize process handles"));
        struct AttributeCleanup { LPPROC_THREAD_ATTRIBUTE_LIST value; ~AttributeCleanup() { DeleteProcThreadAttributeList(value); } } cleanup{startup.lpAttributeList};
        HANDLE inherited[] = {childInput.value, childOutput.value, childErrors.value};
        if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr))
            throw std::runtime_error(winError("Restrict process handles"));
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(application.c_str(), command.data(), nullptr, nullptr, TRUE,
                            CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                            block.data(), directory.c_str(), &startup.StartupInfo, &info)) {
            const DWORD failure = GetLastError();
            std::string reason = winError("Start CLI", failure);
            if (failure == ERROR_BAD_EXE_FORMAT) {
                auto problem = executableProblem(application);
                if (!problem.empty()) {
                    reason += "；" + problem;
                } else {
                    const auto facts = executableFacts(application);
                    reason += "；目标不是可加载的 Windows 可执行文件";
                    if (!facts.empty()) reason += "（" + facts + "）";
                    reason += "（" + narrow(application) + "）";
                }
            }
            throw std::runtime_error(reason);
        }
        p.process.reset(info.hProcess); Handle mainThread(info.hThread);
        if (!AssignProcessToJobObject(p.job.value, p.process.value)) {
            TerminateProcess(p.process.value, 1);
            throw std::runtime_error(winError("Assign CLI process tree"));
        }
        childInput.reset(); childOutput.reset(); childErrors.reset();
        if (ResumeThread(mainThread.value) == static_cast<DWORD>(-1)) throw std::runtime_error(winError("Resume CLI"));
        { std::lock_guard<std::mutex> lock(p.mutex); p.closed = false; }
        p.stdoutThread = std::thread([&p] { p.drainOutput(); });
        p.stderrThread = std::thread([&p] { p.drainError(); });
        return true;
    } catch (const std::exception& e) { error = e.what(); terminate(); return false; }
}

bool HiddenProcess::writeLine(const std::string& line, std::string& error) {
    error.clear(); auto& p = *impl_; std::lock_guard<std::mutex> writeLock(p.writeMutex);
    if (line.size() > kMessageLimit || line.find_first_of("\r\n") != std::string::npos) { error = "Invalid or oversized AI protocol line"; return false; }
    if (!p.input.valid()) { error = "CLI stdin is closed"; return false; }
    std::string data = line + "\n";
    if (!transfer(p.input.value, data.data(), data.size(), true, p.stopEvent.value, GetTickCount64() + kInputWriteTimeout)) {
        const DWORD failure = GetLastError();
        error = winError(failure == ERROR_TIMEOUT ? "CLI stdin write timed out" : "Write CLI stdin", failure);
        // A partial JSON line cannot be safely retried. End the entire CLI tree
        // so cancellation and the owner's destructor are guaranteed to finish.
        if (p.stopEvent.valid()) SetEvent(p.stopEvent.value);
        if (p.job.valid()) TerminateJobObject(p.job.value, 1);
        return false;
    }
    return true;
}
ReadResult HiddenProcess::readLine(std::string& line, unsigned timeoutMs) {
    auto& p = *impl_; std::unique_lock<std::mutex> lock(p.mutex);
    p.ready.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&p] { return !p.lines.empty() || p.closed; });
    if (!p.lines.empty()) {
        line = std::move(p.lines.front()); p.lines.pop_front(); p.outputBytes -= line.size() + 1; return ReadResult::Line;
    }
    line.clear(); return p.closed ? ReadResult::Closed : ReadResult::Timeout;
}
std::string HiddenProcess::takeStderr() {
    std::lock_guard<std::mutex> lock(impl_->mutex); std::string result; result.swap(impl_->stderrText); return result;
}
bool HiddenProcess::running() const { return impl_->process.valid() && WaitForSingleObject(impl_->process.value, 0) == WAIT_TIMEOUT; }
int HiddenProcess::exitCode() const {
    DWORD code = 0;
    if (!impl_->process.valid() || running() || !GetExitCodeProcess(impl_->process.value, &code)) return -1;
    return static_cast<int>(code);
}
void HiddenProcess::terminate() {
    auto& p = *impl_;
    if (p.stopEvent.valid()) SetEvent(p.stopEvent.value);
    if (p.job.valid()) TerminateJobObject(p.job.value, 1);
    else if (p.process.valid() && running()) TerminateProcess(p.process.value, 1);
    if (p.process.valid()) WaitForSingleObject(p.process.value, 3000);
    { std::lock_guard<std::mutex> writeLock(p.writeMutex); p.input.reset(); p.stopEvent.reset(); }
    if (p.stdoutThread.joinable()) p.stdoutThread.join();
    if (p.stderrThread.joinable()) p.stderrThread.join();
    p.output.reset(); p.errors.reset(); p.job.reset();
    // Keep the process handle so exitCode remains available after termination.
    std::lock_guard<std::mutex> lock(p.mutex); p.closed = true; p.ready.notify_all();
}

struct EditorBridge::Impl {
    std::string pipe, secret;
    bool external = false;
    Handle stopEvent, listener;
    PSECURITY_DESCRIPTOR security = nullptr;
    std::thread worker;
    std::mutex mutex;
    std::deque<std::shared_ptr<BridgeRequest>> requests;
    ~Impl() { if (security) LocalFree(security); }

    void serve() {
        while (WaitForSingleObject(stopEvent.value, 0) != WAIT_OBJECT_0) {
            Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            if (!event.valid()) return;
            OVERLAPPED ov{}; ov.hEvent = event.value;
            bool connected = ConnectNamedPipe(listener.value, &ov) != FALSE;
            if (!connected) {
                DWORD error = GetLastError(), unused = 0;
                if (error == ERROR_PIPE_CONNECTED) connected = true;
                else if (error == ERROR_IO_PENDING) connected = finishIo(listener.value, ov, stopEvent.value, INFINITE, unused);
            }
            if (!connected) return;
            try {
                Json envelope;
                // Limit time a client can monopolize the single connection pre-auth.
                if (receiveFrame(listener.value, envelope, stopEvent.value, GetTickCount64() + 5000)) {
                    Json result;
                    std::shared_ptr<BridgeRequest> dispatched;
                    ULONG clientPid = 0;
                    if (external && !GetNamedPipeClientProcessId(listener.value, &clientPid))
                        result = {{"bridge_error", "Cannot identify the local MCP client"}};
                    else if (!envelope.is_object() || !envelope.contains("token") || !envelope["token"].is_string() ||
                        !sameSecret(envelope["token"].get<std::string>(), secret)) result = {{"bridge_error", "Editor bridge authentication failed"}};
                    else if (!envelope.contains("request") || !envelope["request"].is_object()) result = {{"bridge_error", "Invalid editor request"}};
                    else {
                        const Json& request = envelope["request"];
                        std::string method = request.value("method", std::string());
                        if (method != "tools/list" && method != "tools/call") result = {{"bridge_error", "Editor method is not exposed"}};
                        else {
                            auto item = std::make_shared<BridgeRequest>(); item->request = request; dispatched = item;
                            item->clientPid = clientPid;
                            item->receivedAtTick = GetTickCount64();
                            auto future = item->response.get_future();
                            { std::lock_guard<std::mutex> lock(mutex); requests.push_back(item); }
                            bool completed = false;
                            auto lastTick = GetTickCount64(), deadline = lastTick + kBridgeTimeout, nextHeartbeat = lastTick;
                            while (WaitForSingleObject(stopEvent.value, 10) != WAIT_OBJECT_0 && !item->cancelled.load()) {
                                if (future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
                                    result = future.get(); completed = true; break;
                                }
                                const auto now = GetTickCount64();
                                if (item->waitingForUser.load()) {
                                    deadline += now - lastTick;
                                    if (now >= nextHeartbeat) {
                                        if (!sendFrame(listener.value, Json{{"bridge_waiting_for_user", true}}, stopEvent.value, now + kBridgeTimeout)) break;
                                        nextHeartbeat = GetTickCount64() + kBridgeHeartbeat;
                                    }
                                }
                                lastTick = now;
                                if (now >= deadline) break;
                                // If the CLI cancelled/exited, stale queued edits must not run.
                                DWORD available = 0;
                                if (!PeekNamedPipe(listener.value, nullptr, 0, nullptr, &available, nullptr)) break;
                            }
                            if (!completed) { item->cancelled.store(true); result = {{"bridge_error", "Editor request cancelled or timed out"}}; }
                        }
                    }
                    if (sendFrame(listener.value, result, stopEvent.value, GetTickCount64() + kBridgeTimeout)) {
                        // DisconnectNamedPipe discards unread bytes. An application
                        // acknowledgement avoids both data loss and blocking FlushFileBuffers.
                        unsigned char acknowledgement = 0;
                        if (transfer(listener.value, &acknowledgement, 1, false, stopEvent.value,
                                 GetTickCount64() + 5000) && acknowledgement == 1 && dispatched) {
                            dispatched->deliveredAtTick = GetTickCount64();
                            dispatched->responseDelivered.store(true);
                        }
                    }
                }
            } catch (const std::exception&) { /* malformed peers cannot take down the editor */ }
            DisconnectNamedPipe(listener.value);
        }
    }
};

EditorBridge::EditorBridge() : impl_(new Impl) {}
EditorBridge::~EditorBridge() { stop(); }
std::string externalBridgePipe(uint32_t editorPid, BridgeAccess access) {
    return std::string("\\\\.\\pipe\\prefab-ai-") +
        (access == BridgeAccess::Launcher ? "launcher-" : "external-") + std::to_string(editorPid);
}
bool EditorBridge::start(std::string& error, BridgeAccess access) {
    stop(); error.clear(); auto& p = *impl_;
    try {
        // Explicitly enabled external endpoints use the current-user pipe ACL.
        // Internal conversation bridges keep their independent random token.
        p.external = access != BridgeAccess::Internal;
        p.secret = p.external ? std::string() : randomHex();
        p.pipe = p.external ? externalBridgePipe(GetCurrentProcessId(), access)
            : "\\\\.\\pipe\\prefab-ai-" + std::to_string(GetCurrentProcessId()) + "-" + randomHex();
        Handle processToken;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &processToken.value)) throw std::runtime_error(winError("Read current user"));
        DWORD size = 0; GetTokenInformation(processToken.value, TokenUser, nullptr, 0, &size);
        std::vector<unsigned char> bytes(size);
        if (!size || !GetTokenInformation(processToken.value, TokenUser, bytes.data(), size, &size)) throw std::runtime_error(winError("Read current user SID"));
        LPWSTR sid = nullptr;
        if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid, &sid)) throw std::runtime_error(winError("Convert current user SID"));
        std::wstring sddl = L"D:P(A;;GA;;;" + std::wstring(sid) + L")"; LocalFree(sid);
        if (p.security) { LocalFree(p.security); p.security = nullptr; }
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &p.security, nullptr))
            throw std::runtime_error(winError("Configure editor pipe permissions"));
        SECURITY_ATTRIBUTES sa{sizeof(sa), p.security, FALSE};
        p.stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!p.stopEvent.valid()) throw std::runtime_error(winError("Create bridge stop event"));
        p.listener.reset(CreateNamedPipeW(wide(p.pipe).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                        1, 65536, 65536, kBridgeTimeout, &sa));
        if (!p.listener.valid()) throw std::runtime_error(winError("Create editor bridge"));
        p.worker = std::thread([&p] { p.serve(); }); return true;
    } catch (const std::exception& e) { error = e.what(); stop(); return false; }
}
const std::string& EditorBridge::pipeName() const { return impl_->pipe; }
const std::string& EditorBridge::token() const { return impl_->secret; }
std::shared_ptr<BridgeRequest> EditorBridge::takeRequest() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    while (!impl_->requests.empty()) {
        auto request = impl_->requests.front(); impl_->requests.pop_front();
        if (!request->cancelled.load()) return request;
    }
    return {};
}
void EditorBridge::stop() {
    auto& p = *impl_;
    if (p.stopEvent.valid()) SetEvent(p.stopEvent.value);
    if (p.worker.joinable()) p.worker.join();
    { std::lock_guard<std::mutex> lock(p.mutex); for (auto& request : p.requests) request->cancelled.store(true); p.requests.clear(); }
    p.listener.reset(); p.stopEvent.reset();
}

int runMcpStdio(const std::string& pipe, const std::string& token, uint32_t editorPid) {
    if (editorPid ? (pipe != externalBridgePipe(editorPid, BridgeAccess::External) &&
                     pipe != externalBridgePipe(editorPid, BridgeAccess::Launcher))
                  : (pipe.rfind("\\\\.\\pipe\\prefab-ai-", 0) != 0 || token.empty())) return 2;
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE), output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!input || input == INVALID_HANDLE_VALUE || !output || output == INVALID_HANDLE_VALUE) return 2;
    std::mutex outputMutex;
    auto emit = [&](const Json& value) {
        std::string text = value.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
        std::lock_guard<std::mutex> lock(outputMutex);
        size_t offset = 0;
        while (offset < text.size()) {
            DWORD written = 0;
            if (!WriteFile(output, text.data() + offset, static_cast<DWORD>(std::min<size_t>(65536, text.size() - offset)), &written, nullptr) || !written) return false;
            offset += written;
        }
        return true;
    };
    // A worker allows notifications/cancelled to interrupt a pending editor request.
    struct Pending {
        Json id;
        Handle stop{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        std::atomic<bool> done{false};
        std::thread thread;
        ~Pending() { if (stop.valid()) SetEvent(stop.value); if (thread.joinable()) thread.join(); }
    };
    std::vector<std::shared_ptr<Pending>> pending;
    bool initialized = false;
    auto handle = [&](const std::string& line) {
        for (auto it = pending.begin(); it != pending.end();) {
            if ((*it)->done.load()) {
                if ((*it)->thread.joinable()) (*it)->thread.join();
                it = pending.erase(it);
            } else ++it;
        }
        Json request = Json::parse(line, nullptr, false);
        if (request.is_discarded()) { emit(rpcError(nullptr, -32700, "Invalid JSON")); return; }
        if (!request.is_object() || request.value("jsonrpc", std::string()) != "2.0" || !request.contains("method") || !request["method"].is_string()) {
            emit(rpcError(nullptr, -32600, "Invalid JSON-RPC request")); return;
        }
        std::string method = request["method"].get<std::string>();
        bool hasId = request.contains("id"); Json id = hasId ? request["id"] : Json();
        if (hasId && !id.is_string() && !id.is_number_integer() && !id.is_null()) { emit(rpcError(nullptr, -32600, "Invalid request ID")); return; }
        if (method == "notifications/cancelled") {
            auto params = request.value("params", Json::object());
            if (params.is_object() && params.contains("requestId"))
                for (auto& active : pending) if (active->id == params["requestId"]) SetEvent(active->stop.value);
            return;
        }
        if (!hasId) return; // including notifications/initialized
        if (method == "initialize") {
            initialized = true;
            auto params = request.value("params", Json::object());
            std::string requested = params.is_object() && params.contains("protocolVersion") && params["protocolVersion"].is_string()
                                  ? params["protocolVersion"].get<std::string>() : "2024-11-05";
            if (requested != "2024-11-05" && requested != "2025-03-26" && requested != "2025-06-18") requested = "2025-06-18";
            emit(rpcResult(id, {{"protocolVersion", requested}, {"capabilities", {{"tools", {{"listChanged", false}}}}},
                                {"serverInfo", {{"name", "prefab-editor"}, {"version", "1.0.0"}}},
                                {"instructions", editorPid
                                    ? "Start with prefab_get_context. Use its turnId and documentId for subsequent calls. Use prefab_open_document with a known path in the workspace, then prefab_wait_document. Screenshots return PNG image content. Discover supported commands with prefab_get_capabilities. Save only when requested and use prefab_finish_task to release the bound document."
                                    : "Use prefab_get_capabilities to discover editor and workspace commands. Ordinary edits remain unsaved unless saving is explicitly requested. Await requested background jobs and use prefab_finish_task after all steps."}}));
        } else if (method == "ping") emit(rpcResult(id, Json::object()));
        else if (!initialized) emit(rpcError(id, -32002, "Initialize the editor MCP server first"));
        else if (method == "tools/list" || method == "tools/call") {
            if (pending.size() >= 8) { emit(rpcError(id, -32000, "Too many editor requests")); return; }
            for (const auto& active : pending) if (active->id == id) { emit(rpcError(id, -32600, "Duplicate active request ID")); return; }
            auto item = std::make_shared<Pending>(); item->id = id;
            if (!item->stop.valid()) { emit(rpcError(id, -32603, "Cannot create cancellation event")); return; }
            pending.push_back(item);
            item->thread = std::thread([&, item, request, id] {
                try {
                    bridgeCall(pipe, token, editorPid, request, item->stop.value, [&](const Json& response) {
                        return WaitForSingleObject(item->stop.value, 0) != WAIT_OBJECT_0 && emit(rpcResult(id, response));
                    });
                } catch (const std::exception& e) { emit(rpcError(id, -32603, e.what())); }
                item->done.store(true);
            });
        } else emit(rpcError(id, -32601, "Method not found"));
    };
    std::string partial; char buffer[8192]; DWORD count = 0; int result = 0;
    while (ReadFile(input, buffer, sizeof(buffer), &count, nullptr) && count) {
        partial.append(buffer, count);
        size_t from = 0, end;
        while ((end = partial.find('\n', from)) != std::string::npos) {
            if (end - from > kMessageLimit) { emit(rpcError(nullptr, -32600, "Request too large")); result = 2; break; }
            std::string line = partial.substr(from, end - from); from = end + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) { try { handle(line); } catch (const std::exception&) { emit(rpcError(nullptr, -32600, "Invalid request shape")); } }
        }
        if (result) break;
        if (from) partial.erase(0, from);
        if (partial.size() > kMessageLimit) { emit(rpcError(nullptr, -32600, "Request too large")); result = 2; break; }
    }
    for (auto& active : pending) SetEvent(active->stop.value);
    // Join explicitly: worker captures its own shared_ptr, so destruction alone
    // could otherwise run Pending's destructor on that worker and join itself.
    for (auto& active : pending) if (active->thread.joinable()) active->thread.join();
    pending.clear(); return result;
}
} // namespace prefab_ai
