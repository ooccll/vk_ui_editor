"""Production node.query on unsaved documents, lazy facts and verification evidence."""
import argparse
import json
import os
from pathlib import Path
import subprocess

from gui_ai_commands import action, command, tool, values
from gui_ai_measurement import fixture as geometry_fixture
from gui_inspector_edit import label, ref

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_node_query"
PROJECT = OUT / "project"
PREFABS = PROJECT / "assets/Prefab"
SOURCE = PREFABS / "Query.prefab"
OTHER = PREFABS / "Other.prefab"
IMAGE = PROJECT / "reference.png"


def query(frame, parameters=None, **kwargs):
    return command(frame, "node.query", parameters or {}, omitExpectedRevision=True, **kwargs)


def cond(field, value, op="exact", **kwargs):
    return dict(field=field, op=op, value=value, **kwargs)


def selected(node_id, **kwargs):
    return dict(select={"all": [cond("id", node_id)]}, **kwargs)


def edit(frame, node_id, path, value):
    return command(frame, "property.apply", {"operations": [
        dict(op="set_property", object={"id": node_id}, path=path, value=value)]})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    PREFABS.mkdir(parents=True, exist_ok=True)
    from PIL import Image
    Image.new("RGBA", (20, 16), (50, 180, 210, 255)).save(IMAGE)
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")

    def fixture():
        data = geometry_fixture()
        data[2]["_components"] = [ref(10), ref(11)]
        data.extend([label(2, "领取奖励"), label(2, "领取更多"),
                     {"__type__": "Project.Custom", "node": ref(3), "value": 17,
                      "asset": {"__uuid__": "missing-query-resource"}}])
        data[3]["_components"] = [ref(12)]
        return data

    def run(name, actions, dirty=False, data=None, prefix=True):
        SOURCE.write_text(json.dumps(fixture() if data is None else data, ensure_ascii=False), encoding="utf-8")
        other = fixture()
        other[3]["_name"] = "另一文档"
        OTHER.write_text(json.dumps(other, ensure_ascii=False), encoding="utf-8")
        original, other_original = SOURCE.read_bytes(), OTHER.read_bytes()
        if prefix:
            actions = [action(3, "hover", target="tab:1"), action(4, "ai-test-begin")] + actions
        script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
        script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
        process = subprocess.run([str(args.exe), "--no-state", "--no-auto-index", "--ui-scale", "1",
            "--prefab-root", str(PREFABS), "--open", str(SOURCE), "--shot", str(OUT / (name + ".png")),
            "--shot-frames", str(max(a["frame"] for a in actions) + 7), "--edit-script", str(script),
            "--edit-report", str(report)], cwd=ROOT, capture_output=True, timeout=90)
        assert process.returncode == 0, (name, process.stdout.decode("utf-8", errors="replace"))
        result = json.loads(report.read_text(encoding="utf-8"))
        assert not [e for e in result["events"] if e["error"]], (name, result["events"])
        assert SOURCE.read_bytes() == original and OTHER.read_bytes() == other_original, name
        assert result["dirty"] == dirty, name
        print("PASS", name, flush=True)
        return result, values(result)

    # Invalidate in the same frame; identity/property queries must not trigger rendering.
    report, rs = run("lazy_projection_and_custom_components", [
        tool(7, "get_capabilities", args={"command": "node.query"}), command(8, "view.get"),
        action(10, "preview-checkpoint", name="before"), action(10, "workspace-load-invalidate"),
        query(10), query(10, dict(select={"all": [cond("componentType", "Project.Custom")]},
            include=["components", "text", "resource"], properties=[dict(component="Project.Custom", keys=["value"])])),
        action(10, "preview-checkpoint", name="after"), command(10, "view.get")])
    assert all(r["ok"] for r in rs), rs
    assert rs[0]["commands"][0]["effect"] == "read"
    assert rs[2]["total"] == 7 and len(rs[2]["nodes"]) == 7, rs[2]
    assert all(not any(g in n for g in ("layout", "properties", "components", "text", "resource")) for n in rs[2]["nodes"])
    assert not rs[2]["evidence"]["geometry"] and "frameSerial" not in rs[2]
    assert rs[3]["nodes"][0]["id"] == 3 and rs[3]["nodes"][0]["properties"][0]["value"] == 17
    resource = rs[3]["nodes"][0]["resource"][0]
    assert resource["propertyPath"] == "/asset" and resource["reason"] == "uuid_unresolved" and not resource["available"]
    assert rs[1]["state"] == rs[4]["state"] and not report["canUndo"]
    checkpoints = [e for e in report["events"] if e["op"] == "preview-checkpoint"]
    assert checkpoints[0]["renderedRevision"] == checkpoints[1]["renderedRevision"]
    assert checkpoints[0]["frameSerial"] == checkpoints[1]["frameSerial"]
    assert checkpoints[0]["synchronousRenders"] == checkpoints[1]["synchronousRenders"]

    _, rs = run("combinations_subtree_and_paging", [
        query(7, dict(select={"all": [cond("componentType", "cc.Label"), cond("text", "领取", "contains")],
                             "any": [cond("name", "A"), cond("name", "no-match")]}, include=["text", "positionControl"],
                      properties=[dict(component="cc.Label", keys=["fontSize", "missing"])])),
        query(9, {"root": {"id": 6}, "limit": 1}), query(11, {"root": {"id": 6}, "offset": 1, "limit": 1}),
        query(13, {"select": {"all": [cond("activeInHierarchy", False)]}}), query(15, {"offset": 999})])
    assert all(r["ok"] for r in rs), rs
    n = rs[0]["nodes"][0]
    assert rs[0]["total"] == 1 and len(n["text"]) == 2 and n["positionControl"]["node"]["id"] == 2
    assert [p["object"]["id"] for p in n["properties"][:2]] == [10, 11]
    assert rs[1]["total"] == 2 and rs[1]["nodes"][0]["id"] == 6 and rs[1]["nextOffset"] == 1
    assert rs[2]["nodes"][0]["id"] == 8 and not rs[2]["hasMore"]
    assert [n["id"] for n in rs[3]["nodes"]] == [4]
    assert not rs[4]["nodes"] and not rs[4]["hasMore"]

    from gui_inspector_edit import node
    data = [{"__type__": "cc.Prefab", "data": ref(1)}, node("Root", children=range(2, 262))]
    data.extend(node("项" + str(i), parent=1) for i in range(2, 262))
    report, _ = run("complete_paging_large_tree", [query(7, {"limit": 200}, allQueryPages=True)], data=data)
    rs = next(e["pages"] for e in report["events"] if e.get("pages"))
    assert all(r["ok"] and r["total"] == 261 and r["responseBytes"] <= 16384 for r in rs), rs
    assert any(r["pageLimitedBy"] == "maxResponseBytes" for r in rs)
    assert [n["id"] for r in rs for n in r["nodes"]] == list(range(1, 262)) and not rs[-1]["hasMore"]

    # Preserve size of labels in this fixture so direct position and Layout checks stay simple.
    data = geometry_fixture()
    data[2]["_components"] = []
    _, rs = run("latest_unsaved_geometry_and_evidence", [
        query(7, selected(3, include=["layout"])), edit(10, 3, "/@position/x", 16),
        query(10, selected(3)), tool(11, "finish_editing", args={}),
        query(13, selected(3, properties=[dict(keys=["opacity"])])), tool(14, "finish_editing", args={}),
        query(16, selected(3, include=["layout"], properties=[dict(keys=["position"])])),
        tool(18, "finish_editing", args={})], dirty=True, data=data)
    assert rs[0]["ok"] and rs[1]["ok"] and rs[2]["ok"]
    assert rs[3]["error"]["code"] == rs[5]["error"]["code"] == "verification_required"
    assert rs[6]["renderedRevision"] == rs[6]["revision"] == rs[1]["revision"]
    assert rs[6]["nodes"][0]["layout"]["position"]["x"] == 16 and rs[7]["ok"], rs
    assert not rs[6]["verification"]["required"]

    data = geometry_fixture()
    data[2]["_components"] = []
    data[1]["_components"] = [ref(10)]
    data.append({"__type__": "cc.Layout", "node": ref(1), "_enabled": True, "_N$layoutType": 1,
                 "_resize": 0, "_N$spacingX": 8})
    targets = dict(select={"any": [cond("id", 2), cond("id", 3)]}, include=["layout", "positionControl"])
    _, rs = run("latest_layout_after_spacing_change", [query(7, targets), edit(10, 10, "/_N$spacingX", 20),
        query(10, targets)], dirty=True, data=data)
    assert all(r["ok"] for r in rs), rs
    for result, gap in ((rs[0], 8), (rs[2], 20)):
        a, b = [n["layout"]["bounds"] for n in result["nodes"]]
        assert abs(b["left"] - a["left"] - a["width"] - gap) < 0.001
        assert not result["nodes"][1]["positionControl"]["x"]["directEditable"]

    data = geometry_fixture()
    from gui_inspector_edit import fixture as inspector_fixture
    widget = inspector_fixture()[3]
    widget.update(node=ref(3), _alignFlags=8, _left=20)
    data.append(widget)
    data[3]["_components"] = [ref(10)]
    _, rs = run("latest_widget_and_effective_filter", [query(7, selected(3, include=["layout"])),
        edit(10, 10, "/_left", 43), query(10, dict(select={"all": [cond("effectiveProperty", -137, key="position.x")]},
            include=["layout", "positionControl"]))], dirty=True, data=data)
    assert all(r["ok"] for r in rs), rs
    assert rs[2]["total"] == 1 and rs[2]["nodes"][0]["id"] == 3
    assert abs(rs[2]["nodes"][0]["layout"]["position"]["x"] - rs[0]["nodes"][0]["layout"]["position"]["x"] - 23) < 0.001

    _, rs = run("property_coverage_and_old_receipt", [
        query(7, selected(3, properties=[dict(keys=["_name"])]), envelope={"requestId": "old"}),
        edit(10, 3, "/_name", "Changed"),
        query(11, selected(3, properties=[dict(keys=["_name"])]), envelope={"requestId": "old"}),
        tool(13, "finish_editing", args={}),
        query(15, selected(3, properties=[dict(keys=["_name"])])), tool(17, "finish_editing", args={})], dirty=True)
    assert rs[2]["replayed"] and rs[3]["error"]["code"] == "verification_required"
    assert rs[4]["nodes"][0]["properties"][0]["value"] == "Changed" and rs[5]["ok"], rs

    _, rs = run("all_changed_properties_must_be_read", [edit(7, 3, "/_name", "Both"), edit(9, 3, "/_opacity", 200),
        query(11, selected(3, include=["layout"], properties=[dict(keys=["_name"])])),
        tool(13, "finish_editing", args={}), query(15, selected(3, properties=[dict(keys=["opacity"])])),
        tool(17, "finish_editing", args={})], dirty=True)
    assert rs[3]["error"]["code"] == "verification_required" and rs[5]["ok"], rs

    # Querying text configuration cannot satisfy the separate image verification requirement.
    _, rs = run("text_query_keeps_image_verification", [edit(7, 10, "/_string", "新文案"),
        query(10, selected(2, include=["layout", "text"], properties=[dict(component="cc.Label", keys=["string"])])),
        tool(12, "finish_editing", args={})], dirty=True)
    assert rs[1]["ok"] and rs[2]["error"]["code"] == "verification_required"
    pending = rs[1]["verification"]["documents"][0]["pending"]
    assert any(n["kind"] == "image" for n in pending) and not any(n["kind"] == "properties" for n in pending)

    _, rs = run("references_and_cache_invalidation", [
        command(7, "reference.create", dict(parent={"id": 1}, path=str(IMAGE))),
        query(9, {"select": {"all": [cond("kind", "referenceImage")]}, "include": ["resource", "layout"],
                  "properties": [dict(keys=["width"])]}),
        command(11, "reference.update", dict(object={"id": -2}, width=60)),
        query(11, {"root": {"id": -2}, "include": ["layout"], "properties": [dict(keys=["width"])]}),
        command(14, "reference.remove", dict(object={"id": -2})), query(16, {"select": {"all": [cond("kind", "referenceImage")]}})])
    assert all(r["ok"] for r in rs), rs
    assert rs[1]["nodes"][0]["properties"][0]["readOnly"] and rs[1]["nodes"][0]["layout"]["contentSize"]["width"] == 20
    assert rs[3]["nodes"][0]["properties"][0]["value"] == rs[3]["nodes"][0]["layout"]["contentSize"]["width"] == 60
    assert rs[1]["revision"] == rs[3]["revision"] and rs[1]["frameSerial"] != rs[3]["frameSerial"] and rs[5]["total"] == 0

    _, rs = run("same_document_reference_view_isolation", [
        command(7, "reference.create", dict(parent={"id": 1}, path=str(IMAGE))),
        action(10, "new-tab", path=str(SOURCE)), action(13, "wait-workspace-ready", tab=2), command(15, "workspace.list"),
        query(17, {"select": {"all": [cond("kind", "referenceImage")]}}, documentTab=1, envelope={"workspaceId": 1}),
        query(19, {"select": {"all": [cond("kind", "referenceImage")]}}, documentTab=2, envelope={"workspaceId": 2})])
    assert all(r["ok"] for r in rs), rs
    assert rs[2]["documentId"] == rs[3]["documentId"] and rs[2]["total"] == 1 and rs[3]["total"] == 0

    _, rs = run("document_and_view_isolation", [
        action(7, "new-tab", path=str(OTHER)), action(10, "wait-workspace-ready", tab=2), command(12, "workspace.list"),
        query(14, selected(3), documentTab=1), query(16, selected(3), documentTab=2),
        query(18, selected(3), documentTab=1, envelope={"workspaceId": 2}),
        query(20, {"root": {"id": 3, "token": 1}})])
    assert rs[1]["nodes"][0]["name"] == "B" and rs[2]["nodes"][0]["name"] == "另一文档"
    assert rs[1]["documentId"] != rs[2]["documentId"]
    assert rs[3]["error"]["code"] == "wrong_document" and rs[4]["error"]["code"] == "stale_object", rs

    _, rs = run("invalid_parameters", [query(7, {"include": ["unknownLayoutGroup"]}),
        query(9, {"select": {"all": [cond("text", "x", "regex")]}}), query(11, {"limit": 201}),
        query(13, {"root": {"id": 10}}), query(15, {"unknown": True})])
    assert [r["error"]["code"] for r in rs] == ["invalid_arguments", "invalid_arguments", "invalid_arguments", "invalid_reference", "invalid_arguments"]
    print("All node.query GUI checks passed.")


if __name__ == "__main__":
    main()
