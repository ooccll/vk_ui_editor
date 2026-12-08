#!/usr/bin/env bash
# tools/build_gui_imgui.sh — 构建 ImGui(Win32+D3D11) 前端；内核源码**进程内**静态链入
#
# 源文件列表从根目录 build.cmd 解析，GUI 和内核都使用 Zig 构建并链接到同一个 EXE。
# 默认文字后端使用静态链接的 FreeType。
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
OUT=gui_imgui/build
IG=third_party/imgui
mkdir -p "$OUT" "$OUT/lists"

MODE="${1:-release}"
case "$MODE" in
    release)
        EXE="$OUT/vk_ui_editor.exe"
        FT_LIB="$OUT/libfreetype.a"
        CXX_FLAGS=(-O2 -ffunction-sections -fdata-sections -DEDITOR_RELEASE_UPDATES)
        LINK_FLAGS=(-Wl,--gc-sections -Wl,--strip-all)
        FT_FLAGS=(-OReleaseFast -DNDEBUG)
        TEST_SOURCES=()
        rm -f "$OUT/vk_ui_editor.pdb"
        ;;
    small)
        EXE="$OUT/vk_ui_editor_small.exe"
        FT_LIB="$OUT/libfreetype_small.a"
        CXX_FLAGS=(-Oz -ffunction-sections -fdata-sections)
        LINK_FLAGS=(-Wl,--gc-sections -Wl,--strip-all)
        FT_FLAGS=(-OReleaseSmall -DNDEBUG)
        TEST_SOURCES=()
        rm -f "$OUT/vk_ui_editor_small.pdb"
        ;;
    debug)
        EXE="$OUT/vk_ui_editor_debug.exe"
        FT_LIB="$OUT/libfreetype_debug.a"
        CXX_FLAGS=(-O0 -gcodeview -DEDITOR_ENABLE_GUI_TESTS)
        LINK_FLAGS=()
        FT_FLAGS=(-ODebug -fno-strip)
        TEST_SOURCES=(gui_imgui/editor_screenshot.cpp gui_imgui/editor_test_driver.cpp)
        ;;
    *)
        echo "usage: $0 [release|small|debug]"
        exit 2
        ;;
esac

echo "[0/3] embedding Prefab AI rules ..."
python tools/embed_prefab_rules.py doc/PREFAB_AI_RULES.md gui_imgui/prefab_ai_rules_data.h

python - "$OUT/lists" <<'PY'
import io, sys
bs = chr(92); nl = chr(10); out = sys.argv[1]
s = io.open("build.cmd", encoding="utf-8").read()
toks = sorted({t.replace(bs, "/") for t in s.split()
               if t.startswith("src" + bs) and t.endswith(".cpp")})
toks = [t for t in toks if t != "src/main.cpp"]     # GUI 自带 main
io.open(out + "/kernel.txt", "w", encoding="utf-8", newline=nl).write(nl.join(toks) + nl)
print("[list] kernel cpp=%d (excl. main.cpp)" % len(toks))
ft = sorted({t.replace("%FT%" + bs, "third_party/freetype/").replace(bs, "/")
             for t in s.split() if t.startswith("%FT%" + bs) and t.endswith(".c")})
# ImGui FreeType 加载器需要合成粗体/斜体入口；内核原有列表不含此模块。
ft = sorted(set(ft) | {"third_party/freetype/src/base/ftsynth.c"})
io.open(out + "/freetype.txt", "w", encoding="utf-8", newline=nl).write(nl.join(ft) + nl)
print("[list] freetype c=%d" % len(ft))
worker = io.open("tools/ccreator_export.js", encoding="utf-8").read()
io.open("gui_imgui/build/ccreator_worker_data.h", "w", encoding="utf-8", newline=nl).write(
    '#pragma once\ninline constexpr const char* kCcreatorWorkerSource = R"CCREWORKER(' + worker + ')CCREWORKER";\n')
font_catalog = io.open("tools/dx_font_catalog.js", encoding="utf-8").read()
io.open("gui_imgui/build/dx_font_catalog_data.h", "w", encoding="utf-8", newline=nl).write(
    '#pragma once\ninline constexpr const char* kDxFontCatalogSource = R"DXFONTCATALOG(' + font_catalog + ')DXFONTCATALOG";\n')
audit = io.open("tools/dx_resource_audit.py", encoding="utf-8").read()
io.open("gui_imgui/build/dx_audit_data.h", "w", encoding="utf-8", newline=nl).write(
    '#pragma once\ninline constexpr const char* kDxAuditSource = R"DXAUDIT(' + audit + ')DXAUDIT";\n')
PY

# Always build our own portable FreeType: build/libfreetype.a may be a stale
# native-CPU library even when the GUI itself is compiled for generic x64.
echo "[1/2] compiling generic x64 FreeType ..."
zig build-lib -target x86_64-windows-gnu -mcpu=baseline \
    -static -lc "${FT_FLAGS[@]}" -DFT2_BUILD_LIBRARY \
    -Ithird_party/ft-config -Ithird_party/freetype/include \
    $(tr '\n' ' ' < "$OUT/lists/freetype.txt") \
    -femit-bin="$FT_LIB"

echo "[2/3] compiling Windows icon resource ..."
zig rc -I gui_imgui -Fo "$OUT/app_icon.res" gui_imgui/app_icon.rc

echo "[3/3] compiling ImGui + kernel + app (zig c++) ..."
zig c++ -target x86_64-windows-gnu -mcpu=baseline -std=c++17 "${CXX_FLAGS[@]}" -w -ffp-contract=off \
    -DIMGUI_USE_WCHAR32 \
    -DIMGUI_ENABLE_WIN32_DEFAULT_IME_FUNCTIONS \
    -I. -Isrc -Ithird_party/nlohmann -Ithird_party/stb -Ithird_party/skia-capi \
    -Ithird_party/freetype/include -I"$IG" -I"$IG/backends" \
    gui_imgui/main.cpp \
    gui_imgui/app_update.cpp \
    gui_imgui/editor_update.cpp \
    gui_imgui/editor_ai_controller.cpp \
    gui_imgui/editor_ai_panel.cpp \
    gui_imgui/editor_ai_text.cpp \
    gui_imgui/editor_automation.cpp \
    gui_imgui/editor_dx_scroll.cpp \
    gui_imgui/editor_canvas.cpp \
    gui_imgui/editor_canvas_gizmo.cpp \
    gui_imgui/editor_context.cpp \
    gui_imgui/editor_command_host.cpp \
    gui_imgui/node_query.cpp \
    gui_imgui/spatial_query.cpp \
    gui_imgui/layout_sources.cpp \
    gui_imgui/node_visual_facts.cpp \
    gui_imgui/editor_directory_refresh.cpp gui_imgui/directory_monitor.cpp \
    gui_imgui/editor_edit_actions.cpp \
    gui_imgui/editor_export.cpp \
    gui_imgui/editor_external_mcp.cpp \
    gui_imgui/editor_index_jobs.cpp \
    gui_imgui/editor_inspector_panel.cpp \
    gui_imgui/editor_layout.cpp \
    gui_imgui/editor_localization.cpp \
    gui_imgui/editor_list_panel.cpp \
    gui_imgui/editor_file_actions.cpp \
    gui_imgui/editor_log.cpp \
    gui_imgui/editor_log_panel.cpp \
    gui_imgui/editor_measurement.cpp \
    gui_imgui/editor_menu.cpp \
    gui_imgui/editor_svn.cpp gui_imgui/svn_collect.cpp gui_imgui/svn_commit.cpp \
    gui_imgui/editor_game_font.cpp \
    gui_imgui/editor_dx_font_catalog.cpp \
    gui_imgui/editor_options.cpp \
    gui_imgui/editor_overlay.cpp \
    gui_imgui/editor_persistence.cpp \
    gui_imgui/editor_platform.cpp \
    gui_imgui/network_launch_guard.cpp \
    gui_imgui/editor_playback.cpp \
    gui_imgui/editor_preview.cpp \
    gui_imgui/editor_reference.cpp \
    gui_imgui/editor_resource_audit.cpp gui_imgui/editor_prefab_usage.cpp \
    gui_imgui/editor_runtime.cpp \
    gui_imgui/editor_search.cpp \
    gui_imgui/editor_search_panel.cpp \
    gui_imgui/editor_selection.cpp \
    gui_imgui/editor_shortcuts.cpp \
    gui_imgui/editor_startup.cpp \
    gui_imgui/editor_theme.cpp \
    gui_imgui/editor_tree_panel.cpp \
    gui_imgui/editor_ui.cpp \
    gui_imgui/editor_window_runtime.cpp \
    gui_imgui/editor_workspace.cpp gui_imgui/editor_workspace_load.cpp \
    gui_imgui/gpu_preview.cpp gui_imgui/ai_session.cpp gui_imgui/ai_transport.cpp gui_imgui/editor_commands.cpp gui_imgui/prefab_edit.cpp gui_imgui/node_clipboard.cpp gui_imgui/move_gizmo.cpp gui_imgui/inspector.cpp gui_imgui/font_preview.cpp gui_imgui/pss_picker.cpp gui_imgui/ccreator_export.cpp gui_imgui/atlas_jobs.cpp gui_imgui/texture_changes.cpp gui_imgui/atlas_tools.cpp \
    "${TEST_SOURCES[@]}" \
    "$IG/imgui.cpp" "$IG/imgui_draw.cpp" "$IG/imgui_tables.cpp" "$IG/imgui_widgets.cpp" \
    "$IG/misc/freetype/imgui_freetype.cpp" \
    "$IG/backends/imgui_impl_win32.cpp" "$IG/backends/imgui_impl_dx11.cpp" \
    $(tr '\n' ' ' < "$OUT/lists/kernel.txt") \
    "$FT_LIB" "$OUT/app_icon.res" \
    -ld3dcompiler_47 -ld3d11 -ldxgi -ldwmapi -limm32 -lole32 -luuid -luser32 -lgdi32 -lshell32 -ladvapi32 -lwinhttp -lbcrypt -lversion \
    "${LINK_FLAGS[@]}" \
    -Wl,--subsystem,windows \
    -o "$EXE"
ls -l "$EXE" | awk '{print "      exe=" $5}'
echo "[OK] $EXE ($MODE)"
