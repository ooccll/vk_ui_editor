"""search_parity.py — C++ search 子命令 vs Python search_index.py 对拍。

验收口径（阶段 2，search_index 移植）：
  * 结果集合与顺序必须完全一致（rel_path 序列相同）。
  * 每条结果的 score 必须逐值相同。
  * reasons 作为**多重集**比较（Python 对 set 的迭代顺序受 PYTHONHASHSEED 影响，顺序不具可比性）。
  * analyze 模式下逐字段比较结构指纹/标签/tokens 等（排除 path/mtime 等环境相关字段）。

用法：
  python tests/search_parity.py --exe prefab_preview_c++.exe --index <索引.json>
      [--prefab-root R] [--limit 30] [--jobs 8]
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from typing import Any, Dict, List, Optional, Sequence, Tuple

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))

# 覆盖中文关键词、英文关键词、精确名、路径、无命中场景
QUERIES = [
    "背包", "左侧列表", "弹窗", "确认框", "全屏", "滚动区", "表格", "进度", "头像",
    "输入框", "翻页", "遮罩", "奖励", "货币", "下载", "帮助", "树状", "滑动条",
    "panel", "widget", "button", "tab", "list", "scrollview", "toggle", "popup",
    "left side", "right side", "middle content", "bottom nav", "safe area",
    "PanelBag", "PanelBag.prefab", "Public/PanelLeftBag.prefab", "PanelLeftBag",
    "不存在的关键词zzz", "",
]

SPRITE_QUERIES = [
    "img_bg.png", "img_bg", "PopBG", "PopBG.png",
    "UIAtlas2_Achievement_Achievement_img_bg.png", "BG_Opaque2520x1440",
    "不存在精灵zzz.png",
]

PROJECTION_KEYS = [
    "name", "rel_path", "path", "bucket", "type", "prefab_kind",
    "size", "node_count", "tags", "score", "reasons",
]

# analyze 逐字段比较（排除 path/mtime；sprite_refs/tab_descs 在无别名/无 tab 时为空）
ANALYZE_KEYS = [
    "name", "rel_path", "bucket", "type", "prefab_kind", "size", "node_count",
    "component_counts", "tags", "tokens", "key_nodes", "ui_texts", "ui_text_tokens",
    "tab_descs", "sprite_refs", "structure_fingerprint", "search_text",
]


def run_cpp(exe: str, index: str, extra: Sequence[str]) -> Dict[str, Any]:
    cmd = [exe, "search", "--index", index, *extra]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        raise RuntimeError(f"C++ 返回码 {proc.returncode}: {proc.stderr.strip()}")
    return json.loads(proc.stdout)


def project(item: Dict[str, Any]) -> Dict[str, Any]:
    return {k: item.get(k) for k in PROJECTION_KEYS}


def _reasons_multiset(reasons: Optional[Sequence[str]]) -> Counter:
    return Counter(reasons or [])


def py_search_full(query: str, index_data: Dict[str, Any], limit: int) -> List[Dict[str, Any]]:
    """复刻 search_prefabs，但使用 _score_query_against_item 的**完整** reasons。"""
    rows: List[Tuple[int, str, str, Dict[str, Any], List[str]]] = []
    for item in index_data.get("items", []):
        score, reasons = search_index._score_query_against_item(query, item)
        if score <= 0:
            continue
        rows.append((score, item.get("bucket", ""), item.get("rel_path", ""), item, reasons))
    rows.sort(key=lambda r: (-r[0], r[1], r[2]))
    out: List[Dict[str, Any]] = []
    for score, _bucket, _rel, item, reasons in rows[:limit]:
        p = project(item)
        p["score"] = score
        p["reasons"] = list(reasons)
        out.append(p)
    return out


def py_similar_full(prefab_path: str, index_data: Dict[str, Any], limit: int,
                    prefab_root: str) -> List[Dict[str, Any]]:
    """复刻 find_similar_prefabs，但使用 _score_similarity 的**完整** reasons。"""
    target = search_index.analyze_prefab(prefab_path, prefab_root=prefab_root)
    rows: List[Tuple[int, str, Dict[str, Any], List[str]]] = []
    for item in index_data.get("items", []):
        score, reasons = search_index._score_similarity(target, item)
        if score <= 0:
            continue
        rows.append((score, item.get("rel_path", ""), item, reasons))
    rows.sort(key=lambda r: (-r[0], r[1]))
    out: List[Dict[str, Any]] = []
    for score, _rel, item, reasons in rows[:limit]:
        p = project(item)
        p["score"] = score
        p["reasons"] = list(reasons)
        out.append(p)
    return out


def compare_query(name: str, py_results: List[Dict[str, Any]], cpp_results: List[Dict[str, Any]],
                  failures: List[str]) -> None:
    py_seq = [r.get("rel_path") for r in py_results]
    cpp_seq = [r.get("rel_path") for r in cpp_results]
    if py_seq != cpp_seq:
        failures.append(f"[{name}] 结果序列不一致\n  py ={py_seq}\n  cpp={cpp_seq}")
        return
    for py_item, cpp_item in zip(py_results, cpp_results):
        rel = py_item.get("rel_path")
        if py_item.get("score") != cpp_item.get("score"):
            failures.append(f"[{name}] {rel} score 不一致 py={py_item.get('score')} cpp={cpp_item.get('score')}")
        py_reasons = _reasons_multiset(py_item.get("reasons"))
        cpp_reasons = _reasons_multiset(cpp_item.get("reasons"))
        if py_reasons != cpp_reasons:
            failures.append(f"[{name}] {rel} reasons 不一致\n  py ={sorted(py_reasons.elements())}\n  cpp={sorted(cpp_reasons.elements())}")


def cmp_analyze(path: str, py_item: Dict[str, Any], cpp_item: Dict[str, Any],
                failures: List[str]) -> None:
    for key in ANALYZE_KEYS:
        py_val = py_item.get(key)
        cpp_val = cpp_item.get(key)
        if key in ("size",) and isinstance(py_val, list) and isinstance(cpp_val, list):
            py_val = [float(v) for v in py_val]
            cpp_val = [float(v) for v in cpp_val]
        if key == "search_text":
            # Python 用 set 拼接 name_tokens，顺序不确定；比较分词多重集
            py_val = sorted(str(py_val or "").split())
            cpp_val = sorted(str(cpp_val or "").split())
        if isinstance(py_val, float) and isinstance(cpp_val, float):
            if abs(py_val - cpp_val) > 1e-9:
                failures.append(f"[analyze] {path} 字段 {key} 不一致 py={py_val} cpp={cpp_val}")
            continue
        if py_val != cpp_val:
            failures.append(f"[analyze] {path} 字段 {key} 不一致\n  py ={json.dumps(py_val, ensure_ascii=False)[:400]}\n  cpp={json.dumps(cpp_val, ensure_ascii=False)[:400]}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--index", default=None)
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", default=None)
    ap.add_argument("--limit", type=int, default=30)
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--skip-analyze", action="store_true")
    ap.add_argument("--analyze-samples", type=int, default=40)
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    py_tool = os.path.abspath(args.py_tool)
    index_path = os.path.abspath(args.index or os.path.join(py_tool, "prefab_search_index.json"))
    if not os.path.isfile(exe):
        print(f"找不到可执行文件: {exe}", file=sys.stderr)
        return 2
    if not os.path.isfile(index_path):
        print(f"找不到索引文件: {index_path}", file=sys.stderr)
        return 2

    sys.path.insert(0, py_tool)
    global search_index
    import search_index  # type: ignore

    with open(index_path, "r", encoding="utf-8") as f:
        index_data = json.load(f)
    prefab_root = args.prefab_root or index_data.get("prefab_root", "")

    failures: List[str] = []

    # ---- 1) 关键词搜索 ----
    for q in QUERIES:
        py = py_search_full(q, index_data, args.limit)
        cpp = run_cpp(exe, index_path, ["--query", q, "--limit", str(args.limit)])["results"]
        compare_query(f"query:{q!r}", py, cpp, failures)
    print(f"[query] 完成 {len(QUERIES)} 个查询，累计失败 {len(failures)}")

    # ---- 2) 精灵名搜索 ----
    for q in SPRITE_QUERIES:
        py_raw = search_index.search_prefabs_by_sprite_name(q, index_data=index_data)
        py = [project(r) for r in py_raw]
        py_nodes = [[m.get("node_id") for m in (r.get("sprite_matches") or [])] for r in py_raw]
        cpp_raw = run_cpp(exe, index_path, ["--sprite", q])["results"]
        cpp = [project(r) for r in cpp_raw]
        cpp_nodes = [[m.get("node_id") for m in (r.get("sprite_matches") or [])] for r in cpp_raw]
        compare_query(f"sprite:{q!r}", py, cpp, failures)
        if py_nodes != cpp_nodes:
            failures.append(f"[sprite:{q!r}] 命中节点序列不一致\n  py ={py_nodes}\n  cpp={cpp_nodes}")
    print(f"[sprite] 完成 {len(SPRITE_QUERIES)} 个查询，累计失败 {len(failures)}")

    # ---- 3) 结构分析（analyze）逐字段 ----
    if not args.skip_analyze and prefab_root and os.path.isdir(prefab_root):
        rel_paths = [it.get("rel_path") for it in index_data.get("items", []) if it.get("rel_path")]
        step = max(1, len(rel_paths) // max(1, args.analyze_samples))
        sample = rel_paths[::step][: args.analyze_samples]

        def check_one(rel: str) -> List[str]:
            local: List[str] = []
            abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
            if not os.path.isfile(abs_path):
                return local
            try:
                py_item = search_index.analyze_prefab(abs_path, prefab_root=prefab_root)
            except Exception as exc:  # noqa: BLE001
                local.append(f"[analyze] {rel} Python 分析异常: {exc}")
                return local
            proc = run_cpp(exe, index_path, ["--analyze", abs_path, "--prefab-root", prefab_root])
            cmp_analyze(rel, py_item, proc["item"], local)
            return local

        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            for local in pool.map(check_one, sample):
                failures.extend(local)
        print(f"[analyze] 完成 {len(sample)} 个样本，累计失败 {len(failures)}")

    # ---- 4) 相似度搜索 ----
    if prefab_root and os.path.isdir(prefab_root):
        rel_paths = [it.get("rel_path") for it in index_data.get("items", []) if it.get("rel_path")]
        step = max(1, len(rel_paths) // max(1, min(args.analyze_samples, 20)))
        sample = rel_paths[::step][: min(args.analyze_samples, 20)]

        def check_similar(rel: str) -> List[str]:
            local: List[str] = []
            abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
            if not os.path.isfile(abs_path):
                return local
            try:
                py = py_similar_full(abs_path, index_data, 20, prefab_root)
            except Exception as exc:  # noqa: BLE001
                local.append(f"[similar] {rel} Python 分析异常: {exc}")
                return local
            cpp = run_cpp(exe, index_path, ["--similar", abs_path, "--prefab-root", prefab_root])["results"]
            compare_query(f"similar:{rel}", py, cpp, local)
            return local

        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            for local in pool.map(check_similar, sample):
                failures.extend(local)
        print(f"[similar] 完成 {len(sample)} 个样本，累计失败 {len(failures)}")

    if failures:
        print(f"\n===== 对拍失败 {len(failures)} 项 =====")
        for line in failures[:60]:
            print(line)
        if len(failures) > 60:
            print(f"... 其余 {len(failures) - 60} 项省略")
        return 1

    print("\n[OK] search 全量对拍一致（query / sprite / analyze / similar）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())