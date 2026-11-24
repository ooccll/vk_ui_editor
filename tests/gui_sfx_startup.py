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
    actions = [{"frame": 1, "op": "reference-checkpoint", "label": "loading"}] + ui.click(1, "2:sfx-play") + [
        {"frame": 3, "op": "wait-directory-refresh", "controls": ["2:sfx-time"]},
        {"frame": 4, "op": "reference-checkpoint", "label": "ready"},
    ]
    played = run("play_after_startup", actions + ui.click(5, "2:sfx-play") + [
        {"frame": 8, "op": "wait", "ms": 1200},
    ], 14)
    loading, ready = [e["controls"] for e in played["events"] if e["op"] == "reference-checkpoint"]
    assert "2:sfx-play" in loading and "2:sfx-loading" in loading and "2:sfx-time" not in loading
    assert "2:sfx-play" in ready and "2:sfx-time" in ready and "2:sfx-loading" not in ready
    assert played["sfx"]["hasFrame"] and not played["sfx"]["error"], played["sfx"]
    operations = [t["operation"] for t in played["sfxTimings"]]
    assert operations.index("prepare") < operations.index("render"), played["sfxTimings"]
    ready_only = run("ignore_play_during_startup", actions, 9)
    assert ready_only["sfx"]["prepared"] and not ready_only["sfx"]["requested"] and not ready_only["sfx"]["hasFrame"], ready_only["sfx"]
    assert not any(t["operation"] == "render" for t in ready_only["sfxTimings"])
    print("PASS restored SFX preloads; loading controls ignore clicks; ready controls play using one engine")
    print("restored timings:", warmed["sfxTimings"])
    print("play timings:", played["sfxTimings"])


if __name__ == "__main__":
    main()
