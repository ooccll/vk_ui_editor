"""Full-corpus static-state survey: our layout vs the engine reference state.

Runs `prefab_preview_c++.exe compare --cocos-state <engine .state.json> <prefab>` for every
case and aggregates mismatch categories, then cross-references the pixel baseline report so
we can separate:
  * class A: state identical, residual is paint-level only
  * class B: state differs -> reference encodes state the prefab does not express

Usage:
  python tests/state_survey.py --baseline <baseline dir>/report.json [--jobs N] [--limit N]
                               [--report 输出.json]
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor, as_completed
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_EXE = ROOT / "prefab_preview_c++.exe"
DEFAULT_PREFAB_ROOT = "G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab"
DEFAULT_REF_ROOT = "M:/png"


def run_case(job: dict) -> dict:
    rel = job["rel"]
    prefab = Path(job["prefab_root"]) / rel
    state = Path(job["reference_root"]) / (rel[:-7] + ".state.json")
    rec = {"rel": rel}
    if not prefab.is_file():
        rec["status"] = "prefab-missing"
        return rec
    if not state.is_file():
        rec["status"] = "state-missing"
        return rec
    try:
        proc = subprocess.run([job["exe"], "compare", "--cocos-state", str(state), str(prefab)],
                              capture_output=True, text=True, timeout=job["timeout"])
    except subprocess.TimeoutExpired:
        rec["status"] = "timeout"
        return rec
    if proc.returncode != 0:
        rec["status"] = "compare-failed"
        rec["stderr"] = (proc.stderr or proc.stdout or "")[-200:]
        return rec
    try:
        d = json.loads(proc.stdout)
    except Exception as exc:  # noqa: BLE001
        rec["status"] = "parse-failed"
        rec["error"] = str(exc)
        return rec
    rec["status"] = "ok"
    rec["mismatchCount"] = d.get("mismatchCount", 0)
    rec["mismatchCategories"] = d.get("mismatchCategories", {})
    rec["commonNodes"] = d.get("commonNodes", 0)
    return rec


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--baseline", required=True, help="engine_baseline report.json (像素残差)")
    ap.add_argument("--prefab-root", default=DEFAULT_PREFAB_ROOT)
    ap.add_argument("--reference-root", default=DEFAULT_REF_ROOT)
    ap.add_argument("--exe", default=str(DEFAULT_EXE))
    ap.add_argument("--jobs", type=int, default=12)
    ap.add_argument("--limit", type=int, default=None)
    ap.add_argument("--timeout", type=float, default=120.0)
    ap.add_argument("--report", default="")
    args = ap.parse_args()

    baseline = {c["rel"]: c for c in json.loads(Path(args.baseline).read_text(encoding="utf-8"))["cases"]
                if c.get("status") == "ok"}
    rels = sorted(baseline)
    if args.limit:
        rels = rels[: args.limit]
    jobs = [{"rel": r, "prefab_root": args.prefab_root, "reference_root": args.reference_root,
             "exe": args.exe, "timeout": args.timeout} for r in rels]

    started = time.time()
    records = []
    with ProcessPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        futs = {pool.submit(run_case, j): j["rel"] for j in jobs}
        done = 0
        for f in as_completed(futs):
            records.append(f.result())
            done += 1
            if done % 200 == 0 or done == len(futs):
                print(f"  {done}/{len(futs)}", flush=True)
    elapsed = time.time() - started

    ok = [r for r in records if r["status"] == "ok"]
    clean = [r for r in ok if r["mismatchCount"] == 0]
    dirty = [r for r in ok if r["mismatchCount"] > 0]
    cat_totals = Counter()
    cat_cases = Counter()
    for r in dirty:
        for k, v in r["mismatchCategories"].items():
            cat_totals[k] += v
            cat_cases[k] += 1

    # 与像素残差交叉：按 MAE 分档看状态不一致率
    # 按可见并集 RGB MAE 分档，看每一档里"状态不一致"的占比
    buckets = [("==0", 0.0, 0.0), ("(0,0.1]", 0.0, 0.1), ("(0.1,0.5]", 0.1, 0.5),
               ("(0.5,1]", 0.5, 1.0), ("(1,2]", 1.0, 2.0), ("(2,5]", 2.0, 5.0),
               (">5", 5.0, float("inf"))]
    cross = []
    for label, lo, hi in buckets:
        if label == "==0":
            sel = [r for r in ok if baseline[r["rel"]]["union_rgb_mae"] == 0.0]
        else:
            sel = [r for r in ok if lo < baseline[r["rel"]]["union_rgb_mae"] <= hi]
        n = len(sel)
        d = sum(1 for r in sel if r["mismatchCount"] > 0)
        cross.append({"mae_band": label, "cases": n, "state_dirty": d,
                      "ratio": round(d / n, 4) if n else None})

    summary = {
        "cases": len(records),
        "status_counts": dict(Counter(r["status"] for r in records)),
        "state_clean": len(clean),
        "state_dirty": len(dirty),
        "state_dirty_ratio": round(len(dirty) / len(ok), 4) if ok else None,
        "category_case_counts": dict(cat_cases.most_common()),
        "category_totals": dict(cat_totals.most_common()),
        "mae_vs_state_cross": cross,
        "elapsed_sec": round(elapsed, 1),
    }
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    if args.report:
        Path(args.report).write_text(json.dumps({"summary": summary, "cases": records},
                                                ensure_ascii=False, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
