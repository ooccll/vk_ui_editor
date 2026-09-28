"""slice_export_parity.py — 切片导出 Python↔C++ 对拍（阶段 2，slice_exporter）。

对每个 prefab：
  * Python 侧跑 `slice_exporter.export_prefab_slices(prefab, outA, 1600, 900)`（Pillow 路径）；
  * C++ 侧跑 `export <prefab> --out-dir outB --text-backend freetype --sprite-sampler pillow`。
比较：
  1) manifest.json：忽略 exportedAt 与 exports.folderName（目录名不同），其余逐字段；
  2) warnings.json：忽略 generatedAt；
  3) 被引用的精灵 PNG / 九宫格 PNG：逐像素（RGBA）与尺寸严格相等；
  4) 合成图 _full_composite.png：报告像素残差（渲染器口径的既有残差，见 README 的 PNG 二期），
     仅要求尺寸一致。精灵/九宫格 PNG 属于纯图集裁切，要求严格相等。

用法：
  python tests/slice_export_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--limit 6] [--only rel.prefab]...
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

os.environ.setdefault("PREFAB_PREVIEW_DISABLE_SKIA", "1")

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))


def norm_path(value):
    return os.path.normcase(os.path.normpath(value)) if isinstance(value, str) and value else value


CODEPAGE_SENSITIVE = ("localizedName", "displayName", "family", "localizedNameCandidate")
PATH_KEYS = ("atlasPath", "texturePath", "fontPath", "path")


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


class Diff:
    def __init__(self):
        self.mojibake = 0

    def first(self, a, b, path="root"):
        """返回首个差异字符串；无差异返回 None（字体名允许乱码等价并计数）。"""
        if isinstance(a, dict) and isinstance(b, dict):
            for k in sorted(set(a) | set(b)):
                if k not in a:
                    return f"{path}.{k}: 仅 cpp ={b[k]!r}"
                if k not in b:
                    return f"{path}.{k}: 仅 py ={a[k]!r}"
                if k == "font" and isinstance(a[k], dict) and isinstance(b[k], dict):
                    same, mojibake = fonts_equal(a[k], b[k])
                    if mojibake:
                        self.mojibake += 1
                    if not same:
                        return (f"{path}.font: py={norm_font(a[k])!r} cpp={norm_font(b[k])!r}")
                else:
                    sub = self.first(a[k], b[k], f"{path}.{k}")
                    if sub:
                        return sub
            return None
        if isinstance(a, list) and isinstance(b, list):
            if len(a) != len(b):
                return f"{path}: 长度 py={len(a)} cpp={len(b)}"
            for i, (x, y) in enumerate(zip(a, b)):
                sub = self.first(x, y, f"{path}[{i}]")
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


def read_rgba(path):
    from PIL import Image  # type: ignore
    with Image.open(path) as im:
        im = im.convert("RGBA")
        return im.size, im.tobytes()


def norm_manifest(doc):
    doc = json.loads(json.dumps(doc))
    doc.pop("exportedAt", None)
    exports = doc.get("exports") or {}
    exports.pop("folderName", None)
    document = doc.get("document") or {}
    if document.get("path"):
        document["path"] = norm_path(document["path"])
    return doc


def norm_warnings(doc):
    doc = json.loads(json.dumps(doc))
    doc.pop("generatedAt", None)
    return doc


def norm_null_reasons(layers):
    """把 exportSkippedReason 的 C++ 专属原因文本归一（仅 'sprite-save-failed: ...' 前缀）。"""
    for layer in layers or []:
        r = layer.get("exportSkippedReason")
        if isinstance(r, str) and r.startswith("sprite-save-failed"):
            layer["exportSkippedReason"] = "sprite-save-failed"
        norm_null_reasons(layer.get("children") or [])


def referenced_pngs(layers, result):
    for layer in layers or []:
        f = layer.get("exportFile")
        if f:
            result.add(f)
        s9 = layer.get("slice9") or {}
        for key in ("renderedFile", "sourceFile"):
            if s9.get(key):
                result.add(s9[key])
        for piece in s9.get("pieces") or []:
            if (piece or {}).get("file"):
                result.add(piece["file"])
        referenced_pngs(layer.get("children") or [], result)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=6)
    ap.add_argument("--only", nargs="*", default=None)
    np = ap.add_argument("--no-sprites", action="store_true")
    nt = ap.add_argument("--no-text", action="store_true")
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    prefab_root = os.path.abspath(args.prefab_root)
    py_tool = os.path.abspath(args.py_tool)
    sys.path.insert(0, py_tool)
    import core  # type: ignore
    import slice_exporter as se  # type: ignore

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
    checked_files = 0
    composite_rows = []
    diffcheck = Diff()
    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        out_a = tempfile.mkdtemp(prefix="slice_py_")
        out_b = tempfile.mkdtemp(prefix="slice_cpp_")
        with contextlib.redirect_stdout(io.StringIO()):
            py_res = se.export_prefab_slices(abs_path, out_a, 1600, 900,
                                             no_sprites=args.no_sprites,
                                             show_wireframe=False, show_names=False,
                                             show_text=not args.no_text)
        if not py_res.get("ok"):
            failures.append(f"[export] {rel} Python 导出失败: {py_res.get('error')}")
            continue

        cmd = [exe, "export", abs_path, "--out-dir", out_b,
               "--text-backend", "freetype", "--sprite-sampler", "pillow"]
        if args.no_sprites:
            cmd.append("--no-sprites")
        if args.no_text:
            cmd.append("--no-text")
        proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
        if proc.returncode != 0:
            failures.append(f"[export] {rel} C++ rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp_res = json.loads(proc.stdout)
        if not cpp_res.get("ok"):
            failures.append(f"[export] {rel} C++ 导出失败: {cpp_res.get('error')}")
            continue

        if (py_res.get("unique_files"), py_res.get("duplicate_files")) != \
           (cpp_res.get("unique_files"), cpp_res.get("duplicate_files")):
            failures.append(f"[export] {rel} 计数不一致 py=({py_res.get('unique_files')},"
                            f"{py_res.get('duplicate_files')}) cpp=({cpp_res.get('unique_files')},"
                            f"{cpp_res.get('duplicate_files')})")

        py_manifest = norm_manifest(json.load(open(os.path.join(out_a, "manifest.json"),
                                                   encoding="utf-8")))
        cpp_manifest = norm_manifest(json.load(open(os.path.join(out_b, "manifest.json"),
                                                    encoding="utf-8")))
        norm_null_reasons(py_manifest.get("layers"))
        norm_null_reasons(cpp_manifest.get("layers"))
        diff = diffcheck.first(py_manifest, cpp_manifest)
        if diff:
            failures.append(f"[export] {rel} manifest 不一致\n  首个差异: {diff}")
            continue

        py_warn = norm_warnings(json.load(open(os.path.join(out_a, "warnings.json"), encoding="utf-8")))
        cpp_warn = norm_warnings(json.load(open(os.path.join(out_b, "warnings.json"), encoding="utf-8")))
        if py_warn != cpp_warn:
            failures.append(f"[export] {rel} warnings 不一致\n  py={py_warn.get('warnings')}\n"
                            f"  cpp={cpp_warn.get('warnings')}")

        refs = set()
        referenced_pngs(py_manifest.get("layers"), refs)
        refs.add("_full_composite.png")
        for relf in sorted(refs):
            pa = os.path.join(out_a, relf.replace("/", os.sep))
            pb = os.path.join(out_b, relf.replace("/", os.sep))
            if not os.path.isfile(pa) or not os.path.isfile(pb):
                failures.append(f"[export] {rel} 文件缺失 {relf} py={os.path.isfile(pa)} cpp={os.path.isfile(pb)}")
                continue
            size_a, rgba_a = read_rgba(pa)
            size_b, rgba_b = read_rgba(pb)
            if relf == "_full_composite.png":
                composite_rows.append(composite_metric(rel, rgba_a, rgba_b, size_a, size_b))
                if size_a != size_b:
                    failures.append(f"[export] {rel} 合成图尺寸不一致 py={size_a} cpp={size_b}")
                continue
            checked_files += 1
            if size_a != size_b:
                failures.append(f"[export] {rel} {relf} 尺寸不一致 py={size_a} cpp={size_b}")
            elif rgba_a != rgba_b:
                failures.append(f"[export] {rel} {relf} 像素不一致")

    for row in composite_rows:
        print(f"  合成图残差 {row['rel']}: diff_px={row['diff_px']}/{row['pixels']} "
              f"mae={row['mae']:.4f} max={row['max']}")
    print(f"[export] 完成 {len(rels)} 个 prefab、精灵/九宫格 PNG 逐像素校验 {checked_files} 个，"
          f"其中 {diffcheck.mojibake} 处字体名属参考实现代码页乱码、累计失败 {len(failures)}")
    if failures:
        print(f"\n===== 切片导出对拍失败 {len(failures)} 项 =====")
        for line in failures[:15]:
            print(line)
        return 1
    print("\n[OK] 切片导出对拍一致（合成图残差见上，属渲染器口径既有残差）")
    return 0


def composite_metric(rel, a, b, size_a, size_b):
    if size_a != size_b or len(a) != len(b):
        return {"rel": rel, "pixels": 0, "diff_px": -1, "mae": 0.0, "max": -1}
    diff_px = 0
    total = 0
    maxd = 0
    for i in range(0, len(a), 4):
        d = max(abs(a[i] - b[i]), abs(a[i + 1] - b[i + 1]), abs(a[i + 2] - b[i + 2]),
                abs(a[i + 3] - b[i + 3]))
        if d:
            diff_px += 1
        total += d
        if d > maxd:
            maxd = d
    return {"rel": rel, "pixels": len(a) // 4, "diff_px": diff_px,
            "mae": total / max(1, len(a) // 4), "max": maxd}


if __name__ == "__main__":
    raise SystemExit(main())