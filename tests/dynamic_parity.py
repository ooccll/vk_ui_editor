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


def check_dynamic_placement(exe):
    def ref(index):
        return {"__id__": index}

    def node(name, children=(), components=(), *, size=(100, 30), anchor=(0.5, 0.5), position=(0, 0)):
        return {"__type__": "cc.Node", "_name": name, "_active": True,
                "_children": [ref(i) for i in children], "_components": [ref(i) for i in components],
                "_contentSize": {"width": size[0], "height": size[1]},
                "_anchorPoint": {"x": anchor[0], "y": anchor[1]},
                "_trs": {"array": [*position, 0, 0, 0, 0, 1, 1, 1, 1]}}

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        prefabs = root / "tools" / "CocosCreator" / "project" / "assets" / "Prefab"
        prefabs.mkdir(parents=True)
        lua = root / "client" / "mui" / "Lua"
        (lua / "Def").mkdir(parents=True)
        (lua / "Tab").mkdir()
        widget_ids = {"WidgetPlayer": 3601, "WidgetCenter": 3602, "WidgetOffset": 3603}
        (lua / "Def" / "PREFAB_ID.lua").write_text(
            "".join(f"{name} = {widget_id}\n" for name, widget_id in widget_ids.items()), encoding="utf-8")
        (lua / "Tab" / "UIPrefabTab.lua").write_text("".join(
            f'[{widget_id}] = {{["szFilePath"]="{name}.prefab.ccreator", ["szPrefabName"]="{name}"}}\n'
            for name, widget_id in widget_ids.items()), encoding="utf-8")
        (lua / "Panel.lua").write_text(
            "function Panel:AllocateRow(pool, parent)\n"
            "    pool:Allocate(parent)\n"
            "end\n"
            "function Panel:Refresh()\n"
            "    self.pool = PrefabPool.New(PREFAB_ID.WidgetPlayer)\n"
            "    self:AllocateRow(self.pool, self.ScrollBinding)\n"
            "    UIHelper.AddPrefab(PREFAB_ID.WidgetPlayer, self.ScrollBinding)\n"
            "    local rowId = PREFAB_ID.WidgetPlayer\n"
            "    UIHelper.AddPrefab(rowId, self.ScrollBinding)\n"
            "    UIHelper.AddPrefab(PREFAB_ID.WidgetCenter, self.OrdinaryBinding)\n"
            "    UIHelper.AddPrefab(PREFAB_ID.WidgetOffset, self.OrdinaryBinding)\n"
            "    UIHelper.AddPrefab(PREFAB_ID.WidgetCenter, self.HorizontalBinding)\n"
            "    UIHelper.AddPrefab(PREFAB_ID.WidgetCenter, self.HorizontalBinding)\n"
            "end\n", encoding="utf-8")

        prefab_root = {"__type__": "cc.Prefab", "data": ref(1)}
        horizontal_widget = {"__type__": "cc.Widget", "node": ref(1), "_alignFlags": 40}
        (prefabs / "WidgetPlayer.prefab").write_text(
            json.dumps([prefab_root, node("WidgetPlayer", components=(2,), size=(1600, 102), anchor=(0, 0)),
                        horizontal_widget]), encoding="utf-8")
        (prefabs / "WidgetCenter.prefab").write_text(
            json.dumps([prefab_root, node("WidgetCenter")]), encoding="utf-8")
        (prefabs / "WidgetOffset.prefab").write_text(
            json.dumps([prefab_root, node("WidgetOffset", components=(2,), position=(0, 40)), horizontal_widget]),
            encoding="utf-8")
        panel = [prefab_root, node("Panel", (2, 5, 11), (6,), size=(1600, 900)),
                 node("ScrollViewDataList", (3,), (4,), size=(1560, 564), anchor=(0.5, 1)),
                 node("LayoutPlayerDeta", components=(8,), size=(1520, 102), anchor=(0.5, 1)),
                 {"__type__": "cc.ScrollView", "node": ref(2)},
                 node("OrdinaryHost", size=(300, 200)), {"__type__": "cc.LuaBind", "node": ref(1),
                                                       "scriptPath": "Lua/Panel.lua", "variables": [ref(7), ref(9), ref(13)]},
                 {"__type__": "cc.LuaVariable", "_node": ref(2), "name": "ScrollBinding", "type": 0},
                 {"__type__": "cc.Layout", "node": ref(3), "_N$layoutType": 2, "_resize": 1,
                  "_N$verticalDirection": 1, "_N$paddingTop": 12, "_N$spacingY": 4},
                 {"__type__": "cc.LuaVariable", "_node": ref(5), "name": "OrdinaryBinding", "type": 0},
                 node("StaticRow", size=(100, 20)),
                 node("HorizontalHost", components=(12,), size=(300, 120), position=(350, 0)),
                 {"__type__": "cc.Layout", "node": ref(11), "_N$layoutType": 1,
                  "_N$paddingLeft": 10, "_N$spacingX": 5},
                 {"__type__": "cc.LuaVariable", "_node": ref(11), "name": "HorizontalBinding", "type": 0}]
        panel_path = prefabs / "Panel.prefab"
        cases = [({"content": ref(3)}, "LayoutPlayerDeta", False, True),
                 ({"content": None, "_N$content": ref(3)}, "LayoutPlayerDeta", True, True),
                 ({"content": ref(3)}, "LayoutPlayerDeta", False, False),
                 ({"content": ref(5)}, "ScrollViewDataList", False, True)]
        for refs, expected_host, has_static_row, top_down in cases:
            panel[4] = {"__type__": "cc.ScrollView", "node": ref(2), **refs}
            panel[3] = node("LayoutPlayerDeta", children=(10,) if has_static_row else (), components=(8,),
                            size=(1520, 102), anchor=(0.5, 1 if top_down else 0.5),
                            position=(0, 0 if top_down else -51))
            panel[8]["_N$verticalDirection"] = int(top_down)
            panel[8]["_N$paddingBottom"] = 0 if top_down else 16
            panel_path.write_text(json.dumps(panel), encoding="utf-8")
            output = subprocess.check_output([exe, "dynamic", str(panel_path)], encoding="utf-8")
            result = json.loads(output)
            actual = sorted((item["source"], item["name"], item["parent_var"], item["host_node_name"])
                            for item in result["dynamic_widgets"])
            expected = [("AddPrefab", "WidgetCenter", "HorizontalBinding", "HorizontalHost"),
                        ("AddPrefab", "WidgetCenter", "HorizontalBinding", "HorizontalHost"),
                        ("AddPrefab", "WidgetCenter", "OrdinaryBinding", "OrdinaryHost"),
                        ("AddPrefab", "WidgetOffset", "OrdinaryBinding", "OrdinaryHost"),
                        ("AddPrefab", "WidgetPlayer", "ScrollBinding", expected_host),
                        ("AddPrefabVar", "WidgetPlayer", "ScrollBinding", expected_host),
                        ("PrefabPool", "WidgetPlayer", "ScrollBinding", expected_host)]
            if actual != expected:
                raise AssertionError(f"ScrollView {refs}: 预期 {expected}，实际 {actual}。{result.get('error', '')}")

            geometry_by_id = {item["id"]: item for item in result["dynamic_widget_geometry"]}
            if set(geometry_by_id) != {item["id"] for item in result["dynamic_widgets"]}:
                raise AssertionError("动态控件记录和可见矩形不一致")
            expected_bounds = {("AddPrefab", "WidgetCenter"): (750, 435, 100, 30),
                               ("AddPrefab", "WidgetOffset"): (650, 435, 300, 30)}
            if expected_host == "LayoutPlayerDeta":
                first_bottom = 312 if has_static_row else 336  # 静态行高 20，追加动态行前再留 4 像素间距。
                for index, source in enumerate(("PrefabPool", "AddPrefab", "AddPrefabVar")):
                    bottom = first_bottom - index * 106 if top_down else 124 + index * 106
                    expected_bounds[(source, "WidgetPlayer")] = (40, bottom, 1520, 102)
            horizontal_bounds = []
            for item in result["dynamic_widgets"]:
                widget = (item["source"], item["name"])
                geometry = geometry_by_id[item["id"]]
                bounds = tuple(geometry[key] for key in ("left", "bottom", "width", "height"))
                if item["parent_var"] == "HorizontalBinding":
                    horizontal_bounds.append(bounds)
                elif widget in expected_bounds and bounds != expected_bounds[widget]:
                    raise AssertionError(f"{widget} 位置: 预期 {expected_bounds[widget]}，实际 {bounds}")
            if horizontal_bounds != [(1010, 435, 100, 30), (1115, 435, 100, 30)]:
                raise AssertionError(f"横向动态控件未按内边距和间距排列: {horizontal_bounds}")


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
        check_dynamic_placement(exe)
    except (AssertionError, subprocess.CalledProcessError) as exc:
        failures.append(f"[dynamic] 动态控件位置: {exc}")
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
