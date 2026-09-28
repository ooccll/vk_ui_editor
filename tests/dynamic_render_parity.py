"""dynamic_render_parity.py — 动态子控件渲染 Python↔C++ 像素对拍。

Python 基准：core._render_prefab_image(..., no_lua=False, show_background=False,
cocos_canvas=True)（Pillow 路径）。
C++：render --lua --text-backend freetype --sprite-sampler pillow（Pillow 同口径）。
同时给出 no_lua 基线，便于把残差拆成「Pillow 路径固有」与「动态注入/覆盖层」两部分。

用法：
  python tests/dynamic_render_parity.py --exe prefab_preview_c++.exe ^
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


def run_cpp_render(exe, prefab_path, out_rgba, lua):
    cmd = [exe, "render", prefab_path, "--out", out_rgba + ".png", "--dump-rgba", out_rgba,
           "--text-backend", "freetype", "--sprite-sampler", "pillow"]
    if lua:
        cmd.append("--lua")
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        raise RuntimeError(f"C++ render rc={proc.returncode}: {proc.stderr.strip()}")
    with open(out_rgba, "rb") as f:
        return f.read()


def delta(base, other):
    """逐字节有符号差（other - base）：用于隔离「动态注入」的净贡献。"""
    return [other[i] - base[i] for i in range(len(base))]


def compare_delta(d_py, d_cpp):
    if len(d_py) != len(d_cpp):
        return None
    mism = 0
    maxd = 0
    total = 0
    for i in range(len(d_py)):
        d = abs(d_py[i] - d_cpp[i])
        if d:
            mism += 1
        total += d
        if d > maxd:
            maxd = d
    return {"bytes": len(d_py), "mismatch_bytes": mism, "mae": total / max(1, len(d_py)),
            "max": maxd}


def compare(a, b):
    if len(a) != len(b):
        return None
    diff_px = 0
    total = 0
    maxd = 0
    n = len(a)
    for i in range(0, n, 4):
        d = max(abs(a[i] - b[i]), abs(a[i + 1] - b[i + 1]), abs(a[i + 2] - b[i + 2]),
                abs(a[i + 3] - b[i + 3]))
        if d:
            diff_px += 1
        total += d
        if d > maxd:
            maxd = d
    return {"pixels": n // 4, "diff_px": diff_px, "mae": total / (n / 4), "max": maxd}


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
    import core  # type: ignore

    if args.only:
        rels = list(args.only)
    else:
        with open(args.index or os.path.join(py_tool, "prefab_search_index.json"), "r",
                  encoding="utf-8") as f:
            index = json.load(f)
        cands = [it["rel_path"] for it in index.get("items", [])]
        cands.sort()
        rels = []
        # 只挑确实产生动态控件的 prefab
        for rel in cands[::max(1, len(cands) // 120)][:120]:
            p = os.path.join(prefab_root, rel.replace("/", os.sep))
            if not os.path.isfile(p):
                continue
            with contextlib.redirect_stdout(io.StringIO()):
                md = core.collect_preview_metadata(p, no_lua=False, cocos_canvas=True)
            if md.get("dynamic_widgets"):
                rels.append(rel)
            if len(rels) >= args.limit:
                break

    print(f"[render] 待检 prefab: {len(rels)}")
    tmpdir = tempfile.mkdtemp(prefix="dynrender_")
    rows = []
    failures = []
    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        with contextlib.redirect_stdout(io.StringIO()):
            img_base, err0 = core._render_prefab_image(abs_path, scale=1.0, no_sprites=False,
                                                       no_lua=True, show_background=False,
                                                       cocos_canvas=True, canvas_w=1600, canvas_h=900)
            img, err = core._render_prefab_image(abs_path, scale=1.0, no_sprites=False,
                                                 no_lua=False, show_background=False,
                                                 cocos_canvas=True, canvas_w=1600, canvas_h=900)
        if img is None or img_base is None:
            failures.append(f"[render] {rel} Python 渲染失败: {err or err0}")
            continue
        py_rgba = img.tobytes()
        py_base_rgba = img_base.tobytes()

        try:
            cpp_lua = run_cpp_render(exe, abs_path, os.path.join(tmpdir, "a.rgba"), lua=True)
            cpp_base = run_cpp_render(exe, abs_path, os.path.join(tmpdir, "b.rgba"), lua=False)
        except Exception as exc:  # noqa: BLE001
            failures.append(f"[render] {rel} C++ 渲染失败: {exc}")
            continue

        with_lua = compare(py_rgba, cpp_lua)
        base = compare(py_rgba, cpp_base)
        # 净贡献：Python 的 (with_lua - no_lua) 与 C++ 的 (with_lua - no_lua) 应逐字节相同
        dyn = compare_delta(delta(py_base_rgba, py_rgba), delta(cpp_base, cpp_lua))
        rows.append((rel, base, with_lua, dyn))
        print(f"  {rel}\n    no_lua    : {base}\n    with_lua  : {with_lua}\n    动态净贡献: {dyn}")

    if failures:
        print(f"\n===== 渲染对拍失败 {len(failures)} 项 =====")
        for line in failures:
            print(line)
        return 1
    print(f"\n[OK] 完成 {len(rows)} 例像素对拍（残差构成见上表）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())