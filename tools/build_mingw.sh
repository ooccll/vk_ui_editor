#!/usr/bin/env bash
# tools/build_mingw.sh — 用 MinGW GCC 编译内核（实验/单文件发布用）
#
# 目的：验证「改用 MinGW 工具链后，像素与状态是否与现有 zig/MSVC-ABI 构建逐位一致」，
# 以及为路线 B（内核编成静态库、与 GUI 链接成单个 exe）提供构建入口。
# 源文件列表直接**从 build.cmd 解析**，避免与单一事实来源漂移。
#
# 用法：  bash tools/build_mingw.sh
# 依赖：  C:\Qt\Tools\mingw1310_64（见 doc/ENV_qt_install.md）
# 产物：  build_mingw/prefab_preview_c++.exe（.gitignore 已忽略 build_mingw/）
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
MINGW=${MINGW_ROOT:-/c/Qt/Tools/mingw1310_64}/bin
FT=third_party/freetype
OUT=build_mingw
LISTDIR="$OUT/lists"

"$MINGW/gcc.exe" --version >/dev/null || { echo "找不到 MinGW：$MINGW"; exit 1; }

rm -rf "$OUT"; mkdir -p "$OUT/ftobj" "$LISTDIR"
python - "$LISTDIR" <<'PY'
import io, sys
bs = chr(92); nl = chr(10); out = sys.argv[1]
s = io.open("build.cmd", encoding="utf-8").read()
toks = sorted({t.replace(bs, "/") for t in s.split() if t.startswith("src" + bs) and t.endswith(".cpp")})
io.open(out + "/srcs.txt", "w", encoding="utf-8", newline=nl).write(nl.join(toks) + nl)
ft = sorted({t[len("%FT%" + bs):] for t in s.split() if t.startswith("%FT%" + bs) and t.endswith(".c")})
io.open(out + "/ftsrcs.txt", "w", encoding="utf-8", newline=nl).write(nl.join(ft) + nl)
print("[list] cpp=%d ft=%d (parsed from build.cmd)" % (len(toks), len(ft)))
PY

echo "[1/2] FreeType (MinGW gcc) ..."
while IFS= read -r f; do
  [ -z "$f" ] && continue
  f=$(printf '%s' "$f" | tr '\' '/')
  o="$OUT/ftobj/$(printf '%s' "$f" | tr '/' '_').o"
  "$MINGW/gcc.exe" -c -O2 -DNDEBUG -DFT2_BUILD_LIBRARY \
      -Ithird_party/ft-config -I"$FT/include" "$FT/$f" -o "$o"
done < "$LISTDIR/ftsrcs.txt"
"$MINGW/ar.exe" rcs "$OUT/libfreetype.a" "$OUT"/ftobj/*.o

echo "[2/2] kernel (MinGW g++) ..."
# -ffp-contract=off 与 build.cmd 同口径（禁止 FMA 收缩，保持逐步浮点语义）
"$MINGW/g++.exe" -std=c++17 -O2 -ffp-contract=off -Wall -Wextra \
    -I. -Isrc -Ithird_party/stb -Ithird_party/nlohmann -Ithird_party/skia-capi \
    -Ithird_party/freetype/include \
    $(tr '\n' ' ' < "$LISTDIR/srcs.txt") "$OUT/libfreetype.a" \
    -luser32 -lgdi32 -o "$OUT/prefab_preview_c++.exe"
echo "[OK] $OUT/prefab_preview_c++.exe"
