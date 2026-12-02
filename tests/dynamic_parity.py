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
import tempfile
from pathlib import Path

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


def check_pool_scroll_content(exe):
    def ref(index):
        return {"__id__": index}

    def node(name, children=(), components=(), *, size=(100, 30), anchor=(0.5, 0.5)):
        return {"__type__": "cc.Node", "_name": name, "_active": True,
                "_children": [ref(i) for i in children], "_components": [ref(i) for i in components],
                "_contentSize": {"width": size[0], "height": size[1]},
                "_anchorPoint": {"x": anchor[0], "y": anchor[1]},
                "_trs": {"array": [0, 0, 0, 0, 0, 0, 1, 1, 1, 1]}}

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        prefabs = root / "tools" / "CocosCreator" / "project" / "assets" / "Prefab"
        prefabs.mkdir(parents=True)
        lua = root / "client" / "mui" / "Lua"
        (lua / "Def").mkdir(parents=True)
        (lua / "Tab").mkdir()
        (lua / "Def" / "PREFAB_ID.lua").write_text("WidgetPlayer = 3601\n", encoding="utf-8")
        (lua / "Tab" / "UIPrefabTab.lua").write_text(
            '[3601] = {["szFilePath"]="WidgetPlayer.prefab.ccreator", '
            '["szPrefabName"]="WidgetPlayer"}\n', encoding="utf-8")
        (lua / "Panel.lua").write_text(
            "function Panel:Refresh()\n"
            "    self.pool = PrefabPool.New(PREFAB_ID.WidgetPlayer)\n"
            "    self:AllocateRow(self.pool, self.ScrollBinding)\n"
            "    UIHelper.AddPrefab(PREFAB_ID.WidgetPlayer, self.ScrollBinding)\n"
            "end\n"
            "function Panel:AllocateRow(pool, parent)\n"
            "    pool:Allocate(parent)\n"
            "end\n", encoding="utf-8")

        prefab_root = {"__type__": "cc.Prefab", "data": ref(1)}
        (prefabs / "WidgetPlayer.prefab").write_text(
            json.dumps([prefab_root, node("WidgetPlayer", components=(2,), size=(1600, 102), anchor=(0, 0)),
                        {"__type__": "cc.Widget", "node": ref(1), "_alignFlags": 40}]), encoding="utf-8")
        panel = [prefab_root, node("Panel", (2, 5), (6,), size=(1600, 900)),
                 node("ScrollViewDataList", (3,), (4,), size=(1520, 564), anchor=(0.5, 1)),
                 node("LayoutPlayerDeta", components=(8,), size=(1520, 102), anchor=(0.5, 1)),
                 {"__type__": "cc.ScrollView", "node": ref(2)},
                 node("Sibling"), {"__type__": "cc.LuaBind", "node": ref(1),
                                   "scriptPath": "Lua/Panel.lua", "variables": [ref(7)]},
                 {"__type__": "cc.LuaVariable", "_node": ref(2), "name": "ScrollBinding", "type": 0},
                 {"__type__": "cc.Layout", "node": ref(3), "_N$layoutType": 2, "_resize": 1,
                  "_N$verticalDirection": 1, "_N$spacingY": 4}]
        panel_path = prefabs / "Panel.prefab"
        for refs, expected_host in [({"content": ref(3)}, "LayoutPlayerDeta"),
                                    ({"content": None, "_N$content": ref(3)}, "LayoutPlayerDeta"),
                                    ({"content": ref(5)}, "ScrollViewDataList")]:
            panel[4] = {"__type__": "cc.ScrollView", "node": ref(2), **refs}
            panel_path.write_text(json.dumps(panel), encoding="utf-8")
            output = subprocess.check_output([exe, "dynamic", str(panel_path)], encoding="utf-8")
            result = json.loads(output)
            actual = sorted((item["source"], item["name"], item["parent_var"], item["host_node_name"])
                            for item in result["dynamic_widgets"])
            expected = [("AddPrefab", "WidgetPlayer", "ScrollBinding", "ScrollViewDataList"),
                        ("PrefabPool", "WidgetPlayer", "ScrollBinding", expected_host)]
            if actual != expected:
                raise AssertionError(f"ScrollView {refs}: 预期 {expected}，实际 {actual}。{result.get('error', '')}")
            if expected_host == "LayoutPlayerDeta":
                pool_id = next(item["id"] for item in result["dynamic_widgets"] if item["source"] == "PrefabPool")
                row = next(item for item in result["dynamic_widget_geometry"] if item["id"] == pool_id)
                expected_bounds = {"left": 40, "bottom": 348, "width": 1520, "height": 102}
                actual_bounds = {key: row[key] for key in expected_bounds}
                if actual_bounds != expected_bounds:
                    raise AssertionError(f"玩家行没有贴齐滚动内容顶部: {actual_bounds} != {expected_bounds}")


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
    try:
        check_pool_scroll_content(exe)
    except (AssertionError, subprocess.CalledProcessError) as exc:
        failures.append(f"[dynamic] PrefabPool 宿主: {exc}")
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
