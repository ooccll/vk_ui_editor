// ocr.cpp — 对应 screenshot_search.extract_ocr_text / _normalize_spaces
#include "ocr.h"

#include "raster_image.h"
#include "sha1.h"
#include "win_process.h"

#include <cstdlib>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {
namespace {

std::string tempRoot() {
#ifdef _WIN32
    wchar_t tmp[MAX_PATH];
    const DWORD len = GetTempPathW(MAX_PATH, tmp);
    std::string out;
    if (len > 0) {
        const int ulen = WideCharToMultiByte(CP_UTF8, 0, tmp, static_cast<int>(len), nullptr, 0,
                                             nullptr, nullptr);
        out.assign(static_cast<size_t>(ulen), '\0');
        WideCharToMultiByte(CP_UTF8, 0, tmp, static_cast<int>(len), &out[0], ulen, nullptr, nullptr);
    }
    if (!out.empty() && (out.back() == '\\' || out.back() == '/')) out.pop_back();
    return out;
#else
    return "/tmp";
#endif
}

std::string queryImageDir() {
    const char* configured = std::getenv("PREFAB_PREVIEW_QUERY_IMAGE_DIR");
    if (configured != nullptr && *configured != '\0') return configured;
    return tempRoot() + "\\prefab_preview_query_images";
}

// WinRT OCR 脚本（ASCII）。经 PowerShell 调用与 Python winrt 投影相同的引擎。
const char* kOcrScript = R"PS(param([string]$Path)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$WarningPreference = "SilentlyContinue"
Add-Type -AssemblyName System.Runtime.WindowsRuntime | Out-Null
$asTaskGeneric = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and
    $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' })[0]
function Await($op, $type) {
    $m = $asTaskGeneric.MakeGenericMethod($type)
    $t = $m.Invoke($null, @($op))
    $t.Wait(-1) | Out-Null
    return $t.Result
}
[Windows.Storage.StorageFile,Windows.Storage,ContentType=WindowsRuntime] | Out-Null
[Windows.Graphics.Imaging.BitmapDecoder,Windows.Graphics.Imaging,ContentType=WindowsRuntime] | Out-Null
[Windows.Media.Ocr.OcrEngine,Windows.Foundation,ContentType=WindowsRuntime] | Out-Null
$file = Await ([Windows.Storage.StorageFile]::GetFileFromPathAsync($Path)) ([Windows.Storage.StorageFile])
$stream = Await ($file.OpenAsync([Windows.Storage.FileAccessMode]::Read)) ([Windows.Storage.Streams.IRandomAccessStream])
$decoder = Await ([Windows.Graphics.Imaging.BitmapDecoder]::CreateAsync($stream)) ([Windows.Graphics.Imaging.BitmapDecoder])
$bitmap = Await ($decoder.GetSoftwareBitmapAsync()) ([Windows.Graphics.Imaging.SoftwareBitmap])
$engine = [Windows.Media.Ocr.OcrEngine]::TryCreateFromUserProfileLanguages()
if ($null -eq $engine) { exit 3 }
$result = Await ($engine.RecognizeAsync($bitmap)) ([Windows.Media.Ocr.OcrResult])
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
Write-Output $result.Text
)PS";

} // namespace

std::string normalizeOcrSpaces(const std::string& text) {
    // Python: " ".join(text.replace("\r"," ").replace("\n"," ").split())
    std::string replaced = text;
    for (char& c : replaced) {
        if (c == '\r' || c == '\n') c = ' ';
    }
    std::string out;
    bool pendingSpace = false;
    auto isWS = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\f' || c == '\v';
    };
    size_t i = 0;
    while (i < replaced.size()) {
        const unsigned char c = static_cast<unsigned char>(replaced[i]);
        if (isWS(c)) {
            if (!out.empty()) pendingSpace = true;
            i++;
            continue;
        }
        if (pendingSpace) { out.push_back(' '); pendingSpace = false; }
        out.push_back(replaced[i]);
        i++;
    }
    return out;
}

std::string extractOcrText(const std::string& imagePath, std::string& err) {
    err.clear();
    Image img;
    std::string decodeErr;
    if (!decodePng(imagePath, img, decodeErr)) {
        err = "OCR 需要 PNG 输入: " + decodeErr;
        return "";
    }
    const std::string dir = queryImageDir();
    std::error_code ec;
    fs::create_directories(u8path(dir), ec);
    const std::string digest = sha1Hex(img.pixels.data(), img.pixels.size()).substr(0, 16);
    const std::string queryPath = dir + "\\query_" + digest + ".png";
    std::string writeErr;
    if (!writePngRgba(queryPath, img, writeErr)) {
        err = writeErr;
        return "";
    }
    const std::string scriptPath = dir + "\\prefab_preview_ocr.ps1";
    if (!writeFileBin(u8path(scriptPath), kOcrScript, writeErr)) {
        err = writeErr;
        return "";
    }
    const std::string commandLine =
        "powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + scriptPath
        + "\" -Path \"" + queryPath + "\"";
    std::string raw;
    if (!runCaptureCommand(commandLine, 30000, raw)) {
        err = "PowerShell WinRT OCR 调用失败（需要 Windows 10+ 与 OCR 语言包）";
        return "";
    }
    return normalizeOcrSpaces(raw);
}

} // namespace pr