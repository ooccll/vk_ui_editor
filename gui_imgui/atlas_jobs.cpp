#include "atlas_jobs.h"
#include "atlas_tool_install.h"
#include "atlas_console_process.h"
#include "asset_index.h"
#include "raster_image.h"
#include "sha256.h"
#include <windows.h>
#include <objbase.h>
#include <intrin.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cctype>
#include <fstream>
#include <memory>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <limits>

namespace atlas {
std::vector<std::string> javascriptKeys(const ordered_json& object);
namespace {
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle() = default;
    Handle(const Handle&) = delete;
};
std::string pathText(const fs::path& p) { return p.u8string(); }
void requireWritable(const fs::path& path) {
    if (isHdAtlasDestination(path)) throw std::runtime_error(kHdAtlasUnsupported);
}
fs::path withExtension(const fs::path& base, const std::string& extension) { return u8path(pathText(base) + extension); }
std::string read(const fs::path& p) {
    std::string data, error;
    if (!readFileBin(p, data, error)) throw std::runtime_error(error);
    return data;
}
void write(const fs::path& p, const std::string& data) {
    std::string error;
    if (!writeFileBin(p, data, error)) throw std::runtime_error(error);
}
fs::path normalized(const fs::path& p) { return fs::weakly_canonical(fs::absolute(p)); }
std::wstring key(const fs::path& p) {
    auto s = normalized(p).wstring();
    if (!s.empty()) CharLowerBuffW(s.data(), DWORD(s.size()));
    return s;
}
bool inside(const fs::path& p, const fs::path& root) {
    const auto a = key(p), b = key(root);
    return a == b || (a.size() > b.size() && a.compare(0, b.size(), b) == 0 &&
        (a[b.size()] == L'\\' || a[b.size()] == L'/'));
}
void cancelled(const std::atomic<bool>& cancel) {
    if (cancel.load()) throw std::runtime_error("任务已取消");
}
std::wstring environment(const wchar_t* name) {
    wchar_t buf[32768]; const auto n = GetEnvironmentVariableW(name, buf, 32768);
    return n && n < 32768 ? std::wstring(buf, n) : std::wstring();
}
struct RightClickRoot {
    // source is the canonical on-disk root accepted by AtlasPacker. outputRelative
    // is the path below the configured MUI directory where the packer publishes
    // the corresponding atlas files.  The assets/UIAtlas2 source tree has a
    // different logical output root from the historical UIAtlas trees.
    fs::path source, outputRelative;
};
struct Tools {
    fs::path root, atlasPacker, packer, encoder, indexDir, indexExe, indexOutput, mui;
    rightclick::Tool invocation;
    std::vector<RightClickRoot> rightClickRoots;
    std::vector<fs::path> allowed;
};
Tools tools(const std::string& currentProject = {}, bool pack = true) {
    Tools t;
    const auto override = isHdAtlasDestination(u8path(currentProject)) ? std::wstring{} : environment(L"PREFAB_PREVIEW_ATLAS_TOOLS");
    t.invocation = rightclick::discover(pack ? rightclick::Kind::Atlas : rightclick::Kind::Ktx,
        currentProject.empty() ? fs::path() : u8path(currentProject), fs::path(override));
    t.root = t.invocation.toolsRoot;
    t.atlasPacker = pack ? t.invocation.executable : normalized(t.root / "TexUnpacker/AtlasPacker.exe");
    const auto projectRoot = t.root.parent_path();
    const auto legacyRoot = projectRoot.parent_path() / "UIAtlas";
    const auto projectAtlas = projectRoot / "UIAtlas";
    const auto projectAtlas2 = projectRoot / "UIAtlas2";
    const auto assetsAtlas2 = projectRoot / "assets" / "UIAtlas2";
    // Prefer the Creator assets tree used by the atlas editor.  Keep all of the
    // old right-click layouts as fallbacks; junctions are canonicalized and
    // de-duplicated so a linked assets/UIAtlas2 does not create ambiguous maps.
    auto addRightClickRoot = [&](const fs::path& source, const fs::path& outputRelative) {
        if (!fs::is_directory(source)) return;
        const auto canonical = normalized(source);
        for (const auto& existing : t.rightClickRoots)
            if (key(existing.source) == key(canonical)) return;
        t.rightClickRoots.push_back({canonical, outputRelative});
    };
    addRightClickRoot(projectAtlas2, fs::path("UIAtlas2"));
    addRightClickRoot(assetsAtlas2, fs::path("UIAtlas2"));
    addRightClickRoot(legacyRoot, {});
    addRightClickRoot(projectAtlas, {});
    t.packer = t.root / "TexturePacker/bin/TexturePacker.exe";
    t.encoder = t.root / "Astcenc/astcenc-sse2.exe";
    // SSE2 runs on all supported x64 machines; use AVX2 only when the OS enables its state too.
    int cpu[4]{}; __cpuid(cpu, 1);
    if (IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE) && (cpu[2] & (1 << 29)) && (cpu[2] & (1 << 23)))
        t.encoder = t.root / "Astcenc/astcenc-avx2.exe";
    if (!fs::is_regular_file(t.encoder)) t.encoder = t.root / "Astcenc/astcenc-sse2.exe";
    t.indexDir = t.root / "SpriteNameToFile"; t.indexExe = t.indexDir / "SpriteNameToFile.exe";
    const auto ini = t.indexDir / "SpriteNameToFile.ini";
    if (fs::is_regular_file(ini)) {
        std::istringstream lines(read(ini)); std::string line; bool first = true;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (first && line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
            if (line.empty()) continue;
            const auto p = normalized(t.indexDir / u8path(line));
            if (first) { t.indexOutput = p / "UISpriteNameToFileTab.lua"; t.mui = p.parent_path().parent_path(); first = false; }
            else if ((p.filename() == "UIAtlas2" || p.filename() == "Resource") && fs::is_directory(p) && inside(p, t.mui)) t.allowed.push_back(p);
        }
    }
    return t;
}
void requireFile(const fs::path& p) {
    if (!fs::is_regular_file(p)) throw std::runtime_error("缺少工具文件：" + pathText(p));
}
struct Entry { fs::path source, relative; };
struct Prepared {
    Tools tools;
    bool rightClick = false;
    fs::path output, outputBase, sourceDirectory, assetRoot;
    std::vector<Entry> entries;
    std::vector<fs::path> targets, sourceTargets, writes, atlasMetaTargets;
    std::vector<std::array<fs::path, 2>> textureMetaTargets;
};
fs::path allowedRoot(const Tools& t, const fs::path& output, bool pack) {
    for (const auto& root : t.allowed)
        if ((pack || root.filename() == "Resource") && inside(output, root)) return root;
    return {};
}
bool png(const fs::path& p) { auto s = p.extension().wstring(); if (!s.empty()) CharLowerBuffW(s.data(), DWORD(s.size())); return s == L".png"; }
bool validName(const std::string& name) {
    if (name.empty()) return false;
    const auto wide = u8path(name).wstring();
    if (wide.size() > 240 || wide.back() == L'.' || wide.back() == L' ' || wide.find_first_of(L"<>:\"/\\|?*") != std::wstring::npos) return false;
    for (auto c : wide) if (c < 32) return false;
    auto stem = wide.substr(0, wide.find(L'.')); CharUpperBuffW(stem.data(), DWORD(stem.size()));
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" ||
        (stem.size() == 4 && (stem.substr(0, 3) == L"COM" || stem.substr(0, 3) == L"LPT") && stem[3] >= L'1' && stem[3] <= L'9')) return false;
    return true;
}
std::vector<Entry> collect(const Request& request) {
    std::vector<Entry> entries;
    std::set<std::wstring> sources;
    fs::path previousOutput;
    if (request.pack && !request.output.empty() && validName(request.name)) previousOutput = normalized(u8path(request.output) / u8path(request.name + ".png"));
    auto add = [&](const fs::path& source, fs::path relative) {
        if (!png(source)) return;
        const auto actual = normalized(source);
        if (!previousOutput.empty() && key(actual) == key(previousOutput)) return;
        if (sources.insert(key(actual)).second) entries.push_back({actual, request.pack ? actual.filename() : relative});
    };
    for (const auto& input : request.inputs) {
        const auto path = normalized(u8path(input));
        if (fs::is_directory(path)) {
            if (request.recursive) {
                for (auto it = fs::recursive_directory_iterator(path); it != fs::recursive_directory_iterator(); ++it) {
                    const auto& entry = *it;
                    const auto attributes = GetFileAttributesW(entry.path().c_str());
                    if (entry.is_symlink() || (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))) { it.disable_recursion_pending(); continue; }
                    if (entry.is_regular_file()) add(entry.path(), entry.path().lexically_relative(path));
                }
            } else for (const auto& entry : fs::directory_iterator(path)) if (entry.is_regular_file()) add(entry.path(), entry.path().filename());
        } else if (fs::is_regular_file(path) && png(path)) add(path, path.filename());
        else throw std::runtime_error("输入不是PNG或有效目录：" + input);
    }
    if (entries.empty()) throw std::runtime_error("没有找到待处理的PNG图片");
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.relative.native() < b.relative.native(); });
    std::map<std::wstring, fs::path> names;
    for (const auto& entry : entries) {
        auto relative = entry.relative; if (!request.pack) relative.replace_extension(".ktx");
        auto name = relative.wstring(); CharLowerBuffW(name.data(), DWORD(name.size()));
        const auto previous = names.find(name);
        if (previous != names.end()) throw std::runtime_error("输出名称冲突：" + pathText(previous->second) + " 和 " + pathText(entry.source));
        names.emplace(name, entry.source);
    }
    return entries;
}
Prepared prepare(const Request& request) {
    Prepared p; p.tools = tools(request.projectRoot.empty() ? request.textureProject : request.projectRoot, request.pack);
    if (!request.textureProject.empty() && (request.pack || request.rightClick))
        throw std::runtime_error("Texture 导入不能执行图集打包");
    p.rightClick = request.pack && request.rightClick;
    if (p.rightClick) {
        if (request.inputs.size() != 1) throw std::runtime_error("右键兼容打包必须选择一个图集源目录");
        requireFile(p.tools.atlasPacker); requireFile(p.tools.indexExe);
        if (p.tools.indexOutput.empty() || p.tools.mui.empty()) throw std::runtime_error("图集工具配置缺少有效的 MUI 或索引路径");
        p.sourceDirectory = normalized(u8path(request.inputs.front()));
        if (!fs::is_directory(p.sourceDirectory)) throw std::runtime_error("右键兼容打包的输入必须是目录");
        const RightClickRoot* sourceRoot = nullptr;
        for (const auto& candidate : p.tools.rightClickRoots) {
            if (inside(p.sourceDirectory, candidate.source) && key(p.sourceDirectory) != key(candidate.source)) {
                sourceRoot = &candidate;
                break;
            }
        }
        if (!sourceRoot) throw std::runtime_error("图集源目录必须位于右键工具的 UIAtlas2 根目录下，且不能直接选择根目录");
        const auto relative = p.sourceDirectory.lexically_relative(sourceRoot->source);
        // AtlasPacker publishes a source directory as a same-named file: the selected
        // directory itself is the atlas name, not a parent folder for its outputs.
        p.outputBase = normalized(p.tools.mui / sourceRoot->outputRelative / relative);
        p.output = p.outputBase.parent_path();
        if (!inside(p.output, p.tools.mui)) throw std::runtime_error("右键图集输出路径超出 MUI 根目录");
        for (const auto* ext : {".png", ".plist", ".json", ".ktx", ".png.meta", ".plist.meta", ".json.meta", ".ktx.meta"})
            p.targets.push_back(withExtension(p.outputBase, ext));
        Request collectRequest = request; collectRequest.rightClick = false; collectRequest.output.clear(); collectRequest.name.clear();
        p.entries = collect(collectRequest);
        if (p.entries.empty()) throw std::runtime_error("源目录中没有找到待处理的PNG图片");
        p.writes = p.targets;
        for (const auto& target : p.targets)
            if (fs::exists(target) && !fs::is_regular_file(target)) throw std::runtime_error("目标不是文件：" + pathText(target));
        if (!p.tools.mui.empty() && inside(p.outputBase, p.tools.mui / u8path("UIAtlas2")))
            p.assetRoot = normalized(p.tools.mui / u8path("UIAtlas2"));
        return p;
    }
    if (request.output.empty()) throw std::runtime_error("请选择保存目录");
    p.output = normalized(u8path(request.output));
    if (!fs::is_directory(p.output)) throw std::runtime_error("保存目录不存在：" + pathText(p.output));
    const bool textureImport = !request.textureProject.empty();
    if (textureImport && (request.pack || request.rightClick || !isTextureDirectory(request.textureProject, pathText(p.output))))
        throw std::runtime_error("Texture 导入只能保存到当前工程 client/mui/Texture 或其子目录");
    const auto gameRoot = textureImport ? u8path(textureRoot(request.textureProject)) : allowedRoot(p.tools, p.output, request.pack);
    if (textureImport || gameRoot.filename() == L"UIAtlas2") p.assetRoot = normalized(gameRoot);
    if (gameRoot.empty()) throw std::runtime_error(request.pack ?
        "图集只能保存到游戏 UIAtlas2、Resource 或其子目录" : "PNG转KTX只能保存到游戏 Resource 或其子目录");
    const auto project = p.tools.root.parent_path();
    const auto sourceRoot = textureImport ? normalized(gameRoot) : normalized(project / gameRoot.filename());
    if (!textureImport && (!inside(sourceRoot, project) || inside(sourceRoot, p.tools.mui)))
        throw std::runtime_error("切图根目录超出Creator工程范围");
    p.sourceDirectory = normalized(sourceRoot / p.output.lexically_relative(gameRoot));
    if (request.pack) {
        requireFile(p.tools.packer); requireFile(p.tools.indexExe);
        if (p.tools.indexOutput.empty() || p.tools.allowed.empty()) throw std::runtime_error("游戏索引配置缺少有效的 UIAtlas2 或 Resource 目录");
        if (!validName(request.name)) throw std::runtime_error("请输入有效的图集名称，不要包含路径或文件扩展名");
        p.outputBase = normalized(p.output / u8path(request.name));
        for (const auto* ext : {".png", ".plist", ".json", ".ktx"}) p.targets.push_back(withExtension(p.outputBase, ext));
        p.sourceDirectory = normalized(p.sourceDirectory / u8path(request.name));
    }
    if (!inside(p.sourceDirectory, sourceRoot)) throw std::runtime_error("切图保存目录超出Creator资源范围");
    requireFile(request.pack ? p.tools.encoder : p.tools.invocation.executable);
    p.entries = collect(request);
    for (auto& entry : p.entries) {
        auto relative = entry.relative; if (!request.pack) relative.replace_extension(".ktx");
        if (!request.pack) { const auto dest = normalized(p.output / relative); if (!inside(dest, p.output)) throw std::runtime_error("输出路径超出保存目录"); p.targets.push_back(dest); }
        const auto sourceTarget = normalized(p.sourceDirectory / entry.relative);
        if (!inside(sourceTarget, p.sourceDirectory)) throw std::runtime_error("切图路径超出保存目录");
        p.sourceTargets.push_back(sourceTarget);
        if (textureImport) {
            const std::array<fs::path, 2> metas = {normalized(withExtension(sourceTarget, ".meta")), normalized(withExtension(p.targets.back(), ".meta"))};
            for (const auto& meta : metas)
                if (!inside(meta, p.output)) throw std::runtime_error("META路径超出Texture保存目录");
            p.textureMetaTargets.push_back(metas);
        }
    }
    p.writes = p.targets;
    // Atlas output below the Creator assets tree also needs the four file META files.
    // Resource is a runtime-only directory and never receives Creator META.
    if (request.pack && !p.rightClick && gameRoot.filename() == L"UIAtlas2")
        for (const auto* ext : {".png.meta", ".plist.meta", ".json.meta", ".ktx.meta"})
            p.atlasMetaTargets.push_back(withExtension(p.outputBase, ext));
    for (size_t i = 0; i < p.entries.size(); ++i)
        if (key(p.entries[i].source) != key(p.sourceTargets[i])) p.writes.push_back(p.sourceTargets[i]);
    for (const auto& metas : p.textureMetaTargets) p.writes.insert(p.writes.end(), metas.begin(), metas.end());
    p.writes.insert(p.writes.end(), p.atlasMetaTargets.begin(), p.atlasMetaTargets.end());
    std::set<std::wstring> destinations, inputs;
    for (const auto& entry : p.entries) inputs.insert(key(entry.source));
    for (const auto& target : p.writes) {
        if (!destinations.insert(key(target)).second) throw std::runtime_error("输出名称冲突：" + pathText(target));
        if (inputs.count(key(target))) throw std::runtime_error("保存目标会覆盖另一张输入图片：" + pathText(target));
        if (fs::exists(target) && !fs::is_regular_file(target)) throw std::runtime_error("目标不是文件：" + pathText(target));
    }
    for (const auto& target : p.targets)
        if (!inside(target, p.output)) throw std::runtime_error("输出路径超出保存目录");
    return p;
}
ordered_json summary(const Prepared& p) {
    ordered_json result{{"ok", true}, {"count", p.entries.size()}, {"files", ordered_json::array()}, {"targets", ordered_json::array()}, {"existing", ordered_json::array()}, {"writes",ordered_json::array()}};
    for (const auto& entry : p.entries) result["files"].push_back(pathText(entry.source));
    result["source_directory"] = pathText(p.sourceDirectory);
    if (!p.tools.invocation.executable.empty()) {
        result["tool"] = pathText(p.tools.invocation.executable);
        result["installation_required"] = !p.tools.invocation.installed;
    }
    for (const auto& target : p.targets) result["targets"].push_back(pathText(target));
    for (const auto& target : p.sourceTargets) result["targets"].push_back(pathText(target));
    for (const auto& metas : p.textureMetaTargets)
        for (const auto& target : metas) result["targets"].push_back(pathText(target));
    for (const auto& target : p.atlasMetaTargets) result["targets"].push_back(pathText(target));
    std::set<std::wstring> automatic;
    for (const auto& target : p.atlasMetaTargets) automatic.insert(key(target));
    for (const auto& target : p.writes)
        if (fs::exists(target) && !automatic.count(key(target))) result["existing"].push_back(pathText(target));
    for (const auto& target : p.writes)result["writes"].push_back(pathText(target));
    return result;
}
std::wstring quote(const std::wstring& arg) {
    std::wstring out = L"\""; size_t slashes = 0;
    for (auto c : arg) { if (c == L'\\') { ++slashes; continue; } out.append(slashes * (c == L'"' ? 2 : 1), L'\\'); slashes = 0; if (c == L'"') out += L'\\'; out += c; }
    out.append(slashes * 2, L'\\'); return out + L"\"";
}
std::string textOutput(const std::string& bytes) {
    if (bytes.empty()) return {};
    UINT cp = CP_UTF8; auto n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, bytes.data(), int(bytes.size()), nullptr, 0);
    if (!n) { cp = 936; n = MultiByteToWideChar(cp, 0, bytes.data(), int(bytes.size()), nullptr, 0); }
    std::wstring wide(n, 0); if (n) MultiByteToWideChar(cp, 0, bytes.data(), int(bytes.size()), wide.data(), n);
    return fs::path(wide).u8string();
}
std::string process(const fs::path& executable, const std::vector<std::wstring>& args, const fs::path& cwd,
    const std::atomic<bool>& cancel, int timeoutMs = 120000) {
    cancelled(cancel); SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle pipe, writePipe, child, thread, job, input;
    if (!CreatePipe(&pipe.value, &writePipe.value, &attributes, 0)) throw std::runtime_error("无法创建任务管道");
    SetHandleInformation(pipe.value, HANDLE_FLAG_INHERIT, 0);
    input.value = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes, OPEN_EXISTING, 0, nullptr);
    job.value = CreateJobObjectW(nullptr, nullptr); JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) throw std::runtime_error("无法创建进程任务");
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = startup.hStdError = writePipe.value; startup.hStdInput = input.value;
    std::wstring command = quote(executable.wstring()); for (const auto& arg : args) command += L" " + quote(arg);
    if (command.size() >= 32760) throw std::runtime_error("命令行过长");
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
        nullptr, cwd.c_str(), &startup, &info)) throw std::runtime_error("无法启动 " + pathText(executable) + "（Win32 " + std::to_string(GetLastError()) + "）");
    child.value = info.hProcess; thread.value = info.hThread;
    if (!AssignProcessToJobObject(job.value, child.value)) { TerminateProcess(child.value, 1); WaitForSingleObject(child.value, 5000); throw std::runtime_error("无法管理任务进程"); }
    struct FinishJob {
        HANDLE job, process;
        ~FinishJob() { TerminateJobObject(job, 1); WaitForSingleObject(process, 5000); }
    } finish{job.value, child.value};
    CloseHandle(writePipe.value); writePipe.value = nullptr;
    if (ResumeThread(thread.value) == DWORD(-1)) throw std::runtime_error("无法恢复任务进程");
    std::string output; const auto started = GetTickCount64();
    while (true) {
        cancelled(cancel);
        if (timeoutMs > 0 && GetTickCount64() - started > static_cast<ULONGLONG>(timeoutMs)) throw std::runtime_error("任务进程超时：" + pathText(executable));
        DWORD available = 0;
        if (PeekNamedPipe(pipe.value, nullptr, 0, nullptr, &available, nullptr) && available) {
            char buf[4096]; DWORD n = 0;
            if (ReadFile(pipe.value, buf, DWORD(std::min<size_t>(sizeof(buf), available)), &n, nullptr)) output.append(buf, n);
            if (output.size() > 2 * 1024 * 1024) output.erase(0, output.size() - 1024 * 1024);
            continue;
        }
        if (WaitForSingleObject(child.value, 20) == WAIT_OBJECT_0) {
            if (PeekNamedPipe(pipe.value, nullptr, 0, nullptr, &available, nullptr) && available) continue;
            break;
        }
    }
    DWORD code = 1; GetExitCodeProcess(child.value, &code);
    if (code) throw std::runtime_error(pathText(executable.filename()) + " 失败（退出码 " + std::to_string(code) + "）：\n" + textOutput(output));
    return textOutput(output);
}
struct Lock {
    Handle handle; bool acquired = false;
    explicit Lock(const fs::path& path, DWORD waitMs = 0) {
        const auto name = u8path("Local\\PrefabAtlas-" + pr::sha256Hex(pathText(fs::path(key(path))))).wstring();
        handle.value = CreateMutexW(nullptr, FALSE, name.c_str());
        const auto status = handle.value ? WaitForSingleObject(handle.value, waitMs) : WAIT_FAILED;
        acquired = status == WAIT_OBJECT_0 || status == WAIT_ABANDONED;
        if (!acquired) throw std::runtime_error("另一工具窗口正在处理：" + pathText(path));
    }
    ~Lock() { if (acquired) ReleaseMutex(handle.value); }
};
struct Temp {
    fs::path path;
    bool keep = false;
    Temp() {
        const auto root = userDataDir(); if (root.empty()) throw std::runtime_error("无法取得工具缓存目录");
        path = u8path(root) / "atlas" / ("task-" + std::to_string(GetCurrentProcessId()) + "-" + pr::sha256Hex(genFileId()).substr(0, 12)); fs::create_directories(path);
    }
    ~Temp() { if (!keep) { std::error_code ec; fs::remove_all(path, ec); } }
};
void replace(const fs::path& source, const fs::path& target) {
    fs::create_directories(target.parent_path());
    const auto incoming = target.parent_path() / (L".prefab-atlas-" + u8path(pr::sha256Hex(genFileId()).substr(0, 16)).wstring() + L".tmp");
    try {
        fs::copy_file(source, incoming, fs::copy_options::overwrite_existing);
        if (!MoveFileExW(incoming.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) throw std::runtime_error("无法发布文件：" + pathText(target) + "（Win32 " + std::to_string(GetLastError()) + "）");
    } catch (...) { std::error_code ec; fs::remove(incoming, ec); throw; }
}
struct Transaction {
    fs::path backupRoot; std::vector<std::pair<fs::path, fs::path>> backups;
    explicit Transaction(const fs::path& root) : backupRoot(root / "backup") { fs::create_directories(backupRoot); }
    void remember(const fs::path& target) {
        fs::path backup;
        if (fs::exists(target)) { backup = backupRoot / std::to_string(backups.size()); fs::copy_file(target, backup); }
        backups.emplace_back(target, backup);
    }
    std::string rollback() {
        std::string errors;
        for (auto it = backups.rbegin(); it != backups.rend(); ++it) try {
            if (it->second.empty()) fs::remove(it->first);
            else if (!fs::is_regular_file(it->first) || read(it->first) != read(it->second)) replace(it->second, it->first);
        } catch (const std::exception& e) { errors += "\n恢复失败：" + std::string(e.what()); }
        backups.clear(); return errors;
    }
};

// TexturePacker emits the standard XML plist subset. External DTDs are never loaded.
class Plist {
    const std::string& xml; size_t pos = 0;
    void space() {
        while (pos < xml.size()) {
            if (std::isspace(static_cast<unsigned char>(xml[pos]))) { ++pos; continue; }
            const auto comment = xml.compare(pos, 4, "<!--") == 0;
            if (comment || xml.compare(pos, 2, "<?") == 0 || xml.compare(pos, 9, "<!DOCTYPE") == 0) {
                const std::string end = comment ? "-->" : xml[pos + 1] == '?' ? "?>" : ">";
                const auto finish = xml.find(end, pos); if (finish == std::string::npos) throw std::runtime_error("plist XML不完整"); pos = finish + end.size(); continue;
            }
            break;
        }
    }
    std::string tag() { space(); if (pos >= xml.size() || xml[pos] != '<') throw std::runtime_error("plist XML标签无效"); const auto end = xml.find('>', pos); if (end == std::string::npos) throw std::runtime_error("plist XML标签不完整"); auto value = xml.substr(pos + 1, end - pos - 1); pos = end + 1; return value; }
    static std::string unescape(const std::string& value) {
        std::string out;
        for (size_t i = 0; i < value.size(); ++i) {
            if (value[i] != '&') { out += value[i]; continue; }
            const auto end = value.find(';', i); if (end == std::string::npos) throw std::runtime_error("plist XML实体无效");
            const auto entity = value.substr(i + 1, end - i - 1);
            if (entity == "amp") out += '&'; else if (entity == "lt") out += '<'; else if (entity == "gt") out += '>';
            else if (entity == "quot") out += '"'; else if (entity == "apos") out += '\'';
            else if (entity.size() > 1 && entity[0] == '#') {
                const auto cp = std::stoul(entity.substr(entity[1] == 'x' ? 2 : 1), nullptr, entity[1] == 'x' ? 16 : 10);
                if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) throw std::runtime_error("plist XML字符无效");
                std::wstring wide; if (cp <= 0xffff) wide += wchar_t(cp); else { wide += wchar_t(0xd800 + ((cp - 0x10000) >> 10)); wide += wchar_t(0xdc00 + ((cp - 0x10000) & 1023)); } out += fs::path(wide).u8string();
            } else throw std::runtime_error("plist XML包含未知实体");
            i = end;
        }
        return out;
    }
    std::string string(const std::string& name) { const auto end = xml.find("</" + name + ">", pos); if (end == std::string::npos) throw std::runtime_error("plist文本不完整"); const auto text = unescape(xml.substr(pos, end - pos)); pos = end; tag(); return text; }
    ordered_json value(int depth = 0) {
        if (depth > 64) throw std::runtime_error("plist嵌套过深");
        const auto type = tag();
        if (type == "dict" || type == "array") {
            ordered_json result = type == "dict" ? ordered_json::object() : ordered_json::array();
            while (true) {
                space(); if (xml.compare(pos, 2, "</") == 0) { if (tag() != "/" + type) throw std::runtime_error("plist闭合标签不匹配"); break; }
                if (type == "dict") { if (tag() != "key") throw std::runtime_error("plist字典缺少key"); auto k = string("key"); if (result.contains(k)) throw std::runtime_error("plist中图素名称重复：" + k); result[k] = value(depth + 1); }
                else result.push_back(value(depth + 1));
            }
            return result;
        }
        if (type == "dict/" || type == "dict /") return ordered_json::object();
        if (type == "array/" || type == "array /") return ordered_json::array();
        if (type == "true/" || type == "true /") return true;
        if (type == "false/" || type == "false /") return false;
        if (type == "string/" || type == "string /") return "";
        if (type == "string") return string(type);
        if (type == "integer") return std::stoll(string(type));
        if (type == "real") return std::stod(string(type));
        throw std::runtime_error("不支持的plist标签：" + type);
    }
public:
    explicit Plist(const std::string& data) : xml(data) {}
    ordered_json parse() { if (xml.compare(0, 3, "\xef\xbb\xbf") == 0) pos = 3; if (tag().compare(0, 5, "plist") != 0) throw std::runtime_error("不是plist XML"); auto result = value(); if (tag() != "/plist") throw std::runtime_error("plist未闭合"); return result; }
};
std::string escape(const std::string& value) {
    std::string out; for (auto c : value) { if (c == '&') out += "&amp;"; else if (c == '<') out += "&lt;"; else if (c == '>') out += "&gt;"; else if (c == '"') out += "&quot;"; else if (c == '\'') out += "&apos;"; else out += c; } return out;
}
std::string xmlValue(const ordered_json& value) {
    if (value.is_object()) { std::string out = "<dict>\n"; for (auto it = value.begin(); it != value.end(); ++it) out += "<key>" + escape(it.key()) + "</key>" + xmlValue(it.value()); return out + "</dict>\n"; }
    if (value.is_array()) { std::string out = "<array>\n"; for (const auto& item : value) out += xmlValue(item); return out + "</array>\n"; }
    if (value.is_boolean()) return value.get<bool>() ? "<true/>\n" : "<false/>\n";
    if (value.is_number_integer()) return "<integer>" + value.dump() + "</integer>\n";
    if (value.is_number()) return "<real>" + value.dump() + "</real>\n";
    if (!value.is_string()) throw std::runtime_error("plist字段类型无效");
    return "<string>" + escape(value.get<std::string>()) + "</string>\n";
}
std::vector<int> numbers(const std::string& value, size_t count) {
    static const std::regex pattern("-?[0-9]+"); std::vector<int> result;
    for (auto it = std::sregex_iterator(value.begin(), value.end(), pattern); it != std::sregex_iterator(); ++it) result.push_back(std::stoi(it->str()));
    if (result.size() != count) throw std::runtime_error("plist坐标格式无效：" + value); return result;
}
void convertPlist(const fs::path& plist, const fs::path& json, const fs::path& finalTexture, const fs::path& mui, size_t count) {
    auto data = read(plist); auto document = Plist(data).parse();
    auto& frames = document.at("frames"); if (!frames.is_object() || frames.size() != count) throw std::runtime_error("图集图素数量与输入不一致");
    auto base = finalTexture; base.replace_extension();
    auto prefix = base.lexically_relative(mui).generic_u8string(); std::replace(prefix.begin(), prefix.end(), '/', '_'); prefix += '_';
    ordered_json renamed = ordered_json::object(), output = ordered_json::array();
    for (auto it = frames.begin(); it != frames.end(); ++it) {
        auto name = u8path(it.key()).filename().u8string(); if (name.compare(0, prefix.size(), prefix) != 0) name = prefix + name;
        if (renamed.contains(name)) throw std::runtime_error("图集图素名称重复：" + name);
        const auto& frame = it.value(); const auto rect = numbers(frame.at("frame").get<std::string>(), 4);
        const auto offset = numbers(frame.at("offset").get<std::string>(), 2), size = numbers(frame.at("sourceSize").get<std::string>(), 2);
        renamed[name] = frame;
        output.push_back({{"name", name}, {"rect", {{"x", rect[0]}, {"y", rect[1]}, {"w", rect[2]}, {"h", rect[3]}}},
            {"offset", {{"x", offset[0]}, {"y", offset[1]}}}, {"rotated", frame.at("rotated")},
            {"originalSize", {{"w", size[0]}, {"h", size[1]}}}, {"centerRect", {{"x", 0}, {"y", 0}, {"w", size[0]}, {"h", size[1]}}}});
    }
    frames = std::move(renamed);
    for (const auto* field : {"textureFileName", "realTextureFileName"}) document["metadata"][field] = pathText(finalTexture.filename());
    write(plist, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\">\n" + xmlValue(document) + "</plist>\n");
    write(json, output.dump(4) + "\n");
}
pr::Image image(const fs::path& source);
std::string newCreatorUuid();
ordered_json readJsonObject(const fs::path& path) {
    if (!fs::exists(path)) return ordered_json::object();
    auto value = ordered_json::parse(read(path));
    if (!value.is_object()) throw std::runtime_error("META 必须是对象：" + pathText(path));
    return value;
}
std::string uuidOr(ordered_json& object) {
    if (!object.contains("uuid") || !object["uuid"].is_string() || object["uuid"].get<std::string>().empty()) object["uuid"] = newCreatorUuid();
    return object["uuid"].get<std::string>();
}
struct CreatorMetas { ordered_json texture, plist; };
struct MetaSyncCancelled : std::runtime_error {
    MetaSyncCancelled() : std::runtime_error("任务已取消") {}
};
void checkMetaCancellation(const std::atomic<bool>* cancel) {
    if (cancel && cancel->load()) throw MetaSyncCancelled{};
}
ordered_json creatorMetaValue(const ordered_json& value) {
    if (value.is_number_float()) {
        const double number = value.get<double>();
        if (std::isfinite(number) && std::floor(number) == number &&
            number >= double(std::numeric_limits<int64_t>::min()) && number < double(std::numeric_limits<int64_t>::max()))
            return static_cast<int64_t>(number); // JSON.stringify emits 0, not 0.0 or -0.0.
    }
    if (value.is_array()) {
        auto out = ordered_json::array();
        for (const auto& item : value) out.push_back(creatorMetaValue(item));
        return out;
    }
    if (!value.is_object()) return value;
    auto out = ordered_json::object();
    const bool meta = value.contains("ver") && value.contains("uuid") && value.contains("importer") && value["importer"].is_string();
    auto fields = [&](std::initializer_list<const char*> names) {
        for (const auto* name : names) if (value.contains(name)) out[name] = creatorMetaValue(value[name]);
    };
    if (meta) {
        // Creator serializes constructor properties in insertion order, then subMetas.
        fields({"ver", "uuid", "importer"});
        const auto importer = value["importer"].get<std::string>();
        if (importer == "folder") fields({"isBundle", "bundleName", "priority", "compressionType", "optimizeHotUpdate", "inlineSpriteFrames", "isRemoteBundle"});
        else if (importer == "texture") fields({"type", "wrapMode", "filterMode", "premultiplyAlpha", "genMipmaps", "packable", "width", "height", "platformSettings"});
        else if (importer == "sprite-frame") fields({"rawTextureUuid", "trimType", "trimThreshold", "rotated", "offsetX", "offsetY", "trimX", "trimY", "width", "height", "rawWidth", "rawHeight", "borderTop", "borderBottom", "borderLeft", "borderRight", "vertices", "spriteType"});
        else if (value.value("type", "") == "Texture Packer") fields({"rawTextureUuid", "size", "type"});
    }
    for (const auto& name : javascriptKeys(value))
        if (!out.contains(name) && (!meta || name != "subMetas")) out[name] = creatorMetaValue(value.at(name));
    if (meta) fields({"subMetas"});
    return out;
}
std::string creatorMetaText(const ordered_json& meta) {
    return creatorMetaValue(meta).dump(2); // UTF-8, LF, two spaces, no trailing newline/BOM.
}
void writeMetaAtomically(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    static std::atomic<uint64_t> serial{0};
    const auto staged = path.parent_path() / (L"." + path.filename().wstring() + L"." +
        std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(++serial) + L".tmp");
    try {
        write(staged, bytes);
        if (!MoveFileExW(staged.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("无法发布 META：" + pathText(path) + "（Win32 " + std::to_string(GetLastError()) + "）");
    } catch (...) {
        std::error_code ec; fs::remove(staged, ec); throw;
    }
}
std::string newCreatorUuid() {
    GUID identity{};
    const auto result = CoCreateGuid(&identity);
    if (FAILED(result)) throw std::runtime_error("生成资源 UUID 失败（HRESULT " + std::to_string(result) + "）");
    wchar_t text[39]{};
    if (StringFromGUID2(identity, text, 39) != 39) throw std::runtime_error("资源 UUID 格式转换失败");
    std::string uuid(text + 1, text + 37); // Drop braces; GUID text contains only ASCII.
    std::transform(uuid.begin(), uuid.end(), uuid.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return uuid;
}
struct IdentityScope { fs::path root, project, cache; };
IdentityScope identityScope(const fs::path& asset) {
    IdentityScope out; out.root = normalized(asset).parent_path();
    for (auto p = out.root; p != p.parent_path(); p = p.parent_path()) {
        if (p.filename() == L"assets" && fs::exists(p.parent_path() / "project.json")) {
            out.root = p; out.project = p.parent_path(); break;
        }
        if (p.filename() == L"mui" && p.parent_path().filename() == L"client") {
            out.root = p; out.project = p.parent_path().parent_path() / "tools/CocosCreator/project"; break;
        }
    }
    out.cache = u8path(userDataDir()) / "atlas-identities" / (pr::sha256Hex(pathText(fs::path(key(out.root)))) + ".json");
    return out;
}
ordered_json identityRecords(const IdentityScope& scope) {
    if (!fs::exists(scope.cache)) return ordered_json::object();
    return readJsonObject(scope.cache);
}
std::string knownCreatorUuid(const fs::path& asset) {
    if (!fs::exists(asset)) return {};
    const auto scope = identityScope(asset); Lock lock(scope.cache, 5000);
    const auto records = identityRecords(scope);
    const auto name = pathText(fs::path(key(asset)));
    std::string cached;
    int64_t observed = 0;
    if (records.contains(name)) {
        const auto& record = records.at(name);
        if (record.is_null()) return {};
        if (record.is_string()) cached = record.get<std::string>();
        else if (record.is_object()) { cached = record.value("uuid", ""); observed = record.value("observed", int64_t(0)); }
    }
    for (const auto& removed : records.value("$removed", ordered_json::array())) {
        const auto prefix = removed.get<std::string>();
        if (name == prefix || (name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0 && name[prefix.size()] == '\\')) return cached;
    }
    // Read the real Creator database only. Never derive identity from rawTextureUuid.
    const auto database = scope.project / "library/uuid-to-mtime.json";
    if (scope.project.empty() || !fs::is_regular_file(database)) return cached;
    const auto entries = readJsonObject(database);
    auto relativeName = normalized(asset).lexically_relative(scope.root).generic_u8string();
    std::transform(relativeName.begin(), relativeName.end(), relativeName.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        if (!it.value().is_object() || !it.value().contains("relativePath") || !it.value()["relativePath"].is_string()) continue;
        auto relative = it.value()["relativePath"].get<std::string>();
        std::replace(relative.begin(), relative.end(), '\\', '/');
        std::transform(relative.begin(), relative.end(), relative.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (relative == relativeName) return cached.empty() || it.value().value("meta", int64_t(0)) > observed ? it.key() : cached;
    }
    return cached;
}
void rememberCreatorUuid(const fs::path& asset, const std::string& uuid) {
    const auto scope = identityScope(asset); Lock lock(scope.cache, 5000);
    auto records = identityRecords(scope);
    const auto name = pathText(fs::path(key(asset)));
    if (records.contains(name) && records[name].is_object() && records[name].value("uuid", "") == uuid) return;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    records[name] = {{"uuid", uuid}, {"observed", now}};
    writeMetaAtomically(scope.cache, records.dump(2));
}
bool hasIdentity(const ordered_json& meta) {
    return meta.is_object() && meta.contains("uuid") && meta["uuid"].is_string() && !meta["uuid"].get<std::string>().empty();
}
ordered_json importerFields(const ordered_json& old, std::initializer_list<const char*> fields) {
    ordered_json out = ordered_json::object();
    for (const auto* field : fields) if (old.contains(field)) out[field] = old[field];
    return out;
}
ordered_json loadImporterMeta(const fs::path& asset, ordered_json meta) {
    if (meta.is_object() && meta.contains("uuid") && !meta["uuid"].is_null() && !meta["uuid"].is_string())
        throw std::runtime_error("META 的 UUID 类型无效，无法导入：" + pathText(asset));
    if (!hasIdentity(meta)) {
        const bool resetPlist = asset.extension() == L".plist" && meta.is_object() && !meta.empty();
        meta = ordered_json::object();
        const auto known = knownCreatorUuid(asset);
        meta["uuid"] = known.empty() ? newCreatorUuid() : known;
        if (resetPlist) meta["importer"] = "sprite-atlas";
    }
    rememberCreatorUuid(asset, meta.at("uuid").get<std::string>());
    return meta;
}
ordered_json readImporterMeta(const fs::path& asset) {
    const auto path = withExtension(asset, ".meta");
    ordered_json meta = ordered_json::object();
    if (fs::exists(path)) {
        const auto bytes = read(path);
        meta = ordered_json::parse(bytes, nullptr, false);
        if (!hasIdentity(meta)) {
            // Creator regenerates invalid META. Retain the original bytes outside assets.
            const auto backup = u8path(userDataDir()) / "atlas-meta-backup" / (pr::sha256Hex(pathText(path) + bytes) + ".meta");
            if (!fs::exists(backup)) writeMetaAtomically(backup, bytes);
        }
    }
    return loadImporterMeta(asset, std::move(meta));
}
ordered_json textureFields(const ordered_json& meta) {
    auto out = importerFields(meta, {"uuid", "ver", "importer", "type", "wrapMode", "filterMode", "premultiplyAlpha", "genMipmaps", "packable", "platformSettings", "width", "height", "subMetas"});
    if (out.contains("platformSettings") && out["platformSettings"].is_object() && out["platformSettings"].contains("wechatgame")) {
        out["platformSettings"]["minigame"] = out["platformSettings"]["wechatgame"];
        out["platformSettings"].erase("wechatgame");
    }
    return out;
}
ordered_json frameFields(const ordered_json& meta, bool atlas) {
    auto out = importerFields(meta, {"uuid", "ver", "importer", "rawTextureUuid", "trimType", "trimThreshold", "rotated", "offsetX", "offsetY", "trimX", "trimY", "width", "height", "rawWidth", "rawHeight", "borderTop", "borderBottom", "borderLeft", "borderRight", "subMetas"});
    if (atlas && meta.contains("spriteType")) out["spriteType"] = meta["spriteType"];
    return out;
}
// Creator imports every directory below a mounted assets root. The folder META carries
// the directory identity and must stay with the directory when it is renamed.
bool ensureCreatorFolderMeta(const fs::path& folder, std::string& error) {
    try {
        const auto metaPath = withExtension(folder, ".meta");
        // Two tool windows must not publish different identities for the same folder.
        Lock lock(metaPath);
        if (fs::exists(metaPath) && !fs::is_regular_file(metaPath))
            throw std::runtime_error("目录 META 不是文件：" + pathText(metaPath));
        auto meta = importerFields(readImporterMeta(folder), {"ver", "uuid", "importer", "isBundle", "bundleName", "priority", "compressionType", "optimizeHotUpdate", "inlineSpriteFrames", "isRemoteBundle", "subMetas"});
        const auto uuid = meta.at("uuid").get<std::string>();
        meta["ver"] = "1.1.3";
        meta["uuid"] = uuid;
        meta["importer"] = meta.value("importer", "folder");
        meta["isBundle"] = meta.value("isBundle", false);
        meta["bundleName"] = meta.value("bundleName", std::string());
        meta["priority"] = meta.value("priority", 1);
        for (const auto* field : {"compressionType", "optimizeHotUpdate", "inlineSpriteFrames", "isRemoteBundle", "subMetas"}) {
            meta[field] = meta.value(field, ordered_json::object());
            if (!meta[field].is_object()) throw std::runtime_error("目录 META 的 " + std::string(field) + " 必须是对象：" + pathText(metaPath));
        }
        const auto bytes = creatorMetaText(meta);
        if (fs::is_regular_file(metaPath) && read(metaPath) == bytes) return true;
        writeMetaAtomically(metaPath, bytes);
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
struct TextureMetas { ordered_json png, ktx; };
TextureMetas makeTextureMetas(const fs::path& pngPath, const fs::path& ktxPath, int width, int height, const fs::path& source = {}) {
    const auto pngMetaPath = withExtension(pngPath, ".meta"), ktxMetaPath = withExtension(ktxPath, ".meta");
    auto texture = textureFields(readImporterMeta(pngPath));
    auto ktx = importerFields(readImporterMeta(ktxPath), {"ver", "uuid", "importer", "subMetas"});
    auto subs = texture.value("subMetas", ordered_json::object());
    if (!subs.is_object()) subs = ordered_json::object();
    const auto stem = pathText(pngPath.stem());
    // A previous file rename keeps the META's frame identity, even when the old
    // frame name still differs from the current PNG filename.
    if (!subs.empty()) {
        const auto frame = subs.begin().value(); subs = ordered_json::object(); subs[stem] = frame;
    }
    if (!subs.empty() && !subs.contains(stem)) throw std::runtime_error("Texture META 包含多个图素且没有同名图素，保留原文件：" + pathText(pngMetaPath));
    for (const auto& frame : subs) {
        if (!frame.is_object()) throw std::runtime_error("Texture META 的图素必须是对象：" + pathText(pngMetaPath));
    }
    const auto textureUuid = uuidOr(texture);
    texture["ver"] = "2.3.7"; texture["importer"] = "texture"; texture["type"] = texture.value("type", "sprite");
    texture["wrapMode"] = texture.value("wrapMode", "clamp"); texture["filterMode"] = texture.value("filterMode", "bilinear");
    texture["premultiplyAlpha"] = texture.value("premultiplyAlpha", false); texture["genMipmaps"] = texture.value("genMipmaps", false);
    texture["packable"] = texture.value("packable", true);
    texture["platformSettings"] = texture.value("platformSettings", ordered_json::object());
    if (!texture["platformSettings"].is_object()) throw std::runtime_error("Texture META 的 platformSettings 必须是对象");
    texture["width"] = width; texture["height"] = height;
    if (texture["type"] != "sprite") subs = ordered_json::object();
    else if (subs.empty()) subs[stem] = ordered_json::object();
    std::set<std::string> identities{textureUuid};
    for (auto it = subs.begin(); it != subs.end(); ++it) {
        auto& frame = it.value();
        frame = frameFields(frame, false);
        const auto uuid = uuidOr(frame);
        if (!identities.insert(uuid).second) throw std::runtime_error("Texture META 内存在重复 UUID");
        frame["ver"] = "1.0.6"; frame["importer"] = "sprite-frame"; frame["rawTextureUuid"] = textureUuid;
        frame["trimType"] = frame.value("trimType", "custom"); frame["trimThreshold"] = frame.value("trimThreshold", 1);
        int w = frame.value("width", -1), h = frame.value("height", -1);
        int x = frame.value("trimX", 0), y = frame.value("trimY", 0);
        const bool rotated = frame.value("rotated", false);
        const auto trim = frame["trimType"].get<std::string>();
        if (trim == "none") { x = y = 0; w = width; h = height; }
        else if (trim == "auto") {
            const auto pixels = image(source.empty() ? pngPath : source);
            const auto threshold = frame["trimThreshold"].get<int>();
            int left = width, top = height, right = -1, bottom = -1;
            for (int py = 0; py < height; ++py) for (int px = 0; px < width; ++px)
                if (pixels.pixels[(size_t(py) * width + px) * 4 + 3] >= threshold) {
                    left = std::min(left, px); top = std::min(top, py); right = std::max(right, px); bottom = std::max(bottom, py);
                }
            w = std::max(1, right - left + 1); h = std::max(1, bottom - top + 1);
            x = std::clamp(left, 0, width - w); y = std::clamp(top, 0, height - h);
        } else {
            x = std::clamp(x, 0, width - 1); y = std::clamp(y, 0, height - 1);
            w = std::clamp(w == -1 ? width : w, 1, width - x);
            h = std::clamp(h == -1 ? height : h, 1, height - y);
        }
        const double offsetX = x + w / 2.0 - width / 2.0, offsetY = height / 2.0 - y - h / 2.0;
        frame["width"] = w; frame["height"] = h; frame["rawWidth"] = width; frame["rawHeight"] = height;
        frame["trimX"] = x; frame["trimY"] = y; frame["rotated"] = rotated; frame["offsetX"] = offsetX; frame["offsetY"] = offsetY;
        for (const auto* border : {"borderTop", "borderBottom", "borderLeft", "borderRight"}) {
            const auto value = frame.value(border, 0.0);
            if (!std::isfinite(value)) throw std::runtime_error("Texture META 的九宫格参数无效");
            frame[border] = std::clamp(value, 0.0, double(border == std::string("borderLeft") || border == std::string("borderRight") ? w : h));
        }
        frame["borderRight"] = std::min(frame["borderRight"].get<double>(), w - frame["borderLeft"].get<double>());
        frame["borderBottom"] = std::min(frame["borderBottom"].get<double>(), h - frame["borderTop"].get<double>());
        frame["subMetas"] = frame.value("subMetas", ordered_json::object());
        if (!frame["subMetas"].is_object()) throw std::runtime_error("图素 META 的 subMetas 必须是对象");
    }
    texture["subMetas"] = std::move(subs);
    const auto ktxUuid = uuidOr(ktx);
    if (!identities.insert(ktxUuid).second) throw std::runtime_error("PNG 与 KTX META 存在重复 UUID");
    ktx["ver"] = "1.0.3"; ktx["importer"] = "asset";
    ktx["subMetas"] = ktx.value("subMetas", ordered_json::object());
    if (!ktx["subMetas"].is_object()) throw std::runtime_error("KTX META 的 subMetas 必须是对象");
    return {std::move(texture), std::move(ktx)};
}
CreatorMetas mergeCreatorMetas(const fs::path& pngPath, const fs::path& plistPath,
                              ordered_json texture, ordered_json plist, const std::atomic<bool>* cancel = nullptr,
                              const fs::path& identityPng = {}, const fs::path& identityPlist = {}) {
    checkMetaCancellation(cancel);
    const auto pngIdentity = identityPng.empty() ? pngPath : identityPng;
    const auto plistIdentity = identityPlist.empty() ? plistPath : identityPlist;
    texture = textureFields(loadImporterMeta(pngIdentity, std::move(texture)));
    plist = importerFields(loadImporterMeta(plistIdentity, std::move(plist)), {"ver", "uuid", "importer", "rawTextureUuid", "size", "type", "subMetas"});
    const auto textureUuid = uuidOr(texture);
    struct { int width = 0, height = 0; } pixels;
    std::string dimensionError;
    if (!pr::pngDimensions(pathText(pngPath), pixels.width, pixels.height, dimensionError))
        throw std::runtime_error("PNG尺寸读取失败：" + pathText(pngPath) + "\n" + dimensionError);
    texture["ver"] = "2.3.7"; texture["importer"] = "texture"; texture["type"] = "raw";
    // Creator fills these importer defaults on first import. Writing them together with
    // the atlas keeps a packed directory valid before Creator has seen the new PNG.
    texture["wrapMode"] = texture.value("wrapMode", "clamp"); texture["filterMode"] = texture.value("filterMode", "bilinear");
    texture["premultiplyAlpha"] = texture.value("premultiplyAlpha", false); texture["genMipmaps"] = texture.value("genMipmaps", false);
    texture["packable"] = texture.value("packable", true);
    texture["platformSettings"] = texture.value("platformSettings", ordered_json::object());
    if (!texture["platformSettings"].is_object()) throw std::runtime_error("Texture META 的 platformSettings 必须是对象：" + pathText(pngPath));
    texture["width"] = pixels.width; texture["height"] = pixels.height; texture["subMetas"] = texture.value("subMetas", ordered_json::object());
    uuidOr(plist);
    plist["ver"] = "1.2.6"; plist["importer"] = plist.value("importer", "asset"); plist["type"] = "Texture Packer";
    plist["rawTextureUuid"] = textureUuid; plist["size"] = {{"width", pixels.width}, {"height", pixels.height}};
    auto document = Plist(read(plistPath)).parse();
    const auto& frames = document.at("frames"); if (!frames.is_object()) throw std::runtime_error("图集 plist 缺少 frames：" + pathText(plistPath));
    auto oldSubMetas = plist.value("subMetas", ordered_json::object());
    if (!oldSubMetas.is_object()) oldSubMetas = ordered_json::object();
    auto subMetas = ordered_json::object();
    const auto atlasSize = numbers(document.at("metadata").at("size").get<std::string>(), 2);
    if (atlasSize[0] != pixels.width || atlasSize[1] != pixels.height)
        throw std::runtime_error("PNG 与 PLIST 尺寸尚未一致：" + pathText(plistPath));
    for (auto it = frames.begin(); it != frames.end(); ++it) {
        checkMetaCancellation(cancel);
        auto sub = oldSubMetas.value(it.key(), ordered_json::object());
        if (!sub.is_object()) throw std::runtime_error("图素 META 必须是对象：" + it.key());
        sub = frameFields(sub, true);
        const auto rect = numbers(it.value().at("frame").get<std::string>(), 4);
        const auto offset = numbers(it.value().at("offset").get<std::string>(), 2);
        const auto size = numbers(it.value().at("sourceSize").get<std::string>(), 2);
        const bool rotated = it.value().value("rotated", false);
        if (rect[0] < 0 || rect[1] < 0 || rect[2] <= 0 || rect[3] <= 0 ||
            size[0] <= 0 || size[1] <= 0 || rect[2] > size[0] || rect[3] > size[1] ||
            int64_t(rect[0]) + (rotated ? rect[3] : rect[2]) > pixels.width ||
            int64_t(rect[1]) + (rotated ? rect[2] : rect[3]) > pixels.height)
            throw std::runtime_error("图素裁切区域无效：" + it.key());
        sub["ver"] = "1.0.6"; sub["importer"] = "sprite-frame";
        sub["uuid"] = uuidOr(sub); sub["rawTextureUuid"] = textureUuid;
        sub["trimType"] = sub.value("trimType", "auto"); sub["trimThreshold"] = sub.value("trimThreshold", 1);
        sub["rotated"] = it.value().value("rotated", false); sub["width"] = rect[2]; sub["height"] = rect[3];
        sub["rawWidth"] = size[0]; sub["rawHeight"] = size[1]; sub["trimX"] = rect[0]; sub["trimY"] = rect[1];
        sub["offsetX"] = offset[0]; sub["offsetY"] = offset[1];
        for (const auto* field : {"borderTop", "borderBottom", "borderLeft", "borderRight"}) sub[field] = sub.value(field, 0);
        sub["spriteType"] = sub.value("spriteType", "normal"); sub["subMetas"] = sub.value("subMetas", ordered_json::object());
        subMetas[it.key()] = std::move(sub);
    }
    plist["subMetas"] = std::move(subMetas);
    return {std::move(texture), std::move(plist)};
}
void writeCreatorMetas(const fs::path& outputBase, const fs::path& contentBase,
                       const fs::path& temp, const std::atomic<bool>* cancel = nullptr) {
    const auto base = outputBase.filename().u8string();
    const auto pngPath = withExtension(contentBase, ".png");
    const auto plistPath = withExtension(contentBase, ".plist");
    const auto jsonPath = withExtension(outputBase, ".json");
    const auto ktxPath = withExtension(outputBase, ".ktx");
    const auto metaRoot = temp / "creator-meta";
    fs::create_directories(metaRoot);
    auto merged = mergeCreatorMetas(pngPath, plistPath,
        readImporterMeta(withExtension(outputBase, ".png")),
        readImporterMeta(withExtension(outputBase, ".plist")), cancel,
        withExtension(outputBase, ".png"), withExtension(outputBase, ".plist"));
    write(metaRoot / u8path(base + ".png.meta"), creatorMetaText(merged.texture));
    write(metaRoot / u8path(base + ".plist.meta"), creatorMetaText(merged.plist));

    auto jsonMeta = importerFields(readImporterMeta(jsonPath), {"uuid", "ver", "importer", "subMetas"});
    jsonMeta["ver"] = "1.0.2"; jsonMeta["importer"] = "json"; jsonMeta["subMetas"] = jsonMeta.value("subMetas", ordered_json::object());
    write(metaRoot / u8path(base + ".json.meta"), creatorMetaText(jsonMeta));
    auto ktxMeta = importerFields(readImporterMeta(ktxPath), {"uuid", "ver", "importer", "subMetas"});
    ktxMeta["ver"] = "1.0.3"; ktxMeta["importer"] = "asset"; ktxMeta["subMetas"] = ktxMeta.value("subMetas", ordered_json::object());
    write(metaRoot / u8path(base + ".ktx.meta"), creatorMetaText(ktxMeta));
}
uint32_t word(const std::string& data, size_t offset) {
    if (offset + 4 > data.size()) throw std::runtime_error("KTX文件不完整"); uint32_t out = 0; for (int i = 0; i < 4; ++i) out |= uint32_t(static_cast<unsigned char>(data[offset + i])) << (i * 8); return out;
}
void validateKtx(const fs::path& path, int width, int height) {
    const auto data = read(path); const std::string magic("\xabKTX 11\xbb\r\n\x1a\n", 12);
    if (data.size() < 68 || data.compare(0, 12, magic) != 0 || word(data, 12) != 0x04030201 || word(data, 16) != 0 ||
        word(data, 36) != uint32_t(width) || word(data, 40) != uint32_t(height) ||
        word(data, 44) != 0 || word(data, 48) != 0 || word(data, 52) != 1 || word(data, 56) != 1)
        throw std::runtime_error("转换工具没有生成有效的ASTC KTX：" + pathText(path));
    const auto format = word(data, 28);
    const uint32_t index = format >= 0x93d0 && format <= 0x93dd ? format - 0x93d0 : format - 0x93b0;
    static const std::pair<size_t, size_t> blocks[] = {{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
    if (index >= std::size(blocks)) throw std::runtime_error("转换工具输出的KTX不是支持的ASTC格式");
    const auto [bw, bh] = blocks[index];
    const size_t payload = ((size_t(width) + bw - 1) / bw) * ((size_t(height) + bh - 1) / bh) * 16;
    const size_t start = 64 + word(data, 60);
    if (word(data, start) != payload || start + 4 + payload > data.size()) throw std::runtime_error("KTX压缩数据不完整");
}
void encode(const Tools& t, const fs::path& input, const fs::path& output, const fs::path& temp,
    const std::atomic<bool>& cancel, int width, int height) {
    fs::copy_file(input, temp / "input.png", fs::copy_options::overwrite_existing);
    std::error_code ec; fs::remove(temp / "output.ktx", ec);
    process(t.encoder, {L"-cl", L"input.png", L"output.ktx", L"6x6", L"-exhaustive"}, temp, cancel, 0);
    validateKtx(temp / "output.ktx", width, height);
    fs::copy_file(temp / "output.ktx", output, fs::copy_options::overwrite_existing);
}
fs::path encodeWithContextMenu(const Tools& t, const fs::path& source, const fs::path& filename,
    const fs::path& directory, const std::atomic<bool>& cancel, int width, int height) {
    fs::create_directory(directory);
    const auto input = directory / filename;
    auto output = input; output.replace_extension(".ktx");
    fs::copy_file(source, input);
    std::error_code ec; fs::remove(output, ec);
    const auto& executable = t.invocation.executable;
    rightclick::consoleProcess(executable, quote(executable.wstring()) + L" " + quote(input.wstring()), executable.parent_path(), cancel);
    cancelled(cancel);
    if (!fs::is_regular_file(output)) throw std::runtime_error("右键 PNG转KTX 未生成新文件，内部编码可能失败：" + pathText(filename));
    validateKtx(output, width, height);
    return output;
}
pr::Image image(const fs::path& source) {
    pr::Image out; std::string error; if (!pr::decodePng(pathText(source), out, error)) throw std::runtime_error("PNG读取失败：" + pathText(source) + "\n" + error); return out;
}
void verifyIndex(const fs::path& index, const fs::path& json, const fs::path& outputBase, const fs::path& mui) {
    const auto text = read(index); const auto frames = ordered_json::parse(read(json));
    std::map<std::string, std::string> files;
    const std::regex filePattern("\\[([0-9]+)\\]\\s*=\\s*\"([^\"]+)\""), spritePattern("\\[\"([^\"]+)\"\\]\\s*=\\s*([0-9]+)");
    for (auto it = std::sregex_iterator(text.begin(), text.end(), filePattern); it != std::sregex_iterator(); ++it) files[(*it)[1]] = (*it)[2];
    std::map<std::string, std::string> sprites;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), spritePattern); it != std::sregex_iterator(); ++it) sprites[(*it)[1]] = (*it)[2];
    const auto relative = outputBase.lexically_relative(mui).generic_u8string();
    for (const auto& frame : frames) {
        const auto name = frame.at("name").get<std::string>(); const auto match = sprites.find(name);
        if (match == sprites.end() || !files.count(match->second)) throw std::runtime_error("游戏索引没有收录图素：" + name);
        auto path = files.at(match->second); std::replace(path.begin(), path.end(), '\\', '/');
        if (path != relative + ".json" && path != relative + ".plist") throw std::runtime_error("游戏索引图素路径不匹配：" + name + " → " + path);
    }
}
}
namespace {
std::string metaSyncSignature(const std::vector<fs::path>& paths) {
    std::string result;
    for (const auto& path : paths) {
        if (!fs::exists(path)) { result += "missing;"; continue; }
        if (!fs::is_regular_file(path)) throw std::runtime_error("不是文件：" + pathText(path));
        result += std::to_string(fs::file_size(path)) + ":" +
            std::to_string(static_cast<int64_t>(fs::last_write_time(path).time_since_epoch().count())) + ";";
    }
    return result;
}
struct MetaSnapshot {
    fs::path path;
    bool exists;
    std::string bytes;
    explicit MetaSnapshot(const fs::path& p) : path(p), exists(fs::exists(p)), bytes(exists ? read(p) : "") {}
    bool matches() const { return fs::exists(path) == exists && (!exists || read(path) == bytes); }
    ordered_json object() const {
        if (!exists) return ordered_json::object();
        auto value = ordered_json::parse(bytes, nullptr, false);
        if (!hasIdentity(value)) {
            const auto backup = u8path(userDataDir()) / "atlas-meta-backup" / (pr::sha256Hex(pathText(path) + bytes) + ".meta");
            if (!fs::exists(backup)) writeMetaAtomically(backup, bytes);
            return value.is_object() ? value : ordered_json::object();
        }
        return value;
    }
};
#ifdef ATLAS_META_SYNC_TEST
std::function<void()> beforeMetaPublish, afterFirstMetaPublish;
#endif

constexpr int metaCacheVersion = 1, metaRulesVersion = 3;
void loadMetaCache(MetaSyncState& state, const MetaSyncOptions& options, std::string& error) {
    if (state.cacheLoaded || options.cacheDirectory.empty() || options.projectRoot.empty()) return;
    state.cacheLoaded = true;
    try {
        const auto project = pathText(fs::path(key(u8path(options.projectRoot))));
        state.cacheFile = pathText(u8path(options.cacheDirectory) / (pr::sha256Hex(project) + ".json"));
        if (!fs::exists(u8path(state.cacheFile))) return;
        const auto doc = ordered_json::parse(read(u8path(state.cacheFile)));
        if (doc.value("version", 0) != metaCacheVersion || doc.value("rules", 0) != metaRulesVersion ||
            doc.value("project", "") != project || !doc.at("entries").is_object()) return;
        std::map<std::wstring, MetaSyncState::Entry> loaded;
        for (auto it = doc.at("entries").begin(); it != doc.at("entries").end(); ++it) {
            if (!it.value().is_string() || it.value().get<std::string>().empty()) throw std::runtime_error("缓存条目无效");
            // These paths were canonicalized on publication. Do not stat every path during load.
            loaded.emplace(u8path(it.key()).wstring(), MetaSyncState::Entry{it.value().get<std::string>(), 0, true});
        }
        for (auto& item : loaded) state.entries.emplace(item.first, std::move(item.second));
    } catch (const std::exception& e) { error = std::string("图集检查缓存读取失败，将重新检查：") + e.what(); }
}
void saveMetaCache(MetaSyncState& state, const MetaSyncOptions& options, std::string& error, bool force) {
    if (!state.cacheDirty || state.cacheFile.empty()) return;
    const auto now = GetTickCount64();
    if (!force && state.completedSinceSave < 32 && now - state.lastSavedAt < 1000) return;
    state.lastSavedAt = now; state.completedSinceSave = 0;
    fs::path temporary;
    try {
        ordered_json entries = ordered_json::object();
        for (const auto& item : state.entries) if (item.second.complete)
            entries[pathText(fs::path(item.first))] = item.second.signature;
        const auto project = pathText(fs::path(key(u8path(options.projectRoot))));
        const ordered_json doc{{"version", metaCacheVersion}, {"rules", metaRulesVersion},
            {"project", project}, {"entries", std::move(entries)}};
        const auto target = u8path(state.cacheFile);
        Lock cacheLock(target, 5000);
        fs::create_directories(target.parent_path());
        static std::atomic<uint64_t> serial{0};
        temporary = u8path(state.cacheFile + "." + std::to_string(GetCurrentProcessId()) + "." +
            std::to_string(GetTickCount64()) + "." + std::to_string(++serial) + ".tmp");
        const auto bytes = doc.dump();
        {
            Handle output;
            output.value = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            DWORD written = 0;
            if (output.value == INVALID_HANDLE_VALUE || bytes.size() > MAXDWORD ||
                !WriteFile(output.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ||
                written != bytes.size() || !FlushFileBuffers(output.value))
                throw std::runtime_error("无法写入图集检查缓存");
        }
        if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("无法替换缓存文件，Win32 " + std::to_string(GetLastError()));
        state.cacheDirty = false;
    } catch (const std::exception& e) {
        std::error_code ec; if (!temporary.empty()) fs::remove(temporary, ec);
        error = std::string("图集检查缓存保存失败：") + e.what();
    }
}
}
void renameCreatorTextureFrame(const std::string& png) {
    const auto path = u8path(png), metaPath = withExtension(path, ".meta");
    if (!fs::is_regular_file(metaPath)) return;
    auto meta = readJsonObject(metaPath);
    if (meta.value("type", "") != "sprite" || !meta.contains("subMetas") || !meta["subMetas"].is_object() || meta["subMetas"].empty()) return;
    const auto name = pathText(path.stem());
    if (meta["subMetas"].size() == 1 && meta["subMetas"].contains(name)) return;
    const auto frame = meta["subMetas"].begin().value();
    meta["subMetas"] = ordered_json::object(); meta["subMetas"][name] = frame;
    writeMetaAtomically(metaPath, creatorMetaText(meta));
}
void relocateCreatorIdentities(const std::vector<std::pair<std::string, std::string>>& moves) {
    if (moves.empty()) return;
    const auto scope = identityScope(u8path(moves.front().first)); Lock lock(scope.cache, 5000);
    auto records = identityRecords(scope);
    auto removed = records.value("$removed", ordered_json::array());
    for (const auto& move : moves) {
        if (key(identityScope(u8path(move.first)).cache) != key(scope.cache)) throw std::runtime_error("资源移动跨越身份数据库");
        const auto from = pathText(fs::path(key(u8path(move.first))));
        const auto to = move.second.empty() ? std::string() : pathText(fs::path(key(u8path(move.second))));
        const auto previous = records;
        for (auto it = previous.begin(); it != previous.end(); ++it) {
            if (it.key() != from && !(it.key().size() > from.size() && it.key().compare(0, from.size(), from) == 0 && it.key()[from.size()] == '\\')) continue;
            if (!to.empty() && (it.value().is_string() || it.value().is_object())) records[to + it.key().substr(from.size())] = it.value();
            records[it.key()] = nullptr;
        }
        if (std::find(removed.begin(), removed.end(), ordered_json(from)) == removed.end()) removed.push_back(from);
    }
    records["$removed"] = std::move(removed);
    writeMetaAtomically(scope.cache, records.dump(2));
}
bool ensureCreatorFolderMetas(const std::string& folder, const std::string& assetRoot, std::string& error) {
    try {
        requireWritable(u8path(folder));
        if (folder.empty() || assetRoot.empty()) throw std::runtime_error("目录或 Creator 资源根路径为空");
        const auto root = normalized(u8path(assetRoot));
        const auto target = normalized(u8path(folder));
        if (!fs::is_directory(target)) throw std::runtime_error("目录不存在：" + pathText(target));
        if (key(target) == key(root)) return true;
        if (!inside(target, root)) throw std::runtime_error("目录不在 Creator 资源根目录内：" + pathText(target));
        std::vector<fs::path> chain;
        for (auto current = target; key(current) != key(root); current = current.parent_path()) {
            chain.push_back(current);
            if (current == current.parent_path()) break;
        }
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            if (!ensureCreatorFolderMeta(*it, error)) return false;
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}
MetaSyncResult syncCreatorMeta(const std::string& path, MetaSyncState& state, const MetaSyncOptions& options) {
    try {
        checkMetaCancellation(options.cancel);
        const auto pngPath = normalized(u8path(path));
        auto plistPath = pngPath; plistPath.replace_extension(".plist");
        if (!fs::is_regular_file(pngPath) || !fs::is_regular_file(plistPath)) return {};
        const std::vector<fs::path> paths{pngPath, plistPath,
            u8path(pathText(pngPath) + ".meta"), u8path(pathText(plistPath) + ".meta")};
        const auto signature = metaSyncSignature(paths);
        auto& entry = state.entries[key(pngPath)];
        const auto now = GetTickCount64();
        if (entry.signature != signature) {
            if (entry.complete) state.cacheDirty = true;
            entry = {signature, now, false};
            return {MetaSyncStatus::Deferred, {}, 500};
        }
        if (entry.complete) { if (options.stats) ++options.stats->cacheHits; return {}; }
        if (now - entry.observedAt < 500) return {MetaSyncStatus::Deferred, {}, 500 - (now - entry.observedAt)};
        checkMetaCancellation(options.cancel);
        if (options.stats) ++options.stats->checked;
        // Same canonical locks and ordering as the in-app packer, also across windows.
        std::set<std::wstring> keys;
        for (const auto& p : paths) keys.insert(key(p));
        std::vector<std::unique_ptr<Lock>> locks;
        for (const auto& k : keys) locks.push_back(std::make_unique<Lock>(fs::path(k)));
        if (metaSyncSignature(paths) != signature) return {MetaSyncStatus::Deferred, {}, 500};
        std::vector<MetaSnapshot> snapshots;
        for (const auto& p : paths) { checkMetaCancellation(options.cancel); snapshots.emplace_back(p); }
        const auto oldTexture = snapshots[2].object(), oldPlist = snapshots[3].object();
        const auto merged = mergeCreatorMetas(pngPath, plistPath, oldTexture, oldPlist, options.cancel);
        // Normalize legacy formatting once; already canonical Creator META stays untouched.
        const auto textureBytes = creatorMetaText(merged.texture), plistBytes = creatorMetaText(merged.plist);
        const bool textureChanged = textureBytes != snapshots[2].bytes;
        const bool plistChanged = plistBytes != snapshots[3].bytes;
#ifdef ATLAS_META_SYNC_TEST
        if (beforeMetaPublish) beforeMetaPublish();
#endif
        for (const auto& snapshot : snapshots) {
            checkMetaCancellation(options.cancel);
            if (!snapshot.matches()) return {MetaSyncStatus::Deferred, {}, 500};
        }
        if (!textureChanged && !plistChanged) {
            entry.complete = true; state.cacheDirty = true; ++state.completedSinceSave; return {};
        }
        requireWritable(u8path(options.projectRoot));
        if (textureChanged) requireWritable(paths[2]);
        if (plistChanged) requireWritable(paths[3]);
        Temp temp;
        write(temp.path / "texture.meta", textureBytes);
        write(temp.path / "atlas.meta", plistBytes);
        checkMetaCancellation(options.cancel);
        // Once a pair publication starts, finish or roll it back before honoring cancellation.
        Transaction transaction(temp.path);
        try {
            const bool changes[] = {textureChanged, plistChanged};
            const fs::path staged[] = {temp.path / "texture.meta", temp.path / "atlas.meta"};
            for (size_t i = 0; i < 2; ++i) {
                if (!changes[i]) continue;
                if (!snapshots[0].matches() || !snapshots[1].matches() || !snapshots[i + 2].matches())
                    throw std::runtime_error("同步期间文件再次变化，请等待下一次检查");
                transaction.remember(paths[i + 2]);
                replace(staged[i], paths[i + 2]);
#ifdef ATLAS_META_SYNC_TEST
                if (i == 0 && afterFirstMetaPublish) afterFirstMetaPublish();
#endif
            }
        } catch (const std::exception& e) {
            const auto rollback = transaction.rollback();
            if (!rollback.empty()) temp.keep = true;
            throw std::runtime_error(std::string(e.what()) + rollback);
        }
        entry = {metaSyncSignature(paths), GetTickCount64(), true};
        state.cacheDirty = true; ++state.completedSinceSave;
        return {MetaSyncStatus::Synced, {}, 0};
    } catch (const MetaSyncCancelled&) {
        return {MetaSyncStatus::Cancelled, {}, 0};
    } catch (const std::exception& e) {
        return {MetaSyncStatus::Failed, path + "：" + e.what(), 5000};
    }
}
MetaSyncBatch syncCreatorMetas(const std::vector<std::string>& roots, MetaSyncState& state, const MetaSyncOptions& options) {
    MetaSyncBatch batch;
    const auto started = std::chrono::steady_clock::now();
    MetaSyncOptions execution = options; execution.stats = &batch.stats;
    auto stopping = [&] { return options.cancel && options.cancel->load(); };
    if (!stopping()) loadMetaCache(state, options, batch.cacheError);
    auto retry = [&](uint64_t ms) { if (ms && (!batch.retryMs || ms < batch.retryMs)) batch.retryMs = ms; };
    std::set<std::wstring> visited, candidates;
    std::vector<fs::path> pending;
    if (!isHdAtlasDestination(u8path(options.projectRoot)))
        for (const auto& root : roots) if (!isHdAtlasDestination(u8path(root))) pending.push_back(u8path(root));
    bool enumerated = true;
    while (!pending.empty() && !stopping()) {
        auto directory = pending.back(); pending.pop_back();
        try {
            if (!fs::exists(directory) || !visited.insert(key(directory)).second) continue;
            for (const auto& item : fs::directory_iterator(directory)) {
                if (stopping()) break;
                if (item.is_directory()) { pending.push_back(item.path()); continue; }
                auto ext = item.path().extension().wstring();
                if (!ext.empty()) CharLowerBuffW(ext.data(), DWORD(ext.size()));
                if (ext != L".plist" || !item.is_regular_file()) continue;
                auto pngPath = item.path(); pngPath.replace_extension(".png");
                if (!fs::is_regular_file(pngPath) || !candidates.insert(key(pngPath)).second) continue;
                ++batch.stats.visited;
                const auto result = syncCreatorMeta(pathText(pngPath), state, execution);
                if (result.status == MetaSyncStatus::Synced) ++batch.synced;
                if (result.status == MetaSyncStatus::Cancelled) { batch.cancelled = true; break; }
                if (!result.error.empty()) batch.errors[pathText(pngPath)] = result.error;
                retry(result.retryMs);
                saveMetaCache(state, options, batch.cacheError, false);
            }
        } catch (const std::exception& e) { enumerated = false; batch.errors[pathText(directory)] = e.what(); retry(5000); }
    }
    batch.cancelled = batch.cancelled || stopping();
    if (enumerated && !batch.cancelled) {
        for (auto it = state.entries.begin(); it != state.entries.end();) {
            if (!candidates.count(it->first)) { state.cacheDirty = true; it = state.entries.erase(it); }
            else ++it;
        }
    }
    saveMetaCache(state, options, batch.cacheError, true);
    batch.elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    if (options.stats) { options.stats->visited += batch.stats.visited; options.stats->cacheHits += batch.stats.cacheHits; options.stats->checked += batch.stats.checked; }
    return batch;
}
std::string textureRoot(const std::string& projectRoot) {
    if (projectRoot.empty()) return {};
    return pathText(normalized(pr::clientMuiForProject(normalized(u8path(projectRoot))) / "Texture"));
}
bool isTextureDirectory(const std::string& projectRoot, const std::string& path) {
    if (projectRoot.empty() || path.empty()) return false;
    return inside(u8path(path), u8path(textureRoot(projectRoot)));
}
namespace {
std::array<fs::path, 4> textureFiles(const fs::path& pngPath) {
    auto ktx = pngPath; ktx.replace_extension(".ktx");
    return {pngPath, ktx, withExtension(pngPath, ".meta"), withExtension(ktx, ".meta")};
}
fs::path textureRecordPath(const std::string& project, const fs::path& pngPath) {
    const auto root = userDataDir();
    if (root.empty()) throw std::runtime_error("无法取得工具缓存目录");
    return u8path(root) / "texture-conversions" /
        pr::sha256Hex(pathText(fs::path(key(u8path(project))))) /
        (pr::sha256Hex(pathText(fs::path(key(pngPath)))) + ".json");
}
ordered_json textureHashes(const std::array<fs::path, 4>& files, const std::atomic<bool>& cancel) {
    ordered_json hashes = ordered_json::array();
    for (const auto& file : files) {
        cancelled(cancel);
        if (!fs::is_regular_file(file)) return nullptr;
        hashes.push_back(pr::sha256Hex(read(file)));
    }
    cancelled(cancel);
    return hashes;
}
bool recordedTextureMatches(const std::string& project, const fs::path& pngPath, const std::atomic<bool>& cancel) {
    try {
        const auto record = ordered_json::parse(read(textureRecordPath(project, pngPath)));
        if (record.value("version", 0) != 1 || !record.contains("hashes") ||
            !record["hashes"].is_array() || record["hashes"].size() != 4) return false;
        return record["hashes"] == textureHashes(textureFiles(pngPath), cancel);
    } catch (...) { cancelled(cancel); return false; }
}
}
bool textureConversionMatches(const std::string& projectRoot, const std::string& pngPath, const std::atomic<bool>& cancel) {
    return recordedTextureMatches(projectRoot, u8path(pngPath), cancel);
}
Request textureImportRequest(const std::string& projectRoot, const std::string& output,
                             const std::vector<std::string>& inputs, bool overwrite) {
    if (!isTextureDirectory(projectRoot, output)) throw std::runtime_error("目标目录不在当前工程 Texture 根目录内");
    Request request; request.pack = false; request.recursive = true; request.inputs = inputs;
    const auto entries = collect(request);
    request.recursive = false; request.inputs.clear();
    // Match the atlas browser's directory import: recursively collect, then flatten.
    for (const auto& entry : entries) request.inputs.push_back(pathText(entry.source));
    request.output = output; request.projectRoot = request.textureProject = projectRoot; request.overwrite = overwrite;
    return request;
}
ordered_json configuration(bool pack, const std::string& preferred, const std::string& projectRoot) {
    try {
        const auto t = tools(projectRoot, pack); ordered_json roots = ordered_json::array(); fs::path output;
        for (const auto& root : t.allowed) if (pack || root.filename() == "Resource") {
            roots.push_back(pathText(root));
            if (output.empty() || (pack && root.filename() == "UIAtlas2")) output = root;
        }
        if (!preferred.empty()) {
            const auto previous = normalized(u8path(preferred));
            if (fs::is_directory(previous) && !allowedRoot(t, previous, pack).empty()) output = u8path(preferred);
        }
        return {{"ok", true}, {"tools", pathText(t.root)}, {"allowed_roots", roots}, {"output_directory", pathText(output)}, {"index_output",pathText(t.indexOutput)},
            {"tool", pathText(t.invocation.executable)}, {"tool_available", fs::is_regular_file(t.invocation.executable)}, {"installation_required", !t.invocation.installed}};
    }
    catch (const std::exception& e) { return {{"ok", false}, {"error", e.what()}}; }
}
ordered_json inspect(const Request& request) {
    try { return summary(prepare(request)); } catch (const std::exception& e) { return {{"ok", false}, {"error", e.what()}}; }
}
ordered_json inventory(const Request& request) {
    try { Prepared p; p.entries = collect(request); return summary(p); }
    catch (const std::exception& e) { return {{"ok", false}, {"error", e.what()}}; }
}
ordered_json javascriptNumber(const ordered_json& value) {
    if (!value.is_number()) throw std::runtime_error("Atlas 数值字段必须是数值");
    const auto number = value.get<double>();
    if (std::isfinite(number) && std::floor(number) == number &&
        number >= static_cast<double>(std::numeric_limits<int64_t>::min()) &&
        number < static_cast<double>(std::numeric_limits<int64_t>::max()))
        return static_cast<int64_t>(number);
    return number;
}
// The atlas meta is the only place nine-slice borders live (the packed plist has
// none), so frame JSON must be rebuilt from it instead of from the plist.
ordered_json metaFrame(const std::string& name, const ordered_json& sub) {
    if (!sub.is_object()) throw std::runtime_error(name + " 的 META 必须是对象");
    auto copy = [&](ordered_json& target, const char* to, const char* from) {
        if (sub.contains(from)) target[to] = sub.at(from).is_number() ? javascriptNumber(sub.at(from)) : sub.at(from);
    };
    auto numeric = [&](const char* field) -> double {
        if (!sub.contains(field)) return std::numeric_limits<double>::quiet_NaN();
        const auto& value = sub.at(field);
        if (value.is_null()) return 0;
        if (value.is_number()) return value.get<double>();
        if (value.is_boolean()) return value.get<bool>() ? 1 : 0;
        if (value.is_string()) {
            const auto text = value.get<std::string>();
            const auto first = text.find_first_not_of(" \t\r\n");
            if (first == std::string::npos) return 0;
            try { size_t consumed; const auto n = std::stod(text, &consumed);
                if (text.find_first_not_of(" \t\r\n", consumed) == std::string::npos) return n;
            } catch (...) {}
        }
        return std::numeric_limits<double>::quiet_NaN();
    };
    ordered_json frame{{"name", name}};
    if (sub.contains("texture_path")) {
        frame["texturePath"] = sub.at("texture_path");
    }
    frame["rect"] = ordered_json::object();
    copy(frame["rect"], "x", "trimX"); copy(frame["rect"], "y", "trimY");
    copy(frame["rect"], "w", "width"); copy(frame["rect"], "h", "height");
    frame["offset"] = ordered_json::object();
    copy(frame["offset"], "x", "offsetX"); copy(frame["offset"], "y", "offsetY");
    copy(frame, "rotated", "rotated");
    frame["originalSize"] = ordered_json::object();
    copy(frame["originalSize"], "w", "rawWidth"); copy(frame["originalSize"], "h", "rawHeight");
    // Keep the current Cocos Creator plugin behavior, including its borderRgith typo.
    // In JavaScript, a missing borderRgith is undefined and undefined != 0 is true.
    auto nonzero = [&](const char* field) { return !sub.contains(field) || sub.at(field).is_null() || numeric(field) != 0; };
    if (nonzero("borderLeft") || nonzero("borderBottom") || nonzero("borderTop") || nonzero("borderRgith")) {
        const auto width = numeric("width") - numeric("borderRight") - numeric("borderLeft");
        const auto height = numeric("height") - numeric("borderBottom") - numeric("borderTop");
        frame["centerRect"] = ordered_json::object();
        copy(frame["centerRect"], "x", "borderLeft"); copy(frame["centerRect"], "y", "borderTop");
        frame["centerRect"]["w"] = javascriptNumber(width);
        frame["centerRect"]["h"] = javascriptNumber(height);
    }
    return frame;
}
// Object.keys visits array-index names first, even when they occur later in JSON.
std::vector<std::string> javascriptKeys(const ordered_json& object) {
    std::vector<std::pair<uint32_t, std::string>> indices;
    std::vector<std::string> names;
    for (auto it = object.begin(); it != object.end(); ++it) {
        const auto& name = it.key(); uint64_t index = 0;
        bool numeric = !name.empty() && name.size() <= 10 && (name.size() == 1 || name[0] != '0');
        for (const auto c : name) {
            if (c < '0' || c > '9') { numeric = false; break; }
            if (numeric) index = index * 10 + c - '0';
        }
        if (numeric && index < UINT32_MAX) indices.emplace_back(uint32_t(index), name);
        else names.push_back(name);
    }
    std::sort(indices.begin(), indices.end());
    std::vector<std::string> result;
    for (const auto& item : indices) result.push_back(item.second);
    result.insert(result.end(), names.begin(), names.end());
    return result;
}
std::string frameJsonText(const ordered_json& frames, bool tabs = true) {
    auto text = tabs ? creatorMetaValue(frames).dump(1, '\t') : creatorMetaValue(frames).dump(4);
    // JSON.stringify uses decimal notation in [1e-6, 1e21), and unpadded
    // exponents elsewhere. Normalize numeric tokens without touching strings.
    std::string compatible;
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '"') {
            const auto start = i++;
            while (i < text.size()) {
                if (text[i] == '\\') { i += 2; continue; }
                if (text[i++] == '"') break;
            }
            compatible.append(text, start, i - start);
        } else if (text[i] == '-' || (text[i] >= '0' && text[i] <= '9')) {
            const auto start = i++;
            while (i < text.size() && std::string("0123456789.eE+-").find(text[i]) != std::string::npos) ++i;
            auto token = text.substr(start, i - start);
            const bool negative = token[0] == '-'; if (negative) token.erase(0, 1);
            const auto e = token.find_first_of("eE");
            int exponent = e == std::string::npos ? 0 : std::stoi(token.substr(e + 1));
            auto digits = token.substr(0, e); const auto dot = digits.find('.');
            int decimal = int(dot == std::string::npos ? digits.size() : dot) + exponent;
            if (dot != std::string::npos) digits.erase(dot, 1);
            while (digits.size() > 1 && digits[0] == '0') { digits.erase(0, 1); --decimal; }
            while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
            if (digits == "0") compatible += '0';
            else {
                if (negative) compatible += '-';
                if (decimal > 0 && decimal <= 21) {
                    compatible += digits.substr(0, decimal);
                    if (int(digits.size()) < decimal) compatible.append(decimal - digits.size(), '0');
                    else if (int(digits.size()) > decimal) compatible += "." + digits.substr(decimal);
                } else if (decimal <= 0 && decimal > -6) compatible += "0." + std::string(-decimal, '0') + digits;
                else {
                    compatible += digits[0];
                    if (digits.size() > 1) compatible += "." + digits.substr(1);
                    compatible += "e" + std::string(decimal > 0 ? "+" : "") + std::to_string(decimal - 1);
                }
            }
        } else compatible += text[i++];
    }
    text = std::move(compatible);
    // The original plugin replaces escaped backslashes throughout the serialized
    // document, including frame names, not just texturePath.
    size_t pos = 0;
    while ((pos = text.find("\\\\", pos)) != std::string::npos) text.replace(pos++, 2, "/");
    return text;
}
// Rebuild the frame JSON from the atlas meta after repacking. An unchanged atlas
// must stay byte-identical, so keep the existing indentation (the repository
// files use tab indentation without a trailing newline) and emit no newline.
void convertMetaToJson(const fs::path& meta, const fs::path& json, const fs::path& previousJson = {}) {
    const auto document = ordered_json::parse(read(meta));
    const auto& subMetas = document.at("subMetas");
    if (!subMetas.is_object()) throw std::runtime_error("subMetas 必须是对象：" + pathText(meta));
    ordered_json frames = ordered_json::array();
    for (const auto& name : javascriptKeys(subMetas)) frames.push_back(metaFrame(name, subMetas.at(name)));
    bool tabs = true; std::string previous, error;
    if (readFileBin(previousJson.empty() ? json : previousJson, previous, error)) {
        const auto newline = previous.find('\n');
        tabs = newline == std::string::npos || (newline + 1 < previous.size() && previous[newline + 1] == '\t');
    }
    write(json, frameJsonText(frames, tabs));
}
namespace {
fs::path creatorAssetRootFor(const Prepared& p, const fs::path& folder) {
    if (p.assetRoot.empty() || !inside(folder, p.assetRoot)) return {};
    const auto name = p.assetRoot.filename();
    return name == L"Texture" || name == L"UIAtlas2" ? p.assetRoot : fs::path();
}
void ensureAssetFolderMetas(const Prepared& p, const fs::path& folder) {
    const auto root = creatorAssetRootFor(p, folder);
    if (root.empty()) return;
    std::string error;
    if (!ensureCreatorFolderMetas(pathText(folder), pathText(root), error)) throw std::runtime_error(error);
}
bool automaticMeta(const Prepared& p, const fs::path& target) {
    for (const auto& meta : p.atlasMetaTargets) if (key(meta) == key(target)) return true;
    return false;
}
}

#ifdef ATLAS_REFRESH_TEST
int refreshIndexTimeoutMs = 120000;
#else
constexpr int refreshIndexTimeoutMs = 120000;
#endif
ordered_json refreshAll(const std::string& projectRoot, const std::atomic<bool>& cancel, Progress progress, bool indexOnly) {
    ordered_json result{{"ok", false}, {"completed", 0}, {"failed", 0}, {"remaining", 0},
        {"outputs", ordered_json::array()}, {"errors", ordered_json::array()}, {"project", projectRoot}, {"index_status", "skipped"}};
    try {
        const bool dx = isHdAtlasDestination(u8path(projectRoot));
        if (projectRoot.empty() || !fs::is_directory(u8path(projectRoot) / "assets"))
            throw std::runtime_error("无法确定当前工作区的 Cocos 项目目录");
        cancelled(cancel);
        const auto tool = tools(projectRoot);
        if (!dx) requireWritable(tool.indexOutput);
        requireFile(tool.indexExe);
        requireFile(tool.indexDir / "SpriteNameToFile.ini");
        if (tool.indexOutput.empty() || !fs::is_directory(tool.indexOutput.parent_path()))
            throw std::runtime_error("图集映射表配置缺少有效的输出目录");
        if (fs::exists(tool.indexOutput) && !fs::is_regular_file(tool.indexOutput))
            throw std::runtime_error("图集映射表输出不是文件：" + pathText(tool.indexOutput));
        // Same lock as packing: hold it over JSON publication and index generation.
        Lock indexLock(tool.indexOutput);
        // Check write access without truncating the old map or creating an output.
        const auto probe = fs::exists(tool.indexOutput) ? tool.indexOutput : tool.indexOutput.parent_path();
        Handle writable;
        writable.value = CreateFileW(probe.c_str(), fs::is_directory(probe) ? FILE_ADD_FILE : GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            fs::is_directory(probe) ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL, nullptr);
        if (writable.value == INVALID_HANDLE_VALUE) throw std::runtime_error("映射表输出不可写：" + pathText(probe));
        CloseHandle(writable.value); writable.value = nullptr;
        if (progress) progress("扫描 Atlas", 0, 0);
        std::map<std::wstring, fs::path> textures;
        std::set<fs::path> folders;
        for (const auto* directory : {"UIAtlas", "UIAtlas2"}) {
            if (indexOnly) break;
            const auto root = u8path(projectRoot) / "assets" / directory;
            if (!fs::exists(root)) continue;
            // Creator projects commonly mount these directories using Windows junctions.
            std::set<std::wstring> visited;
            std::vector<fs::path> pending{root};
            while (!pending.empty()) {
                cancelled(cancel);
                const auto current = pending.back(); pending.pop_back();
                if (!dx) requireWritable(current);
                if (!visited.insert(key(current)).second) continue;
                if (!dx) folders.insert(current);
                for (const auto& entry : fs::directory_iterator(current)) {
                    cancelled(cancel);
                    if (entry.is_directory()) pending.push_back(entry.path());
                    else if (entry.is_regular_file()) {
                        auto ext = entry.path().extension().wstring();
                        if (!ext.empty()) CharLowerBuffW(ext.data(), DWORD(ext.size()));
                        if (ext == L".png") textures.emplace(key(entry.path()), entry.path());
                    }
                }
            }
        }
        const int total = int(textures.size()); result["remaining"] = total;
        std::vector<std::pair<fs::path, std::string>> folderErrors;
        for (const auto& folder : folders) {
            cancelled(cancel); std::string error;
            if (!ensureCreatorFolderMeta(folder, error)) {
                folderErrors.emplace_back(folder, error);
                result["errors"].push_back(pathText(folder) + "：" + error);
            }
        }
        MetaSyncState syncState;
        MetaSyncOptions syncOptions; syncOptions.cancel = &cancel;
        // Observe the entire batch before waiting once, rather than sleeping per atlas.
        bool settling = false;
        for (const auto& texture : textures) {
            cancelled(cancel);
            if (dx) break;
            settling |= syncCreatorMeta(pathText(texture.second), syncState, syncOptions).status == MetaSyncStatus::Deferred;
        }
        if (settling) for (int i = 0; i < 10; ++i) { cancelled(cancel); Sleep(50); }
        Temp temp;
        int done = 0;
        for (const auto& texture : textures) {
            cancelled(cancel);
            auto metaPath = texture.second; metaPath.replace_extension(".plist.meta");
            auto output = texture.second; output.replace_extension(".json");
            if (progress) progress("同步 META：" + pathText(texture.second), done, total);
            try {
                for (const auto& failure : folderErrors)
                    if (inside(texture.second, failure.first)) throw std::runtime_error(failure.second);
                const auto synced = dx ? MetaSyncResult{} : syncCreatorMeta(pathText(texture.second), syncState, syncOptions);
                cancelled(cancel);
                if (synced.status == MetaSyncStatus::Deferred || synced.status == MetaSyncStatus::Failed)
                    throw std::runtime_error(synced.error.empty() ? "图集文件仍在变化，请稍后刷新" : synced.error);
                Lock lock(output);
                const auto jsonMetaPath = withExtension(output, ".meta");
                Lock metaLock(jsonMetaPath);
                const auto meta = ordered_json::parse(read(metaPath));
                const auto& subMetas = meta.at("subMetas");
                if (!subMetas.is_object()) throw std::runtime_error("subMetas 必须是对象");
                ordered_json frames = ordered_json::array();
                for (const auto& name : javascriptKeys(subMetas)) {
                    cancelled(cancel);
                    frames.push_back(metaFrame(name, subMetas.at(name)));
                }
                if (dx) {
                    // DX Creator exports the existing plist.meta frame information verbatim.
                    std::string error;
                    const auto bytes = frameJsonText(frames);
                    if ((!fs::exists(output) || read(output) != bytes) && !writeFileAtomic(output, bytes, error))
                        throw std::runtime_error(error);
                } else {
                    auto assetMeta = [&](const fs::path& asset, const char* version, const char* importer) {
                        auto value = importerFields(readImporterMeta(asset), {"uuid", "ver", "importer", "subMetas"});
                        value["ver"] = version; value["importer"] = importer;
                        value["subMetas"] = value.value("subMetas", ordered_json::object());
                        if (!value["subMetas"].is_object()) throw std::runtime_error("META 的 subMetas 必须是对象：" + pathText(asset));
                        return creatorMetaText(value);
                    };
                    auto ktx = texture.second; ktx.replace_extension(".ktx");
                    if (fs::is_regular_file(ktx)) {
                        const auto path = withExtension(ktx, ".meta"); Lock ktxLock(path);
                        const auto bytes = assetMeta(ktx, "1.0.3", "asset");
                        if (!fs::exists(path) || read(path) != bytes) writeMetaAtomically(path, bytes);
                    }
                    if (progress) progress("导出 JSON：" + pathText(output), done, total);
                    write(temp.path / "refresh.json", frameJsonText(frames));
                    const auto jsonMeta = assetMeta(output, "1.0.2", "json");
                    write(temp.path / "refresh.json.meta", jsonMeta);
                    cancelled(cancel);
                    Transaction transaction(temp.path / ("refresh-" + std::to_string(done)));
                    try {
                        transaction.remember(output); transaction.remember(jsonMetaPath);
                        replace(temp.path / "refresh.json", output);
                        if (!fs::exists(jsonMetaPath) || read(jsonMetaPath) != jsonMeta)
                            replace(temp.path / "refresh.json.meta", jsonMetaPath);
                    } catch (const std::exception& e) {
                        const auto rollback = transaction.rollback();
                        if (!rollback.empty()) temp.keep = true;
                        throw std::runtime_error(std::string(e.what()) + rollback +
                            (rollback.empty() ? "" : "\n恢复备份保留在：" + pathText(transaction.backupRoot)));
                    }
                }
                result["outputs"].push_back(pathText(output));
                result["completed"] = result["completed"].get<int>() + 1;
            } catch (const std::exception& e) {
                cancelled(cancel);
                result["failed"] = result["failed"].get<int>() + 1;
                result["errors"].push_back(pathText(metaPath) + "：" + e.what());
            }
            result["remaining"] = total - ++done;
        }
        cancelled(cancel);
        if (progress) progress("生成游戏映射表", done, total);
        Transaction indexTransaction(temp.path / "index");
        result["index_status"] = "failed";
        try {
            indexTransaction.remember(tool.indexOutput);
            result["tool_output"] = process(tool.indexExe, {}, tool.indexDir, cancel, refreshIndexTimeoutMs);
            cancelled(cancel);
            requireFile(tool.indexOutput);
            const auto indexText = read(tool.indexOutput);
            if (indexText.find("tbFileList") == std::string::npos || indexText.find("tbSpriteNameToFileMap") == std::string::npos)
                throw std::runtime_error("图集映射程序没有生成有效的映射表");
            result["index"] = pathText(tool.indexOutput);
            result["index_status"] = "succeeded";
        } catch (const std::exception& e) {
            const auto rollback = indexTransaction.rollback();
            if (!rollback.empty()) temp.keep = true;
            throw std::runtime_error("生成游戏映射表失败：" + std::string(e.what()) + rollback +
                (rollback.empty() ? "" : "\n恢复备份保留在：" + pathText(indexTransaction.backupRoot)));
        }
        result["ok"] = result["failed"] == 0 && folderErrors.empty();
        if (progress) progress(result["ok"] == true ? "Atlas 与游戏映射表刷新完成" : "映射表已更新，部分图集刷新失败", done, total);
    } catch (const std::exception& e) {
        result["cancelled"] = cancel.load(); result["error"] = e.what();
    }
    return result;
}
ordered_json run(const Request& request, const std::atomic<bool>& cancel, Progress progress) {
    ordered_json result{{"ok", false}, {"completed", 0}, {"failed", 0}, {"remaining", 0}, {"outputs", ordered_json::array()}, {"errors", ordered_json::array()}};
    try {
        requireWritable(u8path(request.projectRoot));
        requireWritable(u8path(request.textureProject));
        requireWritable(u8path(request.output));
        auto p = prepare(request); result["remaining"] = p.entries.size(); result["output_directory"] = pathText(p.output);
        if (request.pack) requireWritable(p.tools.indexOutput);
        for (const auto& target : p.writes) requireWritable(target);
        result["source_directory"] = pathText(p.sourceDirectory);
        auto update = [&](const std::string& stage, int done) {
            if (progress) progress(stage, done, request.pack ? kPackProgressStages : int(p.entries.size()));
        };
        if (request.pack) update("准备处理", 0);
        std::vector<std::unique_ptr<Lock>> locks;
        if (request.pack) locks.push_back(std::make_unique<Lock>(p.tools.indexOutput));
        std::set<std::wstring> targetLocks;
        for (const auto& target : p.writes) targetLocks.insert(key(target));
        for (const auto& target : targetLocks) locks.push_back(std::make_unique<Lock>(fs::path(target)));
        for (const auto& target : p.writes)
            if (!request.overwrite && fs::exists(target) && !automaticMeta(p, target))
                throw std::runtime_error("目标文件已存在，请确认覆盖：" + pathText(target));
        if (p.rightClick || !request.pack) {
            rightclick::ensureInstalled(p.tools.invocation, cancel, [&](const std::string& stage) { update(stage, 0); });
            result["tool"] = pathText(p.tools.invocation.executable);
        }
        Temp temp;
        if (p.rightClick) {
            update("图集打包中", 1);
            Transaction transaction(temp.path);
            try {
                for (const auto& target : p.writes) transaction.remember(target);
                transaction.remember(p.tools.indexOutput);
                process(p.tools.atlasPacker, {p.sourceDirectory.wstring()}, p.tools.atlasPacker.parent_path(), cancel, 600000);
                cancelled(cancel);
                update("生成图集 JSON", 2);
                const auto base = p.outputBase.filename().u8string();
                for (const auto* ext : {".png", ".plist", ".ktx"})
                    if (!fs::is_regular_file(withExtension(p.outputBase, ext))) throw std::runtime_error("右键图集流程缺少输出：" + pathText(withExtension(p.outputBase, ext)));
                // AtlasPacker may have created new output folders; Creator would import
                // each of them, so publish their folder META before the file META.
                ensureAssetFolderMetas(p, p.output);
                // The meta carries the nine-slice borders, so it is written first and
                // the frame JSON is rebuilt from it to keep repacks identical.
                writeCreatorMetas(p.outputBase, p.outputBase, temp.path, &cancel);
                convertMetaToJson(temp.path / "creator-meta" / u8path(base + ".plist.meta"), withExtension(p.outputBase, ".json"));
                update("生成图集映射表", 3);
                process(p.tools.indexExe, {}, p.tools.indexDir, cancel);
                if (!fs::is_regular_file(withExtension(p.outputBase, ".json"))) throw std::runtime_error("右键图集流程缺少输出：" + pathText(withExtension(p.outputBase, ".json")));
                update("生成 Creator META", 4);
                for (const auto* ext : {".png.meta", ".plist.meta", ".json.meta", ".ktx.meta"}) {
                    cancelled(cancel);
                    const auto source = temp.path / "creator-meta" / u8path(base + ext);
                    replace(source, withExtension(p.outputBase, ext));
                }
                update("校验图集映射", 5);
                cancelled(cancel);
                verifyIndex(p.tools.indexOutput, withExtension(p.outputBase, ".json"), p.outputBase, p.tools.mui);
                cancelled(cancel);
            } catch (const std::exception& e) {
                const auto restoreError = transaction.rollback(); temp.keep = !restoreError.empty();
                throw std::runtime_error(std::string(e.what()) + restoreError + (temp.keep ? "\n恢复备份保留在：" + pathText(temp.path / "backup") : ""));
            }
            result["completed"] = p.entries.size(); result["remaining"] = 0;
            for (const auto& target : p.targets) result["outputs"].push_back(pathText(target));
            result["index"] = pathText(p.tools.indexOutput); result["ok"] = true;
            update("右键图集流程完成", kPackProgressStages);
            return result;
        }
        if (request.pack) {
            update("检查图片并打包图集", 0);
            ensureAssetFolderMetas(p, p.output);
            fs::create_directory(temp.path / "images");
            bool opaque = true, samePot = true; int firstW = 0, firstH = 0;
            for (const auto& entry : p.entries) {
                cancelled(cancel);
                const auto snapshot = temp.path / "images" / entry.source.filename();
                fs::copy_file(entry.source, snapshot);
                const auto pixels = image(snapshot);
                if (!firstW) { firstW = pixels.width; firstH = pixels.height; }
                if (pixels.width != firstW || pixels.height != firstH || (pixels.width & (pixels.width - 1)) || (pixels.height & (pixels.height - 1))) samePot = false;
                for (size_t i = 3; i < pixels.pixels.size(); i += 4) if (pixels.pixels[i] < 255) { opaque = false; break; }
            }
            const int extrude = p.entries.size() == 1 || samePot ? 0 : 1;
            update("打包图集图片", 1);
            const auto packOutput = process(p.tools.packer, {L"--format", L"cocos2d", L"--texture-format", L"png", L"--max-size", L"2048",
                L"--size-constraints", L"NPOT", L"--disable-rotation", L"--shape-padding", L"2", L"--border-padding", L"2", L"--padding", L"0",
                L"--inner-padding", L"0", L"--trim-mode", L"None", L"--opt", opaque ? L"RGB888" : L"RGBA8888", L"--extrude", std::to_wstring(extrude),
                L"--force-publish", L"--data", L"atlas.plist", L"--sheet", L"atlas.png", L"images"}, temp.path, cancel);
            result["tool_output"] = packOutput;
            const auto atlasImage = image(temp.path / "atlas.png");
            if (atlasImage.width > 2048 || atlasImage.height > 2048) throw std::runtime_error("图集超过2048尺寸限制");
            convertPlist(temp.path / "atlas.plist", temp.path / "atlas.json", p.targets.front(), p.tools.mui, p.entries.size());
            update("生成图集KTX", 2); encode(p.tools, temp.path / "atlas.png", temp.path / "atlas.ktx", temp.path, cancel, atlasImage.width, atlasImage.height);
            update(p.atlasMetaTargets.empty() ? "整理图集 JSON" : "生成 Creator META", 3);
            if (!p.atlasMetaTargets.empty()) {
                writeCreatorMetas(p.outputBase, temp.path / "atlas", temp.path, &cancel);
                const auto metaBase = p.outputBase.filename().u8string();
                // Rebuild the frame JSON from the merged PLIST META so nine-slice borders
                // survive a repack and match the right-click/Cocos output.
                convertMetaToJson(temp.path / "creator-meta" / u8path(metaBase + ".plist.meta"),
                    temp.path / "atlas.json", withExtension(p.outputBase, ".json"));
            }
            cancelled(cancel); Transaction transaction(temp.path);
            try {
                update("保存图集、切图并更新游戏索引", 4);
                for (const auto& target : p.writes) transaction.remember(target);
                transaction.remember(p.tools.indexOutput);
                for (const auto& target : p.targets) { cancelled(cancel); replace(temp.path / ("atlas" + pathText(target.extension())), target); }
                for (size_t i = 0; i < p.entries.size(); ++i) {
                    cancelled(cancel);
                    if (key(p.entries[i].source) != key(p.sourceTargets[i]))
                        replace(temp.path / "images" / p.entries[i].source.filename(), p.sourceTargets[i]);
                }
                if (!p.atlasMetaTargets.empty()) {
                    const auto metaBase = p.outputBase.filename().u8string();
                    for (const auto* ext : {".png.meta", ".plist.meta", ".json.meta", ".ktx.meta"}) {
                        cancelled(cancel);
                        replace(temp.path / "creator-meta" / u8path(metaBase + ext), withExtension(p.outputBase, ext));
                    }
                }
                update("生成图集映射表", 4);
                process(p.tools.indexExe, {}, p.tools.indexDir, cancel);
                auto base = p.targets.front(); base.replace_extension();
                update("校验图集映射", 5);
                cancelled(cancel);
                verifyIndex(p.tools.indexOutput, temp.path / "atlas.json", base, p.tools.mui); cancelled(cancel);
            } catch (const std::exception& e) {
                const auto restoreError = transaction.rollback(); temp.keep = !restoreError.empty();
                throw std::runtime_error(std::string(e.what()) + restoreError + (temp.keep ? "\n恢复备份保留在：" + pathText(temp.path / "backup") : ""));
            }
            result["completed"] = p.entries.size(); result["remaining"] = 0;
            for (const auto& target : p.targets) result["outputs"].push_back(pathText(target));
            for (const auto& target : p.atlasMetaTargets) result["outputs"].push_back(pathText(target));
            for (const auto& target : p.sourceTargets) result["outputs"].push_back(pathText(target));
            result["index"] = pathText(p.tools.indexOutput); result["ok"] = true; update("图集打包完成", kPackProgressStages);
        } else {
            if (!p.textureMetaTargets.empty()) ensureAssetFolderMetas(p, p.output);
            for (size_t i = 0; i < p.entries.size(); ++i) {
                cancelled(cancel); const auto& entry = p.entries[i]; update("转换：" + pathText(entry.relative), int(i));
                try {
                    const auto snapshot = temp.path / "source.png";
                    fs::copy_file(entry.source, snapshot, fs::copy_options::overwrite_existing);
                    const auto pixels = image(snapshot);
                    std::array<fs::path, 2> stagedMetas;
                    if (!p.textureMetaTargets.empty()) {
                        const auto metas = makeTextureMetas(p.sourceTargets[i], p.targets[i], pixels.width, pixels.height, snapshot);
                        stagedMetas = {temp.path / "texture.png.meta", temp.path / "texture.ktx.meta"};
                        write(stagedMetas[0], creatorMetaText(metas.png)); write(stagedMetas[1], creatorMetaText(metas.ktx));
                    }
                    const auto encoded = encodeWithContextMenu(p.tools, snapshot, entry.source.filename(),
                        temp.path / ("convert-" + std::to_string(i)), cancel, pixels.width, pixels.height);
                    cancelled(cancel);
                    // Freeze the source during publication; never overwrite an edit made while encoding.
                    Handle sourceGuard;
                    sourceGuard.value = CreateFileW(entry.source.c_str(), GENERIC_READ, FILE_SHARE_READ,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (sourceGuard.value == INVALID_HANDLE_VALUE || read(entry.source) != read(snapshot))
                        throw std::runtime_error("源 PNG 在转换期间已变化或正在写入，请重试：" + pathText(entry.source));
                    ordered_json hashes;
                    if (!p.textureMetaTargets.empty())
                        hashes = textureHashes({snapshot, encoded, stagedMetas[0], stagedMetas[1]}, cancel);
                    Transaction transaction(temp.path / ("item-" + std::to_string(i)));
                    try {
                        transaction.remember(p.targets[i]);
                        const bool copySource = key(entry.source) != key(p.sourceTargets[i]);
                        if (copySource) transaction.remember(p.sourceTargets[i]);
                        if (!p.textureMetaTargets.empty())
                            for (const auto& target : p.textureMetaTargets[i]) transaction.remember(target);
                        replace(encoded, p.targets[i]);
                        cancelled(cancel);
                        if (copySource) replace(snapshot, p.sourceTargets[i]);
                        cancelled(cancel);
                        if (!p.textureMetaTargets.empty()) for (size_t meta = 0; meta < stagedMetas.size(); ++meta) {
                            replace(stagedMetas[meta], p.textureMetaTargets[i][meta]); cancelled(cancel);
                        }
                    } catch (const std::exception& e) {
                        const auto restoreError = transaction.rollback(); temp.keep = temp.keep || !restoreError.empty();
                        throw std::runtime_error(std::string(e.what()) + restoreError +
                            (restoreError.empty() ? "" : "\n恢复备份保留在：" + pathText(transaction.backupRoot)));
                    }
                    // A completed image and its metadata no longer need backups.
                    std::error_code cleanupError; fs::remove_all(transaction.backupRoot, cleanupError);
                    if (!p.textureMetaTargets.empty()) try {
                        const auto recordPath = textureRecordPath(request.textureProject, p.sourceTargets[i]);
                        Lock recordLock(recordPath, 5000);
                        const auto stagedRecord = temp.path / "conversion-record.json";
                        write(stagedRecord, ordered_json{{"version", 1}, {"hashes", hashes}}.dump());
                        replace(stagedRecord, recordPath);
                    } catch (const std::exception& e) {
                        result["warnings"].push_back(std::string("转换成功，但保存转换记录失败，下次可能重复转换：") + e.what());
                    }
                    result["outputs"].push_back(pathText(p.targets[i]));
                    if (!p.textureMetaTargets.empty())
                        for (const auto& target : p.textureMetaTargets[i]) result["outputs"].push_back(pathText(target));
                    result["outputs"].push_back(pathText(p.sourceTargets[i])); result["completed"] = result["completed"].get<int>() + 1;
                } catch (const std::exception& e) {
                    if (cancel.load()) throw;
                    result["failed"] = result["failed"].get<int>() + 1; result["errors"].push_back(pathText(entry.source) + "：" + e.what());
                }
                result["remaining"] = p.entries.size() - i - 1;
            }
            result["ok"] = result["failed"] == 0;
            if (!result["ok"].get<bool>()) result["error"] = "部分PNG转换失败，请查看错误列表";
            update("KTX批量转换完成", int(p.entries.size()));
        }
    } catch (const std::exception& e) { result["error"] = e.what(); result["cancelled"] = cancel.load(); }
    return result;
}
}
