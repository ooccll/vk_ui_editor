"""Exercise Label and RichText font presets through actual ImGui inputs."""
import argparse
import copy
import json
from pathlib import Path

from PIL import Image

import gui_inspector_edit as gui


ROOT = Path(__file__).resolve().parents[1]
CAPTIONS = {
    20: "20-辅助说明，三级按钮",
    24: "24-次级内容",
    26: "26-正文，二级按钮",
    30: "30-中小面板标题，一级按钮",
    38: "38-大型面板标题",
}
FONT = "2:/_fontSize"
BUTTON = FONT + ":presets"
# Overlapping section headers require a hovered frame before the press.
SETUP = [{"frame": 2, "op": "hover", "target": "1:section"}] + gui.click(3, "1:section")


def key(frame, name):
    return [{"frame": frame, "op": "key", "key": name, "down": True},
            {"frame": frame + 1, "op": "key", "key": name, "down": False}]


def choose(frame, size, font=FONT):
    return gui.click(frame, font + ":presets") + gui.click(frame + 4, font + ":preset:" + str(size))


def pair(document, size, font="_fontSize", height="_lineHeight"):
    assert document[2][font] == size and document[2][height] == size, document[2]


def text_component(kind, text):
    if kind == "label":
        return gui.label(1, text)
    return {"__type__": "cc.RichText", "node": gui.ref(1), "_enabled": True,
            "_N$string": text + "<size=18>固定字号</size><color=#FF0000>固定颜色</color>",
            "_fontSize": 24, "_lineHeight": 28,
            "_isSystemFontUsed": True, "_fontFamily": "Arial"}


def exercise(exe, kind):
    gui.OUT = ROOT / f"tests/out/gui_{kind}_font_presets"
    gui.PROJECT = gui.OUT / "project"
    gui.PREFABS = gui.PROJECT / "assets/Prefab"
    gui.PREFABS.mkdir(parents=True, exist_ok=True)
    data = [{"__type__": "cc.Prefab", "data": gui.ref(1)}, gui.node("Font presets", components=(2,)),
            text_component(kind, "字号预设\n第二行")]

    def run(name, actions=(), source_data=None, **kwargs):
        source = data if source_data is None else source_data
        report, before, after = gui.run(exe, name, actions, data=source, **kwargs)
        assert not report["error"] and not report["drafts"], (name, report["error"])
        for field in ("_string", "_N$string"):
            assert report["document"][2].get(field) == source[2].get(field)
        return report, before, after

    baseline, _, _ = run("baseline", SETUP)
    for size in CAPTIONS:
        report, before, after = run(f"choose_{size}", SETUP + choose(6, size))
        pair(report["document"], size)
        assert report["dirty"] and report["canUndo"] and before == after
        assert not any(k.startswith(FONT + ":preset:") for k in report["controls"])
        assert report["imageHash"] != baseline["imageHash"]

    for scale in (1, 1.5, 2):
        for narrow in (False, True):
            name = f"menu_{scale}_{'narrow' if narrow else 'normal'}"
            setup = [{"frame": 1, "op": "panel", "width": (200 if narrow else 360) * scale}]
            setup += [{"frame": 5, "op": "hover", "target": "1:section"}]
            setup += gui.click(6, "1:section")
            opened, before, after = run(name, setup + gui.click(14, BUTTON), scale=scale, frames=22)
            assert opened["document"] == data and not opened["dirty"] and not opened["canUndo"] and before == after
            controls = opened["controls"]
            textbox, button = controls[FONT], controls[BUTTON]
            assert textbox[0] < textbox[2] <= button[0] < button[2]
            assert abs(textbox[1] - button[1]) < 1 and abs(textbox[3] - button[3]) < 1
            previous_y = -1
            with Image.open(gui.OUT / (name + ".png")) as screenshot:
                assert button[2] <= screenshot.width
                for size, caption in CAPTIONS.items():
                    target = FONT + ":preset:" + str(size)
                    rect = controls[target]
                    assert opened["propertyLabels"][target] == caption
                    assert previous_y < rect[1] < rect[3] <= screenshot.height
                    assert 0 <= rect[0] < rect[2] <= screenshot.width
                    previous_y = rect[1]

    for name, cancel in (("escape", key(11, "escape")), ("outside", gui.click(11, "1:/_name"))):
        report, before, after = run("cancel_" + name, SETUP + gui.click(6, BUTTON) + cancel)
        assert report["document"] == data and not report["canUndo"] and not report["dirty"] and before == after
        assert FONT + ":preset:20" not in report["controls"]

    repeated = SETUP + choose(6, 30) + choose(14, 30) + [{"frame": 22, "op": "undo"}]
    undone, before, after = run("repeat_then_undo", repeated, frames=30)
    assert undone["document"] == data and not undone["canUndo"] and undone["canRedo"] and before == after
    redone, _, _ = run("one_step_redo", repeated + [{"frame": 28, "op": "redo"}], frames=36)
    pair(redone["document"], 30)
    assert redone["canUndo"] and not redone["canRedo"]

    equal = copy.deepcopy(data)
    equal[2]["_lineHeight"] = 24
    unchanged, before, after = run("already_equal", SETUP + choose(6, 24), source_data=equal)
    assert unchanged["document"] == equal and not unchanged["dirty"] and not unchanged["canUndo"] and before == after
    redo_actions = SETUP + choose(6, 30) + [{"frame": 14, "op": "undo"},
        {"frame": 18, "op": "tree-checkpoint"}] + choose(20, 24) + [
        {"frame": 28, "op": "tree-checkpoint"}, {"frame": 32, "op": "redo"}]
    preserved, _, _ = run("no_op_preserves_redo", redo_actions, source_data=equal, frames=40)
    checkpoints = [e for e in preserved["events"] if e["op"] == "tree-checkpoint"]
    assert checkpoints[0]["revision"] == checkpoints[1]["revision"]
    pair(preserved["document"], 30)

    saved, before, after = run("save", SETUP + choose(6, 38) + [{"frame": 16, "op": "save"}])
    pair(json.loads(after), 38)
    assert before != after and not saved["dirty"]
    reloaded, before, after = run("reload", SETUP, source_data=json.loads(after))
    pair(reloaded["document"], 38)
    assert not reloaded["dirty"] and before == after

    for field in (FONT, "2:/_lineHeight"):
        actions = SETUP + gui.text_edit(6, field, "bad", enter=False) + choose(14, 26)
        repaired, _, after = run("replace_invalid_" + field.split("/")[-1],
                                 actions + [{"frame": 24, "op": "save"}], frames=32)
        pair(repaired["document"], 26)
        pair(json.loads(after), 26)

    manual, _, _ = run("manual_after_preset", SETUP + choose(6, 20) + gui.text_edit(14, FONT, "27"), frames=30)
    assert manual["document"][2]["_fontSize"] == 27 and manual["document"][2]["_lineHeight"] == 20
    wheeled, _, _ = run("wheel_after_preset", SETUP + choose(6, 20) + gui.click(14, FONT) +
                        gui.wheel(18, FONT, 1) + gui.click(21, "2:/_lineHeight") +
                        gui.wheel(25, "2:/_lineHeight", 2), frames=32)
    assert wheeled["document"][2]["_fontSize"] == 21 and wheeled["document"][2]["_lineHeight"] == 22

    aliases = copy.deepcopy(data)
    for field in ("fontSize", "lineHeight"):
        aliases[2]["_N$" + field] = aliases[2].pop("_" + field)
    aliased, _, _ = run("alias_fields", SETUP + choose(6, 26, "2:/_N$fontSize"), source_data=aliases)
    pair(aliased["document"], 26, "_N$fontSize", "_N$lineHeight")
    assert "_fontSize" not in aliased["document"][2] and "_lineHeight" not in aliased["document"][2]

    print(kind, "font presets passed; screenshots and reports:", gui.OUT)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    for kind in ("label", "richtext"):
        exercise(args.exe, kind)


if __name__ == "__main__":
    main()
