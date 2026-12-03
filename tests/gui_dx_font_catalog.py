"""Exercise DX font maintenance and the six temporary font-size levels in ImGui."""

import argparse
import os
from pathlib import Path
from tempfile import TemporaryDirectory

import gui_dx_label as label
import gui_inspector_edit as ui
from gui_dx_button import act, fixture as button_fixture
from gui_list_view import hover_click


def level(frame, value):
    return (hover_click(frame, "menu-view") + hover_click(frame + 4, "dx-font-size-menu")
            + hover_click(frame + 8, f"dx-font-size:{value}"))


def test_preview(exe, fixture, case):
    actions = [label.capture(5, case + "_original")]
    actions += level(9, -2) + [label.capture(21, case + "_smaller")]
    actions += level(25, 3) + [label.capture(37, case + "_larger"), act(39, "save")]
    actions += level(43, 0) + [label.capture(55, case + "_restored")]
    report, before, after = label.run(exe, case, actions, data=fixture)
    width = lambda name: label.text_width(case + "_" + name)
    assert 0 < width("smaller") < width("original") < width("larger"), report["events"]
    assert width("restored") == width("original")
    assert not report["dirty"] and before == after and report["document"] == fixture


def test_maintenance(exe, root, fixture):
    start = hover_click(4, "menu-tools") + hover_click(10, "dx-font-schemes") + [act(17, "wait", ms=950)]
    actions = start + hover_click(21, "dx-font-row:7") + hover_click(27, "dx-font-copy")
    actions += hover_click(33, "dx-font-save") + [act(41, "wait", ms=950)]
    report, before, after = label.run(exe, "dx_font_catalog_copy", actions, data=fixture)
    font_ini = root / "JX3Native/ui/Scheme/Elem/Font.ini"
    assert "[8]\nName=标题 副本" in font_ini.read_bytes().decode("gb18030").replace("\r\n", "\n")
    assert "dx-font-row:8" in report["controls"] and before == after and not report["dirty"]

    actions = start + hover_click(21, "dx-font-row:8") + hover_click(27, "dx-font-remove")
    actions += hover_click(34, "dx-font-save") + [act(41, "wait", ms=950)]
    report, before, after = label.run(exe, "dx_font_catalog_remove", actions, data=fixture)
    assert "[8]" not in font_ini.read_bytes().decode("gb18030")
    assert "dx-font-row:8" not in report["controls"] and before == after and not report["dirty"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--creator-project", type=Path, required=True)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="dx-font-catalog-gui-") as temp:
        root = Path(temp)
        label.setup(root, args.creator_project)
        os.environ["LOCALAPPDATA"] = str(root / "app-data")
        os.environ["PREFAB_TEST_DISABLE_SFX_WARMUP"] = "1"
        fixture = label.fixture()
        fixture[label.EXT]["fontSchemeId"] = 7
        test_preview(args.exe.resolve(), fixture, "dx_font_size_label")

        button = button_fixture()
        button[2].update(labelTransTarget=ui.ref(3), normalFontSchemeId=7)
        button[4].update({"_N$string": "MMMM", "_string": "MMMM", "_N$file": {"__uuid__": label.FONT_UUID}})
        test_preview(args.exe.resolve(), button, "dx_font_size_button_label")
        test_maintenance(args.exe.resolve(), root, fixture)


if __name__ == "__main__":
    main()
