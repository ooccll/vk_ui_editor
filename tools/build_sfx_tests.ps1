param([switch]$Native)
$ErrorActionPreference = 'Stop'
Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    New-Item -ItemType Directory -Path build -Force | Out-Null
    $common = @('-target', 'x86_64-windows-gnu', '-mcpu=baseline', '-std=c++17', '-O2', '-I.', '-Isrc')
    $worker = @('src/sfx_preview.cpp', 'src/sfx_native.cpp', 'src/sfx_cache.cpp', 'src/win_process.cpp', '-luser32')
    & zig c++ @common '-municode' tests/sfx_cache_test.cpp src/sfx_cache.cpp -o build/sfx_cache_test.exe
    if ($LASTEXITCODE -ne 0) { throw 'Cache test build failed' }
    & build/sfx_cache_test.exe
    if ($LASTEXITCODE -ne 0) { throw 'Cache tests failed' }
    & zig c++ @common tests/sfx_thumbnail_cache_test.cpp src/pss_file.cpp -o build/sfx_thumbnail_cache_test.exe
    if ($LASTEXITCODE -ne 0) { throw 'Thumbnail cache test build failed' }
    & build/sfx_thumbnail_cache_test.exe
    if ($LASTEXITCODE -ne 0) { throw 'Thumbnail cache tests failed' }
    & zig c++ @common tests/sfx_preview_test.cpp src/sfx_preview.cpp src/win_process.cpp -o build/sfx_preview_test.exe
    if ($LASTEXITCODE -ne 0) { throw 'Worker test build failed' }
    & build/sfx_preview_test.exe
    if ($LASTEXITCODE -ne 0) { throw 'Worker tests failed' }
    if ($Native) {
        & zig c++ @common tests/sfx_native_worker_test.cpp @worker -o build/sfx_native_worker_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Native worker test build failed' }
        & build/sfx_native_worker_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Native worker tests failed' }
        & zig c++ @common '-municode' tests/sfx_update_probe.cpp @worker -o build/sfx_update_probe.exe
        if ($LASTEXITCODE -ne 0) { throw 'Update probe build failed' }
        & python tests/gui_sfx_cache_update.py
        if ($LASTEXITCODE -ne 0) { throw 'Native/GUI update tests failed' }
    }
} finally { Pop-Location }
