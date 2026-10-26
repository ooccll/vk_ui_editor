#include "editor_context.h"
#include "editor_platform.h"
#include "atlas_tools.h"
#include "editor_ai_panel.h"
#include "editor_log.h"
#include "editor_reference.h"
#include "editor_theme.h"
#include "editor_export.h"
#include "editor_persistence.h"
#include "editor_directory_refresh.h"
#include "editor_workspace.h"

namespace editor {

static void createRenderTarget(Application& app);
static std::wstring quoteWindowsArg(const std::wstring& arg);
static std::wstring modulePathW();
static bool sameFilePath(const std::filesystem::path& left, const std::filesystem::path& right);
static bool stageUpdateExe(const std::filesystem::path& source, std::filesystem::path& staged);
static std::wstring powershellSingleQuote(const std::wstring& value);
static bool launchUpdateHelper(const std::filesystem::path& current, const std::filesystem::path& staged);
static std::string exePathU8();

bool aiImeComposing(Application& app) { return app.platform.imeComposing; }

bool aiImeEnterBlocked(Application& app) {
    return app.platform.imeComposing || app.platform.imeEnterHeld || GetTickCount64() < app.platform.imeEnterBlockedUntil;
}

void aiHandleImeMessage(Application& app, UINT message, WPARAM key ) {
    switch (message) {
    case WM_IME_STARTCOMPOSITION:
        app.platform.imeComposing = true;
        break;
    case WM_IME_ENDCOMPOSITION:
        app.platform.imeComposing = false;
        app.platform.imeEnterBlockedUntil = GetTickCount64() + 150;
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (key == VK_RETURN && aiImeEnterBlocked(app)) app.platform.imeEnterHeld = true;
        break;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (key == VK_RETURN && app.platform.imeEnterHeld) {
            app.platform.imeEnterHeld = false;
            app.platform.imeEnterBlockedUntil = GetTickCount64() + 150;
        }
        break;
    case WM_KILLFOCUS:
        app.platform.imeComposing = app.platform.imeEnterHeld = false;
        app.platform.imeEnterBlockedUntil = 0;
        break;
    }
}

static void createRenderTarget(Application& app) {
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(app.platform.swapChain->GetBuffer(0, IID_PPV_ARGS(&back))) && back != nullptr) {
        app.platform.device->CreateRenderTargetView(back, nullptr, &app.platform.renderTarget);
        back->Release();
    }
}

bool initD3D(Application& app, HWND hwnd) {
    // 后备缓冲按**客户区**尺寸创建：原先用「请求的窗口尺寸」，它比客户区大一圈窗框
    // （本机实测大 22x56），于是首帧的可视区域与第一张 --shot 出图都比实际客户区大，
    // 一旦窗口尺寸变过（Ctrl+加减、拖分隔条等）才由 WM_SIZE 对齐到客户区。
    // 这里直接取客户区，两种情形就一致了。
    RECT client{};
    GetClientRect(hwnd, &client);
    const UINT clientW = static_cast<UINT>(std::max<LONG>(1, client.right - client.left));
    const UINT clientH = static_cast<UINT>(std::max<LONG>(1, client.bottom - client.top));
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = clientW;
    sd.BufferDesc.Height = clientH;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL fl{};
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                             nullptr, 0, D3D11_SDK_VERSION, &sd, &app.platform.swapChain, &app.platform.device,
                                             &fl, &app.platform.context))) {
        return false;
    }
    createRenderTarget(app);
    return app.platform.renderTarget != nullptr;
}

void cleanupRenderTarget(Application& app) {
    if (app.platform.renderTarget) { app.platform.renderTarget->Release(); app.platform.renderTarget = nullptr; }
}

// ---------------- 结果列表 ----------------
std::string exeDir() {
    wchar_t buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return "";
    return std::filesystem::path(std::wstring(buf, n)).parent_path().u8string();
}

void openDirNative(const std::string& dir) {
    const std::wstring w = u8path(dir).wstring();
    ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void runGame(WorkspaceState& st) {
    std::string executablePath;
    try {
        const auto project = atlasProjectRoot(st);
        if (project.empty() || st.prefabRoot.empty()) {
            st.logging.status = "运行游戏失败：未找到当前项目目录";
        } else {
            const auto executable = (pr::clientMuiForProject(u8path(project)).parent_path() /
                "bin64_m" / "JX3ClientX3DX64.exe").lexically_normal().make_preferred();
            executablePath = executable.u8string();
            std::error_code ec;
            if (!std::filesystem::is_regular_file(executable, ec)) {
                st.logging.status = "运行游戏失败：文件不存在或无法访问：" + executablePath;
                if (ec) st.logging.status += "（错误码 " + std::to_string(ec.value()) + "）";
            } else {
                const auto directory = executable.parent_path().wstring();
                std::wstring command = L"\"" + executable.wstring() + L"\"";
                STARTUPINFOW startup{};
                startup.cb = sizeof(startup);
                startup.dwFlags = STARTF_USESHOWWINDOW;
                startup.wShowWindow = SW_SHOWNORMAL;
                PROCESS_INFORMATION process{};
                if (CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                                   nullptr, directory.c_str(), &startup, &process)) {
                    CloseHandle(process.hThread);
                    CloseHandle(process.hProcess);
                    st.logging.status = "已启动游戏：" + executablePath;
                } else {
                    const DWORD error = GetLastError();
                    st.logging.status = "运行游戏失败（错误码 " + std::to_string(error) + "）：" + executablePath;
                }
            }
        }
    } catch (const std::exception& e) {
        st.logging.status = "运行游戏失败：" + executablePath + "；" + e.what();
    }
    logLine(st, st.logging.status);
}

void openPrefabDirectory(WorkspaceState& st, const std::filesystem::path& source) {
    std::error_code ec;
    auto prefab = std::filesystem::absolute(source, ec);
    if (ec) {
        st.logging.status = "预制路径无法解析：" + source.u8string();
        logLine(st, st.logging.status);
        return;
    }
    prefab = prefab.lexically_normal().make_preferred();
    const auto directory = prefab.parent_path();
    if (!std::filesystem::is_directory(directory, ec)) {
        st.logging.status = "预制所在目录不存在或无法访问：" + directory.u8string();
        logLine(st, st.logging.status);
        return;
    }
    HINSTANCE result;
    if (std::filesystem::is_regular_file(prefab, ec)) {
        const auto parameters = L"/select,\"" + prefab.wstring() + L"\"";
        result = ShellExecuteW(nullptr, L"open", L"explorer.exe", parameters.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        result = ShellExecuteW(nullptr, L"open", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    const auto code = reinterpret_cast<INT_PTR>(result);
    st.logging.status = code > 32 ? "已打开预制所在目录：" + directory.u8string() :
        "打开预制所在目录失败（错误码 " + std::to_string(code) + "）：" + directory.u8string();
    logLine(st, st.logging.status);
}

// 弹出系统「选择文件夹」对话框（Vista+ 原生 IFileDialog）；取消或失败返回空串。
// initial 非空时把浏览起点定位到该目录。COM 按调用成对初始化，未真正初始化时不反初始化。
std::string pickFolderDialog(HWND owner, const std::string& initial) {
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool needUninit = SUCCEEDED(hrInit);
    std::string picked;
    IFileDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&dlg)))) {
        DWORD opts = 0;
        if (SUCCEEDED(dlg->GetOptions(&opts))) {
            dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        }
        if (!initial.empty()) {
            // SHCreateItemFromParsingName 只认原生反斜杠路径：正斜杠或尾部斜杠会直接
            // 返回 E_INVALIDARG（默认根目录 "G:/HD/..." 就是正斜杠写法），那样 SetFolder
            // 根本不会被调用，弹窗会落到系统默认位置。这里先规范化再解析。
            std::filesystem::path startPath = u8path(initial);
            startPath.make_preferred();
            std::wstring w = startPath.wstring();
            while (w.size() > 3 && (w.back() == L'\\' || w.back() == L'/')) w.pop_back();
            IShellItem* start = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(w.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
                dlg->SetFolder(start);
                start->Release();
            }
        }
        if (SUCCEEDED(dlg->Show(owner))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item))) {
                PWSTR pw = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &pw))) {
                    picked = std::filesystem::path(std::wstring(pw)).u8string();
                    CoTaskMemFree(pw);
                }
                item->Release();
            }
        }
        dlg->Release();
    }
    if (needUninit) CoUninitialize();
    return picked;
}

std::vector<std::string> pickAiAttachmentFiles(HWND owner, const std::string& initial) {
    std::vector<std::string> result;
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool needUninit = SUCCEEDED(hrInit);
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dlg));
    if (SUCCEEDED(hr)) {
        DWORD opts = 0;
        if (SUCCEEDED(dlg->GetOptions(&opts)))
            dlg->SetOptions(opts | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
        const COMDLG_FILTERSPEC filters[] = {
            {L"图片文件", L"*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.tga;*.dds"},
            {L"所有文件", L"*.*"}
        };
        dlg->SetFileTypes(2, filters);
        if (!initial.empty()) {
            auto startPath = u8path(initial); startPath.make_preferred();
            IShellItem* start = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(startPath.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
                dlg->SetFolder(start); start->Release();
            }
        }
        if (SUCCEEDED(dlg->Show(owner))) {
            IShellItemArray* items = nullptr;
            if (SUCCEEDED(dlg->GetResults(&items))) {
                DWORD count = 0; items->GetCount(&count);
                for (DWORD i = 0; i < count; ++i) {
                    IShellItem* item = nullptr; PWSTR path = nullptr;
                    if (SUCCEEDED(items->GetItemAt(i, &item)) &&
                        SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                        result.push_back(std::filesystem::path(std::wstring(path)).u8string());
                        CoTaskMemFree(path);
                    }
                    if (item) item->Release();
                }
                items->Release();
            }
        }
        dlg->Release();
    }
    if (needUninit) CoUninitialize();
    return result;
}

static uint8_t clipboardMaskValue(uint32_t value, uint32_t mask) {
    if (!mask) return 0;
    unsigned shift = 0; while (((mask >> shift) & 1u) == 0u && shift < 32) ++shift;
    const uint32_t normalized = (value & mask) >> shift;
    const uint32_t maxValue = mask >> shift;
    return static_cast<uint8_t>((normalized * 255u + maxValue / 2u) / maxValue);
}

static bool clipboardDibToImage(const void* raw, pr::Image& image) {
    if (!raw) return false;
    const auto* header = static_cast<const BITMAPINFOHEADER*>(raw);
    if (header->biSize < sizeof(BITMAPINFOHEADER) || header->biWidth <= 0 || header->biHeight == 0 || header->biPlanes != 1)
        return false;
    const int width = header->biWidth, height = std::abs(header->biHeight);
    const int bits = header->biBitCount;
    if (bits != 16 && bits != 24 && bits != 32) return false;
    if (static_cast<uint64_t>(width) * static_cast<uint64_t>(height) > 64ull * 1024ull * 1024ull) return false;
    const auto* bytes = static_cast<const uint8_t*>(raw);
    size_t offset = header->biSize;
    uint32_t redMask = 0x00ff0000u, greenMask = 0x0000ff00u, blueMask = 0x000000ffu, alphaMask = 0;
    if (header->biCompression == BI_BITFIELDS) {
        if (header->biSize >= sizeof(BITMAPV4HEADER)) {
            const auto* v4 = reinterpret_cast<const BITMAPV4HEADER*>(raw);
            redMask = v4->bV4RedMask; greenMask = v4->bV4GreenMask; blueMask = v4->bV4BlueMask;
            alphaMask = v4->bV4AlphaMask;
        } else {
            const auto* masks = reinterpret_cast<const uint32_t*>(bytes + offset);
            redMask = masks[0]; greenMask = masks[1]; blueMask = masks[2]; offset += 12;
        }
    } else if (bits == 16) {
        redMask = 0x7c00u; greenMask = 0x03e0u; blueMask = 0x001fu;
    }
    const size_t rowBytes = ((static_cast<size_t>(width) * bits + 31u) / 32u) * 4u;
    const auto* pixels = bytes + offset;
    image = pr::Image(width, height);
    for (int y = 0; y < height; ++y) {
        const int sourceY = header->biHeight > 0 ? height - 1 - y : y;
        const auto* row = pixels + static_cast<size_t>(sourceY) * rowBytes;
        for (int x = 0; x < width; ++x) {
            uint32_t value = 0;
            if (bits == 16) value = row[x * 2] | (static_cast<uint32_t>(row[x * 2 + 1]) << 8);
            else if (bits == 24) value = row[x * 3] | (static_cast<uint32_t>(row[x * 3 + 1]) << 8) | (static_cast<uint32_t>(row[x * 3 + 2]) << 16);
            else value = row[x * 4] | (static_cast<uint32_t>(row[x * 4 + 1]) << 8) |
                (static_cast<uint32_t>(row[x * 4 + 2]) << 16) | (static_cast<uint32_t>(row[x * 4 + 3]) << 24);
            auto* pixel = image.at(x, y);
            pixel[0] = clipboardMaskValue(value, redMask);
            pixel[1] = clipboardMaskValue(value, greenMask);
            pixel[2] = clipboardMaskValue(value, blueMask);
            pixel[3] = alphaMask ? clipboardMaskValue(value, alphaMask) : 255;
            if (bits == 32 && !alphaMask && pixel[3] == 0) pixel[3] = 255;
        }
    }
    return true;
}

static bool clipboardBitmapToImage(HBITMAP bitmap, pr::Image& image) {
    if (!bitmap) return false;
    BITMAP info{}; if (!GetObjectW(bitmap, sizeof(info), &info) || info.bmWidth <= 0 || info.bmHeight <= 0) return false;
    HDC dc = GetDC(nullptr); if (!dc) return false;
    BITMAPINFO request{}; request.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); request.bmiHeader.biWidth = info.bmWidth;
    request.bmiHeader.biHeight = -info.bmHeight; request.bmiHeader.biPlanes = 1; request.bmiHeader.biBitCount = 32; request.bmiHeader.biCompression = BI_RGB;
    std::vector<uint8_t> pixels(static_cast<size_t>(info.bmWidth) * info.bmHeight * 4);
    const bool ok = GetDIBits(dc, bitmap, 0, info.bmHeight, pixels.data(), &request, DIB_RGB_COLORS) == info.bmHeight;
    ReleaseDC(nullptr, dc); if (!ok) return false;
    image = pr::Image(info.bmWidth, info.bmHeight);
    for (size_t i = 0; i < pixels.size(); i += 4) { image.pixels[i] = pixels[i + 2]; image.pixels[i + 1] = pixels[i + 1]; image.pixels[i + 2] = pixels[i]; image.pixels[i + 3] = pixels[i + 3] ? pixels[i + 3] : 255; }
    return true;
}

bool captureClipboardImage(pr::Image& image, std::string& error) {
    image = pr::Image{}; error.clear();
    if (!OpenClipboard(nullptr)) { error = "无法打开剪贴板"; return false; }
    bool ok = false;
    const UINT pngFormat = RegisterClipboardFormatW(L"PNG");
    if (pngFormat) if (HANDLE data = GetClipboardData(pngFormat)) {
        if (const auto* raw = static_cast<const char*>(GlobalLock(data))) {
            std::string bytes(raw, raw + GlobalSize(data)); std::string decodeError;
            ok = pr::decodeImageBytes(bytes, image, decodeError); GlobalUnlock(data);
        }
    }
    if (!ok) if (HANDLE data = GetClipboardData(CF_DIBV5)) {
        const auto* raw = GlobalLock(data); ok = clipboardDibToImage(raw, image); if (raw) GlobalUnlock(data);
    }
    if (!ok) if (HANDLE data = GetClipboardData(CF_DIB)) {
        const auto* raw = GlobalLock(data); ok = clipboardDibToImage(raw, image); if (raw) GlobalUnlock(data);
    }
    if (!ok) if (HBITMAP bitmap = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP))) ok = clipboardBitmapToImage(bitmap, image);
    if (!ok) error = "剪贴板中没有位图截图";
    CloseClipboard(); return ok;
}

PrefabSaveChoice pickPrefabSaveDialog(Application& app, HWND owner, const WorkspaceState& st,
                                      const std::string& defaultName ,
                                      const std::string& initialDir ,
                                      const std::wstring& title ) {
    if (!app.testPrefabSaveChoices.empty()) {
        auto result = std::move(app.testPrefabSaveChoices.front());
        app.testPrefabSaveChoices.pop_front(); return result;
    }
    PrefabSaveChoice result;
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileSaveDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (SUCCEEDED(hr)) {
        DWORD options = 0;
        hr = dialog->GetOptions(&options);
        if (SUCCEEDED(hr)) hr = dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
            FOS_OVERWRITEPROMPT | FOS_STRICTFILETYPES | FOS_NOCHANGEDIR);
        const COMDLG_FILTERSPEC filters[] = {{L"预制文件 (*.prefab)", L"*.prefab"}};
        if (SUCCEEDED(hr)) hr = dialog->SetFileTypes(1, filters);
        if (SUCCEEDED(hr)) hr = dialog->SetDefaultExtension(L"prefab");
        const std::string fileName = defaultName.empty() ? st.currentName + ".prefab" : defaultName;
        if (SUCCEEDED(hr)) hr = dialog->SetFileName(u8path(fileName).c_str());
        dialog->SetTitle(title.c_str());
        auto folder = u8path(initialDir.empty() ? st.prefabRoot : initialDir); folder.make_preferred();
        IShellItem* start = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
            dialog->SetFolder(start); start->Release();
        }
        if (SUCCEEDED(hr)) hr = dialog->Show(owner);
        if (SUCCEEDED(hr)) {
            IShellItem* item = nullptr;
            hr = dialog->GetResult(&item);
            if (SUCCEEDED(hr)) {
                PWSTR path = nullptr;
                hr = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
                if (SUCCEEDED(hr)) { result.path = fs::path(path).u8string(); CoTaskMemFree(path); }
                item->Release();
            }
        }
        dialog->Release();
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        result.error = "保存对话框失败（HRESULT " + std::to_string(static_cast<long>(hr)) + "）";
    result.overwrite = true;  // 系统对话框已经完成同名覆盖确认。
    return result;
}

void openOutputDir() { openDirNative(outputDir()); }

// MSVC 文档的 Windows 命令行参数转义（正确处理内层引号与结尾反斜杠）

static std::wstring quoteWindowsArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') { ++it; ++backslashes; }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

static std::wstring modulePathW() {
    std::vector<wchar_t> buffer(32768);
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size() - 1) return std::wstring(buffer.data(), length);
        if (buffer.size() >= 1u << 20) return {};
        buffer.resize(buffer.size() * 2);
    }
}

std::string exeModifiedTime() {
    const std::wstring path = modulePathW();
    if (path.empty()) return {};
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes)) return {};
    SYSTEMTIME utc{}, local{};
    if (!FileTimeToSystemTime(&attributes.ftLastWriteTime, &utc) ||
        !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return {};
    char formatted[32]{};
    std::snprintf(formatted, sizeof(formatted), "%04u-%02u-%02u %02u:%02u",
                  static_cast<unsigned>(local.wYear), static_cast<unsigned>(local.wMonth),
                  static_cast<unsigned>(local.wDay), static_cast<unsigned>(local.wHour),
                  static_cast<unsigned>(local.wMinute));
    return formatted;
}

static bool sameFilePath(const std::filesystem::path& left, const std::filesystem::path& right) {
    std::error_code ec;
    if (std::filesystem::equivalent(left, right, ec) && !ec) return true;
    ec.clear();
    const auto leftAbs = std::filesystem::absolute(left, ec).lexically_normal();
    if (ec) return false;
    ec.clear();
    const auto rightAbs = std::filesystem::absolute(right, ec).lexically_normal();
    if (ec) return false;
    return _wcsicmp(leftAbs.c_str(), rightAbs.c_str()) == 0;
}

static bool stageUpdateExe(const std::filesystem::path& source, std::filesystem::path& staged) {
    wchar_t tempBuffer[MAX_PATH]{};
    const DWORD length = GetTempPathW(_countof(tempBuffer), tempBuffer);
    if (length == 0 || length >= _countof(tempBuffer)) return false;
    const std::filesystem::path updateDir =
        std::filesystem::path(tempBuffer) / L"vk_ui_editor_update";
    std::error_code ec;
    std::filesystem::create_directories(updateDir, ec);
    if (ec) return false;
    staged = updateDir / (L"vk_ui_editor-" + std::to_wstring(GetCurrentProcessId()) +
                          L"-" + std::to_wstring(GetTickCount64()) + L".exe");
    if (!CopyFileW(source.c_str(), staged.c_str(), FALSE)) {
        staged.clear();
        return false;
    }
    return true;
}

static std::wstring powershellSingleQuote(const std::wstring& value) {
    std::wstring quoted = L"'";
    for (const wchar_t c : value) {
        quoted.push_back(c);
        if (c == L'\'') quoted.push_back(L'\'');
    }
    quoted.push_back(L'\'');
    return quoted;
}

static bool launchUpdateHelper(const std::filesystem::path& current, const std::filesystem::path& staged) {
    const std::wstring script =
        L"$ErrorActionPreference='SilentlyContinue'; "
        L"$pidToWait=" + std::to_wstring(GetCurrentProcessId()) + L"; "
        L"$target=" + powershellSingleQuote(current.wstring()) + L"; "
        L"$source=" + powershellSingleQuote(staged.wstring()) + L"; "
        L"$workdir=" + powershellSingleQuote(current.parent_path().wstring()) + L"; "
        L"try { Wait-Process -Id $pidToWait -Timeout 30 -ErrorAction SilentlyContinue } catch {}; "
        L"$copied=$false; "
        L"for ($i=0; $i -lt 20; $i++) { "
        L"try { Copy-Item -LiteralPath $source -Destination $target -Force -ErrorAction Stop; "
        L"$copied=$true; break } catch { Start-Sleep -Milliseconds 500 } }; "
        L"if ($copied) { try { Start-Process -FilePath $target -WorkingDirectory $workdir } catch {} }; "
        L"try { Remove-Item -LiteralPath $source -Force } catch {}";
    std::wstring command = quoteWindowsArg(L"powershell.exe") +
        L" -NoLogo -NoProfile -NonInteractive -WindowStyle Hidden -Command " +
        quoteWindowsArg(script);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');
    const BOOL created = CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    if (!created) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

bool restartForAvailableUpdate() {
    const std::wstring currentText = modulePathW();
    if (currentText.empty()) return false;
    const std::filesystem::path current(currentText);
    const std::filesystem::path source(kUpdateSourceExe);
    if (sameFilePath(current, source)) return false;
    std::error_code ec;
    const auto sourceTime = std::filesystem::last_write_time(source, ec);
    if (ec) return false;
    ec.clear();
    const auto currentTime = std::filesystem::last_write_time(current, ec);
    if (ec || sourceTime <= currentTime) return false;
    std::filesystem::path staged;
    if (!stageUpdateExe(source, staged)) return false;
    if (launchUpdateHelper(current, staged)) return true;
    std::error_code removeEc;
    std::filesystem::remove(staged, removeEc);
    return false;
}

static std::string exePathU8() {
    wchar_t buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return "";
    return std::filesystem::path(std::wstring(buf, n)).u8string();
}

// 对应 gui.py._open_dynamic_widget_external：**新运行一个本工具实例**打开该动态控件。
// 子实例带 --prefab-root 与 --no-state（原版靠「带初始 prefab 时禁用状态保存」达到同样目的，
// 避免子窗口退出时覆盖父窗口的 gui_state.json），并用 --preview-state 继承当前预览选项。
void openDynamicWidgetNewInstance(Application& app, const WorkspaceState& st, const DynamicRow& row) {
    const std::string target = row.path.empty() ? row.luaPath : row.path;
    std::error_code ec;
    if (target.empty()
        || !std::filesystem::is_regular_file(std::filesystem::path(u8path(target).wstring()), ec)) {
        return;   // 调用方按原版文案报「动态 Widget 文件不存在」
    }
    const std::string exe = exePathU8();
    if (exe.empty()) return;
    std::wstring args = quoteWindowsArg(u8path(exe).wstring());
    args += L" " + quoteWindowsArg(L"--open") + L" " + quoteWindowsArg(u8path(target).wstring());
    if (!st.prefabRoot.empty()) {
        args += L" " + quoteWindowsArg(L"--prefab-root") + L" " +
                quoteWindowsArg(u8path(st.prefabRoot).wstring());
    }
    args += L" " + quoteWindowsArg(L"--no-state");
    args += L" --game-font " + quoteWindowsArg(u8path(app.gameFont.style).wstring());
    if (!app.gameFont.directory.empty())
        args += L" --game-font-directory " + quoteWindowsArg(u8path(app.gameFont.directory).wstring());
    const std::string stateJson = buildPreviewStateJson(st).dump(-1);
    args += L" " + quoteWindowsArg(L"--preview-state") + L" " +
            quoteWindowsArg(u8path(stateJson).wstring());
    if (!st.automation.spawnProbe.empty()) {
        args += L" " + quoteWindowsArg(L"--probe-dump") + L" " +
                quoteWindowsArg(u8path(st.automation.spawnProbe).wstring());
    }
    const std::wstring exeW = u8path(exe).wstring();
    const std::wstring cwdW = u8path(exeDir()).wstring();
    const HINSTANCE rc = ShellExecuteW(nullptr, L"open", exeW.c_str(), args.c_str(),
                                       cwdW.empty() ? nullptr : cwdW.c_str(), SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(rc) <= 32) {
        throw std::runtime_error("ShellExecuteW 失败 code=" +
                                 std::to_string(static_cast<long long>(
                                     reinterpret_cast<INT_PTR>(rc))));
    }
}

// ---------------- 主界面 ----------------
void updateWindowTitle(Application& app, const WorkspaceState& st) {
    std::error_code ec;
    std::filesystem::path root = std::filesystem::absolute(u8path(st.prefabRoot), ec);
    if (ec) root = u8path(st.prefabRoot);
    root = root.lexically_normal();
    root.make_preferred();
    const std::wstring title = L"Prefab预览 - " + root.wstring();
    SetWindowTextW(app.platform.window, title.c_str());
}

// ---------------- Win32 窗口过程 ----------------
LRESULT WINAPI wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* application = reinterpret_cast<Application*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        application = static_cast<Application*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(application));
    }
    if (!application) return DefWindowProcW(hwnd, msg, wParam, lParam);
    auto& app = *application;
    if (msg == WM_DROPFILES) {
        const HDROP drop = reinterpret_cast<HDROP>(wParam);
        POINT point{};
        // The atlas editor owns drops that land in its modal first. Keep the
        // handle alive until the consumer has copied all paths; only the
        // consumer that returns true is responsible for cleanup. The AI and
        // reference handlers retain their existing fallback behavior.
        const bool hasPoint = DragQueryPoint(drop, &point);
        if (hasPoint && atlas::handleDropFiles(drop, point)) {
            DragFinish(drop);
        } else if (hasPoint && aiHandleDropFiles(app, drop, point)) {
            DragFinish(drop);
        } else {
            receiveReferenceDrop(app, hwnd, drop);
        }
        return 0;
    }
    if (msg == WM_PASTE && aiHandlePaste(app)) return 0;
    aiHandleImeMessage(app, msg, wParam);
    if (app.platform.nodeDragCursor.handleMessage(msg, lParam)) return TRUE;
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) return true;
    switch (msg) {
        case WM_ACTIVATEAPP:
            if (wParam) requestPrefabDirectoryRefresh(app);
            break;
        case WM_SIZE: {
            if (app.platform.wasMinimized && wParam != SIZE_MINIMIZED) requestPrefabDirectoryRefresh(app);
            app.platform.wasMinimized = wParam == SIZE_MINIMIZED;
            if (app.platform.device != nullptr && wParam != SIZE_MINIMIZED) {
                cleanupRenderTarget(app);
                app.platform.swapChain->ResizeBuffers(0, static_cast<UINT>(LOWORD(lParam)),
                                      static_cast<UINT>(HIWORD(lParam)), DXGI_FORMAT_UNKNOWN, 0);
                createRenderTarget(app);
            }
            return 0;
        }
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_DPICHANGED: {
            // 窗口被拖到不同 DPI 的显示器：按系统建议矩形调整窗口，并重算界面缩放
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested != nullptr) {
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left, suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            if (ImGui::GetCurrentContext() != nullptr) {
                setUiScaleBase(app, queryDpiScale(hwnd));   // 换屏改的是基准，用户的微调倍数保留
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        case WM_CLOSE:
            app.platform.closeRequested = true;
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// namespace
// Windows 下 main(int,char**) 的 argv 由 CRT 按 ANSI 代码页（CP936）转换而来，
// 含中文的参数会乱码（Python 工具没这个问题，因为 Python3 用的是宽命令行）。
// 这里直接用 GetCommandLineW + CommandLineToArgvW 取 UTF-16 再转 UTF-8，
// 使 --open/--prefab-root/--search 等都能安全携带中文（含空格/引号的转义也由系统处理）。
std::vector<std::string> wideArgsUtf8() {
    std::vector<std::string> args;
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv == nullptr) return args;
    for (int i = 0; i < wargc; i++) {
        const int len =
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s(len > 1 ? static_cast<size_t>(len - 1) : 0, '\0');
        if (len > 1) {
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), len, nullptr, nullptr);
        }
        args.push_back(std::move(s));
    }
    LocalFree(wargv);
    return args;
}

namespace {
constexpr UINT_PTR kSharedLaunchWarningTimerId = 0x534C;
constexpr UINT kSharedLaunchWarningTimeoutMs = 10000;
struct SharedLaunchWarningState {
    HWND window = nullptr;
    bool timerActive = false;
};
thread_local SharedLaunchWarningState sharedLaunchWarning;

void CALLBACK sharedLaunchWarningTimeout(HWND window, UINT, UINT_PTR timerId, DWORD) {
    if (window != sharedLaunchWarning.window || !sharedLaunchWarning.timerActive ||
        timerId != kSharedLaunchWarningTimerId) return;
    KillTimer(window, timerId);
    sharedLaunchWarning.timerActive = false;
    PostMessageW(window, WM_CLOSE, 0, 0);
}

LRESULT CALLBACK sharedLaunchWarningHook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HCBT_ACTIVATE && sharedLaunchWarning.window == nullptr) {
        // 只在提示框首次激活时计时，切换窗口后重新激活不会重置倒计时。
        sharedLaunchWarning.window = reinterpret_cast<HWND>(wParam);
        sharedLaunchWarning.timerActive =
            SetTimer(sharedLaunchWarning.window, kSharedLaunchWarningTimerId,
                     kSharedLaunchWarningTimeoutMs, sharedLaunchWarningTimeout) != 0;
        if (!sharedLaunchWarning.timerActive) {
            // 无法创建定时器时也不能留在阻塞提示框中。
            PostMessageW(sharedLaunchWarning.window, WM_CLOSE, 0, 0);
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

void showSharedLaunchWarning() {
    sharedLaunchWarning = {};
    const HHOOK hook = SetWindowsHookExW(WH_CBT, sharedLaunchWarningHook, nullptr,
                                       GetCurrentThreadId());
    if (hook == nullptr) return;
    MessageBoxW(nullptr, L"请勿在共享库中直接运行", L"提示", MB_OK | MB_ICONWARNING);
    if (sharedLaunchWarning.timerActive) {
        KillTimer(sharedLaunchWarning.window, kSharedLaunchWarningTimerId);
    }
    UnhookWindowsHookEx(hook);
    sharedLaunchWarning = {};
}
}

// 共享库中的发布目录只用于存放和分发工具，不允许直接从那里启动 GUI。
// 使用宽路径读取当前模块，避免中文路径经过本地代码页后匹配失败。
bool rejectSharedLibraryLaunch() {
    std::vector<wchar_t> buffer(512);
    std::wstring modulePath;
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                                 static_cast<DWORD>(buffer.size()));
        if (length == 0) return false;
        // Windows 在缓冲区不足时返回截断长度；扩大缓冲区后重试。
        if (length < buffer.size() - 1 || buffer.size() >= 32768) {
            modulePath.assign(buffer.data(), length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }

    for (wchar_t& ch : modulePath) {
        if (ch == L'/') ch = L'\\';
    }
    const std::wstring marker = L"剑网3ui共享库\\共享软件\\";
    const size_t markerLength = marker.size();
    if (modulePath.size() < markerLength) return false;
    for (size_t offset = 0; offset + markerLength <= modulePath.size(); ++offset) {
        if (CompareStringOrdinal(modulePath.data() + offset,
                                 static_cast<int>(markerLength), marker.data(),
                                 static_cast<int>(markerLength), TRUE) == CSTR_EQUAL) {
            showSharedLaunchWarning();
            return true;
        }
    }
    return false;
}
}
