"""Check ToggleObject visibility when editing Is Checked in DX and VK."""
import argparse
import json
import os
from copy import deepcopy
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click


CHECKED = "_N$isChecked"


def fixture():
    data = [
        {"__type__": "cc.Prefab", "data": ui.ref(1)},
        ui.node("ToggleSelect", components=(2, 3), children=(4, 5)),
        {"__type__": "cc.Toggle", "node": ui.ref(1), "_enabled": True,
         CHECKED: False, "checkMark": None},
        {"__type__": "cc.ToggleObject", "node": ui.ref(1), "_enabled": True,
         "_toggle": ui.ref(2), "activateList": [ui.ref(4)], "deactivateList": [ui.ref(5)]},
        ui.node("Checked", parent=1, components=(6,), active=False),
        ui.node("Unchecked", parent=1, components=(7,), active=False),
        ui.label(4, "Checked"),
        ui.label(5, "Unchecked"),
    ]
    return data


def action(frame, op, **fields):
    return dict(frame=frame, op=op, **fields)


def check_project(exe, name, folder, profile):
    ui.PROJECT = ui.OUT / "Tools/CocosCreator" / folder
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    (ui.PROJECT / "project.json").write_text(json.dumps(profile), encoding="utf-8")
    data = fixture()
    checkbox = f"2:/{CHECKED}"
    actions = [action(3, "tree-checkpoint")] + hover_click(6, "1:section")
    actions += hover_click(12, checkbox) + [action(17, "tree-checkpoint")]
    actions += hover_click(22, checkbox) + [action(27, "tree-checkpoint")]
    actions += [action(32, "undo"), action(37, "tree-checkpoint"),
                action(42, "redo"), action(47, "tree-checkpoint")]
    report, before, after = ui.run(exe, name, actions, data=data, frames=55)

    assert before == after, name
    checkpoints = [event for event in report["events"] if event["op"] == "tree-checkpoint"]
    expected = deepcopy(data)
    for phase, checked, checkpoint in zip(
        ("initial", "checked", "unchecked", "undo", "redo"),
        (False, True, False, True, False), checkpoints, strict=True,
    ):
        expected[2][CHECKED] = checked
        assert checkpoint["document"] == expected, (name, phase)
        visibility = checkpoint["tree"]["previewVisible"]
        assert (visibility["4"], visibility["5"]) == (checked, not checked), (name, phase, visibility)

    initial, checked, unchecked, undo, redo = (item["imageHash"] for item in checkpoints)
    assert initial == unchecked == redo and checked == undo and checked != initial, name


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_toggle_visibility"
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")
    profile = {"version": "2.4.9"}
    check_project(args.exe, "dx_toggle_visibility", "project_hd", {**profile, "ui_solution": "hd"})
    check_project(args.exe, "vk_toggle_visibility", "project", profile)
    print("PASS DX and VK ToggleObject preview visibility and edit history")


if __name__ == "__main__":
    main()
