"""Exercise DX font maintenance and the six temporary font-size levels in ImGui."""

import argparse
import os
from PIL import Image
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


def test_scheme_samples(exe, root, fixture):
    config = root / "JX3Native/ui/Scheme/Elem/Font.ini"
    original = config.read_bytes()
    def open_panel():
        return (hover_click(4,"menu-tools") + hover_click(10,"dx-font-schemes")
                + [act(17,"wait",ms=900)] + hover_click(23,"dx-font-row:7"))
    def sample(name, actions):
        end = max(a["frame"] for a in actions)
        report, before, after = label.run(exe, name, actions +
            [act(end+3,"wait",ms=300),act(end+9,"font-sample-checkpoint")], data=fixture)
        assert before == after and config.read_bytes() == original and not report["dirty"]
        rect = tuple(round(v) for v in report["controls"]["dx-font-sample"])
        with Image.open(ui.OUT / (name + ".png")) as shot:
            pixels = shot.convert("RGB").crop(rect)
        state = next(e for e in report["events"] if e["op"]=="font-sample-checkpoint")
        return pixels, state
    def colored_box(image, channel):
        pixels = image.convert("RGBA")
        raw = getattr(pixels,"get_flattened_data",pixels.getdata)()
        mask = Image.new("L",pixels.size)
        mask.putdata([255 if p[channel]>=160 and all(p[c]<90 for c in range(3) if c!=channel) and p[3]>=128
                      else 0 for p in raw])
        return mask.getbbox()
    actions = open_panel() + ui.text_edit(31,"dx-font-sample-text","MMMM")
    pixels, state = sample("dx_scheme_sample",actions + [label.capture(41,"dx_scheme_canvas")])
    assert state["ready"] and state["text"]=="MMMM" and not state["missing"], state
    with Image.open(ui.OUT / "dx_scheme_canvas_pixels.png") as canvas:
        for channel in range(3):
            a, b = colored_box(pixels,channel), colored_box(canvas,channel)
            assert a and b and abs((a[2]-a[0]) - (b[2]-b[0])) <= 3, (a,b,channel)
    fast = actions + hover_click(41,"dx-font-row:0") + hover_click(45,"dx-font-row:7")
    final, state = sample("dx_scheme_rapid_switch", fast)
    assert state["ready"] and all(colored_box(final,c) == colored_box(pixels,c) for c in range(3))
    normal = colored_box(pixels,0)
    edits = actions + hover_click(42,"dx-font-edit") + ui.text_edit(50,"dx-font-scale","1.5")
    bigger, state = sample("dx_scheme_sample_draft", edits + hover_click(64,"dx-font-sample-light"))
    box = colored_box(bigger,0)
    assert state["ready"] and box and (box[2]-box[0]) > 1.4*(normal[2]-normal[0])
    assert bigger.getpixel((1,1)) == (242,242,242) and pixels.getpixel((1,1)) == (32,37,43)
    effects = actions + hover_click(42,"dx-font-edit") + ui.text_edit(50,"dx-font-outline-width","0")
    effects += ui.text_edit(60,"dx-font-shadow-size","0")
    plain, state = sample("dx_scheme_sample_effects", effects)
    assert state["ready"] and colored_box(plain,0) and not colored_box(plain,1) and not colored_box(plain,2)
    restored, _ = sample("dx_scheme_sample_cancel",edits + hover_click(64,"dx-font-cancel"))
    assert colored_box(restored,0) == normal
    _, state = sample("dx_scheme_missing_glyph",open_panel() + ui.text_edit(31,"dx-font-sample-text","龘M"))
    assert "龘" in state["missing"], state
    # Project and font are disposable copies created by label.setup.
    (ui.PROJECT / "assets/Fonts/Caption.ttf").unlink()
    _, state = sample("dx_scheme_missing_file", open_panel())
    assert "Caption.ttf" in state["errorText"] and not state["ready"], state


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
        test_scheme_samples(args.exe.resolve(), root, fixture)


if __name__ == "__main__":
    main()
