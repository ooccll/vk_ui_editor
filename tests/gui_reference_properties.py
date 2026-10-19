"""Reference fields use real inspector inputs; prefab data and history stay untouched."""
import argparse
import math
from pathlib import Path
from PIL import Image

import gui_inspector_edit as ui
from gui_list_view import hover_click


def percent_edit(frame, value):
    return [{"frame": frame-1, "op": "key", "key": "ctrl", "down": True}] + ui.text_edit(frame, "reference:opacity", value)

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_reference_properties"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    image = ui.OUT / "参考图.png"
    Image.new("RGBA", (160, 90), (40, 130, 220, 200)).save(image)
    context = hover_click(8, "node:8", button=1)
    tree = hover_click(3, "back")
    create = tree + [{"frame": 6, "op": "reference-file-choice", "path": str(image)}] + context + hover_click(13, "node-create-reference")
    prefix = create + [{"frame": 18, "op": "inspect", "id": -2}]

    def run(name, actions=(), base=None, **kwargs):
        report, before, after = ui.run(args.exe, name, (prefix if base is None else base) + list(actions),
            inspect=8, frames=kwargs.pop("frames", 48), **kwargs)
        assert before == after, name + ": prefab file changed"
        assert report["document"] == ui.fixture(), name + ": prefab document changed"
        assert not report["dirty"] and not report["canUndo"] and not report["canRedo"]
        return report

    menu = run("menu_order", base=tree + context)
    controls = menu["controls"]
    order = ["node-create", "node-save-prefab", "node-create-reference", "node-create-separator", "node-copy"]
    for a, b in zip(order, order[1:]):
        assert controls[a][3] <= controls[b][1], (a, b)
    baseline = run("layout", hover_click(23, "inspector-language-zh"))
    assert baseline["selected"] == -2
    assert baseline["temporaryReferences"][0]["opacity"] == 0.5
    for a, b in (("x", "y"), ("width", "height")):
        left, right = [baseline["controls"]["reference:" + k] for k in (a, b)]
        assert left[1] == right[1] and left[2] < right[0]
    for field, label in (("position", "坐标"), ("size", "大小"), ("opacity", "透明度")):
        assert baseline["propertyLabels"][f"reference:{field}:label"] == label
    assert baseline["propertyLabels"]["reference:opacity:value"] == "50%"
    english = run("english", hover_click(23, "inspector-language-en"))
    assert english["propertyLabels"]["reference:position:label"] == "Position"
    temporary_menu = run("temporary_menu", base=create + hover_click(28, "node:-2", button=1))
    for control in ("node-create-reference", "node-reference-move-up", "node-reference-move-down", "node-delete-reference"):
        assert control in temporary_menu["controls"]
    for field, initial in (("x", 0), ("y", 0), ("width", 160), ("height", 90), ("opacity", 50)):
        target = "reference:" + field
        result = run("wheel_" + field, ui.click(23, target) + ui.wheel(27, target, 1))
        actual = result["temporaryReferences"][0][field]
        assert math.isclose(actual, (initial + 1) / 100 if field == "opacity" else initial + 1, abs_tol=1e-6)
        assert result["inspectorScroll"] == baseline["inspectorScroll"]
        result = run("shift_" + field, ui.click(23, target) + [
            {"frame": 26, "op": "key", "key": "shift", "down": True}] + ui.wheel(28, target, -1))
        actual = result["temporaryReferences"][0][field]
        assert math.isclose(actual, (initial - 10) / 100 if field == "opacity" else initial - 10, abs_tol=1e-6)
    for field, value in (("x", "-12.5"), ("y", "21.25"), ("width", "321"), ("height", "123"), ("opacity", "73")):
        result = run("text_" + field, percent_edit(23, value) if field == "opacity" else ui.text_edit(23, "reference:" + field, value))
        assert math.isclose(result["temporaryReferences"][0][field], float(value) / 100 if field == "opacity" else float(value), abs_tol=1e-6)
    blur = run("blur", ui.text_edit(23, "reference:x", "42", enter=False) + ui.click(32, "reference:y"))
    assert blur["temporaryReferences"][0]["x"] == 42
    switched = run("selection_commit", ui.text_edit(23, "reference:x", "42", enter=False) +
        [{"frame": 32, "op": "inspect", "id": 8}, {"frame": 37, "op": "inspect", "id": -2}])
    assert switched["temporaryReferences"][0]["x"] == 42
    for field, value, original in (("width", "0", 160), ("x", "1e999", 0), ("x", "-", 0)):
        result = run("invalid_" + field + "_" + value, ui.text_edit(23, "reference:" + field, value))
        assert result["temporaryReferences"][0][field] == original
        assert result["error"]
    for field, ticks, expected in (("width", -1000, 1), ("opacity", -1000, 0), ("opacity", 1000, 1)):
        result = run("bound_" + field + str(ticks), ui.click(23, "reference:" + field) + ui.wheel(27, "reference:" + field, ticks))
        assert result["temporaryReferences"][0][field] == expected
    passive = run("unfocused_wheel", ui.wheel(23, "reference:x", 1))
    assert passive["temporaryReferences"][0]["x"] == 0
    outside = run("outside_wheel", ui.click(23, "reference:x") + ui.wheel(27, "reference:path", -1))
    assert outside["temporaryReferences"][0]["x"] == 0
    fractional = run("fractional_wheel", ui.click(23, "reference:x") +
        ui.wheel(27, "reference:x", .5) + ui.wheel(30, "reference:x", .5))
    assert fractional["temporaryReferences"][0]["x"] == 1
    popup = run("popup_wheel", ui.click(23, "reference:x") + hover_click(27, "menu-file") + ui.wheel(31, "reference:x", 1))
    assert popup["temporaryReferences"][0]["x"] == 0
    blurred = run("focus_lost_wheel", ui.click(23, "reference:x") +
        [{"frame": 28, "op": "focus-event", "focused": False}] + ui.wheel(28, "reference:x", 1))
    assert blurred["temporaryReferences"][0]["x"] == 0
    recovered = run("correct_invalid_input", ui.text_edit(23, "reference:width", "0") +
        ui.text_edit(33, "reference:width", "200"))
    assert recovered["temporaryReferences"][0]["width"] == 200 and not recovered["error"]
    for scale in (1, 1.5, 2):
        for dock in (False, True):
            actions = hover_click(23, "inspector-language-zh")
            if dock:
                actions += hover_click(28, "back") + hover_click(32, "inspector-toggle")
            result = run(f"layout_{scale}_{dock}", actions, scale=scale)
            assert "reference:x" in result["controls"]
            assert result["temporaryReferences"][0]["opacity"] == .5
    saved = run("save_unchanged", ui.text_edit(23, "reference:x", "35") + [{"frame": 35, "op": "save"}])
    assert saved["temporaryReferences"][0]["x"] == 35
    docked = run("docked_wheel", hover_click(23, "back") + hover_click(27, "inspector-toggle") +
        ui.click(32, "reference:x") + ui.wheel(36, "reference:x", 1))
    assert docked["temporaryReferences"][0]["x"] == 1
    for text, expected in (("-12", 0), ("150", 1), ("37.5", .375)):
        result = run("percent_input_" + text, percent_edit(23, text))
        assert math.isclose(result["temporaryReferences"][0]["opacity"], expected, abs_tol=1e-6)
    dragged = run("slider_drag", [
        {"frame":23,"op":"click","target":"reference:opacity"},
        {"frame":26,"op":"hover","target":"reference:opacity","x":.99},
        {"frame":28,"op":"release","target":"reference:opacity","x":.99}])
    assert dragged["temporaryReferences"][0]["opacity"] == 1
    passive = run("slider_unfocused", ui.wheel(23,"reference:opacity",1))
    assert passive["temporaryReferences"][0]["opacity"] == .5
    outside = run("slider_outside", ui.click(23,"reference:opacity") + ui.wheel(27,"reference:path",-1))
    assert outside["temporaryReferences"][0]["opacity"] == .5
    popup = run("slider_popup", ui.click(23,"reference:opacity") + hover_click(27,"menu-file") + ui.wheel(31,"reference:opacity",1))
    assert popup["temporaryReferences"][0]["opacity"] == .5
    removed = run("delete", ui.click(23, "reference:delete"))
    assert not removed["temporaryReferences"]
    print("All reference property checks passed.", flush=True)


if __name__ == "__main__":
    main()
