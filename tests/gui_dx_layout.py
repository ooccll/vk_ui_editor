"""Exercise DX Layout Inspector controls and serialized settings."""
import argparse
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_add_component import choose, open_menu
from gui_ai_commands import action
from gui_list_view import hover_click
from layout_component_parity import fixture


def test_cell_margin(exe, scroll, spacing_x, mode_x):
    component_type = "cc.LayoutCellMargin"
    fields = tuple("_N$margin" + side for side in ("Left", "Right", "Top", "Bottom"))
    data = fixture(1)
    added, before, after = ui.run(exe, "dx_cell_margin_add", choose(component_type, start=8),
                                  data=data, inspect=2, frames=35)
    assert before == after and added["dirty"]
    margin = added["document"][5]
    assert data[2]["_components"] == [] and added["document"][2]["_components"] == [ui.ref(5)]
    assert margin["__type__"] == component_type and margin["node"] == ui.ref(2) and margin["_enabled"]
    assert [margin[key] for key in fields] == [0] * 4
    assert {"5:/" + key for key in fields} <= added["controls"].keys()

    steps = [scroll] + ui.text_edit(11, "5:/" + fields[0], "14.5") + [action(24, "save")]
    edited, _, after = ui.run(exe, "dx_cell_margin_save", steps, data=added["document"], inspect=2, frames=34)
    saved = json.loads(after)
    assert saved[5][fields[0]] == 14.5 and not edited["dirty"]
    assert [saved[5][key] for key in fields[1:]] == [0] * 3

    invalid, before, after = ui.run(exe, "dx_cell_margin_invalid",
        [scroll] + ui.text_edit(11, "5:/" + fields[0], "-1"), data=saved, inspect=2, frames=24)
    assert invalid["document"][5][fields[0]] == 14.5 and before == after and invalid["error"]

    duplicate, before, after = ui.run(exe, "dx_cell_margin_single_instance", choose(component_type, start=8),
                                      data=saved, inspect=2, frames=35)
    assert duplicate["document"][2]["_components"] == [ui.ref(5)] and before == after and not duplicate["dirty"]

    saved[4]["_N$spacingModeX"] = 1
    spacing, before, after = ui.run(exe, "dx_cell_margin_fixed_spacing", [scroll], data=saved, frames=14)
    assert before == after and not spacing["dirty"]
    assert spacing["propertyLabels"][mode_x + ":locked"] == "true"
    assert spacing_x + ":locked" not in spacing["propertyLabels"]
    saved[5]["_enabled"] = False
    spacing, _, _ = ui.run(exe, "dx_disabled_cell_margin", [scroll], data=saved, frames=14)
    assert spacing["propertyLabels"][spacing_x + ":locked"] == "true"
    assert mode_x + ":locked" not in spacing["propertyLabels"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    with TemporaryDirectory(prefix="dx_layout_inspector_") as directory:
        ui.OUT = Path(directory)
        os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
        os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")

        def open_project(dx):
            root = ui.OUT / "Tools/CocosCreator" / ("project_hd" if dx else "project")
            ui.PREFABS = root / "assets/Fixtures"
            ui.PREFABS.mkdir(parents=True, exist_ok=True)
            settings = {"version": "2.4.9"}
            if dx:
                settings["ui_solution"] = "hd"
            (root / "project.json").write_text(json.dumps(settings), encoding="utf-8")

        horizontal = "4:/_N$horizontalDirection"
        mode_x = "4:/_N$spacingModeX"
        mode_y = "4:/_N$spacingModeY"
        spacing_x = "4:/_N$spacingX"
        scale = "4:/_N$affectedByScale"
        scroll = action(4, "scroll", y=1200)
        open_project(True)
        data = fixture(1)
        idle, before, after = ui.run(exe, "dx_layout_legacy_defaults", [scroll], data=data, frames=14)
        assert before == after and not idle["dirty"]
        assert {horizontal, mode_x, spacing_x} <= idle["controls"].keys()
        assert mode_y not in idle["controls"] and scale not in idle["controls"]
        assert idle["propertyLabels"][mode_x + ":value"] == "FIXED"

        steps = [scroll] + hover_click(11, horizontal) + hover_click(17, horizontal + ":option:CENTER")
        steps += hover_click(24, mode_x) + hover_click(31, mode_x + ":option:SPACE_AROUND")
        steps += [action(37, "save")]
        edited, _, saved = ui.run(exe, "dx_layout_edit_and_save", steps, data=data, frames=46)
        layout = json.loads(saved)[4]
        assert layout["_N$horizontalDirection"] == 2 and layout["_N$spacingModeX"] == 1
        assert layout["_N$spacingX"] == 5
        assert edited["propertyLabels"][spacing_x + ":locked"] == "true"

        vertical, _, _ = ui.run(exe, "dx_layout_vertical_fields", [scroll], data=fixture(2), frames=14)
        assert mode_y in vertical["controls"] and mode_x not in vertical["controls"]
        grid, _, _ = ui.run(exe, "dx_layout_grid_fields", [scroll], data=fixture(3), frames=14)
        assert {mode_x, mode_y} <= grid["controls"].keys()

        add = ui.node("AddLayout")
        prefab = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, add]
        steps = hover_click(8, "component-add") + ui.text_edit(16, "component-search", "cc.Layout", enter=False)
        steps += hover_click(26, "component-choice:cc.Layout") + [action(32, "tree-checkpoint")]
        created, _, _ = ui.run(exe, "dx_layout_new_component_defaults", steps, data=prefab, frames=39)
        layout = next(item for item in created["document"] if item["__type__"] == "cc.Layout")
        assert layout["_N$spacingModeX"] == layout["_N$spacingModeY"] == 0

        test_cell_margin(exe, scroll, spacing_x, mode_x)

        open_project(False)
        vk, before, after = ui.run(exe, "vk_layout_existing_fields", [scroll], data=json.loads(saved), frames=14)
        assert before == after and scale in vk["controls"]
        assert mode_x not in vk["controls"] and mode_y not in vk["controls"]
        search = open_menu() + ui.text_edit(8, "component-search", "Layout Cell Margin", enter=False)
        vk, before, after = ui.run(exe, "vk_no_cell_margin", search, data=fixture(1), inspect=2, frames=24)
        assert before == after and "component-search" in vk["controls"]
        assert "component-choice:cc.LayoutCellMargin" not in vk["controls"]


if __name__ == "__main__":
    main()
