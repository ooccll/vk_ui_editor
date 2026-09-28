"""Compare two engine_baseline reports (before/after A/B gate).

Usage:
  python tests/compare_baselines.py --before <dir>/report.json --after <dir>/report.json \
      [--top N] [--json 输出.json]

A case is "improved"/"regressed" by visible-union RGB MAE, using only a 1e-7 epsilon
(baseline is never allowed to look better through rounding). Missing cases on either
side are reported separately as coverage changes, not as wins.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

EPS = 1e-7


def load(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def main() -> int:
    ap = argparse.ArgumentParser(description="A/B compare two engine baselines")
    ap.add_argument("--before", required=True)
    ap.add_argument("--after", required=True)
    ap.add_argument("--top", type=int, default=15)
    ap.add_argument("--json", default="")
    args = ap.parse_args()

    b = {c["rel"]: c for c in load(Path(args.before))["cases"] if c["status"] == "ok"}
    a = {c["rel"]: c for c in load(Path(args.after))["cases"] if c["status"] == "ok"}
    # 输入指纹变化 -> 该用例不可比（语料库是活的工作副本，可能被他人改动）
    input_changed = sorted(r for r in set(b) & set(a)
                           if b[r].get("input") and a[r].get("input")
                           and b[r]["input"].get("sha256") != a[r]["input"].get("sha256"))
    common = sorted((set(b) & set(a)) - set(input_changed))
    missing_after = sorted(set(b) - set(a))
    new_after = sorted(set(a) - set(b))

    improved, regressed, same = [], [], []
    for rel in common:
        db = b[rel]["union_rgb_mae"]
        da = a[rel]["union_rgb_mae"]
        delta = da - db
        if delta < -EPS:
            improved.append((delta, rel, db, da))
        elif delta > EPS:
            regressed.append((delta, rel, db, da))
        else:
            same.append(rel)

    improved.sort(key=lambda t: t[0])
    regressed.sort(key=lambda t: -t[0])
    sum_b = sum(b[r]["union_rgb_mae"] for r in common)
    sum_a = sum(a[r]["union_rgb_mae"] for r in common)
    exact_b = sum(1 for r in common if b[r].get("rgba_exact"))
    exact_a = sum(1 for r in common if a[r].get("rgba_exact"))

    print(f"common cases      : {len(common)}  (输入未变)")
    if input_changed:
        print(f"input changed     : {len(input_changed)}  (已排除，不可比)")
    print(f"improved          : {len(improved)}")
    print(f"regressed         : {len(regressed)}")
    print(f"unchanged         : {len(same)}")
    print(f"union MAE sum     : {sum_b:.4f} -> {sum_a:.4f}  ({sum_a - sum_b:+.4f})")
    print(f"rgba exact        : {exact_b} -> {exact_a}  ({exact_a - exact_b:+d})")
    if missing_after:
        print(f"missing in after  : {len(missing_after)}")
    if new_after:
        print(f"new in after      : {len(new_after)}")
    print(f"\ntop {args.top} regressions (delta, rel, before, after):")
    for d, rel, x, y in regressed[: args.top]:
        print(f"  {d:+.4f}  {rel}  {x:.4f} -> {y:.4f}")
    print(f"\ntop {args.top} improvements:")
    for d, rel, x, y in improved[: args.top]:
        print(f"  {d:+.4f}  {rel}  {x:.4f} -> {y:.4f}")

    if args.json:
        Path(args.json).write_text(json.dumps({
            "common": len(common), "improved": len(improved), "regressed": len(regressed),
            "unchanged": len(same), "union_mae_sum_before": sum_b, "union_mae_sum_after": sum_a,
            "rgba_exact_before": exact_b, "rgba_exact_after": exact_a,
            "input_changed": input_changed,
            "regressions": [{"rel": r, "before": x, "after": y} for _, r, x, y in regressed],
            "improvements": [{"rel": r, "before": x, "after": y} for _, r, x, y in improved],
        }, ensure_ascii=False, indent=2), encoding="utf-8")
    return 0 if not regressed else 0   # 退出码不把回归当失败，由调用方判断


if __name__ == "__main__":
    raise SystemExit(main())
