"""Verify that lazy SFX workers and missing client DLLs do not affect normal UI preview."""
import argparse
import json
from pathlib import Path
import subprocess

import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_sfx_isolation"


def prepare():
    client = OUT / "client"
    client.mkdir(parents=True, exist_ok=True)
    data = ui.fixture()
    data[1]["_components"].remove(ui.ref(12))
    data[1]["_components"].append(ui.ref(13))
    data.append({"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True,
                 "pssPath": "data/test.pss", "loop": True, "z": 0.5, "isPerspective": False})
    source = OUT / "project/assets/Prefab/Working.prefab"
    source.parent.mkdir(parents=True, exist_ok=True)
    source.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    return source, client


def run(exe, source, client, name, play=False, actions=(), inspect=1):
    report = OUT / f"{name}.json"
    script = OUT / f"{name}_script.json"
    script.write_text(json.dumps(actions), encoding="utf-8")
    before = source.read_bytes()
    command = [str(exe), "--no-state", "--no-auto-index", "--ui-scale", "1",
               "--prefab-root", str(source.parent), "--open", str(source),
               "--inspect-node", str(inspect), "--sfx-root", str(client),
               "--shot", str(OUT / f"{name}.png"), "--shot-frames", "120",
               "--edit-script", str(script), "--edit-report", str(report)]
    if play:
        command.append("--sfx-play")
    process = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=60)
    assert process.returncode == 0, process.stderr.decode("utf-8", errors="replace")
    result = json.loads(report.read_text(encoding="utf-8"))
    assert source.read_bytes() == before and not result["dirty"], name
    assert not [event for event in result["events"] if event["error"]], result["events"]
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    source, client = prepare()
    idle = run(args.exe, source, client, "selected_idle")
    assert idle["sfx"]["launches"] == 1, idle["sfx"]
    assert not idle["sfx"]["requested"] and not idle["sfx"]["hasFrame"], idle["sfx"]
    failed = run(args.exe, source, client, "missing_dll", play=True)
    assert failed["sfx"]["state"] == "failed" and failed["sfx"]["error"], failed["sfx"]
    assert failed["sfx"]["launches"] == 1 and not failed["sfx"]["playing"], failed["sfx"]
    assert failed["imageHash"] == idle["imageHash"], "SFX failure changed the UI image"
    retried = run(args.exe, source, client, "retry", play=True,
                  actions=[{"frame": 40, "op": "scroll", "y": 1000}] + ui.click(44, "13:sfx-play"))
    assert retried["sfx"]["launches"] == 2 and retried["sfx"]["error"], retried["sfx"]
    assert retried["imageHash"] == idle["imageHash"]
    changed = run(args.exe, source, client, "switch_node", play=True,
                  actions=[{"frame": 40, "op": "inspect", "id": 8}])
    assert not changed["sfx"]["hasFrame"], changed["sfx"]
    assert changed["imageHash"] == idle["imageHash"], "stale effect on another node"
    stopped = run(args.exe, source, client, "stop", play=True,
                  actions=[{"frame": 40, "op": "scroll", "y": 1000}]
                  + [{"frame":44,"op":"click","target":"13:sfx-time","x":0}, {"frame":45,"op":"release","target":"13:sfx-time","x":0}])
    assert not stopped["sfx"]["requested"], stopped["sfx"]
    assert stopped["imageHash"] == idle["imageHash"], "stop did not restore the UI image"
    print("PASS selected-idle, missing-DLL UI parity, node cancellation, stop")


if __name__ == "__main__":
    main()
