"""Measure the Skia ceiling on state-clean text cases (class A).

For each selected prefab, renders three ways and scores each against the engine reference:
  * Python preview tool with Skia text worker (release backend)
  * Python preview tool with PREFAB_PREVIEW_DISABLE_SKIA=1 (Pillow fallback == our baseline)
  * our own prefab_preview_c++.exe

Only cases whose static state matches the engine exactly are meaningful here (class A);
class B cases have residual that no rasterizer can fix.

Usage:
  python tests/skia_ceiling.py --baseline M:/prefab_cpp_baseline/quad_full3/report.json \
      --python-tool <prefab_preview dir> [--top 12] [--min-mae 1.0] [--jobs 4] [--out 输出.json]
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor, as_completed
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_EXE = ROOT / "prefab_preview_c++.exe"
PREFAB_ROOT = Path("G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab")
REF_ROOT = Path("M:/png")


def metrics(eng_path: Path, cand_path: Path):
    a = np.asarray(Image.open(eng_path).convert("RGBA")).astype(np.int16)
    b = np.asarray(Image.open(cand_path).convert("RGBA")).astype(np.int16)
    if a.shape != b.shape:
        return None
    d = np.abs(a - b)
    vis = (a[..., 3] > 0) | (b[..., 3] > 0)
    if not vis.any():
        return (0.0, 0.0, 0)
    return (round(float(d[..., :3][vis].mean()), 4), round(float(d[..., 3][vis].mean()), 4),
            int(a[..., 3][vis].sum()))


def run_case(job: dict) -> dict:
    rel = job["rel"]
    stem = rel[:-7]
    prefab = PREFAB_ROOT / rel
    eng = REF_ROOT / (stem + ".png")
    work = Path(job["work"])
    out_skia = work / (stem.replace("/", "__") + "_skia.png")
    out_pillow = work / (stem.replace("/", "__") + "_pillow.png")
    out_ours = work / (stem.replace("/", "__") + "_ours.png")

    rec = {"rel": rel}
    env_pillow = dict(os.environ, PREFAB_PREVIEW_DISABLE_SKIA="1")
    base_cmd = [job["python"], "__main__.py", str(prefab), "--cocos-reference", "--no-background"]
    try:
        subprocess.run(base_cmd + ["-o", str(out_skia)], cwd=job["tool"],
                       capture_output=True, text=True, timeout=job["timeout"])
        subprocess.run(base_cmd + ["-o", str(out_pillow)], cwd=job["tool"], env=env_pillow,
                       capture_output=True, text=True, timeout=job["timeout"])
        subprocess.run([job["exe"], "render", str(prefab), "--out", str(out_ours)],
                       capture_output=True, text=True, timeout=job["timeout"])
    except subprocess.TimeoutExpired:
        rec["status"] = "timeout"
        return rec
    rec["skia"] = metrics(eng, out_skia) if out_skia.is_file() else None
    rec["pillow"] = metrics(eng, out_pillow) if out_pillow.is_file() else None
    rec["ours"] = metrics(eng, out_ours) if out_ours.is_file() else None
    rec["status"] = "ok"
    return rec


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--python-tool", required=True, help="prefab_preview（Python）目录")
    ap.add_argument("--python", default=sys.executable)
    ap.add_argument("--exe", default=str(DEFAULT_EXE))
    ap.add_argument("--top", type=int, default=12)
    ap.add_argument("--min-mae", type=float, default=1.0)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--timeout", type=float, default=300.0)
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    baseline = {c["rel"]: c for c in json.loads(Path(args.baseline).read_text(encoding="utf-8"))["cases"]
                if c.get("status") == "ok"}
    # class A：状态与引擎一致（B 类 12 例见 doc/DIAGNOSIS_sprite_resample.md 第 13.2 节）
    class_b = set(json.loads(Path(args.baseline).read_text(encoding="utf-8"))["cases"][0].get("_", "x") or []) \
        if False else set()
    survey = ROOT / "tests" / "out" / "state_survey.json"
    if survey.is_file():
        class_b = {r["rel"] for r in json.loads(survey.read_text(encoding="utf-8"))["cases"]
                   if r.get("mismatchCount", 0) > 0}

    cands = []
    for rel, c in baseline.items():
        if c["union_rgb_mae"] < args.min_mae or rel in class_b:
            continue
        text = (PREFAB_ROOT / rel).read_text(encoding="utf-8", errors="replace")
        if text.count('"cc.Label"') + text.count('"cc.RichText"') == 0:
            continue
        cands.append((c["union_rgb_mae"], rel))
    cands.sort(reverse=True)
    rels = [r for _, r in cands[: args.top]]
    print(f"候选（class A 文本用例，MAE >= {args.min_mae}）: {len(cands)}；取前 {len(rels)}")
    if not rels:
        return 0

    work = Path(tempfile.mkdtemp(prefix="skia_ceiling_"))
    jobs = [{"rel": r, "tool": args.python_tool, "python": args.python, "exe": args.exe,
             "work": str(work), "timeout": args.timeout} for r in rels]
    records = []
    with ProcessPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        futs = {pool.submit(run_case, j): j["rel"] for j in jobs}
        for f in as_completed(futs):
            records.append(f.result())
            print("  done", f.result()["rel"], flush=True)
    records.sort(key=lambda r: r["rel"])

    print(f"\n{'用例':52s} {'Pillow(=我们)':>14s} {'Skia':>10s} {'改善':>8s} {'Skia残差':>9s}")
    tot_p = tot_s = 0.0
    for r in records:
        if not r.get("skia") or not r.get("pillow"):
            print(f"{r['rel'][-52:]:52s}  (渲染失败)")
            continue
        p, s = r["pillow"][0], r["skia"][0]
        tot_p += p
        tot_s += s
        pct = f"{(s - p) / p * 100:+.1f}%" if p else "-"
        print(f"{r['rel'][-52:]:52s} {p:14.4f} {s:10.4f} {pct:>8s} {s:9.4f}")
    print(f"\n合计：Pillow(=我们) {tot_p:.3f} -> Skia {tot_s:.3f}"
          f"（{(tot_s - tot_p) / tot_p * 100:+.1f}%）" if tot_p else "")
    if args.out:
        Path(args.out).write_text(json.dumps({"cases": records}, ensure_ascii=False, indent=2),
                                  encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
