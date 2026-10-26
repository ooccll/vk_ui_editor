"""Exercise caret/selection editing through the actual node-tree F2 input."""
import argparse
import json
import os
from pathlib import Path

import gui_inspector_edit as ui


class Actions:
    def __init__(self):
        self.frame = 3
        self.items = []

    def add(self, op, **values):
        self.items.append(dict(frame=self.frame, op=op, **values))
        self.frame += 2
        return self

    def key(self, key):
        return self.add("key", key=key, down=True).add("key", key=key, down=False)

    def text(self, value):
        return self.add("text", value=value)

    def click(self, target, x=0.5):
        return (self.add("hover", target=target, x=x)
                .add("click", target=target, x=x).add("release", target=target, x=x))

    def begin(self, node=8):
        return self.click(f"node:{node}").key("f2")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--case")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_rename"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(ui.OUT / "clipboard.json")
    original = "甲乙丙丁"

    def check(name, actions, expected, selected=8, node=8, saved=False, inspector=False):
        if args.case and args.case != name:
            return
        data = ui.fixture()
        data[node]["_name"] = original
        result, before, after = ui.run(args.exe, name, actions.items, inspect=None,
                                       data=data, frames=actions.frame + 6)
        actual = result["document"][node]["_name"]
        if callable(expected):
            assert expected(actual), (name, actual)
        else:
            assert actual == expected, (name, actual, expected)
        assert result["selected"] == selected and result["inspector"] == inspector, name
        assert result["nodeTree"]["open"]["1"], name
        assert not result["nodeTree"]["dragActive"], name
        assert result["document"][1]["_children"] == data[1]["_children"], name
        assert result["dirty"] == (actual != original and not saved), name
        if saved:
            assert json.loads(after)[node]["_name"] == actual
        else:
            assert before == after, name
        for event in result["events"]:
            if event["op"] == "tree-checkpoint":
                assert not event["tree"]["dragActive"] and event["textInputActive"], (name, event)

    check("initial_selection", Actions().begin().text("新名称").key("enter"), "新名称")
    check("arrows", Actions().begin().key("right").key("left").text("中")
          .key("enter"), "甲乙丙中丁")
    check("home_end", Actions().begin().key("home").text("首").key("end")
          .text("尾").key("enter"), "首甲乙丙丁尾")
    shift = Actions().begin().key("end").add("key", key="shift", down=True)
    shift.key("left").key("left").add("key", key="shift", down=False)
    check("shift_selection", shift.text("替换").key("enter"), "甲乙替换")

    # The old node-name rectangle covers the glyphs under the inline input.
    # Clicking its middle must insert inside the name rather than replacing it.
    middle = (Actions().begin().key("end").add("wait", ms=500)
              .click("node:8").text("X").key("enter"))
    check("mouse_middle", middle,
          lambda value: value.replace("X", "") == original and 0 < value.find("X") < len(value) - 1)

    mouse_keys = Actions().begin().key("end").add("wait", ms=500).click("node:8", x=0.01)
    check("mouse_then_arrows", mouse_keys.key("right").text("X").key("enter"), "甲X乙丙丁")
    double = Actions().begin().key("end").add("wait", ms=500).click("node:8").click("node:8")
    check("double_click_stays_editing", double.add("tree-checkpoint").key("escape"), original)

    drag = Actions().begin().key("end").add("wait", ms=500)
    drag.add("hover", target="node:8", x=0.01).add("click", target="node:8", x=0.01)
    drag.add("hover", target="node:8", x=1.5).add("tree-checkpoint")
    drag.add("release", target="node:8", x=1.5)
    check("mouse_drag", drag.text("拖选替换").key("enter"), "拖选替换")
    check("cancel", Actions().begin().key("end").text("取消").key("escape"), original)
    check("blur", Actions().begin().key("end").text("提交").click("node:1"),
          original + "提交", selected=1)
    check("empty", Actions().begin().key("backspace").key("enter"), "")
    history = Actions().begin().key("end").text("保存").key("enter")
    check("undo", Actions().begin().text("新名称").key("enter").key("ctrl+z"), original)
    check("redo_save", history.key("ctrl+z").key("ctrl+y").click("save"),
          original + "保存", saved=True)
    check("branch_arrows", Actions().begin(1).key("left").text("首").key("end")
          .text("尾").key("enter"), "首甲乙丙丁尾", selected=1, node=1)
    branch = Actions().begin(1).key("end").add("wait", ms=500).click("node:1", x=0.01)
    check("branch_mouse", branch.text("首").key("enter"), "首甲乙丙丁", selected=1, node=1)
    check("tree_navigation_restored", Actions().begin().key("escape").key("up"), original, selected=6)


if __name__ == "__main__":
    main()
