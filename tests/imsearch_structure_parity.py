"""imsearch_structure_parity.py — 截图搜图结构侧与总入口对拍（阶段 2，screenshot_search）。

覆盖 C++ `imsearch` 与 Python `screenshot_search`：
  * `--structure`        ↔ `_infer_structure_from_image` + `_apply_structure_keyword_override`
  * `--structure-terms`  ↔ `_make_structure_terms`（已随文本侧覆盖，此处补 keyword 覆盖）
  * `--search-image`     ↔ `search_prefabs_by_image`（index_only）
另覆盖 `_score_structure_signature_against_item`：随 `--search-image` 的结果一并校验
（reasons 顺序在结构打分里是确定的，逐项比较）。

用法：
  python tests/imsearch_structure_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--index 索引.json] [--limit 6]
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
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))

STRUCTURE_KEYS = ("type", "tags", "aspect", "fill_ratio", "crop_size", "band_splits",
                  "button_zone", "toggle_zone", "scroll_zone", "split_hints")


def run(exe, args):
    return subprocess.run([exe] + args, capture_output=True, text=True,
                          encoding="utf-8", errors="replace")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=6)
    ap.add_argument("--search-limit", type=int, default=30)
    ap.add_argument("--only", nargs="*", default=None)
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    prefab_root = os.path.abspath(args.prefab_root)
    py_tool = os.path.abspath(args.py_tool)
    index_path = os.path.abspath(args.index or os.path.join(py_tool, "prefab_search_index.json"))
    sys.path.insert(0, py_tool)
    with contextlib.redirect_stdout(io.StringIO()):
        import screenshot_search as ss  # type: ignore
    from PIL import Image  # type: ignore

    index = json.load(open(index_path, encoding="utf-8"))

    if args.only:
        rels = list(args.only)
    else:
        index_rel = sorted(it["rel_path"] for it in index.get("items", []))
        if args.limit > 0 and args.limit < len(index_rel):
            step = max(1, len(index_rel) // args.limit)
            rels = index_rel[::step][: args.limit]
        else:
            rels = index_rel

    failures = []
    struct_checks = 0
    search_checks = 0
    tmpdir = tempfile.mkdtemp(prefix="imstruct_")
    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        png = os.path.join(tmpdir, rel.replace("/", "_") + ".png")
        proc = run(exe, ["render", abs_path, "--out", png])
        if proc.returncode != 0 or not os.path.isfile(png):
            failures.append(f"[struct] {rel} render 失败: {proc.stderr.strip()}")
            continue

        # ---- 结构签名（含 keyword 覆盖），逐字段 ----
        with contextlib.redirect_stdout(io.StringIO()):
            py_img = Image.open(png).convert("RGBA")
            raw_ocr = ss.extract_ocr_text(png)
            ocr_sig = ss._build_ocr_signature(raw_ocr, "")
            py_struct = ss._infer_structure_from_image(py_img, ocr_sig, extra_query="")
        for keywords in ([], ["面板"], ["弹窗", "列表"], ["子界面"]):
            py_sig = py_struct
            if keywords:
                py_sig = ss._apply_structure_keyword_override(py_sig, keywords)
            cmd = ["imsearch", "--structure", "--image", png]
            if keywords:
                cmd += ["--structure-keywords", ",".join(keywords)]
            proc = run(exe, cmd)
            if proc.returncode != 0:
                failures.append(f"[struct] {rel} {keywords} rc={proc.returncode}: {proc.stderr.strip()}")
                continue
            cpp_sig = json.loads(proc.stdout)["signature"]
            struct_checks += 1
            for key in STRUCTURE_KEYS:
                if py_sig.get(key) != cpp_sig.get(key):
                    failures.append(f"[struct] {rel} {keywords} {key} 不一致\n"
                                    f"  py ={py_sig.get(key)!r}\n  cpp={cpp_sig.get(key)!r}")
            if py_sig.get("manual_structure_tags") != cpp_sig.get("manual_structure_tags"):
                failures.append(f"[struct] {rel} {keywords} manual_structure_tags 不一致 "
                                f"py={py_sig.get('manual_structure_tags')} "
                                f"cpp={cpp_sig.get('manual_structure_tags')}")

        # ---- 总入口（index_only）----
        for extra_query, keywords in (("", []), ("背包", []), ("", ["面板"])):
            with contextlib.redirect_stdout(io.StringIO()):
                py_results, py_meta = ss.search_prefabs_by_image(
                    png, index_data=index, limit=args.search_limit,
                    extra_query=extra_query, structure_keywords=keywords)
            cmd = ["imsearch", "--search-image", "--index", index_path, "--image", png,
                   "--limit", str(args.search_limit)]
            if extra_query:
                cmd += ["--query", extra_query]
            if keywords:
                cmd += ["--structure-keywords", ",".join(keywords)]
            proc = run(exe, cmd)
            if proc.returncode != 0:
                failures.append(f"[search] {rel} q={extra_query!r} kw={keywords} rc={proc.returncode}: "
                                f"{proc.stderr.strip()}")
                continue
            payload = json.loads(proc.stdout)
            search_checks += 1
            py_keys = [(it.get("rel_path"), it.get("score"), it.get("score_float"))
                       for it in py_results]
            cpp_keys = [(it.get("rel_path"), it.get("score"), it.get("score_float"))
                        for it in payload["results"]]
            if py_keys != cpp_keys:
                # 找出首个差异
                detail = "长度不同 py=%d cpp=%d" % (len(py_keys), len(cpp_keys))
                for i, (a, b) in enumerate(zip(py_keys, cpp_keys)):
                    if a != b:
                        detail = f"#{i}\n  py ={a}\n  cpp={b}"
                        break
                failures.append(f"[search] {rel} q={extra_query!r} kw={keywords} 结果不一致 {detail}")
            # reasons：参考实现把文本理由截断（base[:3] 后 [:8]），且其顺序受 Python set
            # 迭代顺序影响；本实现保留完整多重集。故校验 **Python 的 reasons 多重集 ⊆ C++ 的**。
            for i, (py_it, cpp_it) in enumerate(zip(py_results, payload["results"])):
                py_r = Counter(py_it.get("reasons") or [])
                cpp_r = Counter(cpp_it.get("reasons") or [])
                if py_r - cpp_r:
                    failures.append(f"[search] {rel} q={extra_query!r} kw={keywords} #{i} "
                                    f"{py_it.get('rel_path')} reasons 非子集 差={sorted((py_r - cpp_r).elements())} "
                                    f"cpp={sorted(cpp_r.elements())}")
                    break
            for key in ("ocr_text", "combined_query", "candidate_count", "search_mode",
                        "structure_tags", "manual_structure_tags", "fill_ratio"):
                if py_meta.get(key) != payload["meta"].get(key):
                    failures.append(f"[search] {rel} q={extra_query!r} meta.{key} 不一致 "
                                    f"py={py_meta.get(key)!r} cpp={payload['meta'].get(key)!r}")

    print(f"[imsearch-struct] 结构签名校验 {struct_checks} 项、总入口校验 {search_checks} 项，"
          f"累计失败 {len(failures)}")
    if failures:
        print(f"\n===== 结构侧对拍失败 {len(failures)} 项 =====")
        for line in failures[:10]:
            print(line)
        return 1
    print("\n[OK] 截图搜图结构侧与总入口对拍一致")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())