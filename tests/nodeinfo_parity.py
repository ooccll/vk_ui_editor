"""nodeinfo_parity.py — manifest 文本/精灵字段 Python↔C++ 对拍（slice_exporter 片段）。

Python 侧调用 `slice_exporter._collect_node_info`（完整函数，会顺带导出精灵 PNG，写到临时
目录），只取每个节点的 `text`（label/richtext，含 outline/shadow）、`sprite`、`tint`
子树与 C++ `manifest` 比较（导出相关字段不在比较范围内）。

字体名的代码页差异沿用 fontinfo_parity 的口径：localizedName/displayName/family/
localizedNameCandidate 允许「乱码等价」并显式计数；其余字段严格要求相等。

用法：
  python tests/nodeinfo_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--limit 10] [--index ...]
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

CODEPAGE_SENSITIVE = ("localizedName", "displayName", "family", "localizedNameCandidate")
PATH_KEYS = ("atlasPath", "texturePath")


def mojibake_variants(value):
    out = set()
    for enc in ("gbk", "gb18030"):
        try:
            out.add(value.encode(enc, errors="ignore").decode("utf-8", errors="ignore"))
        except Exception:  # noqa: BLE001
            pass
    return {v for v in out if v and v != value}


def norm_font(font):
    out = dict(font)
    path = out.get("fontPath") or ""
    out["fontPath"] = os.path.normcase(os.path.normpath(path)) if path else ""
    return out


def fonts_equal(py_font, cpp_font):
    py_font = norm_font(py_font)
    cpp_font = norm_font(cpp_font)
    if py_font == cpp_font:
        return True, False
    mojibake = False
    for key in py_font:
        pv, cv = py_font.get(key), cpp_font.get(key)
        if pv == cv:
            continue
        if key in CODEPAGE_SENSITIVE and pv in mojibake_variants(str(cv)):
            mojibake = True
            continue
        return False, False
    return True, mojibake


def norm_path(value):
    return os.path.normcase(os.path.normpath(value)) if isinstance(value, str) and value else value


def view(entry):
    """只取本片段负责的字段（text/sprite/tint），递归子节点。"""
    return {
        "text": entry.get("text"),
        "sprite": entry.get("sprite"),
        "tint": entry.get("tint"),
        "_children": [view(c) for c in (entry.get("children") or [])],
    }


class Checker:
    def __init__(self):
        self.failures = []
        self.mojibake = 0

    def diff(self, a, b, path="root"):
        """返回首个差异字符串；无差异返回 None。a=Python, b=C++。"""
        if isinstance(a, dict) and isinstance(b, dict):
            for k in sorted(set(a) | set(b)):
                if k not in a:
                    return f"{path}.{k}: 仅 cpp ={b[k]!r}"
                if k not in b:
                    return f"{path}.{k}: 仅 py ={a[k]!r}"
                if k == "font":
                    same, mojibake = fonts_equal(a[k], b[k])
                    if mojibake:
                        self.mojibake += 1
                    if not same:
                        return f"{path}.font: py={norm_font(a[k])!r} cpp={norm_font(b[k])!r}"
                else:
                    sub = self.diff(a[k], b[k], f"{path}.{k}")
                    if sub:
                        return sub
            return None
        if isinstance(a, list) and isinstance(b, list):
            if len(a) != len(b):
                return f"{path}: 长度 py={len(a)} cpp={len(b)}"
            for i, (x, y) in enumerate(zip(a, b)):
                sub = self.diff(x, y, f"{path}[{i}]")
                if sub:
                    return sub
            return None
        if a == b:
            return None
        leaf = path.rsplit(".", 1)[-1].split("[", 1)[0]
        if leaf in PATH_KEYS and norm_path(a) == norm_path(b):
            return None
        if leaf in CODEPAGE_SENSITIVE and isinstance(b, str) and a in mojibake_variants(b):
            self.mojibake += 1
            return None
        return f"{path}: py={a!r} cpp={b!r}"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=10)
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
    checker = Checker()
    checked_nodes = 0
    texts = 0
    sprites = 0
    tmpdir = tempfile.mkdtemp(prefix="nodepar_")
    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        try:
            with io.StringIO() as buf, contextlib.redirect_stdout(buf):
                paths = core.detect_paths(abs_path)
                uuid_index.build_index(paths["project_root"], paths["atlas_root"], "")
                root = parse_prefab(abs_path)
                core.prepare_prefab_layout(root, 1600, 900, log=quiet_log)
                state = se.ExportState(
                    output_dir=tmpdir, canvas_w=1600, canvas_h=900,
                    sprite_resolver=core._build_sprite_resolver(False))
                py_entry = se._collect_node_info(root, [0], 0, state, 255.0, True, quiet_log)
        except Exception as exc:  # noqa: BLE001
            failures.append(f"[nodeinfo] {rel} Python 异常: {exc}")
            continue

        proc = subprocess.run([exe, "manifest", abs_path], capture_output=True, text=True,
                              encoding="utf-8", errors="replace")
        if proc.returncode != 0:
            failures.append(f"[nodeinfo] {rel} C++ rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp_entry = json.loads(proc.stdout)["layers"][0]

        py_view, cpp_view = view(py_entry), view(cpp_entry)

        def count(v):
            nonlocal texts, sprites, checked_nodes
            checked_nodes += 1
            if v.get("text"):
                texts += 1
            if v.get("sprite"):
                sprites += 1
            for c in v["_children"]:
                count(c)

        count(py_view)
        sub = checker.diff(py_view, cpp_view)
        if sub:
            failures.append(f"[nodeinfo] {rel} 文本/精灵字段不一致\n  首个差异: {sub}")

    print(f"[nodeinfo] 完成 {len(rels)} 个 prefab、{checked_nodes} 个节点"
          f"（text {texts}、sprite {sprites}），其中 {checker.mojibake} 个属参考实现代码页乱码、"
          f"累计失败 {len(failures)}")
    if failures:
        print(f"\n===== nodeinfo 对拍失败 {len(failures)} 项 =====")
        for line in failures[:15]:
            print(line)
        return 1
    print("\n[OK] 文本/精灵字段对拍一致")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())