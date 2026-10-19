"""Real ImGui input regression for the sprite picker's nine-slice editor."""
import argparse
import json
from pathlib import Path
from PIL import Image

import gui_inspector_edit as ui
import gui_reference_picker as picker


PREFIX = "reference-nine-slice-"
EDGES = ("left", "right", "top", "bottom")


def values(result):
    return [result["picker"]["nineSlice" + edge.title()] for edge in EDGES]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    source, _, _, _ = picker.setup(ui.ROOT / "tests/out/gui_nine_slice")
    meta_path = source.with_suffix(".png.meta")
    original_meta = meta_path.read_bytes()
    opening = [{"frame": 2, "op": "scroll", "y": 9000}] + ui.click(4, "12:/_spriteFrame:choose")
    opening += ui.click(100, PREFIX + "toggle")

    def run(name, actions=(), scale=1, expected=None, frames=150):
        meta_path.write_bytes(original_meta)
        result, before, after = ui.run(args.exe, "nine_" + name, opening + list(actions), scale=scale, frames=frames)
        assert before == after and not result["dirty"], name
        if expected is not None:
            assert values(result) == expected, (name, values(result), expected)
        return result

    for scale in (1, 1.5, 2):
        result = run(f"layout_{scale}", scale=scale, expected=[0, 0, 0, 0])
        c = result["controls"]
        title = c["reference-preview-title"]
        previous = title
        for mode in range(4):
            rect = c["reference-zoom:" + str(mode)]
            assert abs((title[1] + title[3] - rect[1] - rect[3]) / 2) < 2 * scale
            assert previous[2] < rect[0]
            previous = rect
        assert previous[2] <= c["reference-window"][2]
        for edge in EDGES:
            label, field = c[PREFIX + edge + "-label"], c[PREFIX + edge]
            assert label[3] <= field[1] and label[0] == field[0]
        assert c[PREFIX + "left-label"][2] < c[PREFIX + "right-label"][0]
        assert c[PREFIX + "apply"][3] < c["reference-close"][1]
        narrow = run(f"narrow_{scale}", [{"frame": 104, "op": "window-size", "name": "选择引用 · SpriteFrame",
            "width": 680 * scale, "height": 650 * scale}], scale=scale)
        c = narrow["controls"]
        assert c["reference-zoom:3"][2] <= c["reference-preview-viewport"][2]
        assert c[PREFIX + "left-label"][2] < c[PREFIX + "right-label"][0]
        assert c[PREFIX + "right-plus"][2] <= c["reference-preview-viewport"][2] + 1

    # All edges, all zoom modes: drag from the border to 1/4 of the image.
    for mode in range(4):
        for i, edge in enumerate(EDGES):
            x, y = {"left": (.25, .5), "right": (.75, .5), "top": (.5, .25), "bottom": (.5, .75)}[edge]
            actions = ui.click(104, "reference-zoom:" + str(mode)) + [
                {"frame": 110, "op": "click", "target": PREFIX + edge + "-line"},
                {"frame": 113, "op": "hover", "target": "reference-preview", "x": x, "y": y},
                {"frame": 116, "op": "release", "target": "reference-preview", "x": x, "y": y}]
            expected = [0, 0, 0, 0]
            expected[i] = 12
            result = run(f"drag_{edge}_{mode}", actions)
            # ImGui floors mouse coordinates; a centered image can start on a half pixel at 1x.
            assert all(abs(actual - wanted) <= (1 if n == i else 0)
                       for n, (actual, wanted) in enumerate(zip(values(result), expected)))
            assert result["picker"]["nineSliceDirty"]
            c = result["controls"]
            rect, line = c["reference-preview"], c[PREFIX + edge + "-line"]
            axis, fraction = (0, x) if i < 2 else (1, y)
            assert abs((line[axis] + line[axis + 2]) / 2 - (rect[axis] + (rect[axis + 2] - rect[axis]) * fraction)) <= (rect[axis + 2] - rect[axis]) / 48

    for i, edge in enumerate(EDGES):
        target = PREFIX + edge
        expected = [0, 0, 0, 0]
        expected[i] = 1
        run("wheel_" + edge, ui.click(106, target) + ui.wheel(110, target, 1), expected=expected)
        expected[i] = 10
        run("shift_" + edge, ui.click(106, target) + [
            {"frame": 110, "op": "key", "key": "shift", "down": True}] + ui.wheel(111, target, 1), expected=expected)

    target = PREFIX + "left"
    run("wheel_fractional", ui.click(106, target) + sum((ui.wheel(110 + n * 2, target, .25) for n in range(4)), []), expected=[1, 0, 0, 0])
    run("wheel_partial", ui.click(106, target) + ui.wheel(110, target, .5), expected=[0, 0, 0, 0])
    for name, actions in (
        ("unfocused", ui.wheel(110, target, 1)),
        ("outside", ui.click(106, target) + ui.wheel(110, target + "-label", 1)),
        ("other_input", ui.click(106, target) + ui.wheel(110, PREFIX + "right", 1)),
        ("horizontal", ui.click(106, target) + ui.wheel(110, target, 0, 1)),
    ):
        run("wheel_" + name, actions, expected=[0, 0, 0, 0])
    run("wheel_trickle", [{"frame": 103, "op": "input-trickle", "enabled": True}] +
        ui.click(106, target) + ui.wheel(111, target, 1), expected=[1, 0, 0, 0])
    run("typing_enter", ui.text_edit(106, target, "9"), expected=[9, 0, 0, 0])
    run("typing_blur", ui.text_edit(106, target, "7", False) + ui.click(116, PREFIX + "right"), expected=[7, 0, 0, 0])
    run("typing_then_wheel", ui.text_edit(106, target, "7", False) + ui.wheel(116, target, 1), expected=[8, 0, 0, 0])
    result = run("wheel_back_to_original", ui.click(106, target) + ui.wheel(110, target, 1) + ui.wheel(114, target, -1), expected=[0, 0, 0, 0])
    assert not result["picker"]["nineSliceDirty"]
    run("negative", ui.text_edit(106, target, "-8"), expected=[0, 0, 0, 0])
    run("limit", ui.text_edit(106, PREFIX + "right", "8") + ui.text_edit(120, target, "999"), expected=[39, 8, 0, 0])
    run("wheel_limit", ui.click(106, target) + ui.wheel(110, target, 100), expected=[47, 0, 0, 0])
    run("step_button", ui.click(106, target + "-plus"), expected=[1, 0, 0, 0])
    changed = ui.text_edit(106, target, "9")
    result = run("revert", changed + ui.click(120, PREFIX + "revert"), expected=[0, 0, 0, 0])
    assert not result["picker"]["nineSliceDirty"] and meta_path.read_bytes() == original_meta
    result = run("apply_blur", ui.text_edit(106, target, "9", False) + ui.click(120, PREFIX + "apply"), expected=[9, 0, 0, 0])
    assert not result["picker"]["nineSliceDirty"]
    saved = json.loads(meta_path.read_bytes())
    assert saved["subMetas"]["Initial"]["borderLeft"] == 9
    saved["subMetas"]["Initial"].pop("borderLeft")
    for key in ("borderRight", "borderTop", "borderBottom"):
        assert saved["subMetas"]["Initial"].pop(key) == 0
    assert saved == json.loads(original_meta)
    reopened = changed + ui.click(120, PREFIX + "apply") + ui.click(126, "reference-close")
    reopened += ui.click(132, "12:/_spriteFrame:choose") + ui.click(220, PREFIX + "toggle")
    result = run("apply_reopen", reopened, expected=[9, 0, 0, 0], frames=240)
    assert not result["picker"]["nineSliceDirty"]
    result = run("revert_applied", changed + ui.click(120, PREFIX + "apply") +
        ui.text_edit(128, target, "15") + ui.click(140, PREFIX + "revert"), expected=[9, 0, 0, 0])
    assert not result["picker"]["nineSliceDirty"]
    run("switch_image", changed + ui.click(120, "asset-choice:" + ui.SPRITE_UUID), expected=[0, 0, 0, 0])
    assert meta_path.read_bytes() == original_meta
    # Drag beyond the image, release, then move back: release must end the drag.
    run("drag_outside_release", [
        {"frame": 106, "op": "click", "target": PREFIX + "left-line"},
        {"frame": 110, "op": "hover", "target": "reference-preview", "x": 1.2},
        {"frame": 113, "op": "release", "target": "reference-preview", "x": 1.2},
        {"frame": 116, "op": "hover", "target": "reference-preview", "x": .2}], expected=[47, 0, 0, 0])
    # Large images exercise scroll offsets and clipped hit targets at 4x.
    meta = json.loads(original_meta)
    for frame in meta["subMetas"].values():
        frame.update(width=256, height=256, rawWidth=256, rawHeight=256)
    original_meta = json.dumps(meta).encode("utf-8")
    Image.new("RGBA", (256, 256), (70, 110, 180, 255)).save(source)
    zoom = ui.click(104, "reference-zoom:3")
    baseline = run("large_baseline", zoom)
    for axis, edge in ((0, "top"), (1, "left")):
        scroll = ui.wheel(110, "reference-preview-viewport", -3 if axis else 0, -3 if not axis else 0)
        actions = zoom + scroll + [
            {"frame": 116, "op": "click", "target": PREFIX + edge + "-line"},
            {"frame": 120, "op": "hover", "target": "reference-preview", "x": .25, "y": .25},
            {"frame": 124, "op": "release", "target": "reference-preview", "x": .25, "y": .25}]
        expected = [64, 0, 0, 0] if axis else [0, 0, 64, 0]
        result = run("scrolled_" + edge, actions, expected=expected)
        assert result["controls"]["reference-preview"][axis] < baseline["controls"]["reference-preview"][axis]
    # Focused input wheel must not scroll a preview that was just scrolled.
    scrolled = run("scrolled_baseline", zoom + ui.wheel(110, "reference-preview-viewport", -3))
    adjusted = run("scrolled_wheel", zoom + ui.wheel(110, "reference-preview-viewport", -3) +
        ui.click(116, target) + ui.wheel(120, target, 1), expected=[1, 0, 0, 0])
    assert adjusted["controls"]["reference-preview"] == scrolled["controls"]["reference-preview"]
    for frame in meta["subMetas"].values():
        frame.update(width=1, height=1, rawWidth=1, rawHeight=1)
    original_meta = json.dumps(meta).encode("utf-8")
    Image.new("RGBA", (1, 1), (70, 110, 180, 255)).save(source)
    run("single_pixel", ui.click(106, target) + ui.wheel(110, target, 100) +
        ui.text_edit(120, PREFIX + "bottom", "50"), expected=[0, 0, 0, 0])
    meta_path.write_bytes(original_meta)
    print("All nine-slice GUI scenarios passed; screenshots and reports:", ui.OUT)


if __name__ == "__main__":
    main()
