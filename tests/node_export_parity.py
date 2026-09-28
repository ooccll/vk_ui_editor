"""node_export_parity.py — 单节点导出 Python↔C++ 对拍（阶段 2，slice_exporter）。

对每个 prefab：
  * Python 侧 `slice_exporter.export_prefab_node_slices(prefab, node_id, outA, 1600, 900, mode=...)`；
  * C++ 侧 `node-export <prefab> --node <id> --out-dir outB --mode ...`。
比较结果 JSON 的 ok/node_id/node_name/mode/unique_files/duplicate_files/exported_files，
以及导出的 PNG 逐像素与尺寸（文件名相对 output_dir 比较）。

用法：
  python tests/node_export_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--limit 5] [--only rel.prefab]...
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

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))


def read_rgba(path):
    from PIL import Image  # type: ignore
    with Image.open(path) as im:
        im = im.convert("RGBA")
        return im.size, im.tobytes()


def rel_files(result):
    base = result.get("output_dir")
    out = []
    for p in result.get("output_files") or []:
        out.append(os.path.relpath(p, base).replace("\\", "/"))
    return sorted(out)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=5)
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
    checked = 0
    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        with contextlib.redirect_stdout(io.StringIO()):
            paths = core.detect_paths(abs_path)
            uuid_index.build_index(paths["project_root"], paths["atlas_root"], "")
            root = parse_prefab(abs_path)
            core.prepare_prefab_layout(root, 1600, 900)

        # 候选节点：raw 取第一个可解析精灵帧的节点；stretched_9slice 找拉伸九宫格
        raw_id = None
        s9_id = None
        stack = [root]
        while stack:
            node = stack.pop()
            stack.extend(reversed(node.children))
            sprite_info, sprite_data = se._resolve_node_sprite_frame(node)
            if sprite_info is None:
                continue
            if raw_id is None:
                raw_id = str(node.idx)
            try:
                img = se.get_sprite_image(sprite_info)
            except Exception:  # noqa: BLE001
                img = None
            if img is not None and se._node_is_stretched_9slice(node, sprite_info, sprite_data or {}, img):
                s9_id = str(node.idx)
            if raw_id and s9_id:
                break

        for mode, node_id in (("raw", raw_id), ("stretched_9slice", s9_id)):
            if node_id is None:
                continue
            out_a = tempfile.mkdtemp(prefix="node_py_")
            out_b = tempfile.mkdtemp(prefix="node_cpp_")
            with contextlib.redirect_stdout(io.StringIO()):
                py_res = se.export_prefab_node_slices(abs_path, node_id, out_a, 1600, 900, mode=mode)
            proc = subprocess.run([exe, "node-export", abs_path, "--node", node_id,
                                   "--out-dir", out_b, "--mode", mode],
                                  capture_output=True, text=True, encoding="utf-8", errors="replace")
            if proc.returncode != 0:
                failures.append(f"[node] {rel} {mode} C++ rc={proc.returncode}: {proc.stderr.strip()}")
                continue
            cpp_res = json.loads(proc.stdout)

            if bool(py_res.get("ok")) != bool(cpp_res.get("ok")):
                failures.append(f"[node] {rel} {mode} ok 不一致 py={py_res.get('ok')} "
                                f"cpp={cpp_res.get('ok')} ({py_res.get('error')} / {cpp_res.get('error')})")
                continue
            if not py_res.get("ok"):
                checked += 1
                continue

            for key in ("node_id", "node_name", "mode", "unique_files", "duplicate_files",
                        "exported_files"):
                if py_res.get(key) != cpp_res.get(key):
                    failures.append(f"[node] {rel} {mode} {key} 不一致 py={py_res.get(key)!r} "
                                    f"cpp={cpp_res.get(key)!r}")
            py_files = rel_files(py_res)
            cpp_files = rel_files(cpp_res)
            if py_files != cpp_files:
                failures.append(f"[node] {rel} {mode} 文件名不一致 py={py_files} cpp={cpp_files}")
                continue
            for relf in py_files:
                pa = os.path.join(py_res["output_dir"], relf.replace("/", os.sep))
                pb = os.path.join(cpp_res["output_dir"], relf.replace("/", os.sep))
                checked += 1
                if not os.path.isfile(pb):
                    failures.append(f"[node] {rel} {mode} cpp 缺文件 {relf}")
                    continue
                sa, ra = read_rgba(pa)
                sb, rb = read_rgba(pb)
                if sa != sb or ra != rb:
                    failures.append(f"[node] {rel} {mode} {relf} 像素/尺寸不一致 py={sa} cpp={sb}")

    print(f"[node] 完成 {len(rels)} 个 prefab、校验 {checked} 项，累计失败 {len(failures)}")
    if failures:
        print(f"\n===== 单节点导出对拍失败 {len(failures)} 项 =====")
        for line in failures[:15]:
            print(line)
        return 1
    print("\n[OK] 单节点导出对拍一致")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())