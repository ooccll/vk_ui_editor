param(
    [string]$RendererSource = 'gui_imgui/gpu_preview.cpp',
    [string]$OutputDirectory = 'gui_imgui/build',
    [switch]$DxBackgroundBlur
)
$ErrorActionPreference = 'Stop'
Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    if (!(Test-Path gui_imgui/build/lists/kernel.txt) -or !(Test-Path gui_imgui/build/libfreetype.a)) {
        throw 'Run bash tools/build_gui_imgui.sh release to generate the kernel list and font library first.'
    }
    $kernelSources = Get-Content gui_imgui/build/lists/kernel.txt
    New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
    $common = @('-target', 'x86_64-windows-gnu', '-mcpu=baseline', '-std=c++17', '-O2', '-w', '-ffp-contract=off',
        '-I.', '-Isrc', '-Igui_imgui', '-Ithird_party/nlohmann', '-Ithird_party/stb', '-Ithird_party/skia-capi',
        '-Ithird_party/freetype/include', $RendererSource) + $kernelSources + @(
        'gui_imgui/build/libfreetype.a',
        '-ld3dcompiler_47', '-ld3d11', '-ldxgi', '-lole32', '-luuid', '-luser32', '-lgdi32', '-lshell32', '-ladvapi32')
    $blurTest = Join-Path $OutputDirectory 'dx_background_blur_test.exe'
    & zig c++ @common 'tests/dx_background_blur_test.cpp' '-o' $blurTest
    if ($LASTEXITCODE -ne 0) { throw 'DX background blur test build failed.' }
    if ($DxBackgroundBlur) {
        & (Resolve-Path $blurTest)
        if ($LASTEXITCODE -ne 0) { throw 'DX background blur test failed.' }
        return
    }
    & zig c++ @common '-municode' 'tests/gpu_engine_probe.cpp' '-o' (Join-Path $OutputDirectory 'gpu_engine_probe.exe')
    if ($LASTEXITCODE -ne 0) { throw 'GPU engine probe build failed.' }
    & zig c++ @common 'tests/gpu_prepared_test.cpp' '-o' (Join-Path $OutputDirectory 'gpu_prepared_test.exe')
    if ($LASTEXITCODE -ne 0) { throw 'GPU prepared test build failed.' }
    & zig c++ @common 'tests/native_text_raster_test.cpp' '-o' (Join-Path $OutputDirectory 'native_text_raster_test.exe')
    if ($LASTEXITCODE -ne 0) { throw 'Native text raster test build failed.' }
} finally {
    Pop-Location
}
