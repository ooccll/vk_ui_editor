"""Optional GUI integration check using the installed HD client's real PSS."""
import argparse
import json
from pathlib import Path
import subprocess
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_sfx_native"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/prefab_gui_imgui.exe")
    parser.add_argument("--client", default="G:/HD/sword3-products/client")
    parser.add_argument("--pss", default="data/public/TagEditor/Default.pss")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    source = OUT / "Native.prefab"
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Native SFX", components=(2,)),
            {"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True,
             "pssPath": args.pss, "loop": True, "z": 0.5, "isPerspective": False}]
    source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    original = source.read_bytes()

    def run(name, play=False, actions=()):
        script = OUT / (name + "_script.json")
        script.write_text(json.dumps(actions), encoding="utf-8")
        report = OUT / (name + ".json")
        command = [str(args.exe), "--no-state", "--no-auto-index", "--prefab-root", str(OUT),
                   "--open", str(source), "--inspect-node", "1", "--sfx-root", args.client,
                   "--ui-scale", "1", "--shot", str(OUT / (name + ".png")), "--shot-frames", "40",
                   "--edit-script", str(script), "--edit-report", str(report)]
        if play:
            command.append("--sfx-play")
        result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=30)
        assert result.returncode == 0, result.stderr.decode("utf-8", errors="replace")
        state = json.loads(report.read_text(encoding="utf-8"))
        assert source.read_bytes() == original and not state["dirty"]
        assert not [event for event in state["events"] if event["error"]], state["events"]
        return state

    idle = run("idle")
    assert idle["sfx"]["backend"] == 0 and idle["sfx"]["launches"] == 0, idle["sfx"]
    native = run("native", True, [{"frame": 8, "op": "wait", "ms": 5000},
        {"frame": 12, "op": "click", "target": "2:sfx-time", "x": 0.32},
        {"frame": 13, "op": "release", "target": "2:sfx-time", "x": 0.32},
        {"frame": 18, "op": "wait", "ms": 2500}])
    assert native["sfx"]["hasFrame"] and not native["sfx"]["error"], native["sfx"]
    assert not native["sfx"]["playing"] and native["sfx"]["launches"] == 1, native["sfx"]
    assert native["imageHash"] != idle["imageHash"], "native frame was not visible in the GUI"
    print("PASS default native backend, lazy startup, visible native overlay, timeline pause, unchanged prefab")


if __name__ == "__main__":
    main()
