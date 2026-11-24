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
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--client", default="G:/HD/sword3-products/client")
    parser.add_argument("--pss", default="data/public/TagEditor/Default.pss")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    prefabs = OUT / "tools/CocosCreator/project/assets/Prefab"
    prefabs.mkdir(parents=True, exist_ok=True)
    source = prefabs / "Native.prefab"
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Native SFX", components=(2, 4), children=(3,)),
            {"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True,
             "pssPath": args.pss, "loop": True, "z": 0.5, "isPerspective": False}, ui.node("Other", parent=1),
            {"__type__": "cc.LuaBind", "node": ui.ref(1), "_enabled": True,
             "scriptPath": "Lua/host.lua", "variables": [ui.ref(5)]},
            {"__type__": "cc.LuaVariable", "_node": ui.ref(3), "name": "container", "type": 0}]
    source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    original = source.read_bytes()
    foreground = [data[0], ui.node("Foreground", components=(2,)), ui.label(1, "FOREGROUND")]
    (prefabs / "Foreground.prefab").write_text(json.dumps(foreground), encoding="utf-8")
    lua = OUT / "client/mui/Lua"
    for name, contents in [
        ("Def/PREFAB_ID.lua", "Foreground = 1"),
        ("Tab/UIPrefabTab.lua", '[1] = {["szFilePath"] = "Foreground.prefab.ccreator", ["szPrefabName"] = "Foreground"}'),
        ("host.lua", "UIHelper.AddPrefab(PREFAB_ID.Foreground, self.container)"),
    ]:
        path = lua / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(contents, encoding="utf-8")

    def run(name, play=False, actions=(), extra=()):
        script = OUT / (name + "_script.json")
        script.write_text(json.dumps(actions), encoding="utf-8")
        report = OUT / (name + ".json")
        command = [str(args.exe), "--no-state", "--no-auto-index", "--prefab-root", str(prefabs),
                   "--open", str(source), "--inspect-node", "1", "--sfx-root", args.client,
                   "--ui-scale", "1", "--shot", str(OUT / (name + ".png")), "--shot-frames", "40",
                   "--edit-script", str(script), "--edit-report", str(report), *extra]
        if play:
            command.append("--sfx-play")
        result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=30)
        assert result.returncode == 0, result.stderr.decode("utf-8", errors="replace")
        state = json.loads(report.read_text(encoding="utf-8"))
        assert source.read_bytes() == original and not state["dirty"]
        assert not [event for event in state["events"] if event["error"]], state["events"]
        return state

    idle = run("idle")
    assert idle["sfx"]["backend"] == "client" and idle["sfx"]["launches"] == 1, idle["sfx"]
    playback = [{"frame": 8, "op": "wait-directory-refresh", "controls": ["2:sfx-time"]},
        {"frame": 12, "op": "click", "target": "2:sfx-time", "x": 0.32},
        {"frame": 13, "op": "release", "target": "2:sfx-time", "x": 0.32},
        { "frame": 18, "op": "wait", "ms": 2500}]
    native = run("native", True, playback)
    assert native["sfx"]["hasFrame"] and not native["sfx"]["error"], native["sfx"]
    assert not native["sfx"]["playing"] and native["sfx"]["launches"] == 1, native["sfx"]
    assert native["imageHash"] != idle["imageHash"], "native frame was not visible in the GUI"
    stopped = run("stopped", True, playback + [{"frame":24,"op":"click","target":"2:sfx-time","x":0}, {"frame":25,"op":"release","target":"2:sfx-time","x":0}])
    assert not stopped["sfx"]["requested"] and stopped["sfx"]["engineReady"], stopped["sfx"]
    assert stopped["imageHash"] == idle["imageHash"]
    changed = run("changed", True, playback + [{"frame": 24, "op": "inspect", "id": 3}])
    assert not changed["sfx"]["hasFrame"] and changed["sfx"]["engineReady"], changed["sfx"]
    assert changed["imageHash"] == idle["imageHash"]
    # Each isolated worker may compile updated client shaders into its private
    # output directory before preparing the selected PSS.
    warm = [{"frame": 4, "op": "wait-directory-refresh", "controls": ["2:sfx-time"]}]
    prepared = run("prepared", False, warm)
    assert prepared["sfx"]["engineReady"] and prepared["sfx"]["prepared"] and not prepared["sfx"]["hasFrame"], prepared["sfx"]
    ordinary = run("ordinary", False, [{"frame": 2,"op":"inspect","id":3},
                                       {"frame": 4,"op":"wait","ms":5000}, {"frame": 8,"op":"wait","ms":3500}])
    assert ordinary["sfxEngines"][0]["ready"] and ordinary["imageHash"] == idle["imageHash"], ordinary["sfxEngines"]
    # The discarded preparation may leave only a cancel response in the timing history.
    assert ordinary["firstFrameMs"] > 0 and ordinary["sfxEngines"][0]["launches"] == 1
    rapid = run("rapid", False, warm + [
        {"frame":12,"op":"inspect","id":3}, {"frame":13,"op":"inspect","id":1},
        {"frame":14,"op":"inspect","id":3}, {"frame":15,"op":"inspect","id":1},
        {"frame":18,"op":"wait","ms":300}, {"frame":24,"op":"wait","ms":300}])
    assert rapid["sfx"]["prepared"] and not rapid["sfx"]["hasFrame"] and rapid["sfx"]["launches"]==1,rapid["sfx"]
    replay = run("replay", False, warm + ui.click(12,"2:sfx-play") +
        [{"frame": 16, "op": "wait", "ms": 250}] + ui.click(19,"2:sfx-play") +
        [{"frame": 23, "op": "wait", "ms": 250}] + [{"frame":25,"op":"click","target":"2:sfx-time","x":0}, {"frame":26,"op":"release","target":"2:sfx-time","x":0}] + ui.click(29,"2:sfx-play") +
        [{"frame": 33, "op": "wait", "ms": 250}])
    assert replay["sfx"]["hasFrame"] and replay["sfx"]["launches"] == 1 and not replay["sfx"]["error"], replay["sfx"]
    renders = [t for t in replay["sfxTimings"] if t["operation"] == "render"]
    assert renders and all("engineInitMs" not in t and "prepareMs" not in t for t in renders), renders

    # Check both paint paths while the SFX plays behind an injected foreground.
    # Renaming its host forces a real scene rebuild at the same paused sample.
    for renderer in ("gpu", "cpu"):
        actions = warm + [{"frame": 11, "op": "preview-checkpoint"}] + ui.click(12, "2:sfx-play") + [
            {"frame": 15, "op": "wait", "ms": 800}, {"frame": 17, "op": "wait", "ms": 600},
            {"frame": 19, "op": "preview-checkpoint"}, {"frame": 22, "op": "preview-checkpoint"},
            {"frame": 23, "op": "click", "target": "2:sfx-time", "x": 0.32},
            {"frame": 24, "op": "release", "target": "2:sfx-time", "x": 0.32},
            {"frame": 26, "op": "wait", "ms": 1000}, {"frame": 28, "op": "wait", "ms": 500},
            {"frame": 31, "op": "preview-checkpoint"},
            {"frame": 31, "op": "set", "id": 3, "path": "/_name", "value": "Renamed host"},
            {"frame": 34, "op": "preview-checkpoint"}, {"frame": 35, "op": "undo"},
        ]
        state = run("prepared_tree_" + renderer, actions=actions,
                    extra=("--lua", "--no-dynamic-overlay", "--preview-renderer", renderer))
        before, playing, later, paused, rebuilt = [e for e in state["events"] if e["op"] == "preview-checkpoint"]
        assert all(e["renderer"] == renderer for e in (before, playing, later, paused, rebuilt))
        assert before["imageHash"] != idle["imageHash"], "Lua foreground was not drawn"
        assert playing["hasFrame"] and later["time"] != playing["time"], "SFX did not advance"
        assert paused["hasFrame"] and paused["imageHash"] != before["imageHash"]
        assert all(e["synchronousRenders"] == before["synchronousRenders"] for e in (playing, later, paused))
        assert rebuilt["synchronousRenders"] > paused["synchronousRenders"]
        assert rebuilt["hasFrame"] and rebuilt["imageHash"] == paused["imageHash"], "cached paint differs from a full scene render"

    print("first UI frame ms:", ordinary["firstFrameMs"])
    print("timings:", replay["sfxTimings"])
    print("PASS native-only backend, stop, node cancellation, lazy startup, visible native overlay, timeline pause, unchanged prefab")


if __name__ == "__main__":
    main()
