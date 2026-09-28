"""Engine-parity baseline harness (development-only).

Renders each .prefab with prefab_preview_c++.exe and compares the decoded RGBA
against the Cocos Creator engine reference PNG, byte-for-byte without resizing,
alignment or tolerance masks.

Reference layout: <reference-root>/<rel>.png and <reference-root>/<rel>.state.json
both mirror the prefab tree under <prefab-root>.

Usage:
  python tests/engine_baseline.py --prefab-root G:/.../Prefab --reference-root M:/png \
      --output-root M:/prefab_cpp_baseline/<name> [--limit N] [--jobs N] [--only rel]...
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor, as_completed
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_EXE = ROOT / "prefab_preview_c++.exe"


def _metrics(ref: np.ndarray, cand: np.ndarray) -> dict:
    d = np.abs(ref.astype(np.int16) - cand.astype(np.int16))
    rgb = d[..., :3]
    alpha = d[..., 3]
    rgb_any = rgb.max(axis=2) > 0
    visible = (ref[..., 3] > 0) | (cand[..., 3] > 0)
    union_px = int(visible.sum())
    if union_px:
        union_rgb_mae = float(rgb[visible].mean())
        union_mismatch = int(rgb_any[visible].sum())
    else:
        union_rgb_mae = 0.0
        union_mismatch = 0
    ys, xs = np.where(rgb_any)
    bbox = [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())] if xs.size else None
    return {
        "rgba_exact": bool(d.max() == 0),
        "rgb_mismatch_px": int(rgb_any.sum()),
        "alpha_mismatch_px": int((alpha > 0).sum()),
        "rgb_mae_full": float(rgb.mean()),
        "alpha_mae_full": float(alpha.mean()),
        "max_channel_diff": int(d.max()),
        "visible_union_px": union_px,
        "union_rgb_mae": union_rgb_mae,
        "union_rgb_mismatch_px": union_mismatch,
        "ref_visible_px": int((ref[..., 3] > 0).sum()),
        "cand_visible_px": int((cand[..., 3] > 0).sum()),
        "diff_bbox": bbox,
    }


def _run_case(job: dict) -> dict:
    rel = job["rel"]
    stem = rel[:-7] if rel.endswith(".prefab") else rel
    prefab = Path(job["prefab_root"]) / rel
    ref_png = Path(job["reference_root"]) / (stem + ".png")
    out_png = Path(job["output_root"]) / (stem + ".png")
    out_png.parent.mkdir(parents=True, exist_ok=True)
    try:
        stat = prefab.stat()
        input_fp = {"bytes": stat.st_size, "mtimeNs": stat.st_mtime_ns,
                    "sha256": hashlib.sha256(prefab.read_bytes()).hexdigest()}
    except OSError:
        input_fp = None
    record = {"rel": rel, "prefab": str(prefab), "reference": str(ref_png),
              "input": input_fp}
    if not prefab.is_file():
        record["status"] = "prefab-missing"
        return record
    if not ref_png.is_file():
        record["status"] = "reference-missing"
        return record
    cmd = [job["exe"], "render", str(prefab), "--out", str(out_png),
           "--canvas-w", str(job["canvas_w"]), "--canvas-h", str(job["canvas_h"]),
           *job["render_args"]]
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=job["timeout"])
    except subprocess.TimeoutExpired:
        record["status"] = "render-timeout"
        return record
    if proc.returncode != 0 or not out_png.is_file():
        record["status"] = "render-failed"
        record["stderr"] = (proc.stderr or proc.stdout or "")[-400:]
        return record
    try:
        ref = np.asarray(Image.open(ref_png).convert("RGBA")).astype(np.int16)
        cand = np.asarray(Image.open(out_png).convert("RGBA")).astype(np.int16)
    except Exception as exc:  # noqa: BLE001
        record["status"] = "decode-failed"
        record["error"] = str(exc)
        return record
    if ref.shape != cand.shape:
        record["status"] = "size-mismatch"
        record["ref_shape"] = list(ref.shape)
        record["cand_shape"] = list(cand.shape)
        return record
    record["status"] = "ok"
    record.update(_metrics(ref, cand))
    return record


def _collect(prefab_root: Path, reference_root: Path, only: list[str], limit: int | None,
             only_from: str = "") -> list[str]:
    if only_from:
        rels = [ln.strip().replace("\\", "/") for ln in
                Path(only_from).read_text(encoding="utf-8").splitlines() if ln.strip()]
        return rels[:limit] if limit else rels
    if only:
        rels = [o.replace("\\", "/") for o in only]
    else:
        rels = sorted(p.relative_to(prefab_root).as_posix() for p in prefab_root.rglob("*.prefab"))
    if limit:
        rels = rels[:limit]
    return rels


def _summarize(records: list[dict], elapsed: float) -> dict:
    status_counts: dict[str, int] = {}
    for r in records:
        status_counts[r["status"]] = status_counts.get(r["status"], 0) + 1
    ok = [r for r in records if r["status"] == "ok"]
    exact = [r for r in ok if r["rgba_exact"]]
    exact_visible = [r for r in exact if r["ref_visible_px"] > 0]
    exact_blank = [r for r in exact if r["ref_visible_px"] == 0]
    union_mae = np.array([r["union_rgb_mae"] for r in ok]) if ok else np.array([0.0])
    ranked = sorted(ok, key=lambda r: r["union_rgb_mae"], reverse=True)[:20]
    thresholds = [0.0, 0.1, 0.5, 1.0, 2.0, 5.0, 10.0]
    hist = {}
    for t in thresholds:
        hist[str(t)] = sum(1 for r in ok if r["union_rgb_mae"] <= t)
    return {
        "cases": len(records),
        "status_counts": status_counts,
        "ok": len(ok),
        "rgba_exact": len(exact),
        "rgba_exact_visible": len(exact_visible),
        "rgba_exact_blank": len(exact_blank),
        "union_rgb_mae_mean": float(union_mae.mean()),
        "union_rgb_mae_max": float(union_mae.max()),
        "union_rgb_mae_le": hist,
        "worst20": [
            {"rel": r["rel"], "union_rgb_mae": r["union_rgb_mae"],
             "union_rgb_mismatch_px": r["union_rgb_mismatch_px"],
             "max_channel_diff": r["max_channel_diff"]}
            for r in ranked
        ],
        "elapsed_sec": round(elapsed, 1),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Engine-parity baseline harness")
    ap.add_argument("--prefab-root", default="G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab")
    ap.add_argument("--reference-root", default="M:/png")
    ap.add_argument("--output-root", required=True)
    ap.add_argument("--exe", default=str(DEFAULT_EXE))
    ap.add_argument("--limit", type=int, default=None)
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--canvas-w", type=int, default=1600)
    ap.add_argument("--canvas-h", type=int, default=900)
    ap.add_argument("--timeout", type=float, default=120.0)
    ap.add_argument("--only", action="append", default=[])
    ap.add_argument("--render-arg", action="append", default=[],
                    help="透传给 render 子命令的附加参数，可重复")
    ap.add_argument("--only-from", default="",
                    help="从文件读取用例相对路径列表（每行一个），用于快速 A/B 子集")
    args = ap.parse_args()

    prefab_root = Path(args.prefab_root)
    reference_root = Path(args.reference_root)
    output_root = Path(args.output_root)
    exe = Path(args.exe)
    if not exe.is_file():
        print(f"exe not found: {exe}", file=sys.stderr)
        return 2
    if output_root.exists() and any(output_root.iterdir()):
        print(f"output-root must be new or empty: {output_root}", file=sys.stderr)
        return 2
    output_root.mkdir(parents=True, exist_ok=True)

    rels = _collect(prefab_root, reference_root, args.only, args.limit, args.only_from)
    print(f"cases: {len(rels)}  prefab-root={prefab_root}  reference-root={reference_root}")

    jobs = [{"rel": r, "prefab_root": str(prefab_root), "reference_root": str(reference_root),
             "output_root": str(output_root), "exe": str(exe), "canvas_w": args.canvas_w,
             "canvas_h": args.canvas_h, "timeout": args.timeout,
             "render_args": args.render_arg} for r in rels]

    started = time.time()
    records: list[dict] = []
    with ProcessPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        futures = {pool.submit(_run_case, j): j["rel"] for j in jobs}
        done = 0
        for fut in as_completed(futures):
            records.append(fut.result())
            done += 1
            if done % 50 == 0 or done == len(futures):
                print(f"  {done}/{len(futures)}", flush=True)
    elapsed = time.time() - started

    records.sort(key=lambda r: r["rel"])
    summary = _summarize(records, elapsed)
    (output_root / "report.json").write_text(
        json.dumps({"summary": summary, "cases": records}, ensure_ascii=False, indent=2),
        encoding="utf-8")

    lines = [
        "# Engine-parity baseline",
        "",
        f"- cases: {summary['cases']}",
        f"- status: {summary['status_counts']}",
        f"- rgba exact: {summary['rgba_exact']} "
        f"(visible {summary['rgba_exact_visible']}, blank {summary['rgba_exact_blank']})",
        f"- union rgb MAE: mean {summary['union_rgb_mae_mean']:.4f} / max {summary['union_rgb_mae_max']:.4f}",
        f"- union rgb MAE <= thresholds: {summary['union_rgb_mae_le']}",
        f"- elapsed: {summary['elapsed_sec']}s",
        "",
        "## worst 20 (visible-union rgb MAE)",
        "",
        "| rel | union_mae | mismatch_px | max_ch |",
        "|---|---|---|---|",
    ]
    for w in summary["worst20"]:
        lines.append(f"| {w['rel']} | {w['union_rgb_mae']:.4f} | {w['union_rgb_mismatch_px']} | {w['max_channel_diff']} |")
    (output_root / "summary.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("summary:", json.dumps(summary, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
