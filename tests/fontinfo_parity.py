"""fontinfo_parity.py — 文本组件字体信息 Python↔C++ 对拍（slice_exporter 片段）。

比较 Python `slice_exporter._collect_font_info` 与 C++ `fontinfo`：
逐节点（先序）Label（enabled）与 RichText，字段逐一相等；`fontPath` 按 normpath 比较。

用法：
  python tests/fontinfo_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--limit 15]
"""
from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))


def mojibake_variants(value):
    """参考实现可能的乱码形态：真实 UTF-8 字节被按 GBK 解出后，再由 Python 按 utf-8
    忽略非法字节解码的结果（控制台代码页非 UTF-8 时出现）。"""
    out = set()
    try:
        out.add(value.encode("gbk", errors="ignore").decode("utf-8", errors="ignore"))
    except Exception:  # noqa: BLE001
        pass
    try:
        out.add(value.encode("gb18030", errors="ignore").decode("utf-8", errors="ignore"))
    except Exception:  # noqa: BLE001
        pass
    return {v for v in out if v and v != value}


# 这些字段由 PowerShell 的输出编码决定，参考实现可能得到乱码（见 doc/archive/STAGE2_slice_exporter.md）
CODEPAGE_SENSITIVE = ("localizedName", "displayName", "family",
                      "localizedNameCandidate")


def fonts_equal(py_font, cpp_font):
    """返回 (是否一致, 是否为乱码等价)。"""
    py_font = norm_font(py_font)
    cpp_font = norm_font(cpp_font)
    if py_font == cpp_font:
        return True, False
    mojibake_matched = False
    for key in py_font:
        pv, cv = py_font.get(key), cpp_font.get(key)
        if pv == cv:
            continue
        if key in CODEPAGE_SENSITIVE and pv in mojibake_variants(str(cv)):
            mojibake_matched = True
            continue
        return False, False
    return True, mojibake_matched


def norm_font(font):
    out = dict(font)
    path = out.get("fontPath") or ""
    out["fontPath"] = os.path.normcase(os.path.normpath(path)) if path else ""
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=15)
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
    mojibake_count = 0
    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        with contextlib.redirect_stdout(io.StringIO()):
            paths = core.detect_paths(abs_path)
            uuid_index.build_index(paths["project_root"], paths["atlas_root"], "")
            root = parse_prefab(abs_path)

        py_entries = []
        stack = [root]
        while stack:
            node = stack.pop()
            stack.extend(reversed(node.children))
            if node.label:
                py_entries.append((node.idx, "cc.Label", se._collect_font_info(node.label.data)))
            rich = node.get_component("cc.RichText")
            if rich:
                py_entries.append((node.idx, "cc.RichText", se._collect_font_info(rich.data)))

        proc = subprocess.run([exe, "fontinfo", abs_path], capture_output=True, text=True,
                              encoding="utf-8", errors="replace")
        if proc.returncode != 0:
            failures.append(f"[fontinfo] {rel} C++ rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp_entries = [(e["node_index"], e["component"], e["font"])
                       for e in json.loads(proc.stdout)["fonts"]]

        if len(py_entries) != len(cpp_entries):
            failures.append(f"[fontinfo] {rel} 条目数不一致 py={len(py_entries)} cpp={len(cpp_entries)}")
            continue
        for (pi, pc, pf), (ci, cc, cf) in zip(py_entries, cpp_entries):
            checked += 1
            if pi != ci or pc != cc:
                failures.append(f"[fontinfo] {rel} 顺序/组件不一致 py=({pi},{pc}) cpp=({ci},{cc})")
                break
            same, mojibake = fonts_equal(pf, cf)
            if mojibake:
                mojibake_count += 1
            if not same:
                failures.append(f"[fontinfo] {rel} node {pi} 字体字段不一致\n"
                                f"  py ={json.dumps(norm_font(pf), ensure_ascii=False)}\n"
                                f"  cpp={json.dumps(norm_font(cf), ensure_ascii=False)}")
                break

    print(f"[fontinfo] 完成 {len(rels)} 个 prefab、{checked} 个文本组件，"
          f"其中 {mojibake_count} 个属参考实现代码页乱码、累计失败 {len(failures)}")
    if failures:
        print(f"\n===== fontinfo 对拍失败 {len(failures)} 项 =====")
        for line in failures[:15]:
            print(line)
        return 1
    print("\n[OK] 字体信息对拍一致")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())