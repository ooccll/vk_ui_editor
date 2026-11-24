"""Integration against a disposable client DLL copy. Never overwrite installed client DLLs."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import time
import tempfile
from concurrent.futures import ThreadPoolExecutor
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/sfx_cache_update"


def fixture(source: Path) -> Path:
    manifest = json.loads(subprocess.check_output(
        [str(ROOT / "build/sfx_cache_test.exe"), str(source)], cwd=ROOT))
    # The game engine itself has legacy path-length/encoding limits; cache unit tests cover long Unicode paths separately.
    client = Path(tempfile.gettempdir()) / "VkUiSfxUpdate" / f"client-{os.getpid()}-{time.time_ns()}"
    (client / "bin64").mkdir(parents=True)
    (client / "update-test-only").write_text("disposable DLL copy", encoding="utf-8")
    for entry in manifest["sources"]:
        target = client / "bin64" / entry["relative"]
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(entry["path"], target)
    # Read assets through directory junctions; logs and DLL writes remain in the test client.
    junctions = []
    excluded = {"bin64", "bin64_m", "logs", "minidump", "temp", "cache", "__rmbcache", "screenshot", "persistentdata", "userdata"}
    for directory in source.iterdir():
        name = directory.name
        if not directory.is_dir() or name.startswith(".") or name.lower() in excluded:
            continue
        def quote(value):
            return "'" + str(value).replace("'", "''") + "'"
        junctions.append(f"New-Item -ItemType Junction -Path {quote(client / name)} -Target {quote(directory)} | Out-Null")
    subprocess.run(["powershell.exe", "-NoProfile", "-Command", "$ErrorActionPreference='Stop'\n" + "\n".join(junctions)], check=True, capture_output=True)
    for item in source.iterdir():
        if item.is_file() and item.suffix.lower() in (".ini", ".cfg", ".config", ".txt", ".zip", ".manifest"):
            shutil.copy2(item, client / item.name)
    for item in (source / "bin64").iterdir():
        if item.is_file() and item.suffix.lower() in (".ini", ".cfg", ".conf", ".manifest"):
            shutil.copy2(item, client / "bin64" / item.name)
    return client


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--client", type=Path, default=Path("G:/HD/sword3-products/client"))
    args = parser.parse_args()
    client = fixture(args.client.resolve())
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "last_client.txt").write_text(str(client), encoding="utf-8")
    subprocess.run([str(ROOT / "build/sfx_update_probe.exe"), str(client)], cwd=ROOT, check=True, timeout=180)
    gui_update(client, replay=False)
    gui_update(client, replay=True)
    print("Test DLL copy:", client)


def gui_update(client, replay):
    name = "replay" if replay else "stopped"
    marker = OUT / f"{name}-before.png"
    marker.unlink(missing_ok=True)
    source = OUT / "gui_project/assets/Prefab/Update.prefab"
    source.parent.mkdir(parents=True, exist_ok=True)
    source.write_text(json.dumps([
        {"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("SFX update", components=(2,)),
        {"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True,
         "pssPath": "data/public/TagEditor/Default.pss", "loop": True, "z": .5, "isPerspective": False}
    ]), encoding="utf-8")
    original = source.read_bytes()
    actions = [{"frame": 3, "op": "wait", "ms": 5000}, {"frame": 7, "op": "wait", "ms": 4000},
               {"frame": 10, "op": "preview-save", "path": str(marker)},
               {"frame": 11, "op": "wait", "ms": 3500}]
    if replay:
        actions += [{"frame": 12, "op": "wait-directory-refresh", "controls": ["2:sfx-retry"]}]
        actions += ui.click(15, "2:sfx-retry") + [
            {"frame": 18, "op": "wait-directory-refresh", "controls": ["2:sfx-time"]},
            {"frame": 19, "op": "preview-checkpoint"},
        ]
        actions += ui.click(20, "2:sfx-play") + [{"frame": 23, "op": "wait", "ms": 1400}]
    script = OUT / f"{name}-script.json"
    script.write_text(json.dumps(actions), encoding="utf-8")
    report = OUT / f"{name}-report.json"
    dll = client / "bin64/KG3DEngineAdapterX64.dll"
    original_dll = dll.read_bytes()

    def replace():
        deadline = time.monotonic() + 35
        while not marker.exists():
            if time.monotonic() >= deadline:
                raise TimeoutError("GUI did not reach update checkpoint")
            time.sleep(.02)
        backup = dll.with_suffix(".updating")
        dll.rename(backup)
        dll.write_bytes(original_dll + b"\0")
        backup.unlink()

    try:
        with ThreadPoolExecutor(max_workers=1) as pool:
            update = pool.submit(replace)
            run = subprocess.run([
                str(ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"), "--no-state", "--no-auto-index",
                "--prefab-root", str(source.parent), "--open", str(source), "--inspect-node", "1",
                "--sfx-root", str(client), "--sfx-play", "--ui-scale", "1", "--shot", str(OUT / f"{name}.png"),
                "--shot-frames", "28", "--edit-script", str(script), "--edit-report", str(report)
            ], cwd=ROOT, capture_output=True, timeout=60)
            update.result()
            assert run.returncode == 0, run.stderr
        result = json.loads(report.read_text(encoding="utf-8"))
        assert source.read_bytes() == original and not result["dirty"]
        assert not [event for event in result["events"] if event["error"]], result["events"]
        state = result["sfx"]
        if replay:
            assert state["launches"] == 2 and state["hasFrame"] and state["engineReady"] and not state["error"], state
            prepared = next(event for event in result["events"] if event["op"] == "preview-checkpoint")
            assert not prepared["hasFrame"], "retry should prepare without playing"
        else:
            assert state["launches"] == 1 and not state["hasFrame"] and not state["playing"] and not state["engineReady"], state
            assert "客户端引擎已更新" in state["error"], state
        print("PASS GUI update", name)
    finally:
        dll.write_bytes(original_dll)


if __name__ == "__main__":
    main()
