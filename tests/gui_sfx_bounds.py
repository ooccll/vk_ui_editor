"""A zero-size, inactive SFX has a resource reference box without displaying particle pixels."""
import json
import struct
import subprocess
from pathlib import Path
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_sfx_bounds"
CLIENT = Path("G:/HD/sword3-products/client")


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    source = OUT / "Bounds.prefab"
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Canvas", children=(2,)),
            ui.node("Effect", parent=1, components=(3,), active=False),
            {"__type__": "cc.SFX", "node": ui.ref(2), "_enabled": True,
             "pssPath": "data/public/TagEditor/Default.pss", "loop": True}]
    data[1]["_contentSize"].update(width=1600, height=900)
    data[2]["_contentSize"].update(width=0, height=0)
    source.write_text(json.dumps(data), encoding="utf-8")
    original = source.read_bytes()
    raw = (CLIENT / data[3]["pssPath"]).read_bytes()
    offset = next(struct.unpack_from("<III", raw, 16+i*12)[1]
                  for i in range(struct.unpack_from("<I", raw, 12)[0])
                  if struct.unpack_from("<I", raw, 16+i*12)[0] == 0)
    max_x, max_y, _, min_x, min_y, _ = struct.unpack_from("<6f", raw, offset+33)

    def run(name, extra):
        actions = [{"frame": 3, "op": "wait", "ms": 5000}, {"frame": 7, "op": "wait", "ms": 2000}] + extra
        script = OUT / (name + "_script.json")
        script.write_text(json.dumps(actions), encoding="utf-8")
        report = OUT / (name + ".json")
        process = subprocess.run([str(ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"), "--no-state", "--no-auto-index",
            "--prefab-root", str(OUT), "--open", str(source), "--inspect-node", "2", "--ui-scale", "1",
            "--sfx-root", str(CLIENT), "--shot", str(OUT / (name + ".png")), "--shot-frames", "30",
            "--edit-script", str(script), "--edit-report", str(report)], cwd=ROOT, capture_output=True, timeout=25)
        assert process.returncode == 0, process.stderr
        state = json.loads(report.read_text(encoding="utf-8"))
        assert not [event for event in state["events"] if event["error"]], state["events"]
        assert source.read_bytes() == original
        assert not state["sfx"]["hasFrame"] and not state["sfx"]["playing"], state["sfx"]
        return state

    idle = run("never_played", [])
    expected = [800+min_x, 450-max_y, 800+max_x, 450-min_y]
    assert all(abs(a-b)<.01 for a,b in zip(idle["sfxReferenceRect"], expected)), idle["sfxReferenceRect"]
    stopped = run("stopped", ui.click(11,"3:sfx-play") + [{"frame":14,"op":"wait","ms":300},
        {"frame":18,"op":"click","target":"3:sfx-time","x":0},
        {"frame":19,"op":"release","target":"3:sfx-time","x":0}])
    assert stopped["sfxReferenceRect"] == idle["sfxReferenceRect"]
    assert stopped["imageHash"] == idle["imageHash"], "selection box leaked into rendered image"
    edited = run("transformed", [
        {"frame":11,"op":"set","id":2,"path":"/@position","value":{"x":100,"y":50,"z":0}},
        {"frame":11,"op":"set","id":2,"path":"/@scale","value":{"x":-2,"y":3,"z":1}},
        {"frame":11,"op":"set","id":2,"path":"/@rotation","value":{"x":0,"y":0,"z":90}},
        {"frame":15,"op":"wait","ms":400}])
    expected = [900-3*max_y, 400+2*min_x, 900-3*min_y, 400+2*max_x]
    assert all(abs(a-b)<.02 for a,b in zip(edited["sfxReferenceRect"], expected)), edited["sfxReferenceRect"]
    changed = run("other_node", [{"frame":12,"op":"inspect","id":1}])
    assert changed["sfxReferenceRect"] is None, "stale bounds after selection change"
    print("PASS zero-size inactive SFX bounds before playback, stopped persistence, transform, selection change, overlay-only")


if __name__ == "__main__":
    main()
