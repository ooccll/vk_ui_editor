"""Build a head-review pack for the worst residual cases (engine parity).

For the top-N cases by visible-union RGB MAE it reports per-case evidence and writes a
side-by-side image (engine on top, ours below) so a human can accept or reject each one:

  <out>/<idx>_<name>.png    engine vs ours, cropped to the diff bbox (with margin)
  <out>/review.json         per-case metrics + classification
  <out>/summary.md          the table

Classification inputs:
  * state_survey.json -> B-class (state differs from the engine; not a rendering issue)
  * prefab text components -> whether the case has Label/RichText
Usage:
  python tests/head_review.py --baseline <dir>/report.json --out <新目录> [--top 30]
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
PREFAB_ROOT = Path("G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--top", type=int, default=30)
    ap.add_argument("--margin", type=int, default=16)
    args = ap.parse_args()

    out = Path(args.out)
    if out.exists() and any(out.iterdir()):
        print(f"输出目录必须为新目录或空目录: {out}")
        return 2
    out.mkdir(parents=True, exist_ok=True)

    cases = [c for c in json.loads(Path(args.baseline).read_text(encoding="utf-8"))["cases"]
             if c.get("status") == "ok"]
    survey_path = ROOT / "tests" / "out" / "state_survey.json"
    survey = {}
    if survey_path.is_file():
        survey = {r["rel"]: r.get("mismatchCount", 0)
                  for r in json.loads(survey_path.read_text(encoding="utf-8"))["cases"]}

    cases.sort(key=lambda c: -c["union_rgb_mae"])
    rows = []
    for idx, c in enumerate(cases[: args.top], start=1):
        rel = c["rel"]
        stem = rel[:-7]
        eng_path = Path("M:/png") / (stem + ".png")
        ours_path = Path(args.baseline).parent / (stem + ".png")
        prefab = PREFAB_ROOT / rel
        text = prefab.read_text(encoding="utf-8", errors="replace")
        has_text = (text.count('"cc.Label"') + text.count('"cc.RichText"')) > 0
        rec = {
            "rank": idx,
            "rel": rel,
            "union_rgb_mae": c["union_rgb_mae"],
            "union_rgb_mismatch_px": c["union_rgb_mismatch_px"],
            "max_channel_diff": c["max_channel_diff"],
            "state_mismatch": survey.get(rel, None),
            "class": "B(状态不一致)" if survey.get(rel, 0) > 0 else "A(状态一致)",
            "has_text": has_text,
            "diff_bbox": c.get("diff_bbox"),
        }
        if eng_path.is_file() and ours_path.is_file():
            e = np.asarray(Image.open(eng_path).convert("RGBA"))
            o = np.asarray(Image.open(ours_path).convert("RGBA"))
            box = c.get("diff_bbox")
            # 墨迹掩膜位移搜索：区分「结构/位移」与「覆盖率」两类残差
            if e.shape == o.shape:
                ea = e[..., 3].astype(np.int16)
                oa = o[..., 3].astype(np.int16)
                ai = ea > 128
                bi = oa > 128
                union = int((ai | bi).sum())
                rec["ink_iou_no_shift"] = round(float((ai & bi).sum()) / union, 4) if union else 1.0
                rec["ink_ratio_ours_over_engine"] = (round(float(bi.sum()) / float(ai.sum()), 3)
                                                     if ai.sum() else None)
                best = None
                for dy in range(-2, 3):
                    for dx in range(-2, 3):
                        sb = np.roll(np.roll(bi, dy, 0), dx, 1)
                        un = int((ai | sb).sum())
                        v = float((ai & sb).sum()) / un if un else 1.0
                        if best is None or v > best[0]:
                            best = (v, dx, dy)
                rec["ink_iou_best"] = round(best[0], 4)
                rec["ink_best_shift"] = [best[1], best[2]]
                # 位移能显著改善 => 结构/位移类；否则判为覆盖率类
                if best[0] - rec["ink_iou_no_shift"] > 0.05 and (best[1] or best[2]):
                    rec["kind"] = "结构/位移"
                elif rec["ink_iou_no_shift"] >= 0.995:
                    rec["kind"] = "几乎重合(仅强度差)"
                else:
                    rec["kind"] = "覆盖率"
            if box:
                m = args.margin
                x0 = max(0, box[0] - m); y0 = max(0, box[1] - m)
                x1 = min(e.shape[1], box[2] + m); y1 = min(e.shape[0], box[3] + m)
                if x1 - x0 > 0 and y1 - y0 > 0:
                    rec["crop"] = [x0, y0, x1, y1]
                    ei = Image.fromarray(e[y0:y1, x0:x1])
                    oi = Image.fromarray(o[y0:y1, x0:x1])
                    w, h = ei.size
                    pad = 2
                    canvas = Image.new("RGBA", (w, h * 2 + pad), (40, 40, 48, 255))
                    canvas.paste(ei, (0, 0))
                    canvas.paste(oi, (0, h + pad))
                    draw = ImageDraw.Draw(canvas)
                    draw.rectangle([0, 0, w - 1, h - 1], outline=(0, 200, 255, 255))
                    draw.rectangle([0, h + pad, w - 1, h * 2 + pad - 1],
                                   outline=(255, 160, 0, 255))
                    name = rel.split("/")[-1].replace(".prefab", "")[:40]
                    canvas.convert("RGB").save(out / f"{idx:02d}_{name}.png")
        rows.append(rec)

    (out / "review.json").write_text(json.dumps({"cases": rows}, ensure_ascii=False, indent=2),
                                     encoding="utf-8")
    lines = ["# 头部残差评审包", "",
             "每张图：**上=引擎参考**（蓝框），**下=本工具**（橙框），按差异包围盒裁剪。", "",
             "| # | 用例 | MAE | 差异像素 | 最大通道差 | 类别 | 含文本 | 墨迹IoU | 最佳位移 | 墨迹比 | 残差性质 |",
             "|---|---|---|---|---|---|---|---|---|---|---|"]
    for r in rows:
        lines.append(
            f"| {r['rank']} | {r['rel'].split('/')[-1].replace('.prefab','')} | "
            f"{r['union_rgb_mae']:.2f} | {r['union_rgb_mismatch_px']} | "
            f"{r['max_channel_diff']} | {r['class']} | {'是' if r['has_text'] else '否'} | "
            f"{r.get('ink_iou_no_shift','-')} | {r.get('ink_best_shift','-')} | "
            f"{r.get('ink_ratio_ours_over_engine','-')} | {r.get('kind','-')} |")
    (out / "summary.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"生成 {len(rows)} 个用例 -> {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
