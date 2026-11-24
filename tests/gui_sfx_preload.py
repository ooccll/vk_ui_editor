"""Real-client regression: idle preload includes visible effects and skips hidden effects."""
import json
from pathlib import Path
import subprocess
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_sfx_preload"


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    source = OUT / "Preload.prefab"
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)},
            ui.node("Root", children=(2, 4)),
            ui.node("Visible", parent=1, components=(3,)),
            {"__type__": "cc.SFX", "node": ui.ref(2), "_enabled": True,
             "pssPath": "data/public/TagEditor/Default.pss", "loop": True, "z": .5},
            ui.node("Hidden", parent=1, components=(5,)),
            {"__type__": "cc.SFX", "node": ui.ref(4), "_enabled": True,
             "pssPath": "data/source/other/HD特效/UI_M/Pss/Skill/SkillNew/UIxinFaSelect.pss", "loop": True, "z": .5}]
    data[4]["_active"] = False
    source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    original = source.read_bytes()
    actions = [{"frame": n, "op": "wait", "ms": 5000} for n in (4, 8, 12)] + [
        {"frame": 20, "op": "inspect", "id": 2},
        {"frame": 22, "op": "wait-directory-refresh", "controls": ["3:sfx-time"]},
        {"frame": 29, "op": "reference-checkpoint", "label": "first_ready"},
        {"frame": 30, "op": "inspect", "id": 4},
        {"frame": 31, "op": "reference-checkpoint", "label": "second_loading"},
        {"frame": 34, "op": "wait-directory-refresh", "controls": ["5:sfx-time"]},
        {"frame": 38, "op": "reference-checkpoint", "label": "second_ready"},
    ]
    script = OUT / "script.json"; script.write_text(json.dumps(actions), encoding="utf-8")
    report = OUT / "report.json"
    process = subprocess.run([str(ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"),
        "--no-state", "--no-auto-index", "--prefab-root", str(OUT), "--open", str(source),
        "--inspect-node", "1", "--sfx-root", "G:/HD/sword3-products/client", "--ui-scale", "1",
        "--shot", str(OUT / "prepared.png"), "--shot-frames", "48",
        "--edit-script", str(script), "--edit-report", str(report)],
        cwd=ROOT, capture_output=True, timeout=45)
    assert process.returncode == 0, process.stderr.decode("utf-8", errors="replace")
    state = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in state["events"] if event["error"]], state["events"]
    first, loading, ready = [event["controls"] for event in state["events"] if event["op"] == "reference-checkpoint"]
    assert "3:sfx-time" in first
    assert "5:sfx-loading" in loading and "3:sfx-time" not in loading and "5:sfx-time" not in loading
    assert "5:sfx-time" in ready and "5:sfx-loading" not in ready
    prepared = [row for row in state["sfxTimings"] if row["operation"] == "prepare"]
    assert len(prepared) == 2, prepared
    assert "prepareMs" not in prepared[0], "visible candidate was not prepared while idle"
    assert prepared[1].get("prepareMs", 0) > 0, "hidden candidate was speculatively prepared"
    assert state["sfx"]["prepared"] and not state["sfx"]["requested"] and not state["sfx"]["hasFrame"]
    assert state["sfx"]["launches"] == 1 and not state["dirty"] and source.read_bytes() == original
    print("PASS visible idle preloading, hidden-node exclusion, no autoplay, same engine, unchanged prefab")


if __name__ == "__main__":
    main()
