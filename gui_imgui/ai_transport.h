#pragma once
#include "third_party/nlohmann/json.hpp"
#include <atomic>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace prefab_ai {
using Json = nlohmann::ordered_json;
enum class ReadResult { Line, Timeout, Closed };

// Returns a UTF-8 reason when `path` cannot be launched as a Windows program
// (wrong platform, truncated download, script shim, architecture mismatch).
// Empty when the file looks launchable, is a .cmd/.bat wrapper, or is unreadable.
std::string executableProblem(const std::string& path);

// All text is UTF-8. stdout and stderr are continuously drained independently.
// start/terminate are lifecycle operations; readLine/writeLine may run on a worker.
class HiddenProcess {
public:
    HiddenProcess();
    ~HiddenProcess();
    HiddenProcess(const HiddenProcess&) = delete;
    HiddenProcess& operator=(const HiddenProcess&) = delete;
    bool start(const std::string& exe, const std::vector<std::string>& args,
               const std::string& cwd, const std::map<std::string, std::string>& env,
               std::string& error);
    bool writeLine(const std::string& line, std::string& error);
    ReadResult readLine(std::string& line, unsigned timeoutMs);
    std::string takeStderr();
    bool running() const;
    int exitCode() const; // -1 while running or before start
    void terminate(); // kills the child process tree and drains remaining output
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct BridgeRequest {
    Json request;
    std::promise<Json> response;
    uint32_t clientPid = 0; // Obtained from the local pipe, never from JSON.
    // GUI must skip a cancelled request before accessing its target document.
    std::atomic<bool> cancelled{false};
    // Set only while the host is displaying a pending approval/question. This
    // suspends execution timeout; transport I/O and cancellation stay bounded.
    std::atomic<bool> waitingForUser{false};
    // True only after the MCP worker has forwarded the result to CLI stdout.
    std::atomic<bool> responseDelivered{false};
    uint64_t receivedAtTick = 0;
    std::atomic<uint64_t> deliveredAtTick{0};
    // GUI thread only: merge asynchronous polls into one logical tool call.
    size_t performanceIndex = size_t(-1);
    uint64_t firstDispatchTick = 0;
};

// Local, current-user-only named pipe. Never calls editor code off the GUI thread.
// takeRequest() is nonblocking; fulfill response on the GUI thread.
enum class BridgeAccess { Internal, External, Launcher };

class EditorBridge {
public:
    EditorBridge();
    ~EditorBridge();
    EditorBridge(const EditorBridge&) = delete;
    EditorBridge& operator=(const EditorBridge&) = delete;
    bool start(std::string& error, BridgeAccess access = BridgeAccess::Internal);
    const std::string& pipeName() const;
    const std::string& token() const;
    std::shared_ptr<BridgeRequest> takeRequest();
    void stop();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Call before GUI initialization when --ai-mcp-stdio is present.
// Reads/writes newline-delimited MCP JSON-RPC on inherited stdio, never a console.
std::string externalBridgePipe(uint32_t editorPid, BridgeAccess access);
int runMcpStdio(const std::string& pipe, const std::string& token, uint32_t editorPid = 0);
} // namespace prefab_ai
