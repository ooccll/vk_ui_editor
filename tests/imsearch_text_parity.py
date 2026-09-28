"""imsearch_text_parity.py — 截图搜图文本侧 Python↔C++ 对拍（阶段 2，screenshot_search）。

覆盖 C++ `imsearch` 与 Python `screenshot_search` 的：
  * `--ocr-signature`  ↔ `_build_ocr_signature`（逐字段）
  * `--text-scores`    ↔ 逐 item 调 `_score_text_signature_against_item`
  * `--query-scores`   ↔ `_collect_text_score_map`
  * `--structure-terms`↔ `_make_structure_terms`
score 严格相等；reasons 按**多重集**比较（沿用 search_parity 的口径：Python 对 set 的
迭代顺序受 PYTHONHASHSEED 影响）。

用法：
  python tests/imsearch_text_parity.py --exe prefab_preview_c++.exe [--index 索引.json]
"""
from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
import subprocess
import sys
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))

OCR_TEXTS = [
    "",
    "背",
    "背 包 （ 48 / 150 ） ÷ 任 务 ÷ 装 备 ÷ 材 料",
    "背包  背包\n背包",
    "AAAA",
    "abc def gh",
    "a 面板 b 列表 c",
    "全 屏 弹 窗 面 板 列 表",
    "整理批量丢弃123",
    "  leading and trailing  ",
]

QUERIES = ["", "背包", "bag", "面板 列表", "Panel"]
TAG_SETS = [
    ["panel", "list", "unknown", "tab"],
    ["widget", "popup", "button", "content_shell"],
    [],
]


def run(exe, args):
    return subprocess.run([exe] + args, capture_output=True, text=True,
                          encoding="utf-8", errors="replace")


def reasons_of(entry):
    return Counter(entry.get("reasons") or [])


def _py_text_full(sig, extra_query, item):
    """复刻 _score_text_signature_against_item，但保留**完整** base reasons（不截断）。"""
    import screenshot_search as ss  # type: ignore
    import search_index as si  # type: ignore
    score = 0.0
    reasons = []
    blob = ss._normalize_spaces(" ".join(item.get("ui_texts") or []))
    ui_flat = ss._flatten_cjk_text(blob)
    search_text = str(item.get("search_text", "") or "")
    item_tokens = set(item.get("tokens") or [])
    matched = 0
    for gram in sig.get("cjk_grams") or []:
        if gram in ui_flat:
            score += ss._gram_weight(gram)
            if len(reasons) < 4:
                reasons.append(f"ocr_ui:{gram}")
            matched += 1
        elif gram in ss._flatten_cjk_text(search_text):
            score += ss._gram_weight(gram) * 0.55
            if len(reasons) < 4:
                reasons.append(f"ocr_text:{gram}")
            matched += 1
        if matched >= 6:
            break
    for term in sig.get("latin_terms") or []:
        if term in item_tokens:
            score += 4.0
            if len(reasons) < 6:
                reasons.append(f"ocr_token:{term}")
        elif term in search_text.lower():
            score += 2.0
            if len(reasons) < 6:
                reasons.append(f"ocr_text:{term}")
    if extra_query:
        bs, br = si._score_query_against_item(extra_query, item)
        if bs > 0:
            score += float(bs)
            reasons.extend(br)
    return score, reasons


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--index", default=None)
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    py_tool = os.path.abspath(args.py_tool)
    index_path = os.path.abspath(args.index or os.path.join(py_tool, "prefab_search_index.json"))
    sys.path.insert(0, py_tool)
    with contextlib.redirect_stdout(io.StringIO()):
        import screenshot_search as ss  # type: ignore
        import search_index as si  # type: ignore

    index = json.load(open(index_path, encoding="utf-8"))
    items = index.get("items", [])

    failures = []
    sig_checks = 0
    score_checks = 0

    # 1) structure-terms
    for tags in TAG_SETS:
        py_terms = ss._make_structure_terms(tags)
        proc = run(exe, ["imsearch", "--structure-terms", "--tags", ",".join(tags)])
        if proc.returncode != 0:
            failures.append(f"[terms] {tags} rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp_terms = json.loads(proc.stdout)["terms"]
        if py_terms != cpp_terms:
            failures.append(f"[terms] {tags} 不一致 py={py_terms} cpp={cpp_terms}")

    # 2) ocr-signature 逐 query × 文本
    for text in OCR_TEXTS:
        for query in QUERIES:
            py_sig = ss._build_ocr_signature(text, query)
            cmd = ["imsearch", "--ocr-signature", "--ocr-text", text]
            if query:
                cmd += ["--query", query]
            proc = run(exe, cmd)
            if proc.returncode != 0:
                failures.append(f"[signature] {text!r}/{query!r} rc={proc.returncode}")
                continue
            cpp_sig = json.loads(proc.stdout)["signature"]
            sig_checks += 1
            if py_sig != cpp_sig:
                failures.append(f"[signature] {text!r}/{query!r} 不一致\n"
                                f"  py ={json.dumps(py_sig, ensure_ascii=False)}\n"
                                f"  cpp={json.dumps(cpp_sig, ensure_ascii=False)}")

    # 3) text-scores：签名 × items 逐项打分（score 对参考实现严格，reasons 为完整多重集）
    for text in ("背 包 （ 48 / 150 ） ÷ 任 务", "全 屏 弹 窗 面 板", "abc 面板"):
        for query in ("", "背包"):
            py_sig = ss._build_ocr_signature(text, query)
            expected = {}
            for item in items:
                real_score, _ = ss._score_text_signature_against_item(py_sig, query, item)
                full_score, full_reasons = _py_text_full(py_sig, query, item)
                assert real_score == full_score
                if real_score <= 0:
                    continue
                key = os.path.abspath(item.get("path", ""))
                expected[key] = {"score": float(real_score), "reasons": full_reasons}
            cmd = ["imsearch", "--text-scores", "--index", index_path, "--ocr-text", text]
            if query:
                cmd += ["--query", query]
            proc = run(exe, cmd)
            if proc.returncode != 0:
                failures.append(f"[text-scores] {text!r}/{query!r} rc={proc.returncode}")
                continue
            cpp_scores = json.loads(proc.stdout)["scores"]
            score_checks += 1
            if set(expected) != set(cpp_scores):
                failures.append(f"[text-scores] {text!r}/{query!r} 命中集合不同 "
                                f"py={len(expected)} cpp={len(cpp_scores)}")
                continue
            for key, pv in expected.items():
                cv = cpp_scores[key]
                if float(pv["score"]) != float(cv["score"]) or reasons_of(pv) != reasons_of(cv):
                    failures.append(f"[text-scores] {text!r}/{query!r} {os.path.basename(key)} 不一致\n"
                                    f"  py ={pv} cpp={cv}")
                    break

    # 4) query-scores：整份索引（score 对 _collect_text_score_map 严格，reasons 完整多重集）
    for query in ("背包", "bag", "面板 列表"):
        real_map = ss._collect_text_score_map(index, query)
        expected = {}
        for item in items:
            fs, fr = si._score_query_against_item(query, item)
            if fs <= 0:
                continue
            expected[os.path.abspath(item.get("path", ""))] = {"score": float(fs), "reasons": fr}
        # 参考实现截断到 8 条，此处仅校验其 score 与完整口径一致
        for key, pv in real_map.items():
            assert expected[key]["score"] == float(pv["score"])
        proc = run(exe, ["imsearch", "--query-scores", "--index", index_path, "--query", query])
        if proc.returncode != 0:
            failures.append(f"[query-scores] {query!r} rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp_map = json.loads(proc.stdout)["scores"]
        score_checks += 1
        if set(expected) != set(cpp_map):
            failures.append(f"[query-scores] {query!r} 命中集合不同 py={len(expected)} cpp={len(cpp_map)}")
            continue
        for key, pv in expected.items():
            cv = cpp_map[key]
            if float(pv["score"]) != float(cv["score"]) or reasons_of(pv) != reasons_of(cv):
                failures.append(f"[query-scores] {query!r} {os.path.basename(key)} 不一致\n"
                                f"  py ={pv} cpp={cv}")
                break

    print(f"[imsearch] signature 校验 {sig_checks} 项、打分校验 {score_checks} 组，"
          f"累计失败 {len(failures)}")
    if failures:
        print(f"\n===== 文本侧对拍失败 {len(failures)} 项 =====")
        for line in failures[:15]:
            print(line)
        return 1
    print("\n[OK] 截图搜图文本侧对拍一致")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())