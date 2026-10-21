"""Verify completion gates and actual Layout results through production GUI tools."""
import argparse
import json
import os
from pathlib import Path

import gui_ai_panel as ai
import gui_workspace_tabs as tabs

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_verification"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")
    tabs.OUT = OUT

    def run(name, actions, layout=False):
        ai.reset_files()
        original = json.loads(ai.WORKING.read_text(encoding="utf-8"))
        if layout:
            original[2]["_N$overflow"] = 1
            original[1]["_components"].append({"__id__": len(original)})
            original.append({"__type__": "cc.Layout", "node": {"__id__": 1}, "_enabled": True,
                             "_N$layoutType": 1, "_resize": 0, "_N$spacingX": 8})
            ai.WORKING.write_text(json.dumps(original, ensure_ascii=False), encoding="utf-8")
        report = tabs.run(args.exe, name, actions, frames=58, reset=False,
                          root=ai.PREFABS, source=ai.WORKING)
        assert json.loads(ai.WORKING.read_text(encoding="utf-8")) == original
        return report, ai.responses(report)

    call, action, edit = ai.call, ai.action, ai.edit
    report, results = run("text_requires_latest_properties_and_image", [action(3, "ai-test-begin"),
        call(5, "capture_screenshot"), edit(8, "VERIFIED"), call(10, "finish_editing"),
        call(12, "get_properties", object={"id": 2}), call(14, "finish_editing"),
        call(17, "capture_screenshot"), call(20, "finish_editing")])
    assert results[2]["error"]["code"] == results[4]["error"]["code"] == "verification_required"
    ai.success(results[-1])
    assert report["ai"]["editingFinished"]
    assert results[5]["data"]["evidence"]["renderedRevision"] == results[1]["revision"]
    assert not results[5]["verification"]["required"]

    report, results = run("position_requires_target_geometry", [action(3, "ai-test-begin"),
        edit(6, 36, node=8, path="/@position/x"), call(9, "get_properties", object={"id": 8}),
        call(12, "inspect_node_visual", object={"id": 16}, includeImage=False), call(15, "finish_editing"),
        call(18, "inspect_node_visual", object={"id": 8}, includeImage=False), call(22, "finish_editing")])
    assert results[3]["error"]["code"] == "verification_required"
    ai.success(results[-1])
    assert results[4]["data"]["node"]["position"]["x"] == 36

    report, results = run("layout_source_and_spacing_verification", [action(3, "ai-test-begin"),
        call(5, "get_properties", object={"id": 13}),
        call(7, "inspect_node_visual", object={"id": 8}, includeImage=False),
        edit(10, 100, node=6, path="/@position/x"),
        edit(13, 20, node=18, path="/_N$spacingX"), call(16, "finish_editing"),
        call(19, "get_properties", object={"id": 18}),
        call(22, "inspect_node_visual", object={"id": 1}, includeImage=False), call(25, "finish_editing")], layout=True)
    assert not results[0]["positionControl"]["x"]["directEditable"]
    assert results[2]["error"]["code"] == "position_controlled"
    assert results[4]["error"]["code"] == "verification_required"
    ai.success(results[-1])
    geometries = results[6]["data"]["evidence"]["geometry"]
    after = next(item for item in geometries if item["id"] == 8)["position"]["x"]
    assert after != results[1]["data"]["node"]["position"]["x"]
    assert report["document"][6]["_trs"] == ai.fixture()[6]["_trs"]

    wrapper_ops = [
        {"op": "create_node", "parent": {"id": 1}, "alias": "wrap", "name": "WidgetLayoutItem"},
        {"op": "set_property", "object": {"alias": "wrap"}, "path": "/_contentSize", "value": next(g["size"] for g in geometries if g["id"] == 6)},
        {"op": "move_node", "node": {"alias": "wrap"}, "target": {"id": 6}, "placement": "before"},
        {"op": "move_node", "node": {"id": 6}, "target": {"alias": "wrap"}, "placement": "child"},
        {"op": "set_property", "object": {"id": 6}, "path": "/@position/x", "value": 0}]
    report, results = run("wrapper_offset_survives_layout_without_moving_siblings", [action(3, "ai-test-begin"),
        call(5, "inspect_node_visual", object={"id": 8}, includeImage=False),
        call(8, "apply_operations", operations=wrapper_ops),
        call(12, "inspect_node_visual", object={"id": 8}, includeImage=False),
        edit(16, 12, node=6, path="/@position/x"),
        call(19, "inspect_node_visual", object={"id": 6}, includeImage=False),
        call(22, "inspect_node_visual", object={"id": 8}, includeImage=False),
        action(25, "ai-test-verify"), call(28, "finish_editing")], layout=True)
    assert all(r.get("ok") for r in results), results
    assert results[0]["data"]["node"]["position"] == results[2]["data"]["node"]["position"] == results[5]["data"]["node"]["position"]
    assert results[4]["data"]["node"]["position"]["x"] == 12
    assert report["document"][13]["node"] == {"__id__": 6}

    report, results = run("structure_checks_tree_and_latest_render", [action(3, "ai-test-begin"),
        call(6, "apply_operations", operations=[{"op": "delete_node", "node": {"id": 16}}]),
        call(9, "capture_screenshot"), call(12, "finish_editing"), call(15, "get_tree"), call(18, "finish_editing")])
    assert results[2]["error"]["code"] == "verification_required"
    ai.success(results[-1])
    assert all(node["id"] != 16 for node in results[3]["nodes"])

    for end in ("ai-test-complete", "ai-stop"):
        report, _ = run("unverified_" + end, [action(3, "ai-test-begin"), edit(6, "UNVERIFIED"), action(10, end)])
        assert not report["ai"]["busy"] and report["dirty"] and report["canUndo"]
        messages = [m for history in report["ai"]["histories"].values() for m in history]
        assert any("未完成验收" in m["text"] for m in messages)
    print("All AI verification GUI checks passed.")


if __name__ == "__main__":
    main()
