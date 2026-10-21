"""Exercise Label node color presets through actual ImGui controls."""
import argparse
import copy
import json
from pathlib import Path

from PIL import Image

import gui_inspector_edit as gui
from gui_label_font_presets import key


ROOT = Path(__file__).resolve().parents[1]
COLOR = "1:/_color"
BUTTON = COLOR + ":presets"
PRESETS = (
    ("大标题、醒目文本", "FFFFFF", 255),
    ("小标题、次级醒目文本、次级描述文本", "D7F6FF", 255),
    ("描述文本", "AED6E0", 255),
    ("置灰态", "D7F6FF", 153),
    ("完成、增益、正向颜色", "95FF95", 255),
    ("失败、减益、负面颜色", "FF8288", 255),
    ("提醒、数值、标题、地点颜色", "FFEA88", 255),
    ("条件、NPC颜色", "76FEFF", 255),
    ("用于亮底的深色字体", "245460", 255),
    ("品质灰色", "B6D4DC", 255),
    ("品质绿色", "82FF82", 255),
    ("品质蓝色", "73D6FF", 255),
    ("品质紫色", "FFB0F3", 255),
    ("品质橙色", "FFCF65", 255),
)


def color(index):
    _, hex_value, alpha = PRESETS[index]
    return {"__type__": "cc.Color", "r": int(hex_value[:2], 16), "g": int(hex_value[2:4], 16),
            "b": int(hex_value[4:], 16), "a": alpha}


def choose(frame, index):
    return gui.click(frame, BUTTON) + gui.click(frame + 4, COLOR + ":preset:" + str(index))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    gui.OUT = ROOT / "tests/out/gui_label_color_presets"
    gui.PROJECT = gui.OUT / "project"
    gui.PREFABS = gui.PROJECT / "assets/Prefab"
    gui.PREFABS.mkdir(parents=True, exist_ok=True)
    data = [{"__type__": "cc.Prefab", "data": gui.ref(1)}, gui.node("Color presets", components=(2,)),
            gui.label(1, "文字颜色预设")]
    data[1]["_color"] = {"__type__": "cc.Color", "r": 110, "g": 130, "b": 150, "a": 200}
    data[1]["_opacity"] = 201

    def run(name, actions=(), source_data=None, **kwargs):
        report, before, after = gui.run(args.exe, name, actions, data=data if source_data is None else source_data,
                                       **kwargs)
        assert not report["error"] and not report["drafts"], (name, report["error"])
        return report, before, after

    def changed(report, index, original=data):
        expected = copy.deepcopy(original)
        expected[1]["_color"] = color(index)
        assert report["document"] == expected, report["document"][1]

    baseline, _, _ = run("baseline")
    for index in range(len(PRESETS)):
        report, before, after = run(f"choose_{index}", choose(6, index))
        changed(report, index)
        assert report["dirty"] and report["canUndo"] and before == after
        assert report["imageHash"] != baseline["imageHash"]
        assert COLOR + ":preset:0" not in report["controls"]

    restored_alpha, _, _ = run("disabled_then_normal", choose(6, 3) + choose(14, 1), frames=28)
    changed(restored_alpha, 1)
    row, _, _ = run("whole_row_click", gui.click(6, BUTTON) + [
        {"frame": 10, "op": "click", "target": COLOR + ":preset:2", "x": .95},
        {"frame": 11, "op": "release", "target": COLOR + ":preset:2", "x": .95}])
    changed(row, 2)

    for scale in (1, 1.5, 2):
        for narrow in (False, True):
            name = f"menu_{scale}_{'narrow' if narrow else 'normal'}"
            actions = [{"frame": 1, "op": "panel", "width": (200 if narrow else 360) * scale}]
            opened, before, after = run(name, actions + gui.click(6, BUTTON), scale=scale)
            assert opened["document"] == data and not opened["canUndo"] and before == after
            controls = opened["controls"]
            swatch, button = controls[COLOR], controls[BUTTON]
            assert swatch[0] < swatch[2] <= button[0] < button[2] <= controls["node-panel"][2]
            assert abs(swatch[1] - button[1]) < 1 and abs(swatch[3] - button[3]) < 1
            row_ends = [controls[COLOR + ":preset:" + str(index)][2] for index in range(len(PRESETS))]
            assert max(row_ends) - min(row_ends) < 1, "each whole row is selectable"
            previous_y = -1
            with Image.open(gui.OUT / (name + ".png")) as screenshot:
                for index, (caption, hex_value, alpha) in enumerate(PRESETS):
                    target = COLOR + ":preset:" + str(index)
                    rect = controls[target]
                    assert opened["propertyLabels"][target] == caption + "  #" + hex_value + ("  A153" if alpha == 153 else "")
                    assert 0 <= rect[0] < rect[2] <= screenshot.width
                    assert previous_y < rect[1] < rect[3] <= screenshot.height
                    previous_y = rect[1]

    for name, cancel in (("escape", key(11, "escape")), ("outside", gui.click(11, "1:/_name"))):
        report, before, after = run("cancel_" + name, gui.click(6, BUTTON) + cancel)
        assert report["document"] == data and not report["canUndo"] and not report["dirty"] and before == after
        assert COLOR + ":preset:0" not in report["controls"]

    repeated = choose(6, 5) + choose(14, 5) + [{"frame": 22, "op": "undo"}]
    undone, before, after = run("one_step_undo_after_repeat", repeated, frames=30)
    assert undone["document"] == data and not undone["canUndo"] and undone["canRedo"] and before == after
    redone, _, _ = run("one_step_redo", repeated + [{"frame": 28, "op": "redo"}], frames=36)
    changed(redone, 5)
    equal = copy.deepcopy(data)
    equal[1]["_color"] = color(0)
    same, before, after = run("already_equal", choose(6, 0), source_data=equal)
    assert same["document"] == equal and not same["dirty"] and not same["canUndo"] and before == after
    preserved, _, _ = run("no_op_preserves_redo", choose(6, 7) + [
        {"frame": 14, "op": "undo"}, {"frame": 18, "op": "tree-checkpoint"}] + choose(20, 0) + [
        {"frame": 28, "op": "tree-checkpoint"}, {"frame": 32, "op": "redo"}], source_data=equal, frames=40)
    checkpoints = [e for e in preserved["events"] if e["op"] == "tree-checkpoint"]
    assert checkpoints[0]["revision"] == checkpoints[1]["revision"]
    changed(preserved, 7, equal)

    saved, before, after = run("save", choose(6, 3) + [{"frame": 16, "op": "save"}])
    changed(saved, 3)
    assert before != after and not saved["dirty"]
    reloaded, before, after = run("reload", source_data=json.loads(after))
    changed(reloaded, 3)
    assert not reloaded["dirty"] and not reloaded["canUndo"] and before == after

    disabled = copy.deepcopy(data)
    disabled[2]["_enabled"] = False
    hidden, _, _ = run("disabled_label", choose(6, 4), source_data=disabled)
    changed(hidden, 4, disabled)
    for kind in ("plain", "richtext"):
        other = copy.deepcopy(data)
        if kind == "plain":
            other = other[:2]
            other[1]["_components"] = []
        else:
            other[2] = {"__type__": "cc.RichText", "node": gui.ref(1), "_enabled": True,
                        "_N$string": "RichText", "_N$fontSize": 24, "_N$lineHeight": 28}
        report, before, after = run(kind + "_no_presets", source_data=other)
        assert BUTTON not in report["controls"] and report["document"] == other and before == after
    outlined = copy.deepcopy(data)
    outlined[1]["_components"].append(gui.ref(3))
    outlined.append({"__type__": "cc.LabelOutline", "node": gui.ref(1), "_enabled": True,
                     "_color": color(5), "_width": 1})
    report, _, _ = run("outline_no_presets", source_data=outlined)
    assert BUTTON in report["controls"] and "3:/_color:presets" not in report["controls"]

    # A wide panel leaves room for the existing picker below its color swatch.
    setup = [{"frame": 1, "op": "panel", "width": 900}]
    run("original_picker_open", setup + gui.click(6, COLOR))
    custom_actions = setup + gui.click(6, COLOR) + [
        {"frame": 11, "op": "click", "target": COLOR, "x": 4, "y": 4},
        {"frame": 12, "op": "release", "target": COLOR, "x": 4, "y": 4}]
    custom, _, after = run("original_picker_custom", custom_actions + gui.click(16, "1:/_name") + [
        {"frame": 20, "op": "save"}], frames=28)
    expected = copy.deepcopy(data)
    expected[1]["_color"] = custom["document"][1]["_color"]
    assert custom["document"] == expected and expected[1]["_color"] != data[1]["_color"]
    assert expected[1]["_color"]["a"] == 200 and json.loads(after) == expected

    short_setup = [{"frame": 1, "op": "viewport-size", "width": 1280, "height": 360},
                   {"frame": 4, "op": "scroll", "y": 180}]
    short, _, _ = run("short_menu", short_setup + gui.click(8, BUTTON))
    with Image.open(gui.OUT / "short_menu.png") as screenshot:
        assert short["controls"][COLOR + ":preset:13"][3] > screenshot.height
    scrolled, _, _ = run("short_menu_scrolled", short_setup + gui.click(8, BUTTON) +
                         gui.wheel(12, COLOR + ":preset:0", -20), frames=28)
    with Image.open(gui.OUT / "short_menu_scrolled.png") as screenshot:
        rect = scrolled["controls"][COLOR + ":preset:13"]
        assert 0 <= rect[1] < rect[3] <= screenshot.height
    chosen, before, after = run("short_menu_choose_last", short_setup + gui.click(8, BUTTON) +
        gui.wheel(12, COLOR + ":preset:0", -20) + gui.click(18, COLOR + ":preset:13"), frames=28)
    changed(chosen, 13)
    assert before == after
    print("Label node color presets passed; screenshots and reports:", gui.OUT)


if __name__ == "__main__":
    main()
