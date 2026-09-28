"""slice_skeleton_parity.py — 切片 manifest 骨架字段 Python↔C++ 对拍。

Python 侧调用 `slice_exporter._collect_node_info`（完整函数，会顺带导出精灵 PNG），
只取骨架字段与 C++ `manifest` 比较（文本/精灵/导出相关字段不在比较范围内）。

用法：
  python tests/slice_skeleton_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--limit 20] [--index ...]
"""
from __future__ import annotations

import argparse
import io
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))

SKELETON_KEYS = [
    "id", "name", "type", "kind", "visible", "active", "effectiveVisible", "opacity",
    "effectiveOpacity", "blendMode", "bounds", "boundsNoEffects", "pathIndices",
    "stackIndexTopFirst", "itemIndex", "allLocked", "transform", "placement", "components",
]


def skeleton(entry):
    out = {k: entry.get(k) for k in SKELETON_KEYS}
    out["_children"] = [skeleton(c) for c in (entry.get("children") or [])]
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=20)
    ap.add_argument("--only", nargs="*", default=None)
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    prefab_root = os.path.abspath(args.prefab_root)
    py_tool = os.path.abspath(args.py_tool)
    sys.path.insert(0, py_tool)
    import core  # type: ignore
    import slice_exporter as se  # type: ignore
    import uuid_index  # type: ignore
    from prefab_parser import parse_prefab  # type: ignore

    def quiet_log(_msg):
        pass

    if args.only:
        rels = list(args.only)
    else:
        with open(args.index or os.path.join(py_tool, "prefab_search_index.json"), "r",
                  encoding="utf-8") as f:
            index = json.load(f)
        rels = sorted(it["rel_path"] for it in index.get("items", []))
        if args.limit > 0 and args.limit < len(rels):
            step = max(1, len(rels) // args.limit)
            rels = rels[::step][: args.limit]

    failures = []
    tmpdir = tempfile.mkdtemp(prefix="sliceskel_")
    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        try:
            with io.StringIO() as buf, __import__("contextlib").redirect_stdout(buf):
                paths = core.detect_paths(abs_path)
                uuid_index.build_index(paths["project_root"], paths["atlas_root"], "")
                root = parse_prefab(abs_path)
                core.prepare_prefab_layout(root, 1600, 900, log=quiet_log)
                state = se.ExportState(
                    output_dir=tmpdir, canvas_w=1600, canvas_h=900,
                    sprite_resolver=core._build_sprite_resolver(False))
                py_entry = se._collect_node_info(root, [0], 0, state, 255.0, True, quiet_log)
        except Exception as exc:  # noqa: BLE001
            failures.append(f"[skeleton] {rel} Python 异常: {exc}")
            continue

        proc = subprocess.run([exe, "manifest", "--skeleton-only", abs_path], capture_output=True,
                              text=True, encoding="utf-8", errors="replace")
        if proc.returncode != 0:
            failures.append(f"[skeleton] {rel} C++ rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp_entry = json.loads(proc.stdout)["layers"][0]

        py_sk = skeleton(py_entry)
        cpp_sk = skeleton(cpp_entry)
        if py_sk != cpp_sk:
            failures.append(f"[skeleton] {rel} 骨架不一致\n  首个差异: {first_diff(py_sk, cpp_sk)}")

    print(f"[skeleton] 完成 {len(rels)} 个 prefab，累计失败 {len(failures)}")
    if failures:
        print(f"\n===== manifest 骨架对拍失败 {len(failures)} 项 =====")
        for line in failures[:20]:
            print(line)
        return 1
    print("\n[OK] manifest 骨架字段对拍一致")
    return 0


def first_diff(a, b, path="root"):
    if isinstance(a, dict) and isinstance(b, dict):
        for k in sorted(set(a) | set(b)):
            if k not in a:
                return f"{path}.{k}: 仅 cpp ={b[k]!r}"
            if k not in b:
                return f"{path}.{k}: 仅 py ={a[k]!r}"
            if a[k] != b[k]:
                return first_diff(a[k], b[k], f"{path}.{k}")
        return "无差异"
    if isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            return f"{path}: 长度 py={len(a)} cpp={len(b)}"
        for i, (x, y) in enumerate(zip(a, b)):
            if x != y:
                return first_diff(x, y, f"{path}[{i}]")
        return "无差异"
    return f"{path}: py={a!r} cpp={b!r}"


if __name__ == "__main__":
    raise SystemExit(main())