"""Exercise explicit AI measurement against latest GUI geometry and reference images."""
import argparse
import json
import math
import os
from pathlib import Path
import subprocess

from PIL import Image, ImageDraw

from gui_ai_commands import action, command, values
from gui_inspector_edit import node, ref

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_measurement"
PROJECT = OUT / "project"
PREFABS = PROJECT / "assets/Prefab"
SOURCE = PREFABS / "Measurement.prefab"
TEXTURE = PROJECT / "assets/Texture/transparent.png"
UUID = "20000000-0000-4000-8000-000000000010"


def fixture():
    def rect(name, width, height, x=0, y=0, **kwargs):
        n = node(name, **kwargs)
        n["_contentSize"].update(width=width, height=height)
        n["_trs"]["array"][:2] = [x, y]
        return n
    return [{"__type__": "cc.Prefab", "data": ref(1)},
            rect("Root", 400, 300, children=(2, 3, 4, 5, 6)),
            rect("A", 100, 80, -100, parent=1, components=(9,)),
            rect("B", 40, 20, -10, parent=1),
            rect("Hidden", 40, 20, -10, 80, parent=1, active=False),
            rect("Zero", 0, 0, parent=1),
            rect("Clip", 60, 40, 100, parent=1, components=(7,), children=(8,)),
            {"__type__": "cc.Mask", "node": ref(6), "_enabled": True, "_type": 0, "_inverted": False},
            rect("Clipped", 20, 20, 100, parent=6),
            {"__type__": "cc.Sprite", "node": ref(2), "_enabled": True,
             "_spriteFrame": {"__uuid__": UUID}, "_type": 0, "_sizeMode": 0, "_isTrimmedMode": True}]


def measure(frame, a=2, b=3, **kwargs):
    return command(frame, "measure.get", {"a": {"id": a}, "b": {"id": b}}, omitExpectedRevision=True, **kwargs)


def move(frame, x, node_id=3):
    return command(frame, "property.apply", {"operations": [
        {"op": "set_property", "object": {"id": node_id}, "path": "/@position/x", "value": x}]})


def distances(pair, field="control"):
    return sorted(round(s["px"], 3) for s in pair[field])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    PREFABS.mkdir(parents=True, exist_ok=True)
    TEXTURE.parent.mkdir(parents=True, exist_ok=True)
    image = Image.new("RGBA", (100, 80))
    ImageDraw.Draw(image).rectangle((10, 12, 89, 67), fill=(40, 160, 220, 255))
    image.save(TEXTURE)
    TEXTURE.with_suffix(".png.meta").write_text(json.dumps({"uuid": "measurement-texture", "importer": "texture",
        "subMetas": {"transparent": {"uuid": UUID, "rawTextureUuid": "measurement-texture", "width": 100, "height": 80,
            "rawWidth": 100, "rawHeight": 80, "trimX": 0, "trimY": 0, "offsetX": 0, "offsetY": 0}}}), encoding="utf-8")
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")

    def run(name, actions, data=None, dirty=False, prefix=True):
        SOURCE.write_text(json.dumps(fixture() if data is None else data, ensure_ascii=False), encoding="utf-8")
        before = SOURCE.read_bytes()
        if prefix:
            actions = [action(3, "hover", target="tab:1"), action(4, "ai-test-begin")] + actions
        script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
        script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
        result = subprocess.run([str(args.exe), "--no-state", "--no-auto-index", "--ui-scale", "1", "--prefab-root", str(PREFABS),
            "--open", str(SOURCE), "--shot", str(OUT / (name + ".png")),
            "--shot-frames", str(max(a["frame"] for a in actions) + 6), "--edit-script", str(script),
            "--edit-report", str(report)], cwd=ROOT, capture_output=True, timeout=90)
        assert result.returncode == 0, (name, result.stdout.decode("utf-8", errors="replace"))
        r = json.loads(report.read_text(encoding="utf-8"))
        assert not [e for e in r["events"] if e["error"]], (name, r["events"])
        assert SOURCE.read_bytes() == before and r["dirty"] == dirty, name
        print("PASS", name, flush=True)
        return r, values(r)

    report, rs = run("explicit_keeps_unrelated_selection", [
        command(7, "node.select", {"nodes": [{"id": 1}]}),
        command(8, "view.get"), measure(8), command(8, "view.get"), command(10, "measure.get")])
    assert all(r["ok"] for r in rs), rs
    pair = rs[2]["measurement"]
    assert pair["active"] and pair["source"] == "explicit" and not pair["enabled"], pair
    assert pair["selected"]["id"] == 2 and pair["hovered"]["id"] == 3
    assert distances(pair) == [20] and distances(pair, "visual") == [30], pair
    assert pair["visualDifferent"] and pair["hoveredVisual"] == pair["hoveredControl"]
    assert rs[1]["state"] == rs[3]["state"] and rs[1]["state"]["selectedNodes"][0]["id"] == 1
    assert rs[0]["revision"] == rs[2]["revision"] == rs[4]["revision"] and not rs[4]["measurement"]["active"]
    assert not report["canUndo"]

    view = report["controls"]["preview-view"]
    origin = ((view[0] + view[2] - report["imageSize"][0] * report["zoom"]) / 2,
              (view[1] + view[3] - report["imageSize"][1] * report["zoom"]) / 2)
    bounds = pair["hoveredControl"]
    pointer = (origin[0] + (bounds["left"] + bounds["right"]) / 2 * report["zoom"],
               origin[1] + (bounds["top"] + 1) * report["zoom"])
    _, rs = run("hover_survives_explicit_refresh", [
        action(1, "inspect", id=4), action(2, "ai-config", permission=0, visible=False),
        action(3, "pointer", x=pointer[0], y=pointer[1]), action(5, "ai-test-begin"),
        command(7, "measure.get"), action(7, "workspace-load-invalidate"), measure(7),
        command(7, "measure.get"), command(7, "view.get")], prefix=False)
    assert all(r["ok"] for r in rs), rs
    before, after = rs[0]["measurement"], rs[2]["measurement"]
    assert before["active"] and after["active"], rs
    for field in ("selected", "hovered", "control", "selectedControl", "hoveredControl"):
        assert before[field] == after[field], (field, before, after)
    assert rs[3]["state"]["selectedNodes"][0]["id"] == 4

    _, rs = run("empty_selection", [
        action(3, "hover", target="preview-view", x=0.05, y=0.05),
        action(4, "click", target="preview-view", x=0.05, y=0.05),
        action(5, "release", target="preview-view", x=0.05, y=0.05),
        action(7, "ai-test-begin"), measure(10), command(12, "view.get")], prefix=False)
    assert rs[0]["ok"] and not rs[1]["state"]["selectedNodes"], rs

    _, rs = run("containment_hidden_and_clipped", [measure(7, 1, 3), measure(9, 2, 4), measure(11, 2, 8)])
    assert all(r["ok"] for r in rs), rs
    assert distances(rs[0]["measurement"]) == [140, 140, 170, 190]
    assert distances(rs[1]["measurement"]) == [20, 30]
    assert distances(rs[2]["measurement"]) == [240]

    data = fixture()
    data[3]["_trs"]["array"][:2] = [-60, -30]
    _, rs = run("partial_overlap", [measure(7)], data=data)
    assert rs[0]["ok"] and distances(rs[0]["measurement"]) == [10, 60, 70], rs

    # 同帧修改再测量，不能依赖下一帧正常重绘；重复 requestId 仍重放旧收据。
    first = measure(7, envelope={"requestId": "original-distance"})
    _, rs = run("immediate_remeasurement_and_replay", [first, move(10, 10), measure(10),
        measure(12, envelope={"requestId": "original-distance"}), measure(14)], dirty=True)
    assert all(r["ok"] for r in rs), rs
    assert distances(rs[0]["measurement"]) == [20]
    assert distances(rs[2]["measurement"]) == distances(rs[4]["measurement"]) == [40]
    assert rs[3]["replayed"] and rs[3]["measurement"] == rs[0]["measurement"]
    assert rs[2]["revision"] == rs[1]["revision"] == rs[4]["revision"] > rs[0]["revision"]

    data = fixture()
    data[1]["_components"] = [ref(10)]
    data.append({"__type__": "cc.Layout", "node": ref(1), "_enabled": True, "_N$layoutType": 1,
                 "_resize": 0, "_N$spacingX": 8})
    _, rs = run("latest_layout_spacing", [measure(7), command(10, "property.apply", {"operations": [
        {"op": "set_property", "object": {"id": 10}, "path": "/_N$spacingX", "value": 20}]}), measure(10)], data=data, dirty=True)
    assert all(r["ok"] for r in rs), rs
    assert distances(rs[0]["measurement"]) == [8] and distances(rs[2]["measurement"]) == [20]

    _, rs = run("reference_images_and_view_refresh", [
        command(7, "reference.create", {"parent": {"id": 1}, "path": str(TEXTURE)}),
        command(10, "reference.update", {"object": {"id": -2}, "x": 10, "y": 0, "opacity": 1}),
        command(10, "view.get"), measure(10, 2, -2), command(10, "view.get"),
        command(13, "reference.create", {"parent": {"id": 1}, "path": str(TEXTURE)}),
        measure(15, -2, -3), measure(17, -2, -2),
        command(19, "reference.update", {"object": {"id": -2}, "visible": False}), measure(19, 2, -2)])
    assert all(r["ok"] for i, r in enumerate(rs) if i != 7), rs
    pair = rs[3]["measurement"]
    assert pair["hovered"]["id"] == -2 and pair["visualDifferent"], pair
    assert distances(pair) == [10] and distances(pair, "visual") == [30], pair
    assert math.isclose(pair["hoveredVisual"]["width"], 80, abs_tol=0.1)
    assert rs[2]["state"] == rs[4]["state"] and rs[1]["revision"] == rs[3]["revision"] == rs[0]["revision"]
    assert rs[6]["measurement"]["selected"]["id"] == -2 and rs[6]["measurement"]["hovered"]["id"] == -3
    assert rs[7]["error"]["code"] == "invalid_arguments"
    assert rs[9]["measurement"]["hoveredControl"] == pair["hoveredControl"]

    _, rs = run("invalid_endpoints", [
        measure(7, 2, 2), measure(9, 2, 5), measure(11, 2, 9),
        command(13, "measure.get", {"a": {"id": 2, "token": 1}, "b": {"id": 3}}),
        command(15, "measure.get", {"a": {"id": 2}}), measure(17, 2, -2),
        measure(19, envelope={"workspaceId": 999})])
    assert [r["error"]["code"] for r in rs] == ["invalid_arguments", "measurement_unavailable", "invalid_reference",
        "stale_object", "invalid_arguments", "stale_object", "unknown_workspace"], rs
    print("All explicit AI measurement GUI checks passed.")


if __name__ == "__main__":
    main()
