"""Restore a selected SFX without --inspect-node; preparation must start after first present."""
import json
from pathlib import Path
import subprocess
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_sfx_startup"


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    source = OUT / "Restored.prefab"
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)},
            ui.node("Restored SFX", components=(2,)),
            {"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True,
             "pssPath": "data/public/TagEditor/Default.pss", "loop": False, "z": 0.5}]
    source.write_text(json.dumps(data), encoding="utf-8")
    original = source.read_bytes()
    state = {"version": 2, "active_workspace": 7, "sfx_client_root": "G:/HD/sword3-products/client",
             "workspaces": [{"id": 7, "prefab_root": str(OUT), "current": str(source),
                             "selected": 1, "inspector": True}]}

    def run(name, actions, frames, startup=False):
        state_file = OUT / (name + "_state.json")
        state_file.write_text(json.dumps(state), encoding="utf-8")
        script = OUT / (name + "_script.json")
        script.write_text(json.dumps(actions), encoding="utf-8")
        report = OUT / (name + ".json")
        result = subprocess.run([str(ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"),
            "--state-file", str(state_file), "--no-auto-index", "--ui-scale", "1",
            "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report)] + (["--startup-shot"] if startup else []),
            cwd=ROOT, capture_output=True, timeout=25)
        assert result.returncode == 0, result.stderr
        doc = json.loads(report.read_text(encoding="utf-8"))
        assert not [e for e in doc["events"] if e["error"]], doc["events"]
        assert doc["activeWorkspace"] == 7 and doc["selected"] == 1
        assert source.read_bytes() == original and not doc["dirty"]
        assert len(doc["sfxEngines"]) == 1 and doc["sfxEngines"][0]["launches"] == 1
        return doc

    # No GUI ticks while waiting: this catches preparation depending on a later redraw/debounce.
    warmed = run("restored", [{"frame": 1, "op": "wait", "ms": 5000},
        {"frame": 1, "op": "wait", "ms": 1500}], 4)
    assert warmed["sfx"]["prepared"] and not warmed["sfx"]["requested"] and not warmed["sfx"]["hasFrame"], warmed["sfx"]
    async_warmed = run("async_restored", [{"frame": 0, "op": "workspace-load-invalidate"},
        {"frame": 1, "op": "wait", "ms": 5000},
        {"frame": 1, "op": "wait", "ms": 1500}], 4, startup=True)
    assert async_warmed["sfx"]["prepared"] and not async_warmed["sfx"]["requested"], async_warmed["sfx"]
    played = run("play_during_startup", [{"frame": 1, "op": "wait", "ms": 500}] +
        ui.click(2, "2:sfx-play") + [{"frame": 4, "op": "wait", "ms": 5000},
        {"frame": 4, "op": "wait", "ms": 2000},
        {"frame": 8, "op": "wait", "ms": 300}], 12)
    assert played["sfx"]["hasFrame"] and not played["sfx"]["error"], played["sfx"]
    frames = [t for t in played["sfxTimings"] if t["operation"] == "render"]
    # If play arrives during engine startup, the latest render may own the not-yet-started
    # asset preparation; it must still reuse the session engine rather than initialize again.
    assert frames and all("engineInitMs" not in t for t in frames), frames
    print("PASS restored SFX prepares without another UI tick; play during startup reuses one engine")
    print("restored timings:", warmed["sfxTimings"])
    print("play timings:", played["sfxTimings"])


if __name__ == "__main__":
    main()
