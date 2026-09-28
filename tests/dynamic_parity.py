"""dynamic_parity.py — C++ dynamic 子命令 vs Python core.collect_preview_metadata 对拍。

比较 Lua 动态子控件注入结果：`dynamic_widgets` 记录（有序、逐字段）与 `dynamic_widget_names`。
路径类字段按 normpath 比较。

用法：
  python tests/dynamic_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--index ../prefab_preview/prefab_search_index.json] ^
      [--limit 40] [--cocos-canvas] [--only 相对路径.prefab]...
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))

RECORD_KEYS = ["id", "name", "parent_var", "host_node_id", "host_node_name",
               "conditional", "source", "line_number"]
PATH_KEYS = ["path", "prefab_path", "lua_path"]


def norm_path(value):
    if not value:
        return None
    return os.path.normcase(os.path.normpath(str(value)))


def normalize_record(rec):
    out = {k: rec.get(k) for k in RECORD_KEYS}
    for k in PATH_KEYS:
        out[k] = norm_path(rec.get(k))
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=40)
    ap.add_argument("--cocos-canvas", action="store_true")
    ap.add_argument("--only", nargs="*", default=None)
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    if not os.path.isfile(exe):
        print(f"找不到可执行文件: {exe}", file=sys.stderr)
        return 2
    prefab_root = os.path.abspath(args.prefab_root)
    sys.path.insert(0, os.path.abspath(args.py_tool))
    import core  # type: ignore

    if args.only:
        rels = list(args.only)
    else:
        index_path = args.index or os.path.join(os.path.abspath(args.py_tool), "prefab_search_index.json")
        with open(index_path, "r", encoding="utf-8") as f:
            index = json.load(f)
        rels = [it["rel_path"] for it in index.get("items", [])
                if (it.get("component_counts") or {}).get("cc.LuaBind")]
        rels.sort()
        if args.limit > 0 and args.limit < len(rels):
            step = max(1, len(rels) // args.limit)
            rels = rels[::step][: args.limit]

    print(f"[dynamic] 待检 prefab: {len(rels)}（含 cc.LuaBind）")
    failures = []
    n_widgets = 0
    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        py = core.collect_preview_metadata(abs_path, no_lua=False, show_conditional=True,
                                           cocos_canvas=args.cocos_canvas)
        extra = ["--cocos-canvas"] if args.cocos_canvas else []
        proc = subprocess.run([exe, "dynamic", abs_path, *extra, "--pretty"],
                              capture_output=True, text=True, encoding="utf-8", errors="replace")
        # --pretty 仅用于阅读；此处解析非 pretty 输出更稳妥
        proc = subprocess.run([exe, "dynamic", abs_path, *extra],
                              capture_output=True, text=True, encoding="utf-8", errors="replace")
        if proc.returncode != 0:
            failures.append(f"[dynamic] {rel} C++ rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp = json.loads(proc.stdout)

        if (py.get("error") or "") != (cpp.get("error") or ""):
            failures.append(f"[dynamic] {rel} error 不一致 py={py.get('error')!r} cpp={cpp.get('error')!r}")
            continue
        if py.get("error"):
            continue

        py_recs = [normalize_record(r) for r in py.get("dynamic_widgets", [])]
        cpp_recs = [normalize_record(r) for r in cpp.get("dynamic_widgets", [])]
        n_widgets += len(cpp_recs)
        if py_recs != cpp_recs:
            failures.append(f"[dynamic] {rel} 记录不一致（py={len(py_recs)} cpp={len(cpp_recs)}）"
                            f"\n  首个差异: {_first_diff(py_recs, cpp_recs)}")
        if list(py.get("dynamic_widget_names", [])) != list(cpp.get("dynamic_widget_names", [])):
            failures.append(f"[dynamic] {rel} names 不一致\n  py ={py.get('dynamic_widget_names')}"
                            f"\n  cpp={cpp.get('dynamic_widget_names')}")
        if py.get("prefab_name") != cpp.get("prefab_name") or py.get("prefab_ext") != cpp.get("prefab_ext"):
            failures.append(f"[dynamic] {rel} prefab_name/ext 不一致")

    print(f"[dynamic] 共 {n_widgets} 个动态控件记录，累计失败 {len(failures)}")
    if failures:
        print(f"\n===== dynamic 对拍失败 {len(failures)} 项 =====")
        for line in failures[:40]:
            print(line)
        if len(failures) > 40:
            print(f"... 其余 {len(failures) - 40} 项省略")
        return 1
    print("\n[OK] dynamic 对拍一致（记录 + names）")
    return 0


def _first_diff(a, b):
    for i in range(max(len(a), len(b))):
        x = a[i] if i < len(a) else None
        y = b[i] if i < len(b) else None
        if x != y:
            return f"#{i}\n    py ={x}\n    cpp={y}"
    return "none"


if __name__ == "__main__":
    raise SystemExit(main())