"""index_build_parity.py — C++ 索引构建 vs Python analyze_prefab（带别名/tab）对拍。

与 search_parity.py 的区别：本工具以 **C++ build_search_index 的产物** 为被测对象，
逐字段比较「Python 现场分析（含 sprite 别名与 MUI tab 描述）」与「C++ 构建的索引条目」。
两边都读取**当前**语料库快照，因此不受索引历史漂移影响。

覆盖：prefab 遍历、analyze 全字段、sprite 别名扫描（*.plist.meta）、MUI tab 描述。

用法：
  python tests/index_build_parity.py --exe prefab_preview_c++.exe
      --prefab-root G:/HD/.../assets/Prefab [--samples 60] [--jobs 12] [--out 临时索引.json]
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from typing import Any, Dict, List

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))

COMPARE_KEYS = [
    "name", "root_name", "rel_path", "bucket", "type", "prefab_kind", "size", "node_count",
    "component_counts", "tags", "tokens", "key_nodes", "ui_texts", "ui_text_tokens",
    "tab_descs", "sprite_refs", "structure_fingerprint",
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--samples", type=int, default=60)
    ap.add_argument("--jobs", type=int, default=12)
    ap.add_argument("--out", default=None)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    py_tool = os.path.abspath(args.py_tool)
    prefab_root = os.path.abspath(args.prefab_root)
    if not os.path.isfile(exe):
        print(f"找不到可执行文件: {exe}", file=sys.stderr)
        return 2
    if not os.path.isdir(prefab_root):
        print(f"找不到 prefab 根: {prefab_root}", file=sys.stderr)
        return 2

    tmpdir = None
    out_path = args.out
    if not out_path:
        tmpdir = tempfile.mkdtemp(prefix="cpp_index_build_")
        out_path = os.path.join(tmpdir, "index.json")
    out_path = os.path.abspath(out_path)

    try:
        build = subprocess.run(
            [exe, "search", "--build-index", "--prefab-root", prefab_root, "--out", out_path],
            capture_output=True, text=True, encoding="utf-8", errors="replace")
        if build.returncode != 0:
            print(f"C++ 构建失败 rc={build.returncode}: {build.stderr.strip()}", file=sys.stderr)
            return 1
        ack = json.loads(build.stdout)
        print(f"[build] C++ 索引: total={ack['total_prefabs']} failed={ack['failed_count']} "
              f"耗时={ack['seconds']:.2f}s → {out_path}")

        with open(out_path, "r", encoding="utf-8") as f:
            cpp_index = json.load(f)
        cpp_items = {it["rel_path"]: it for it in cpp_index["items"]}

        sys.path.insert(0, py_tool)
        import search_index  # type: ignore

        py_prefabs = []
        for root_dir, _dirs, files in os.walk(prefab_root):
            for name in files:
                if name.lower().endswith(".prefab"):
                    rel = os.path.relpath(os.path.join(root_dir, name), prefab_root).replace("\\", "/")
                    py_prefabs.append(rel)
        py_prefabs.sort()
        print(f"[build] Python 遍历到 {len(py_prefabs)} 个 .prefab；C++ 索引 {len(cpp_items)} 条")
        if len(py_prefabs) != len(cpp_items):
            missing = sorted(set(py_prefabs) - set(cpp_items))[:10]
            print(f"[FAIL] prefab 数量不一致；C++ 缺 {len(set(py_prefabs)-set(cpp_items))} 个，例如 {missing}")
            return 1

        print("[scan] 构建 sprite 别名与 tab 描述（Python 侧一次）...")
        aliases = search_index._build_sprite_aliases_by_uuid(prefab_root)
        tabs = search_index.load_tab_descriptions(prefab_root)
        print(f"[scan] aliases uuid={len(aliases)} tab keys={len(tabs)}")

        step = max(1, len(py_prefabs) // max(1, args.samples))
        sample = py_prefabs[::step][: args.samples]
        failures: List[str] = []

        def check_one(rel: str) -> List[str]:
            local: List[str] = []
            abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
            try:
                py_item = search_index.analyze_prefab(
                    abs_path, prefab_root=prefab_root,
                    sprite_aliases_by_uuid=aliases, tab_descs_by_rel=tabs)
            except Exception as exc:  # noqa: BLE001
                local.append(f"[analyze] {rel} Python 异常: {exc}")
                return local
            cpp_item = cpp_items.get(rel)
            if cpp_item is None:
                local.append(f"[analyze] {rel} C++ 索引缺失")
                return local
            for key in COMPARE_KEYS:
                a, b = py_item.get(key), cpp_item.get(key)
                if key == "size" and isinstance(a, list) and isinstance(b, list):
                    a = [float(v) for v in a]
                    b = [float(v) for v in b]
                if a != b:
                    local.append(f"[analyze] {rel} 字段 {key} 不一致\n  py ={json.dumps(a, ensure_ascii=False)[:300]}\n"
                                 f"  cpp={json.dumps(b, ensure_ascii=False)[:300]}")
            return local

        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            for local in pool.map(check_one, sample):
                failures.extend(local)

        if failures:
            print(f"\n===== 索引构建对拍失败 {len(failures)} 项（样本 {len(sample)}）=====")
            for line in failures[:30]:
                print(line)
            return 1
        print(f"\n[OK] 索引构建对拍一致（{len(sample)} 个样本，含 sprite_refs/tab_descs 全字段）")
        return 0
    finally:
        if tmpdir and not args.keep:
            shutil.rmtree(tmpdir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())