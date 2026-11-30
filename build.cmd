@echo off
rem build.cmd - build prefab_preview_c++ (C++ port of prefab_preview)
rem NOTE: keep this file ASCII-only; cmd.exe parses batch files in the console
rem codepage and fails silently on non-ASCII bytes.
setlocal
cd /d "%~dp0"
if not exist build mkdir build

rem ---------------------------------------------------------------- FreeType
rem Built into a static library first: zig c++ cannot compile C sources while
rem -std=c++17 is in effect, so the C library and the C++ tool are separate steps.
set FT=third_party\freetype
echo [1/2] building FreeType static library...
rem Pin both FreeType and C++ to generic x64, never the build machine's CPU.
zig build-lib -target x86_64-windows-gnu -mcpu=baseline -static -lc -OReleaseFast -DNDEBUG -DFT2_BUILD_LIBRARY ^
    -Ithird_party\ft-config -I%FT%\include ^
    %FT%\src\base\ftsystem.c %FT%\src\base\ftdebug.c %FT%\src\base\ftinit.c ^
    %FT%\src\base\ftbase.c %FT%\src\base\ftbitmap.c %FT%\src\base\ftglyph.c ^
    %FT%\src\base\ftstroke.c %FT%\src\base\ftmm.c ^
    %FT%\src\sfnt\sfnt.c %FT%\src\truetype\truetype.c %FT%\src\smooth\smooth.c ^
    %FT%\src\raster\raster.c %FT%\src\autofit\autofit.c %FT%\src\psnames\psnames.c ^
    %FT%\src\psaux\psaux.c %FT%\src\cff\cff.c ^
    -femit-bin=build\libfreetype.a
if errorlevel 1 (
    echo [FAIL] FreeType compile error
    exit /b 1
)

rem ------------------------------------------------------- prefab_preview_c++
rem -ffp-contract=off keeps float arithmetic step-by-step like numpy (pixel parity
rem for the PNG path); it is harmless for the state chain.
echo [2/2] building prefab_preview_c++.exe...
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 -O2 -ffp-contract=off -Wall -Wextra ^
    -I. -Isrc -Ithird_party\stb -Ithird_party\nlohmann -Ithird_party\skia-capi ^
    -Ithird_party\freetype\include ^
    src\main.cpp src\commands_state.cpp src\commands_compare.cpp src\commands_render.cpp src\commands_incr_selftest.cpp src\commands_query.cpp src\prefab_tree.cpp ^
    src\layout_world.cpp src\layout_component.cpp src\pipeline.cpp src\progress_bar.cpp src\runtime_visibility.cpp src\state_snapshot.cpp src\sfx_native.cpp src\animation_clip.cpp ^
    src\diagnostics.cpp src\sha256.cpp src\sfx_cache.cpp src\result_envelope.cpp src\query_request.cpp src\layout_trace.cpp ^
    src\state_compare.cpp src\asset_index.cpp src\font_tables.cpp src\font_resolve.cpp src\dx_text_catalog.cpp src\dx_localization.cpp ^
    src\text_common.cpp src\text_label.cpp src\text_rich.cpp src\html_parser.cpp ^
    src\text_prepare.cpp src\math_match.cpp src\render_node.cpp src\raster_image.cpp src\raster_filter.cpp src\glyph_raster.cpp src\text_raster.cpp src\text_raster_skia.cpp src\text_raster_native.cpp src\sprite_frame.cpp src\label_layout.cpp src\label_paint.cpp src\rich_paint.cpp src\draw_primitive.cpp src\bmfont.cpp src\pss_file.cpp src\sfx_render.cpp src\sfx_preview.cpp src\commands_render_sfx.cpp ^
    src\util.cpp src\prefab_model.cpp src\search_index.cpp src\index_binary.cpp src\commands_search.cpp src\prefab_id_resolver.cpp src\commands_resolve.cpp src\lua_file_cache.cpp src\lua_analyzer.cpp src\commands_lua.cpp src\dynamic_widgets.cpp src\commands_dynamic.cpp src\rich_text_runs.cpp src\commands_runs.cpp src\sha1.cpp src\commands_sig.cpp src\slice_manifest.cpp src\commands_manifest.cpp src\font_names.cpp src\slice_text_info.cpp src\slice_sprite_info.cpp src\commands_fontinfo.cpp src\slice_exporter.cpp src\commands_export.cpp src\cocos_clipboard.cpp src\commands_clipboard.cpp src\win_process.cpp src\ocr.cpp src\commands_ocr.cpp src\screenshot_text.cpp src\screenshot_structure.cpp src\commands_imsearch.cpp ^
    -Lbuild -lfreetype -luser32 -lgdi32 ^
    -o prefab_preview_c++.exe
if errorlevel 1 (
    echo [FAIL] compile error
    exit /b 1
)

echo [OK] build done: prefab_preview_c++.exe
endlocal
