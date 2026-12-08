"""Exercise DX RichText sizing through the Inspector and preview layout."""
import argparse
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_ai_commands import action
from gui_list_view import hover_click


MODE = "2:/richTextSizeMode"
WIDTH = "_N$maxWidth"


def fixture(width_field=WIDTH, width=0):
    return [
        {"__type__": "cc.Prefab", "data": ui.ref(1)},
        ui.node("RichText", components=(2,)),
        {"__type__": "cc.RichText", "node": ui.ref(1), "_enabled": True,
         "_N$string": "AAAA AAAA AAAA", "_N$fontSize": 20, "_N$lineHeight": 24,
         "_isSystemFontUsed": True, "_fontFamily": "Arial", width_field: width},
    ]


def project(root, dx):
    project_root = root / "Tools/CocosCreator" / ("project_hd" if dx else "project")
    fixtures = project_root / "assets/Fixtures"
    fixtures.mkdir(parents=True)
    settings = {"version": "2.4.9"}
    if dx:
        settings["ui_solution"] = "hd"
    (project_root / "project.json").write_text(json.dumps(settings), encoding="utf-8")
    return fixtures


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    with TemporaryDirectory(prefix="dx_rich_text_") as temp:
        ui.OUT = Path(temp)
        ui.PREFABS = project(ui.OUT, True)
        os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
        os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")

        actions = [action(3, "scroll", y=400), action(7, "tree-checkpoint")]
        actions += hover_click(12, MODE) + hover_click(17, MODE + ":option:fixed")
        actions += [action(20, "tree-checkpoint"), action(21, "layout-checkpoint")]
        actions += ui.text_edit(25, "2:/" + WIDTH, "60") + [action(35, "tree-checkpoint")]
        actions += hover_click(42, MODE) + hover_click(49, MODE + ":option:natural")
        actions += [action(54, "tree-checkpoint"), action(57, "undo"),
                    action(62, "tree-checkpoint"), action(66, "save")]
        report, _, after = ui.run(exe, "mode_round_trip", actions, frames=74, data=fixture())
        first, pristine, *changes = [e for e in report["events"] if e["op"] == "tree-checkpoint"]
        assert not pristine["dirty"] and pristine["revision"] == first["revision"]
        assert pristine["document"][2] == fixture()[2]
        pending = next(e for e in report["events"] if e["op"] == "layout-checkpoint")
        assert MODE + ":hint" in pending["propertyLabels"]
        natural, fixed, reset, undone = (e["skeleton"]["transform"] for e in (first, *changes))
        assert natural["renderWidth"] > 60 and fixed["renderWidth"] == 60
        assert fixed["renderHeight"] > natural["renderHeight"]
        assert reset == natural and undone == fixed
        assert not report["dirty"] and json.loads(after)[2] == fixture(width=60)[2]

        legacy_width = "_maxWidth"
        actions = [action(3, "scroll", y=400)]
        actions += hover_click(8, MODE) + hover_click(15, MODE + ":option:natural") + [action(22, "save")]
        legacy, _, after = ui.run(exe, "legacy_storage", actions, frames=30, data=fixture(legacy_width, 90))
        assert not legacy["dirty"] and json.loads(after)[2] == fixture(legacy_width, 0)[2]

        from gui_node_multiselect import choose
        nodes = fixture(width=80)
        nodes[1]["_children"] = [ui.ref(3)]
        nodes += [ui.node("Child", parent=1, components=(4,)), fixture("_maxWidth", 0)[2]]
        nodes[4]["node"] = ui.ref(3)
        actions = (hover_click(8, "back") + hover_click(14, "inspector-toggle") +
                   choose(20, 1) + choose(26, 3, "ctrl") + hover_click(34, "multi-field") +
                   ui.text_edit(40, "multi-filter", "尺寸模式", enter=False))
        actions += (hover_click(60, "multi-option:cc.RichText:/_N$maxWidth:mode") +
                    hover_click(68, "multi-value") + hover_click(74, "multi-choice:0") +
                    hover_click(82, "multi-apply") + [action(90, "save")])
        report, _, after = ui.run(exe, "batch_natural", actions, inspect=3, frames=100, data=nodes)
        saved = json.loads(after)
        assert saved[2][WIDTH] == 0 and saved[4]["_maxWidth"] == 0

        ui.PREFABS = project(ui.OUT, False)
        actions = ui.text_edit(8, "2:/" + WIDTH, "70") + [action(19, "save")]
        vk, _, after = ui.run(exe, "vk_width", actions, frames=27, data=fixture())
        assert MODE not in vk["controls"] and json.loads(after)[2] == fixture(width=70)[2]


if __name__ == "__main__":
    main()
