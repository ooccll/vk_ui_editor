"""Verify that lazy SFX workers and missing client DLLs do not affect normal UI preview."""
import argparse
import json
from pathlib import Path
import struct
import subprocess

from PIL import Image
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_sfx_isolation"


def distribution(class_id, values):
    return struct.pack("<5i", 0, class_id, 0, 0, 0) + struct.pack("<" + "f" * len(values), *values)


def module(kind, params):
    return struct.pack("<II", kind, len(params)) + b"".join(params)


def scalar(kind, value):
    return struct.pack("<If" if kind == 1 else "<Ii", kind, value)


def prepare():
    client = OUT / "client"
    (client / "data").mkdir(parents=True, exist_ok=True)
    Image.new("RGBA", (8, 8), (0, 220, 120, 255)).save(client / "data/test.png")
    general = bytearray(137)
    struct.pack_into("<I", general, 29, 200)
    modules = [module(0, []), module(9, [scalar(1, 0), scalar(1, 1), scalar(3, 1), scalar(4, 0)]),
               module(13, [distribution(0, [10]), scalar(4, 1)]),
               module(16, [scalar(1, 1), distribution(3, [90, 90, 0])])]
    launcher = bytearray(396)
    launcher[:4] = b"test"
    struct.pack_into("<I", launcher, 260, 1)
    launcher[266] = 1
    launcher[267] = 1
    launcher[268] = 1
    struct.pack_into("<iIii2f", launcher, 292, 0, len(modules), 0, 1, 1, 0)
    blocks = [(0, bytes(general)), (1, b"data/test.png\0"), (2, bytes(launcher) + b"".join(modules))]
    offset = 16 + len(blocks) * 12
    table = bytearray()
    payload = bytearray()
    for kind, block in blocks:
        table += struct.pack("<III", kind, offset, len(block))
        payload += block
        offset += len(block)
    (client / "data/test.pss").write_bytes(struct.pack("<IIII", 0x00524150, 0, offset, 3) + table + payload)
    data = ui.fixture()
    data[1]["_components"].remove(ui.ref(12))
    data[1]["_components"].append(ui.ref(13))
    data.append({"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True,
                 "pssPath": "data/test.pss", "loop": True, "z": 0.5, "isPerspective": False})
    source = OUT / "project/assets/Prefab/Working.prefab"
    source.parent.mkdir(parents=True, exist_ok=True)
    source.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    return source, client


def run(exe, source, client, name, backend="client", play=False, actions=(), inspect=1):
    report = OUT / f"{name}.json"
    script = OUT / f"{name}_script.json"
    script.write_text(json.dumps(actions), encoding="utf-8")
    before = source.read_bytes()
    command = [str(exe), "--no-state", "--no-auto-index", "--ui-scale", "1",
               "--prefab-root", str(source.parent), "--open", str(source),
               "--inspect-node", str(inspect), "--sfx-root", str(client), "--sfx-backend", backend,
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
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/prefab_gui_imgui.exe")
    args = parser.parse_args()
    source, client = prepare()
    idle = run(args.exe, source, client, "selected_idle")
    assert idle["sfx"]["launches"] == 0 and idle["sfx"]["state"] == "idle", idle["sfx"]
    assert not idle["sfx"]["requested"] and not idle["sfx"]["hasFrame"], idle["sfx"]
    failed = run(args.exe, source, client, "missing_dll", play=True)
    assert failed["sfx"]["state"] == "failed" and failed["sfx"]["error"], failed["sfx"]
    assert failed["sfx"]["launches"] == 1 and not failed["sfx"]["playing"], failed["sfx"]
    assert failed["imageHash"] == idle["imageHash"], "SFX failure changed the UI image"
    ready = run(args.exe, source, client, "approximate", backend="approximate", play=True)
    assert ready["sfx"]["launches"] == 1 and ready["sfx"]["hasFrame"], ready["sfx"]
    assert not ready["sfx"]["error"] and ready["imageHash"] != idle["imageHash"], ready["sfx"]
    changed = run(args.exe, source, client, "switch_node", backend="approximate", play=True,
                  actions=[{"frame": 40, "op": "inspect", "id": 8}])
    assert changed["sfx"]["state"] == "idle" and not changed["sfx"]["hasFrame"], changed["sfx"]
    assert changed["imageHash"] == idle["imageHash"], "stale effect on another node"
    stopped = run(args.exe, source, client, "stop", backend="approximate", play=True,
                  actions=[{"frame": 40, "op": "scroll", "y": 1000}]
                  + ui.click(44, "13:sfx-stop"))
    assert stopped["sfx"]["state"] == "idle" and not stopped["sfx"]["requested"], stopped["sfx"]
    assert stopped["imageHash"] == idle["imageHash"], "stop did not restore the UI image"
    print("PASS selected-idle, missing-DLL UI parity, isolated approximate frame, node cancellation, stop")


if __name__ == "__main__":
    main()
