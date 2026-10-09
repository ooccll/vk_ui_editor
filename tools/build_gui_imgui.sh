#!/usr/bin/env bash
# tools/build_gui_imgui.sh — 构建 ImGui(Win32+D3D11) 前端；内核源码**进程内**静态链入
#
# 与 build_mingw.sh 同理：源文件列表从 build.cmd 解析，避免漂移；工具链仍是 zig c++（MSVC ABI），
# 与内核一致，故可单进程链接；文本后端用内核内的 freetype，不需要 libSkiaSharp.dll。
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
OUT=gui_imgui/build
IG=third_party/imgui
MINGWLIB=/c/Qt/Tools/mingw1310_64/x86_64-w64-mingw32/lib   # 仅借 d3dcompiler 导入库
mkdir -p "$OUT" "$OUT/lists"

python - "$OUT/lists" <<'PY'
import io, sys
bs = chr(92); nl = chr(10); out = sys.argv[1]
s = io.open("build.cmd", encoding="utf-8").read()
toks = sorted({t.replace(bs, "/") for t in s.split()
               if t.startswith("src" + bs) and t.endswith(".cpp")})
toks = [t for t in toks if t != "src/main.cpp"]     # GUI 自带 main
io.open(out + "/kernel.txt", "w", encoding="utf-8", newline=nl).write(nl.join(toks) + nl)
print("[list] kernel cpp=%d (excl. main.cpp)" % len(toks))
worker = io.open("tools/ccreator_export.js", encoding="utf-8").read()
io.open("gui_imgui/build/ccreator_worker_data.h", "w", encoding="utf-8", newline=nl).write(
    '#pragma once\ninline constexpr const char* kCcreatorWorkerSource = R"CCREWORKER(' + worker + ')CCREWORKER";\n')
PY

echo "[1/1] compiling ImGui + kernel + app (zig c++) ..."
zig c++ -std=c++17 -O2 -w -ffp-contract=off \
    -DIMGUI_ENABLE_WIN32_DEFAULT_IME_FUNCTIONS \
    -I. -Isrc -Ithird_party/nlohmann -Ithird_party/stb -Ithird_party/skia-capi \
    -Ithird_party/freetype/include -I"$IG" -I"$IG/backends" \
    gui_imgui/main.cpp gui_imgui/ai_session.cpp gui_imgui/ai_transport.cpp gui_imgui/ai_skills.cpp gui_imgui/editor_commands.cpp gui_imgui/prefab_edit.cpp gui_imgui/node_clipboard.cpp gui_imgui/move_gizmo.cpp gui_imgui/inspector.cpp gui_imgui/font_preview.cpp gui_imgui/pss_picker.cpp gui_imgui/ccreator_export.cpp gui_imgui/atlas_jobs.cpp gui_imgui/atlas_tools.cpp \
    "$IG/imgui.cpp" "$IG/imgui_draw.cpp" "$IG/imgui_tables.cpp" "$IG/imgui_widgets.cpp" \
    "$IG/backends/imgui_impl_win32.cpp" "$IG/backends/imgui_impl_dx11.cpp" \
    $(tr '\n' ' ' < "$OUT/lists/kernel.txt") \
    build/libfreetype.a \
    -L"$MINGWLIB" -ld3dcompiler -ld3d11 -ldxgi -ldwmapi -limm32 -lole32 -luser32 -lgdi32 -lshell32 -ladvapi32 \
    -Wl,--subsystem,windows \
    -o "$OUT/vk_ui_editor.exe"
ls -l "$OUT/vk_ui_editor.exe" | awk '{print "      exe=" $5}'
echo "[OK] $OUT/vk_ui_editor.exe"
