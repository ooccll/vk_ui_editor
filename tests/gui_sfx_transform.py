"""Check actual native pixels after editing a paused SFX node and its parent."""
import json
from pathlib import Path
import subprocess
from PIL import Image
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_sfx_transform"


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)},
            ui.node("Canvas", children=(2,)), ui.node("Parent", parent=1, children=(3,)),
            ui.node("Effect", parent=2, components=(4,)),
            {"__type__": "cc.SFX", "node": ui.ref(3), "_enabled": True, "loop": True,
             "pssPath": "data/source/other/新特效/其他/Pss/UI_长歌门蓝条01.pss", "z": 0.5}]
    data[1]["_contentSize"].update(width=1600, height=900)
    data[3]["_contentSize"].update(width=0, height=0)
    source = OUT / "Transform.prefab"
    source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    original = source.read_bytes()

    def run(name, edits):
        actions = [{"frame": 3, "op": "wait", "ms": 5000}, {"frame": 6, "op": "wait", "ms": 2200},
                   {"frame": 9, "op": "click", "target": "4:sfx-time", "x": 0.32},
                   {"frame": 10, "op": "release", "target": "4:sfx-time", "x": 0.32},
                   {"frame": 13, "op": "wait", "ms": 250}] + edits + [
                   {"frame": 19, "op": "wait", "ms": 350}, {"frame": 23, "op": "hover", "target": "4:section"}]
        script = OUT / (name + "_script.json")
        script.write_text(json.dumps(actions), encoding="utf-8")
        report = OUT / (name + ".json")
        result = subprocess.run([str(ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"), "--no-state", "--no-auto-index",
            "--open", str(source), "--prefab-root", str(OUT), "--inspect-node", "3", "--ui-scale", "1",
            "--sfx-root", "G:/HD/sword3-products/client", "--shot", str(OUT / (name + ".png")),
            "--shot-frames", "26", "--edit-script", str(script), "--edit-report", str(report)],
            capture_output=True, cwd=ROOT, timeout=25)
        assert result.returncode == 0, result.stderr
        state = json.loads(report.read_text(encoding="utf-8"))
        assert not [e for e in state["events"] if e["error"]], state["events"]
        assert state["sfx"]["hasFrame"] and not state["sfx"]["playing"] and not state["sfx"]["error"], state["sfx"]
        assert state["sfx"]["launches"] == 1 and source.read_bytes() == original
        # Isolate the teal native material; selection outlines are blue and UI labels orange.
        image = Image.open(OUT / (name + ".png")).convert("RGB")
        mask = Image.new("L", image.size)
        pixels = image.load(); selected = mask.load()
        for y in range(int(image.height * .15), int(image.height * .85)):
            for x in range(int(image.width * .18), int(image.width * .83)):
                r, g, b = pixels[x, y]
                if g > 80 and g > r * 1.4 and g > b * 1.05:
                    selected[x, y] = 255
        box = mask.getbbox()
        assert box, name
        print(name, box)
        return box, state

    def edit(node, prop, x, y, z):
        return {"frame": 16, "op": "set", "id": node, "path": "/@" + prop,
                "value": {"x": x, "y": y, "z": z}}

    base, baseline = run("baseline", [])
    sized, resized = run("sized", [
        {"frame": 16, "op": "set", "id": 3, "path": "/_contentSize/width", "value": 220},
        {"frame": 16, "op": "set", "id": 3, "path": "/_contentSize/height", "value": 50},
    ])
    assert abs(baseline["zoom"] - resized["zoom"]) < 0.001
    # Check the exact two-axis displacement in canvas space. Independent particle
    # simulations vary at the edges, so check their large horizontal shift separately.
    for before, after, shift in zip(baseline["sfxReferenceRect"], resized["sfxReferenceRect"], (-110, -25, -110, -25)):
        assert abs(after - before - shift) < .02, (before, after, shift)
    pixel_shift_x = (sized[0] + sized[2] - base[0] - base[2]) / 2
    assert abs(pixel_shift_x + 110 * baseline["zoom"]) < 35, (base, sized)
    moved, _ = run("moved", [edit(3, "position", 200, 100, 0)])
    assert 150 < moved[0] - base[0] < 250 and -150 < moved[1] - base[1] < -50, (base, moved)
    scaled, _ = run("scaled", [edit(3, "scale", 2, 2, 1)])
    ratio = (scaled[2] - scaled[0]) / (base[2] - base[0])
    assert 1.7 < ratio < 2.3, (base, scaled)
    parent, _ = run("parent", [edit(2, "position", 200, 100, 0), edit(2, "scale", 2, 2, 1)])
    assert 150 < parent[0] - scaled[0] < 250 and -150 < parent[1] - scaled[1] < -50, (scaled, parent)
    print("PASS native position, size-dependent origin, 2x scale, parent transforms, paused refresh and process reuse")


if __name__ == "__main__":
    main()
