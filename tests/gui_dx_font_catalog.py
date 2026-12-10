"""Exercise DX font maintenance and the six temporary font-size levels in ImGui."""

import argparse
import json
import os
from copy import deepcopy
from pathlib import Path
from tempfile import TemporaryDirectory

from PIL import Image

import gui_dx_label as label
import gui_inspector_edit as ui
from gui_ai_commands import values
from gui_ai_node_query import query
from gui_dx_button import act, fixture as button_fixture
from gui_list_view import hover_click


def level(frame, value):
    return (hover_click(frame, "menu-view") + hover_click(frame + 4, "dx-font-size-menu")
            + hover_click(frame + 8, f"dx-font-size:{value}"))


def test_preview(exe, fixture, case, label_id, world_scales):
    def check_layout(frame):
        scope = [{"field": "id", "op": "exact", "value": node_id} for node_id in world_scales]
        return query(frame, {"select": {"any": scope}, "include": ["textMetrics", "layoutSources"],
                             "maxResponseBytes": 65536})

    actions = [act(3, "ai-test-begin"), label.capture(5, case + "_original"), check_layout(7)]
    actions += level(9, -2) + [label.capture(21, case + "_smaller"), check_layout(23)]
    actions += level(25, 3) + [label.capture(37, case + "_larger"), check_layout(38), act(39, "ai-test-end"),
                               act(41, "save")]
    actions += level(46, 0) + [label.capture(58, case + "_restored"), act(59, "ai-test-begin"),
                               check_layout(61), act(62, "ai-test-end")]
    report, before, after = label.run(exe, case, actions, data=fixture)
    width = lambda name: label.text_width(case + "_" + name)
    assert 0 < width("smaller") < width("original") < width("larger"), report["events"]
    assert width("restored") == width("original")
    measurements = values(report)
    assert len(measurements) == 4 and all(m["ok"] for m in measurements), measurements
    for measured, expected_size in zip(measurements, (72, 69, 77, 72)):
        nodes = {node["id"]: node for node in measured["nodes"]}
        metrics = nodes[label_id]["textMetrics"]["components"][0]
        assert metrics["actualFontSize"] == expected_size, metrics
        for node_id, (x, y) in world_scales.items():
            transform = nodes[node_id]["layoutSources"]["transform"]
            assert transform["worldScale"] == {"x": x, "y": y}, transform
    assert not report["dirty"] and before == after and report["document"] == fixture


def test_scaled_previews(exe, root, fixture):
    font_ini = root / "JX3Native/ui/Scheme/Elem/Font.ini"
    original = font_ini.read_bytes()
    font_ini.write_bytes(original.replace(b"Color=red\n", b"Color=red\nFontScale=1.5\n", 1))
    try:
        scaled = [dict(obj) for obj in fixture]
        scaled[0]["data"] = ui.ref(4)
        scaled[1].update(_parent=ui.ref(4), _children=[ui.ref(5)])
        scaled[1]["_trs"] = ui.node("Transform")["_trs"]
        scaled[1]["_trs"]["array"][7:9] = [1.25, 0.75]
        scaled.extend([ui.node("Root", children=(1, 6)), ui.node("Child", parent=1),
                       ui.node("Sibling", parent=4)])
        test_preview(exe, scaled, "dx_font_size_label", 1, {1: (1.25, 0.75), 5: (1.25, 0.75), 6: (1, 1)})

        button = button_fixture()
        button[2].update(labelTransTarget=ui.ref(3), normalFontSchemeId=7)
        button[4].update({"_N$string": "MMMM", "_string": "MMMM", "_N$file": {"__uuid__": label.FONT_UUID}})
        test_preview(exe, button, "dx_font_size_button_label", 3, {3: (1, 1)})
    finally:
        font_ini.write_bytes(original)


def test_maintenance(exe, root, fixture):
    actions = [act(3, "scroll", y=1500)] + hover_click(8, label.FONT_SCHEME + ":choose")
    actions += [act(17, "wait", ms=950)] + hover_click(27, "dx-font-copy")
    actions += hover_click(33, "dx-font-save") + [act(41, "wait", ms=950)]
    actions += [act(45, "layout-checkpoint"), act(46, "tree-checkpoint")]
    actions += hover_click(51, "dx-font-apply") + [act(57, "save")]
    report, _, after = label.run(exe, "dx_font_catalog_copy", actions, data=fixture)
    font_ini = root / "JX3Native/ui/Scheme/Elem/Font.ini"
    assert "[8]\nName=标题 副本" in font_ini.read_bytes().decode("gb18030").replace("\r\n", "\n")
    selected = next(e["controls"] for e in report["events"] if e["op"] == "layout-checkpoint")
    assert "dx-font-selected:8" in selected and "dx-font-row:8" in selected
    unchanged = next(e for e in report["events"] if e["op"] == "tree-checkpoint")
    assert unchanged["document"] == fixture and not unchanged["dirty"]
    assert json.loads(after)[label.EXT]["fontSchemeId"] == 8 and not report["dirty"]

    start = hover_click(4, "menu-tools") + hover_click(10, "dx-font-schemes") + [act(17, "wait", ms=950)]
    actions = start + hover_click(21, "dx-font-row:8") + hover_click(27, "dx-font-remove")
    actions += hover_click(34, "dx-font-save") + [act(41, "wait", ms=950)]
    report, before, after = label.run(exe, "dx_font_catalog_remove", actions, data=fixture)
    assert "[8]" not in font_ini.read_bytes().decode("gb18030")
    assert "dx-font-row:8" not in report["controls"] and before == after and not report["dirty"]


def test_picker(exe, root, fixture):
    folder = root / "JX3Native/ui/Scheme/Elem"
    configs = [folder / "Font.ini", folder / "Color.txt"]
    original = [file.read_bytes() for file in configs]
    data = deepcopy(fixture)
    second = len(data)
    data[1]["_children"] = [ui.ref(second)]
    data.extend([ui.node("Other caption", parent=1, components=(second + 1, second + 2)),
                 ui.label(second, "Other caption"), {**data[label.EXT], "node": ui.ref(second)}])
    actions = [act(3, "scroll", y=1500)] + hover_click(8, label.FONT_SCHEME + ":choose")
    actions += [act(13, "wait", ms=950), act(17, "layout-checkpoint")]
    actions += hover_click(22, "dx-font-row:0") + [act(27, "layout-checkpoint"), act(28, "tree-checkpoint")]
    actions += [act(30, "inspect", id=second)]
    actions += hover_click(32, "dx-font-apply") + [act(38, "save")]
    report, _, after = label.run(exe, "dx_font_catalog_pick", actions, data=data)
    opened, selected = [e["controls"] for e in report["events"] if e["op"] == "layout-checkpoint"]
    assert "dx-font-selected:7" in opened and "dx-font-selected:0" in selected
    browsed = next(e["document"] for e in report["events"] if e["op"] == "tree-checkpoint")
    assert browsed == data
    data[label.EXT]["fontSchemeId"] = 0
    assert report["document"] == json.loads(after) == data and not report["dirty"] and not report["error"]
    assert [file.read_bytes() for file in configs] == original


def test_color_reload(exe, root, fixture):
    color_table = root / "JX3Native/ui/Scheme/Elem/Color.txt"
    original = color_table.read_bytes()
    header, *rows = original.decode("utf-8").splitlines()
    blue_index = next(index for index, row in enumerate(rows) if row.startswith("blue\t"))
    reordered = "\n".join((header, rows.pop(blue_index), *rows, ""))
    data = deepcopy(fixture)
    data[label.EXT]["fontSchemeColorName"] = "gold"
    second = len(data)
    data[1]["_children"] = [ui.ref(second)]
    data.extend([ui.node("Other caption", parent=1, components=(second + 1, second + 2)),
                 ui.label(second, "Other caption"), {**data[label.EXT], "node": ui.ref(second)}])
    actions = [act(3, "scroll", y=1500)] + hover_click(8, label.COLOR_SCHEME + ":choose")
    actions += [act(13, "wait", ms=950)] + hover_click(23, "dx-font-color-row:blue")
    actions += [act(28, "layout-checkpoint"), act(30, "external-write-text", path=str(color_table), text=reordered)]
    actions += hover_click(36, "dx-font-reload") + [act(41, "wait", ms=950), act(46, "layout-checkpoint")]
    actions += [act(49, "inspect", id=second)] + hover_click(53, "dx-font-use-color") + [act(60, "save")]
    try:
        report, _, after = label.run(exe, "dx_color_reload_by_name", actions, data=data)
        before_reload, after_reload = [event["controls"] for event in report["events"] if event["op"] == "layout-checkpoint"]
        assert "dx-font-selected-color:blue" in before_reload and "dx-font-selected-color:blue" in after_reload
        assert before_reload["dx-font-color-row:blue"] == before_reload[f"dx-font-row:{blue_index}"]
        assert after_reload["dx-font-color-row:blue"] == after_reload["dx-font-row:0"]
        data[label.EXT]["fontSchemeColorName"] = "blue"
        assert report["document"] == json.loads(after) == data and not report["dirty"] and not report["error"]
        assert color_table.read_text(encoding="utf-8") == reordered
    finally:
        color_table.write_bytes(original)


def test_color_copy(exe, root, fixture):
    color_table = root / "JX3Native/ui/Scheme/Elem/Color.txt"
    original = color_table.read_bytes()
    data = deepcopy(fixture)
    data[label.EXT]["fontSchemeColorName"] = "gold"
    actions = [act(3, "scroll", y=1500)] + hover_click(8, label.COLOR_SCHEME + ":choose")
    actions += [act(13, "wait", ms=950)] + hover_click(23, "dx-font-copy")
    actions += ui.text_edit(30, "dx-font-hex", "#AA33DZ", enter=False)
    actions += hover_click(40, "dx-font-save") + [act(46, "layout-checkpoint")]
    actions += ui.text_edit(50, "dx-font-hex", "#AA33DD", enter=False)
    actions += hover_click(60, "dx-font-save") + [act(67, "wait", ms=950), act(73, "tree-checkpoint")]
    actions += hover_click(78, "dx-font-use-color") + [act(85, "save")]
    try:
        report, _, after = label.run(exe, "dx_color_copy_and_apply", actions, data=data)
        invalid_hex = next(event for event in report["events"] if event["op"] == "layout-checkpoint")
        assert "dx-font-cancel" in invalid_hex["controls"]
        saved_color = next(event for event in report["events"] if event["op"] == "tree-checkpoint")
        assert saved_color["document"] == data and not saved_color["dirty"]
        rows = color_table.read_text(encoding="utf-8").splitlines()
        assert "gold\t255\t255\t0" in rows and "gold 副本\t170\t51\t221" in rows
        data[label.EXT]["fontSchemeColorName"] = "gold 副本"
        assert report["document"] == json.loads(after) == data and not report["dirty"] and not report["error"]
    finally:
        color_table.write_bytes(original)


def test_close_and_footer(exe, root, fixture):
    config = root / "JX3Native/ui/Scheme/Elem/Font.ini"
    original = config.read_bytes()
    actions = [act(3, "scroll", y=1500)] + hover_click(8, label.FONT_SCHEME + ":choose")
    actions += [act(17, "wait", ms=950), act(21, "layout-checkpoint")]
    actions += hover_click(24, "dx-font-edit") + [act(28, "wait", ms=350)]
    actions += hover_click(33, "dx-font-outline-enabled")
    actions += hover_click(40, "dx-font-title-close") + [act(46, "layout-checkpoint")]
    actions += hover_click(50, "dx-font-discard-title-close") + [act(54, "layout-checkpoint"), act(57, "wait", ms=250)]
    actions += hover_click(60, "dx-font-text-color-manage") + [act(65, "layout-checkpoint")]
    actions += hover_click(69, "dx-font-title-close") + [act(74, "layout-checkpoint")]
    actions += hover_click(78, "dx-font-title-close") + [act(84, "layout-checkpoint")]
    actions += hover_click(88, "dx-font-discard-edit") + [act(93, "layout-checkpoint")]
    actions += hover_click(97, label.FONT_SCHEME + ":choose") + [act(105, "wait", ms=950)]
    actions += hover_click(111, "dx-font-title-close") + [act(116, "layout-checkpoint")]
    report, before, after = label.run(exe, "dx_font_catalog_close", actions, data=fixture)
    opened, guarded, kept, colors, returned, prompted, discarded, closed = (
        event["controls"] for event in report["events"] if event["op"] == "layout-checkpoint"
    )

    def check_footer(controls, title_close, keys):
        assert all(key in controls for key in (title_close, *keys)), sorted(controls)
        buttons = [controls[key] for key in keys]
        assert all(button[1] == buttons[0][1] for button in buttons), buttons
        assert all(0 <= right[0] - left[2] <= 16 for left, right in zip(buttons, buttons[1:])), buttons
        close = controls[title_close]
        assert abs(buttons[-1][2] - close[2]) <= 2 * (close[2] - close[0]), (buttons, close)

    check_footer(opened, "dx-font-title-close", ("dx-font-reload", "dx-font-close", "dx-font-apply"))
    check_footer(guarded, "dx-font-discard-title-close", ("dx-font-continue-edit", "dx-font-discard-edit"))
    check_footer(kept, "dx-font-title-close", ("dx-font-reload", "dx-font-close", "dx-font-cancel", "dx-font-save"))
    check_footer(colors, "dx-font-title-close", ("dx-font-reload", "dx-font-close", "dx-font-remove", "dx-font-use-color"))
    assert "dx-font-discard-title-close" not in kept and "dx-font-save" in returned
    assert "dx-font-discard-edit" in prompted
    assert all("dx-font-title-close" not in state for state in (discarded, closed))
    assert before == after and not report["dirty"] and config.read_bytes() == original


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
    def colored_box(image, *channels):
        pixels = image.convert("RGBA")
        raw = getattr(pixels,"get_flattened_data",pixels.getdata)()
        mask = Image.new("L",pixels.size)
        mask.putdata([255 if p[3] >= 128 and all(p[c] >= 160 if c in channels else p[c] < 90 for c in range(3))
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
    toggles = actions + hover_click(42, "dx-font-edit")
    toggles += hover_click(50, "dx-font-outline-enabled") + hover_click(55, "dx-font-shadow-enabled")
    toggles += hover_click(60, "dx-font-outline-enabled") + hover_click(65, "dx-font-shadow-enabled")
    restored_effects, state = sample("dx_scheme_sample_restored_effects", toggles)
    assert state["ready"] and all(colored_box(restored_effects, c) == colored_box(pixels, c) for c in range(3))
    choices = actions + hover_click(42, "dx-font-edit") + hover_click(50, "dx-font-resource")
    choices += ui.text_edit(57, "dx-font-resource-search", "Caption.ttf", enter=False)
    choices += hover_click(66, "dx-font-resource-option:0") + hover_click(75, "dx-font-text-color")
    choices += ui.text_edit(82, "dx-font-search", "#ffff00", enter=False)
    choices += hover_click(91, "dx-font-color-row:gold") + hover_click(97, "dx-font-use-color")
    gold, state = sample("dx_scheme_sample_named_color", choices)
    assert state["ready"] and colored_box(gold, 0, 1)
    managed = edits + hover_click(63, "dx-font-text-color-manage")
    managed += ui.text_edit(71, "dx-font-search", "#ffff00", enter=False)
    managed += hover_click(81, "dx-font-color-row:gold") + hover_click(89, "dx-font-use-color")
    returned, state = sample("dx_scheme_sample_color_manager", managed)
    returned_box = colored_box(returned, 0, 1)
    assert state["ready"] and returned_box and (returned_box[2] - returned_box[0]) > 1.4 * (normal[2] - normal[0])
    restored, _ = sample("dx_scheme_sample_cancel",edits + hover_click(64,"dx-font-cancel"))
    assert colored_box(restored,0) == normal
    for case, scale in (("zero", "0"), ("negative", "-1"), ("nonfinite", "1e999")):
        invalid = actions + hover_click(42, "dx-font-edit") + ui.text_edit(50, "dx-font-scale", scale)
        _, state = sample(f"dx_scheme_invalid_{case}", invalid + hover_click(64, "dx-font-save"))
        assert not state["ready"] and "缩放" in state["errorText"], state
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
        os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
        os.environ["PREFAB_TEST_DISABLE_SFX_WARMUP"] = "1"
        fixture = label.fixture()
        fixture[label.EXT]["fontSchemeId"] = 7
        test_scaled_previews(args.exe.resolve(), root, fixture)
        test_picker(args.exe.resolve(), root, fixture)
        test_color_reload(args.exe.resolve(), root, fixture)
        test_color_copy(args.exe.resolve(), root, fixture)
        test_close_and_footer(args.exe.resolve(), root, fixture)
        test_maintenance(args.exe.resolve(), root, fixture)
        test_scheme_samples(args.exe.resolve(), root, fixture)


if __name__ == "__main__":
    main()
