"""Fetch the SkiaSharp native Skia library and the C API headers.

Skia is deliberately NOT committed: it is a large third-party binary. Run this once per
checkout to populate:
  third_party/skia/libSkiaSharp.dll   (win-x64, loaded at runtime via LoadLibrary)
  third_party/skia-capi/*.h           (C API declarations, vendored)

Pinned version: SkiaSharp native assets 4.152.1 (Skia milestone 152 line).
The C API headers come from the mono/skia fork branch `skiasharp` — they are the authoritative
declarations for the exported sk_* symbols.

Usage:
  python tools/fetch_skia_native.py [--version 4.152.1] [--force]
"""
from __future__ import annotations

import argparse
import io
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DLL_DIR = ROOT / "third_party" / "skia"
HDR_DIR = ROOT / "third_party" / "skia-capi"

NUPKG = ("https://api.nuget.org/v3-flatcontainer/skiasharp.nativeassets.win32/"
         "{ver}/skiasharp.nativeassets.win32.{ver}.nupkg")
HDR_BASE = "https://raw.githubusercontent.com/mono/skia/skiasharp/include/c"
HEADERS = ["sk_types.h", "sk_surface.h", "sk_canvas.h", "sk_paint.h", "sk_font.h",
           "sk_typeface.h", "sk_textblob.h", "sk_bitmap.h", "sk_string.h", "sk_data.h",
           "sk_image.h", "sk_stream.h", "sk_path.h"]


def fetch(url: str, timeout: int = 120) -> bytes:
    with urllib.request.urlopen(url, timeout=timeout) as resp:
        return resp.read()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", default="4.152.1")
    ap.add_argument("--force", action="store_true")
    args = ap.parse_args()

    HDR_DIR.mkdir(parents=True, exist_ok=True)
    DLL_DIR.mkdir(parents=True, exist_ok=True)

    for name in HEADERS:
        dst = HDR_DIR / name
        if dst.is_file() and not args.force:
            print(f"skip header {name} ({dst.stat().st_size} bytes)")
            continue
        data = fetch(f"{HDR_BASE}/{name}")
        dst.write_bytes(data)
        print(f"header {name}: {len(data)} bytes")

    dst = DLL_DIR / "libSkiaSharp.dll"
    if dst.is_file() and not args.force:
        print(f"skip dll ({dst.stat().st_size} bytes)")
        return 0
    url = NUPKG.format(ver=args.version)
    print(f"downloading {url}")
    pkg = fetch(url, timeout=300)
    with zipfile.ZipFile(io.BytesIO(pkg)) as z:
        member = "runtimes/win-x64/native/libSkiaSharp.dll"
        data = z.read(member)
    dst.write_bytes(data)
    print(f"dll {member}: {len(data)} bytes -> {dst}")
    print("note: SkiaSharp is MIT-licensed; add its notice when shipping.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
