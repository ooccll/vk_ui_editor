#include "svn_commit.h"
#include <windows.h>
#include <objidl.h>
#include <xmllite.h>
#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>
#include <future>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <optional>
#ifdef SVN_COMMIT_TEST_METRICS
#include "tests/svn_metrics.h"
#endif

namespace svn_commit {
namespace {
std::wstring wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    if (!s.empty() && !n) throw std::runtime_error("无效 UTF-8 参数");
    std::wstring result(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), result.data(), n); return result;
}
std::string utf8(const wchar_t* s, size_t n) {
    int size = WideCharToMultiByte(CP_UTF8, 0, s, int(n), nullptr, 0, nullptr, nullptr);
    std::string result(size, 0); WideCharToMultiByte(CP_UTF8, 0, s, int(n), result.data(), size, nullptr, nullptr); return result;
}
std::wstring quote(const std::wstring& s) {
    std::wstring out = L"\""; size_t slashes = 0;
    for (auto c : s) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(slashes * (c == L'"' ? 2 : 1), L'\\'); slashes = 0;
        if (c == L'"') out += L'\\'; out += c;
    }
    out.append(slashes * 2, L'\\'); return out + L'"';
}
// TortoiseProc parses its raw command line, not CommandLineToArgvW output.
// Quote only the value after ':'; its parser does not unescape backslashes.
std::wstring tortoisePathOption(const wchar_t* key, const std::wstring& value) {
    if (value.find_first_of(L"\"\r\n") != std::wstring::npos)
        throw std::runtime_error("TortoiseSVN 路径参数包含无效字符");
    return std::wstring(L"/") + key + L":\"" + value + L"\"";
}
struct Handle {
    HANDLE h = nullptr;
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
struct Attributes {
    std::vector<unsigned char> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST value = nullptr;
    ~Attributes() { if (value) DeleteProcThreadAttributeList(value); }
};
struct ProcessResult { DWORD code = 0; std::string out, error; };
ProcessResult run(const Tools& tools, const std::vector<std::string>& args, unsigned timeout = 180000) {
    checkCancelled(tools.cancel);
    checkCancelled(tools.abort);
    const bool readOnly = !args.empty() && (args.front() == "info" || args.front() == "status");
    const auto& exe = tools.svn;
    timeout = std::max(1u, std::min(timeout, tools.timeoutMs));
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    Handle outRead, outWrite, errRead, errWrite, input, process, thread;
    if (!CreatePipe(&outRead.h, &outWrite.h, &sa, 0) || !CreatePipe(&errRead.h, &errWrite.h, &sa, 0))
        throw std::runtime_error("无法创建 SVN 输出管道");
    SetHandleInformation(outRead.h, HANDLE_FLAG_INHERIT, 0); SetHandleInformation(errRead.h, HANDLE_FLAG_INHERIT, 0);
    input.h = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    if (input.h == INVALID_HANDLE_VALUE) throw std::runtime_error("无法创建 SVN 输入句柄");
    // Concurrent children must not inherit one another's pipe write handles.
    Attributes attributes; SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes); attributes.storage.resize(bytes);
    auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.storage.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) throw std::runtime_error("无法初始化 SVN 进程属性");
    attributes.value = list;
    HANDLE handles[] = {outWrite.h, errWrite.h, input.h};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr))
        throw std::runtime_error("无法设置 SVN 进程句柄");
    STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof(si); si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdOutput = outWrite.h; si.StartupInfo.hStdError = errWrite.h; si.StartupInfo.hStdInput = input.h;
    si.lpAttributeList = list;
    std::wstring command = quote(exe.wstring());
    for (const auto& a : args) command += L" " + quote(wide(a));
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
        nullptr, nullptr, &si.StartupInfo, &pi))
        throw std::runtime_error("无法启动 SVN，Win32 错误：" + std::to_string(GetLastError()));
    process.h = pi.hProcess; thread.h = pi.hThread;
#ifdef SVN_COMMIT_TEST_METRICS
    svn_test::ProcessProbe probe(args);
#endif
    CloseHandle(outWrite.h); outWrite.h = nullptr; CloseHandle(errWrite.h); errWrite.h = nullptr;
    ProcessResult result; auto start = GetTickCount64();
    auto drain = [](HANDLE pipe, std::string& text) {
        DWORD count = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &count, nullptr) || !count) return false;
        char buffer[8192]; DWORD got = 0;
        if (ReadFile(pipe, buffer, std::min<DWORD>(count, sizeof(buffer)), &got, nullptr)) text.append(buffer, got);
        return got != 0;
    };
    while (true) {
        if (readOnly && ((tools.cancel && tools.cancel->load()) || (tools.abort && tools.abort->load()))) {
            TerminateProcess(process.h, 1); WaitForSingleObject(process.h, INFINITE);
            throw Cancelled();
        }
        bool read = drain(outRead.h, result.out); read = drain(errRead.h, result.error) || read;
        if (GetTickCount64() - start > timeout || result.out.size() + result.error.size() > 64 * 1024 * 1024) {
            TerminateProcess(process.h, 1); WaitForSingleObject(process.h, 5000);
            throw std::runtime_error("SVN 查询超时或输出超过限制");
        }
        if (!read && WaitForSingleObject(process.h, 10) == WAIT_OBJECT_0) {
            if (drain(outRead.h, result.out) || drain(errRead.h, result.error)) continue;
            break;
        }
    }
    GetExitCodeProcess(process.h, &result.code);
    // Old Windows SVN installations emit diagnostics in the local ANSI code page.
    if (!result.error.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, result.error.data(), int(result.error.size()), nullptr, 0)) {
        int n = MultiByteToWideChar(CP_ACP, 0, result.error.data(), int(result.error.size()), nullptr, 0);
        std::wstring decoded(n, 0); MultiByteToWideChar(CP_ACP, 0, result.error.data(), int(result.error.size()), decoded.data(), n);
        result.error = utf8(decoded.data(), decoded.size());
    }
    return result;
}
struct Xml {
    std::string name, text;
    std::map<std::string, std::string> attrs;
    std::vector<Xml> children;
    const Xml& child(const std::string& n) const {
        for (const auto& c : children) if (c.name == n) return c;
        static const Xml empty; return empty;
    }
    std::string attr(const std::string& n) const { auto i = attrs.find(n); return i == attrs.end() ? "" : i->second; }
};
template<class T> struct ComPtr { T* p = nullptr; ~ComPtr() { if (p) p->Release(); } };
Xml parseXml(const std::string& body, const Cancellation& cancel = {}) {
    // Use the system XML reader, including entity decoding and strict malformed-input checks.
    static HMODULE lib = LoadLibraryW(L"xmllite.dll");
    using Create = HRESULT (WINAPI*)(REFIID, void**, IMalloc*);
    auto create = lib ? reinterpret_cast<Create>(GetProcAddress(lib, "CreateXmlReader")) : nullptr;
    ComPtr<IXmlReader> reader; ComPtr<IStream> stream;
    const IID readerId = {0x7279fc81, 0x709d, 0x4095, {0xb6, 0x3d, 0x69, 0xfe, 0x4b, 0x0d, 0x90, 0x30}};
    if (!create || FAILED(create(readerId, reinterpret_cast<void**>(&reader.p), nullptr)) ||
        FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream.p))) throw std::runtime_error("无法创建 SVN XML 解析器");
    ULONG written; stream.p->Write(body.data(), ULONG(body.size()), &written);
    LARGE_INTEGER zero{}; stream.p->Seek(zero, STREAM_SEEK_SET, nullptr);
    reader.p->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit);
    if (FAILED(reader.p->SetInput(stream.p))) throw std::runtime_error("SVN XML 输入无效");
    Xml root; std::vector<Xml*> stack{&root}; XmlNodeType type; HRESULT hr;
    while ((hr = reader.p->Read(&type)) == S_OK) {
        checkCancelled(cancel);
        const wchar_t* text = nullptr; UINT length = 0;
        if (type == XmlNodeType_Element) {
            reader.p->GetLocalName(&text, &length);
            stack.back()->children.push_back({}); auto* node = &stack.back()->children.back(); node->name = utf8(text, length);
            const bool empty = reader.p->IsEmptyElement();
            if (reader.p->MoveToFirstAttribute() == S_OK) do {
                reader.p->GetLocalName(&text, &length); auto key = utf8(text, length);
                reader.p->GetValue(&text, &length); node->attrs[key] = utf8(text, length);
            } while (reader.p->MoveToNextAttribute() == S_OK);
            reader.p->MoveToElement(); if (!empty) stack.push_back(node);
        } else if (type == XmlNodeType_EndElement) {
            if (stack.size() <= 1) throw std::runtime_error("SVN XML 结构无效"); stack.pop_back();
        } else if (type == XmlNodeType_Text || type == XmlNodeType_CDATA || type == XmlNodeType_Whitespace) {
            reader.p->GetValue(&text, &length); stack.back()->text += utf8(text, length);
        }
    }
    if (FAILED(hr) || stack.size() != 1 || root.children.size() != 1) throw std::runtime_error("SVN XML 输出无法解析");
    return root.children.front();
}
std::string target(const fs::path& p) { return fs::absolute(p).u8string() + "@"; }
struct Info { std::string repo, url; };
std::optional<Info> exactInfo(const Tools& tools, const fs::path& p) {
        const auto r = run(tools, {"info", "--xml", "--non-interactive", target(p)}, 45000);
        if (!r.code) {
            const auto xml = parseXml(r.out, tools.cancel); const auto& entry = xml.child("entry");
            const auto& repo = entry.child("repository");
            if (!repo.child("uuid").text.empty()) return Info{repo.child("uuid").text + "|" + repo.child("root").text,
                entry.child("url").text};
        } else if (r.error.find("W155010") == std::string::npos && r.error.find("E155007") == std::string::npos &&
                   r.error.find("W155007") == std::string::npos && r.error.find("E200009") == std::string::npos)
            throw std::runtime_error("SVN info 失败：" + p.u8string() + "；" + r.error);
    return std::nullopt;
}
using Status = FileStatus;
void entries(const Xml& xml, std::vector<Status>& out, const Cancellation& cancel) {
    checkCancelled(cancel);
    if (xml.name == "entry") {
        const auto& status = xml.child("wc-status");
        if (!status.name.empty()) out.push_back({fs::u8path(xml.attr("path")), status.attr("item"), status.attr("props"), status.attr("tree-conflicted") == "true"});
    }
    for (const auto& c : xml.children) entries(c, out, cancel);
}
std::vector<Status> status(const Tools& tools, const fs::path& p, bool recursive) {
    auto r = run(tools, {"status", "--xml", "--non-interactive", "--depth", recursive ? "infinity" : "empty", target(p)});
    if (r.error.find("W155007") != std::string::npos || r.error.find("E155007") != std::string::npos)
        throw std::runtime_error("路径不在 SVN 工作副本：" + p.u8string());
    if (r.code) throw std::runtime_error("SVN status 失败：" + p.u8string() + "；" + r.error);
    std::vector<Status> out; entries(parseXml(r.out, tools.cancel), out, tools.cancel);
    if (out.empty() && r.error.find("W155010") != std::string::npos) out.push_back({p, "unversioned", "none"});
    else if (!r.error.empty()) throw std::runtime_error("SVN status 警告：" + p.u8string() + "；" + r.error);
    return out;
}
bool changed(const Status& s) {
    static const std::set<std::string> items{"modified", "added", "replaced", "conflicted", "unversioned", "deleted", "missing"};
    return items.count(s.item) || s.props == "modified" || s.props == "conflicted";
}
// Exactly eight workers per preparation task; the same pool serves every read phase.
class ReadPool {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::function<void()>> queue;
    std::vector<std::thread> workers;
    bool closing = false;
public:
    ReadPool() {
        try {
            for (int i = 0; i < 8; ++i) workers.emplace_back([this] {
                while (true) {
                    std::function<void()> work;
                    { std::unique_lock<std::mutex> lock(mutex); wake.wait(lock, [&] { return closing || !queue.empty(); });
                      if (closing && queue.empty()) return;
                      work = std::move(queue.front()); queue.pop_front(); }
                    work();
                }
            });
        } catch (...) { close(); throw; }
    }
    void close() {
        { std::lock_guard<std::mutex> lock(mutex); closing = true; } wake.notify_all();
        for (auto& worker : workers) if (worker.joinable()) worker.join();
    }
    ~ReadPool() { close(); }
    template<class F> void each(size_t count, const Tools& tools, F work) {
        std::mutex errorMutex; std::exception_ptr firstError;
        std::vector<std::future<void>> pending;
        try {
            for (size_t i = 0; i < count; ++i) {
                auto task = std::make_shared<std::packaged_task<void()>>([&, i] {
                    if (tools.abort->load()) return;
                    try { checkCancelled(tools.cancel); work(i); }
                    catch (...) {
                        std::lock_guard<std::mutex> lock(errorMutex);
                        if (!firstError) firstError = std::current_exception();
                        tools.abort->store(true);
                    }
                });
                pending.push_back(task->get_future());
                { std::lock_guard<std::mutex> lock(mutex); queue.push_back([task] { (*task)(); }); }
                wake.notify_one();
            }
        } catch (...) {
            { std::lock_guard<std::mutex> lock(errorMutex); if (!firstError) firstError = std::current_exception(); }
            tools.abort->store(true);
        }
        for (auto& f : pending) f.wait();
        if (firstError) std::rethrow_exception(firstError);
        checkCancelled(tools.cancel);
    }
};
template<class T> class QueryCache {
    std::mutex mutex;
    std::map<std::string, std::shared_future<T>> values;
public:
    template<class F> T get(const std::string& key, F compute) {
        std::shared_future<T> future;
        std::shared_ptr<std::promise<T>> owner;
        { std::lock_guard<std::mutex> lock(mutex);
          auto found = values.find(key);
          if (found != values.end()) future = found->second;
          else { owner = std::make_shared<std::promise<T>>(); future = owner->get_future().share(); values.emplace(key, future); } }
        if (owner) {
            try { owner->set_value(compute()); } catch (...) { owner->set_exception(std::current_exception()); }
        }
        return future.get();
    }
    // Called only in the serial write phase, after all read jobs have joined.
    void erase(const std::string& key) { std::lock_guard<std::mutex> lock(mutex); values.erase(key); }
};
struct Queries {
    Tools tools;
    ReadPool pool;
    QueryCache<std::string> paths;
    QueryCache<std::vector<Status>> statuses;
    QueryCache<std::optional<Info>> infos;
    explicit Queries(const Tools& input) : tools(input) { tools.abort = std::make_shared<std::atomic<bool>>(false); }
    std::string key(const fs::path& p) {
        return paths.get(fs::absolute(p).lexically_normal().generic_u8string(), [&] { return pathKey(p); });
    }
    std::vector<Status> state(const fs::path& p, bool recursive = false) {
        checkCancelled(tools.cancel); checkCancelled(tools.abort);
        return statuses.get(key(p) + (recursive ? "|recursive" : "|empty"), [&] { return status(tools, p, recursive); });
    }
    Info info(const fs::path& original) {
        const auto originalKey = key(original);
        for (auto p = fs::absolute(original); !p.empty();) {
            checkCancelled(tools.cancel); checkCancelled(tools.abort);
            const auto k = key(p);
            const auto found = infos.get(k, [&] { return exactInfo(tools, p); });
            if (found) return {found->repo, k == originalKey ? found->url : ""};
            const auto parent = p.parent_path(); if (parent == p) break; p = parent;
        }
        throw std::runtime_error("路径不在 SVN 工作副本：" + original.u8string());
    }
    void added(const fs::path& path) {
        for (auto p = fs::absolute(path); !p.empty();) {
            const auto k = key(p); infos.erase(k); statuses.erase(k + "|empty"); statuses.erase(k + "|recursive");
            const auto parent = p.parent_path(); if (parent == p) break; p = parent;
        }
    }
};
class CheckProgress {
    Progress callback;
    std::mutex mutex;
    size_t done = 0, total;
    ULONGLONG last = 0;
    void report() { if (callback) callback("已检查 " + std::to_string(done) + " / " + std::to_string(total)); last = GetTickCount64(); }
public:
    CheckProgress(const Progress& cb, size_t n) : callback(cb), total(n) { report(); }
    void completed() {
        std::lock_guard<std::mutex> lock(mutex); ++done;
        if (done == total || GetTickCount64() - last >= 100) report();
    }
};
fs::path search(const wchar_t* name) {
    wchar_t buffer[32768]; auto n = SearchPathW(nullptr, name, nullptr, 32768, buffer, nullptr);
    return n && n < 32768 ? fs::path(buffer) : fs::path();
}
fs::path tempDirectory() {
    wchar_t root[32768], name[MAX_PATH];
    if (!GetTempPathW(32768, root) || !GetTempFileNameW(root, L"vks", 0, name)) throw std::runtime_error("无法创建 SVN 临时文件");
    DeleteFileW(name);
    if (!CreateDirectoryW(name, nullptr)) throw std::runtime_error("无法创建 SVN 临时目录");
    return fs::path(name);
}
void write(const fs::path& p, const std::string& s) {
    std::ofstream out(p, std::ios::binary); out.write(s.data(), s.size());
    if (!out) throw std::runtime_error("无法写入 SVN 清单：" + p.u8string());
}
}
fs::path findTortoise() {
    auto path = search(L"TortoiseProc.exe");
    if (!path.empty()) return path;
    for (const auto* env : {L"ProgramFiles", L"ProgramFiles(x86)"}) {
        wchar_t buffer[32768]; auto n = GetEnvironmentVariableW(env, buffer, 32768);
        if (!n || n >= 32768) continue;
        auto candidate = fs::path(buffer) / "TortoiseSVN" / "bin" / "TortoiseProc.exe";
        if (fs::is_regular_file(candidate)) return candidate;
    }
    return {};
}
std::vector<fs::path> updateTargets(const fs::path& gameRoot, bool dx) {
    const auto root = gameRoot.lexically_normal();
    if (dx) return {root / "Tools/CocosCreator/project_hd", root / "Tools/CocosCreator/engine", root / "JX3Native/ui"};
    return {
        root / L"tools" / L"CocosCreator" / L"project",
        root / L"tools" / L"CocosCreator" / L"engine",
        root / L"client" / L"mui",
        root / L"client" / L"ui" / L"Scheme",
        root / L"client" / L"ui" / L"Script" / L"common",
    };
}
std::vector<fs::path> commitTargets(const fs::path& gameRoot, bool dx) {
    const auto root = gameRoot.lexically_normal();
    if (dx) {
        const auto project = root / "Tools/CocosCreator/project_hd";
        const auto engine = project.parent_path() / "engine";
        std::vector<fs::path> targets{project / "assets"};
        for (const auto* atlas : {"UIAtlas", "UIAtlas2"})
            if (fs::is_directory(project / atlas)) targets.push_back(project / atlas);
        for (const auto& item : {project / "packages", project / "Tools", engine / "cocos2d", engine / "editor",
                                 engine / "modules.json", root / "JX3Native/ui"}) targets.push_back(item);
        return targets;
    }
    const auto project = root / L"tools" / L"CocosCreator" / L"project";
    const auto engine = root / L"tools" / L"CocosCreator" / L"engine";
    return {
        project / L"assets",
        project / L"UIAtlas",
        project / L"UIAtlas2",
        project / L"packages",
        project / L"Tools",
        engine / L"cocos2d",
        engine / L"editor",
        engine / L"modules.json",
        root / L"client" / L"mui",
        root / L"client" / L"ui" / L"Script" / L"common",
        root / L"client" / L"ui" / L"Scheme",
    };
}
static void launchDirectoryAction(const Tools& tools, const std::vector<fs::path>& targets, bool commit) {
    if (tools.tortoise.empty()) throw std::runtime_error("未找到 TortoiseProc.exe，请安装 TortoiseSVN");
    std::wstring joined;
    for (const auto& p : targets) {
        if (!joined.empty()) joined += L'*';
        joined += fs::absolute(p).wstring();
    }
    std::wstring command = quote(tools.tortoise.wstring()) +
        (commit ? L" /command:commit " : L" /command:update ") + tortoisePathOption(L"path", joined);
    if (commit) command += L" /logmsg:\"\" /closeonend:0";
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if (!CreateProcessW(tools.tortoise.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        throw std::runtime_error("无法启动 TortoiseSVN，Win32 错误：" + std::to_string(GetLastError()));
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
}
void launchUpdate(const Tools& tools, const std::vector<fs::path>& targets) {
    launchDirectoryAction(tools, targets, false);
}
void launchDirectoryCommit(const Tools& tools, const std::vector<fs::path>& targets) {
    launchDirectoryAction(tools, targets, true);
}
fs::path findSvn() {
    Tools tools; tools.svn = search(L"svn.exe");
    for (const auto* env : {L"ProgramFiles", L"ProgramFiles(x86)"}) {
        wchar_t buffer[32768]; auto n = GetEnvironmentVariableW(env, buffer, 32768);
        if (!n || n >= 32768) continue;
        for (const auto* vendor : {L"TortoiseSVN", L"SlikSvn", L"VisualSVN"}) {
            auto p = fs::path(buffer) / vendor / "bin" / "svn.exe";
            if (tools.svn.empty() && fs::is_regular_file(p)) tools.svn = p;
        }
    }
    if (tools.svn.empty()) throw std::runtime_error("未找到 svn.exe，请安装 SVN 命令行工具");
    return tools.svn;
}
std::vector<FileStatus> directoryStatus(const Tools& tools, const fs::path& directory) {
    const auto r = run(tools, {"status", "--xml", "--verbose", "--no-ignore", "--ignore-externals",
        "--non-interactive", "--depth", "files", target(directory)});
    if (r.code || !r.error.empty()) throw std::runtime_error("SVN status 失败：" + directory.u8string() + "；" + r.error);
    std::vector<FileStatus> out;
    entries(parseXml(r.out, tools.cancel), out, tools.cancel);
    const auto root = pathKey(directory);
    const auto found = std::find_if(out.begin(), out.end(), [&](const FileStatus& s) { return pathKey(s.path) == root; });
    if (found == out.end() || found->item == "unversioned" || found->item == "ignored")
        throw std::runtime_error("目录未纳入 SVN：" + directory.u8string());
    return out;
}
Tools findTools() {
    Tools tools; tools.svn = findSvn(); tools.tortoise = findTortoise();
    if (tools.tortoise.empty()) throw std::runtime_error("未找到 TortoiseProc.exe，请安装 TortoiseSVN");
    return tools;
}
std::vector<CommitGroup> prepare(const Tools& tools, const Candidates& candidates, std::vector<std::string>& log, const Progress& progress) {
    checkCancelled(tools.cancel);
    Queries q(tools);
    std::map<std::string, std::pair<fs::path, bool>> unique;
    for (const auto& p : candidates.files) unique.emplace(q.key(p), std::make_pair(fs::absolute(p), false));
    for (const auto& p : candidates.directories) unique[q.key(p)] = {fs::absolute(p), true};
    std::vector<std::pair<fs::path, bool>> targets;
    for (const auto& [key, task] : unique) targets.push_back(task);
    std::vector<std::vector<Status>> checked(targets.size());
    CheckProgress counter(progress, targets.size());
    q.pool.each(targets.size(), q.tools, [&](size_t i) {
        const auto& [path, recursive] = targets[i];
        for (const auto& state : q.state(path, recursive)) if (changed(state)) {
            checkCancelled(q.tools.cancel); checkCancelled(q.tools.abort);
            checked[i].push_back(state);
            if (state.item == "unversioned" && fs::is_directory(state.path)) {
                for (fs::recursive_directory_iterator it(state.path), end; it != end; ++it) {
                    checkCancelled(q.tools.cancel); checkCancelled(q.tools.abort);
                    if (it->path().filename() == ".svn" || it->is_symlink()) { if (it->is_directory()) it.disable_recursion_pending(); continue; }
                    checked[i].push_back({it->path(), "unversioned", "none"});
                }
            }
        }
        counter.completed();
    });
    std::map<std::string, Status> changes;
    for (const auto& batch : checked) for (const auto& state : batch) changes[q.key(state.path)] = state;
    std::vector<Status> changedPaths;
    for (const auto& [key, state] : changes) changedPaths.push_back(state);
    if (changedPaths.empty()) return {};
    if (progress) progress("正在整理提交信息…");
    std::vector<Info> repositories(changedPaths.size());
    // Validate every changed path before performing any additions. Unchanged paths
    // need no info call; status already rejects a non-working-copy warning.
    q.pool.each(changedPaths.size(), q.tools, [&](size_t i) { repositories[i] = q.info(changedPaths[i].path); });
    std::map<std::string, std::map<std::string, fs::path>> grouped;
    auto addTarget = [&](const fs::path& p, const std::string& repo) { grouped[repo][q.key(p)] = p; };
    bool addingReported = false;
    for (size_t i = 0; i < changedPaths.size(); ++i) {
        checkCancelled(q.tools.cancel);
        const auto& state = changedPaths[i]; const auto& repo = repositories[i].repo;
        if (state.item == "unversioned") {
            if (!addingReported && progress) progress("正在添加未入库文件…");
            addingReported = true;
            auto r = run(q.tools, {"add", "--parents", "--depth", "empty", "--force", target(state.path)}, 45000);
            if (r.code) throw std::runtime_error("SVN Add 失败：" + state.path.u8string() + "；" + r.error);
            q.added(state.path);
            for (auto parent = state.path.parent_path(); !parent.empty() && parent != parent.parent_path(); parent = parent.parent_path()) {
                const auto parents = q.state(parent);
                if (parents.empty() || parents.front().item != "added") break;
                addTarget(parent, repo);
                const auto meta = fs::path(parent.wstring() + L".meta");
                if (fs::is_regular_file(meta)) {
                    const auto metaState = q.state(meta);
                    if (!metaState.empty() && changed(metaState.front())) {
                        if (metaState.front().item == "unversioned") {
                            r = run(q.tools, {"add", "--depth", "empty", target(meta)}, 45000);
                            if (r.code) throw std::runtime_error("SVN Add 元数据失败：" + meta.u8string() + "；" + r.error);
                            q.added(meta);
                        }
                        addTarget(meta, repo);
                    }
                }
            }
        }
        addTarget(state.path, repo);
    }
    if (addingReported && progress) progress("正在整理提交信息…");
    std::vector<fs::path> messagePaths;
    for (const auto& [repo, paths] : grouped) for (const auto& [key, p] : paths) messagePaths.push_back(p);
    std::vector<std::string> urls(messagePaths.size());
    q.pool.each(messagePaths.size(), q.tools, [&](size_t i) {
        auto info = q.info(messagePaths[i]); // Cached for unchanged metadata; refreshed after Add.
        urls[i] = info.url.empty() ? "Svn_Add后才能显示URL:" + messagePaths[i].u8string() : info.url;
    });
    std::vector<CommitGroup> result; size_t url = 0;
    for (const auto& [repo, paths] : grouped) {
        CommitGroup group; group.repository = repo;
        for (const auto& [key, path] : paths) {
            group.paths.push_back(path); group.message += urls[url++] + "\n";
            log.push_back("待提交：" + path.u8string());
        }
        result.push_back(std::move(group));
    }
    checkCancelled(tools.cancel); return result;
}

void launch(const Tools& tools, const std::vector<CommitGroup>& groups) {
    for (const auto& group : groups) {
        checkCancelled(tools.cancel);
        auto dir = tempDirectory();
        try {
            auto list = dir / "paths.txt", message = dir / "message.txt";
            // TortoiseSVN requires UTF-16LE without a BOM, one absolute path per line.
            std::wstring paths;
            for (const auto& p : group.paths) paths += fs::absolute(p).wstring() + L"\n";
            std::string bytes(reinterpret_cast<const char*>(paths.data()), paths.size() * sizeof(wchar_t));
            write(list, bytes); write(message, group.message);
            std::wstring command = quote(tools.tortoise.wstring()) + L" /command:commit " + tortoisePathOption(L"pathfile", list.wstring()) +
                L" /deletepathfile " + tortoisePathOption(L"logmsgfile", message.wstring());
            STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
            if (!CreateProcessW(tools.tortoise.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
                throw std::runtime_error("无法启动 TortoiseSVN，Win32 错误：" + std::to_string(GetLastError()));
            CloseHandle(pi.hThread);
            std::thread([process = pi.hProcess, dir] {
                WaitForSingleObject(process, INFINITE); CloseHandle(process);
                std::error_code ec; fs::remove_all(dir, ec);
            }).detach();
        } catch (...) { std::error_code ec; fs::remove_all(dir, ec); throw; }
    }
}
}
