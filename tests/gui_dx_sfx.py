"""Preview a DX SFX from the shared client's 新特效 directory on the canvas and in the picker."""
import argparse
import json
from pathlib import Path

import gui_inspector_edit as ui
import gui_workspace_tabs as tabs


PSS = r"data\source\other\新特效\其他\Pss\G_勾01.pss"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--client", help="Override the editor's shared client directory")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_dx_sfx"
    ui.PROJECT = ui.OUT / "Tools/CocosCreator/project_hd"
    ui.PREFABS = ui.PROJECT / "assets/Fixtures"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    (ui.PROJECT / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}')
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Canvas", children=(2,)),
            ui.node("Effect", parent=1, components=(3,), active=False),
            {"__type__": "cc.SFX", "node": ui.ref(2), "_enabled": True, "pssPath": PSS,
             "loop": False, "z": .5, "isPerspective": False}]
    data[2]["_contentSize"].update(width=0, height=0)

    def run(name, actions, frames):
        report, before, after = ui.run(args.exe, name, actions, data=data, frames=frames,
                                      extra=("--sfx-root", args.client) if args.client else ())
        assert before == after and not report["dirty"]
        assert not report["sfx"]["error"], report["sfx"]
        return report

    select = [{"frame": 4, "op": "inspect", "id": 2},
              {"frame": 6, "op": "wait-directory-refresh", "controls": ["3:sfx-time"]}]
    timeline = select + [{"frame": 8, "op": "preview-checkpoint"}] + ui.click(9, "3:sfx-play") + [
        {"frame": 13, "op": "wait", "ms": 1000}, {"frame": 17, "op": "preview-checkpoint"},
        {"frame": 19, "op": "click", "target": "3:sfx-time", "x": .3},
        {"frame": 20, "op": "release", "target": "3:sfx-time", "x": .3},
        {"frame": 23, "op": "wait", "ms": 1200}, {"frame": 26, "op": "preview-checkpoint"},
        {"frame": 28, "op": "inspect", "id": 1}]
    canvas = run("canvas", timeline, 34)
    idle, playing, sampled = [e for e in canvas["events"] if e["op"] == "preview-checkpoint"]
    assert playing["hasFrame"] and playing["time"] > 0
    assert sampled["time"] > 0 and sampled["hasFrame"] and sampled["imageHash"] != idle["imageHash"]
    assert canvas["imageHash"] == idle["imageHash"] and not canvas["sfx"]["hasFrame"]
    assert canvas["sfx"]["selectedId"] == -1 and not canvas["sfx"]["playing"]
    assert len(canvas["sfxEngines"]) == 1 and canvas["sfxEngines"][0]["launches"] == 1

    opened = select + ui.click(9, "3:/pssPath:choose") + [
        {"frame": 12, "op": "wait-directory-refresh", "controls": ["pss:time", "pss:dir:新特效/其他/Pss"]},
        {"frame": 15, "op": "wait", "ms": 600}]
    picker = run("picker", opened, 20)["pssPicker"]
    assert Path(picker["pending"]) == Path(PSS) and picker["canConfirm"]
    assert picker["hasFrame"] and not picker["error"], picker

    tabs.OUT = ui.OUT
    state = ui.OUT / "session.json"
    state.write_text(json.dumps({"version": 2, "active_workspace": 1, "workspaces": [
        {"id": 1, "prefab_root": str(ui.PREFABS), "current": str(ui.PREFABS / "Working.prefab"),
         "selected": 2, "inspector": True}]}), encoding="utf-8")
    restored = tabs.run(args.exe, "restored", [{"frame": 3, "op": "wait-directory-refresh",
                        "controls": ["3:sfx-time"]}], state=state, restore=True, reset=False,
                        extra=["--startup-shot"] + (["--sfx-root", args.client] if args.client else []))
    assert restored["sfx"]["selectedId"] == 2 and restored["sfx"]["prepared"] and not restored["sfx"]["requested"]


if __name__ == "__main__":
    main()
