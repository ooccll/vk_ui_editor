"""rich_runs_parity.py — C++ runs 子命令 vs Python slice_exporter 富文本 runs 对拍。

两部分：
  1. 语料用例：从 prefab 的 cc.RichText 组件取 raw 文本，按
     `_collect_rich_text_info` 的方式构造 base_style（font/size/color + 四个布尔），
     调用 Python `slice_exporter._parse_rich_text_runs` 与 C++ `runs` 比较。
  2. 合成用例：覆盖 color/size/b/i/u/s/font/br、闭合与嵌套、单值属性、实体（数字+命名），
     用于暴露解析器本身的偏差。

用法：
  python tests/rich_runs_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--limit 300] [--index ...]
"""
from __future__ import annotations

import argparse
import html
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))

SYNTHETIC = [
    "纯文本",
    "<color=#FF0000>红</color>",
    "<color=#F00>三位色</color>",
    '<color="#00FF0080">八位带透明</color>',
    "<color value='#123456'>属性形式</color>",
    "<size=30>大</size>普通",
    "<size value='18'>属性尺寸</size>",
    "<b>粗</b><i>斜</i><u>下划线</u><s>删除线</s>",
    "<font face='宋体'>字体族</font>",
    "<font face='宋体' color='#00FF00' size=20>复合</font>",
    "第一行<br/>第二行<br>第三行",
    "<color=#FF0000><size=40><b>嵌套</b>中</size>外</color>",
    "<color=#FF0000>未闭合",
    "</color>多余闭合",
    "<unknown>未知标签</unknown>",
    "实体 &amp; &lt; &gt; &quot; &#65; &#x42; &nbsp;",
    "未知实体 &foo; 保留",
    "<br>",
    "",
    "<color=>空值</color>",
    "<size=abc>非法尺寸</size>",
    "混合 <color=#ABCDEF>色</color> 与 <b>粗</b> 及 <br/> 换行",
]


def build_style(se, comp_data, node_color):
    color = node_color
    return {
        "font": se._collect_font_info(comp_data),
        "size": float(se._first_non_none(comp_data, "_fontSize", "_N$fontSize", default=24) or 24),
        "color": se._rgba_to_color_object(color[0], color[1], color[2], color[3]),
        "fauxBold": False,
        "fauxItalic": False,
        "underline": False,
        "strikeThru": False,
    }


def entity_gap(entity_name: str) -> bool:
    """该命名实体 Python 能解出、而 C++ 未覆盖 → 真实缺口（否则两边都原样保留）。"""
    probe = f"&{entity_name};"
    return html.unescape(probe) != probe


def run_cpp(exe, cases, tmpdir):
    in_path = os.path.join(tmpdir, "cases.json")
    with open(in_path, "w", encoding="utf-8") as f:
        json.dump(cases, f, ensure_ascii=False)
    proc = subprocess.run([exe, "runs", "--input", in_path], capture_output=True, text=True,
                          encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        raise RuntimeError(f"C++ runs rc={proc.returncode}: {proc.stderr.strip()}")
    return json.loads(proc.stdout)["results"]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=300)
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    prefab_root = os.path.abspath(args.prefab_root)
    py_tool = os.path.abspath(args.py_tool)
    sys.path.insert(0, py_tool)
    import slice_exporter as se  # type: ignore
    from prefab_parser import parse_prefab  # type: ignore

    failures = []
    tmpdir = tempfile.mkdtemp(prefix="richruns_")

    # ---- 1) 合成用例（共用一套固定 style）----
    style = {
        "font": {"requested": "SystemFont", "postScriptName": "", "displayName": "SystemFont",
                 "family": "SystemFont", "style": "", "englishName": "SystemFont",
                 "localizedName": "SystemFont", "englishNameCandidate": "SystemFont",
                 "localizedNameCandidate": "SystemFont", "fontPath": "", "isSystemFont": True},
        "size": 24.0,
        "color": {"model": "RGBA", "red": 255, "green": 255, "blue": 255, "alpha": 255,
                  "hex": "#FFFFFFFF"},
        "fauxBold": False, "fauxItalic": False, "underline": False, "strikeThru": False,
    }
    synth_cases = [{"raw": raw, "style": style} for raw in SYNTHETIC]
    cpp_results = run_cpp(exe, synth_cases, tmpdir)
    for raw, res in zip(SYNTHETIC, cpp_results):
        py = se._parse_rich_text_runs(raw, style)
        if py != res["runs"]:
            failures.append(f"[synth] {raw!r}\n  py ={json.dumps(py, ensure_ascii=False)[:400]}"
                            f"\n  cpp={json.dumps(res['runs'], ensure_ascii=False)[:400]}")
        if any(entity_gap(n) for n in (res.get("unknownEntities") or [])):
            failures.append(f"[synth] {raw!r} C++ 未覆盖但 Python 能解出的实体 "
                            f"{[n for n in res['unknownEntities'] if entity_gap(n)]}")
    print(f"[synth] 完成 {len(SYNTHETIC)} 个用例，累计失败 {len(failures)}")

    # ---- 2) 语料用例 ----
    with open(args.index or os.path.join(py_tool, "prefab_search_index.json"), "r",
              encoding="utf-8") as f:
        index = json.load(f)
    rels = [it["rel_path"] for it in index.get("items", [])
            if (it.get("component_counts") or {}).get("cc.RichText")]
    rels.sort()
    cases = []
    py_runs = []
    for rel in rels:
        if len(cases) >= args.limit:
            break
        p = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(p):
            continue
        try:
            root = parse_prefab(p)
        except Exception:  # noqa: BLE001
            continue
        stack = [root]
        while stack and len(cases) < args.limit:
            node = stack.pop()
            stack.extend(reversed(node.children))
            comp = node.get_component("cc.RichText")
            if not comp:
                continue
            raw = str(se._first_non_none(comp.data, "_N$string", "_string", default="") or "")
            st = build_style(se, comp.data, node.color)
            cases.append({"raw": raw, "style": st})
            py_runs.append(se._parse_rich_text_runs(raw, st))

    cpp_results = run_cpp(exe, cases, tmpdir)
    corpus_bad = 0
    for (c, py, res) in zip(cases, py_runs, cpp_results):
        if py != res["runs"]:
            corpus_bad += 1
            if corpus_bad <= 5:
                failures.append(f"[corpus] {c['raw']!r}\n"
                                f"  py ={json.dumps(py, ensure_ascii=False)[:400]}\n"
                                f"  cpp={json.dumps(res['runs'], ensure_ascii=False)[:400]}")
        if any(entity_gap(n) for n in (res.get("unknownEntities") or [])):
            failures.append(f"[corpus] {c['raw']!r} 未覆盖但 Python 能解出的实体 "
                            f"{[n for n in res['unknownEntities'] if entity_gap(n)]}")
    print(f"[corpus] 完成 {len(cases)} 个 RichText 用例（{corpus_bad} 不一致），累计失败 {len(failures)}")

    if failures:
        print(f"\n===== runs 对拍失败 {len(failures)} 项 =====")
        for line in failures[:30]:
            print(line)
        return 1
    print("\n[OK] 富文本 runs 对拍一致（合成 + 语料）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())