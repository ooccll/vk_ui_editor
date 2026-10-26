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
struct Handle {
    HANDLE h = nullptr;
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
struct ProcessResult { DWORD code = 0; std::string out, error; };
ProcessResult run(const Tools& tools, const std::vector<std::string>& args, unsigned timeout = 180000) {
    checkCancelled(tools.cancel);
    const bool readOnly = !args.empty() && (args.front() == "info" || args.front() == "status");
    const auto& exe = tools.svn;
    timeout = std::max(1u, std::min(timeout, tools.timeoutMs));
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    Handle outRead, outWrite, errRead, errWrite, process, thread;
    if (!CreatePipe(&outRead.h, &outWrite.h, &sa, 0) || !CreatePipe(&errRead.h, &errWrite.h, &sa, 0))
        throw std::runtime_error("无法创建 SVN 输出管道");
    SetHandleInformation(outRead.h, HANDLE_FLAG_INHERIT, 0); SetHandleInformation(errRead.h, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = outWrite.h; si.hStdError = errWrite.h; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    std::wstring command = quote(exe.wstring());
    for (const auto& a : args) command += L" " + quote(wide(a));
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        throw std::runtime_error("无法启动 SVN，Win32 错误：" + std::to_string(GetLastError()));
    process.h = pi.hProcess; thread.h = pi.hThread;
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
        if (readOnly && tools.cancel && tools.cancel->load()) {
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
Info info(const Tools& tools, fs::path p) {
    const auto original = p;
    while (!p.empty()) {
        const auto r = run(tools, {"info", "--xml", "--non-interactive", target(p)}, 45000);
        if (!r.code) {
            const auto xml = parseXml(r.out, tools.cancel); const auto& entry = xml.child("entry");
            const auto& repo = entry.child("repository");
            if (!repo.child("uuid").text.empty()) return {repo.child("uuid").text + "|" + repo.child("root").text,
                entry.child("url").text};
        } else if (r.error.find("W155010") == std::string::npos && r.error.find("E155007") == std::string::npos &&
                   r.error.find("W155007") == std::string::npos && r.error.find("E200009") == std::string::npos)
            throw std::runtime_error("SVN info 失败：" + p.u8string() + "；" + r.error);
        auto parent = p.parent_path(); if (parent == p) break; p = parent;
    }
    throw std::runtime_error("路径不在 SVN 工作副本：" + original.u8string());
}
struct Status { fs::path path; std::string item, props; };
void entries(const Xml& xml, std::vector<Status>& out, const Cancellation& cancel) {
    checkCancelled(cancel);
    if (xml.name == "entry") {
        const auto& status = xml.child("wc-status");
        if (!status.name.empty()) out.push_back({fs::u8path(xml.attr("path")), status.attr("item"), status.attr("props")});
    }
    for (const auto& c : xml.children) entries(c, out, cancel);
}
std::vector<Status> status(const Tools& tools, const fs::path& p, bool recursive) {
    auto r = run(tools, {"status", "--xml", "--non-interactive", "--depth", recursive ? "infinity" : "empty", target(p)});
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
Tools findTools() {
    Tools tools{search(L"svn.exe"), search(L"TortoiseProc.exe")};
    for (const auto* env : {L"ProgramFiles", L"ProgramFiles(x86)"}) {
        wchar_t buffer[32768]; auto n = GetEnvironmentVariableW(env, buffer, 32768);
        if (!n || n >= 32768) continue;
        for (const auto* vendor : {L"TortoiseSVN", L"SlikSvn", L"VisualSVN"}) {
            auto p = fs::path(buffer) / vendor / "bin" / "svn.exe";
            if (tools.svn.empty() && fs::is_regular_file(p)) tools.svn = p;
        }
        auto p = fs::path(buffer) / "TortoiseSVN" / "bin" / "TortoiseProc.exe";
        if (tools.tortoise.empty() && fs::is_regular_file(p)) tools.tortoise = p;
    }
    if (tools.svn.empty()) throw std::runtime_error("未找到 svn.exe，请安装 SVN 命令行工具");
    if (tools.tortoise.empty()) throw std::runtime_error("未找到 TortoiseProc.exe，请安装 TortoiseSVN");
    return tools;
}
std::vector<CommitGroup> prepare(const Tools& tools, const Candidates& candidates, std::vector<std::string>& log, const Progress& progress) {
    checkCancelled(tools.cancel);
    std::map<std::string, Status> changes;
    std::map<std::string, Info> infos;
    auto inspect = [&](const fs::path& p, bool recursive) {
        if (progress) progress("查询 SVN 状态：" + p.u8string());
        info(tools, p); // Reject paths outside a working copy before doing any svn add.
        for (const auto& s : status(tools, p, recursive)) if (changed(s)) {
            checkCancelled(tools.cancel);
            changes[pathKey(s.path)] = s;
            if (s.item == "unversioned" && fs::is_directory(s.path)) {
                for (fs::recursive_directory_iterator it(s.path), end; it != end; ++it) {
                    checkCancelled(tools.cancel);
                    if (it->path().filename() == ".svn" || it->is_symlink()) { if (it->is_directory()) it.disable_recursion_pending(); continue; }
                    changes[pathKey(it->path())] = {it->path(), "unversioned", "none"};
                }
            }
        }
    };
    for (const auto& p : candidates.files) inspect(p, false);
    for (const auto& p : candidates.directories) inspect(p, true);
    // Resolve every working copy first, so an invalid later candidate cannot cause partial additions.
    for (const auto& [key, s] : changes) infos[key] = info(tools, s.path);
    std::map<std::string, CommitGroup> groups;
    auto addTarget = [&](const fs::path& p, const std::string& repo) {
        auto& group = groups[repo]; group.repository = repo;
        if (std::none_of(group.paths.begin(), group.paths.end(), [&](const fs::path& q) { return pathKey(p) == pathKey(q); })) group.paths.push_back(p);
    };
    for (const auto& [key, s] : changes) {
        checkCancelled(tools.cancel);
        const auto& repo = infos.at(key).repo;
        if (s.item == "unversioned") {
            if (progress) progress("添加 SVN 文件及必要父目录：" + s.path.u8string());
            auto r = run(tools, {"add", "--parents", "--depth", "empty", "--force", target(s.path)}, 45000);
            if (r.code) throw std::runtime_error("SVN Add 失败：" + s.path.u8string() + "；" + r.error);
            log.push_back("SVN Add：" + s.path.u8string());
            for (auto parent = s.path.parent_path(); !parent.empty() && parent != parent.parent_path(); parent = parent.parent_path()) {
                const auto state = status(tools, parent, false);
                if (state.empty() || state.front().item != "added") break;
                addTarget(parent, repo);
                const auto meta = fs::path(parent.wstring() + L".meta");
                if (fs::is_regular_file(meta)) {
                    const auto metaState = status(tools, meta, false);
                    if (!metaState.empty() && changed(metaState.front())) {
                        if (metaState.front().item == "unversioned") {
                            r = run(tools, {"add", "--depth", "empty", target(meta)}, 45000);
                            if (r.code) throw std::runtime_error("SVN Add 元数据失败：" + meta.u8string() + "；" + r.error);
                        }
                        addTarget(meta, repo);
                    }
                }
            }
        }
        addTarget(s.path, repo);
    }
    std::vector<CommitGroup> result;
    for (auto& [repo, group] : groups) {
        std::sort(group.paths.begin(), group.paths.end(), [](const fs::path& a, const fs::path& b) { return pathKey(a) < pathKey(b); });
        for (const auto& p : group.paths) {
            auto r = run(tools, {"info", "--show-item", "url", "--non-interactive", target(p)}, 45000);
            std::string line = r.code ? "Svn_Add后才能显示URL:" + p.u8string() : r.out;
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (line.empty()) line = "Svn_Add后才能显示URL:" + p.u8string();
            group.message += line + "\n";
            log.push_back("待提交：" + p.u8string());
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
            std::wstring command = quote(tools.tortoise.wstring()) + L" /command:commit " + quote(L"/pathfile:" + list.wstring()) +
                L" /deletepathfile " + quote(L"/logmsgfile:" + message.wstring());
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
