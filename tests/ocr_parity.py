"""ocr_parity.py — 截图 OCR Python↔C++ 对拍（阶段 2，screenshot_search 的 OCR）。

对每个 prefab：先用 C++ `render` 生成一张 PNG（两侧 OCR 同一文件），再比较
Python `screenshot_search.extract_ocr_text` 与 C++ `ocr` 的文本（均为 `_normalize_spaces`
之后的结果）。

用法：
  python tests/ocr_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--limit 8] [--only rel.prefab]...
"""
from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=8)
    ap.add_argument("--only", nargs="*", default=None)
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    prefab_root = os.path.abspath(args.prefab_root)
    py_tool = os.path.abspath(args.py_tool)
    sys.path.insert(0, py_tool)
    with contextlib.redirect_stdout(io.StringIO()):
        import screenshot_search as ss  # type: ignore

    ready, reason = ss._ensure_winrt_ready()
    if not ready:
        print(f"[ocr] Python WinRT 不可用，跳过：{reason}")
        return 0

    if args.only:
        rels = list(args.only)
    else:
        with open(args.index or os.path.join(py_tool, "prefab_search_index.json"), "r",
                  encoding="utf-8") as f:
            index = json.load(f)
        rels = sorted(it["rel_path"] for it in index.get("items", []))
        if args.limit > 0 and args.limit < len(rels):
            step = max(1, len(rels) // args.limit)
            rels = rels[::step][: args.limit]

    failures = []
    checked = 0
    nonempty = 0
    tmpdir = tempfile.mkdtemp(prefix="ocr_parity_")
    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        png = os.path.join(tmpdir, rel.replace("/", "_") + ".png")
        proc = subprocess.run([exe, "render", abs_path, "--out", png],
                              capture_output=True, text=True, encoding="utf-8", errors="replace")
        if proc.returncode != 0 or not os.path.isfile(png):
            failures.append(f"[ocr] {rel} render 失败: {proc.stderr.strip()}")
            continue
        with contextlib.redirect_stdout(io.StringIO()):
            py_text = ss.extract_ocr_text(png)
        proc = subprocess.run([exe, "ocr", png], capture_output=True, text=True,
                              encoding="utf-8", errors="replace")
        if proc.returncode != 0:
            failures.append(f"[ocr] {rel} C++ rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp = json.loads(proc.stdout)
        checked += 1
        if py_text:
            nonempty += 1
        if py_text != cpp.get("text"):
            failures.append(f"[ocr] {rel} 文本不一致\n  py ={py_text!r}\n  cpp={cpp.get('text')!r}")

    print(f"[ocr] 完成 {len(rels)} 个 prefab、校验 {checked} 张（其中 {nonempty} 张有文字），"
          f"累计失败 {len(failures)}")
    if failures:
        print(f"\n===== OCR 对拍失败 {len(failures)} 项 =====")
        for line in failures[:15]:
            print(line)
        return 1
    print("\n[OK] OCR 对拍一致")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())