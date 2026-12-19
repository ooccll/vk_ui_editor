"""Exercise EditBox text and component references in a synthetic DX project."""

import argparse
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_resource_refresh import action, write
from gui_workspace_tabs import key


PLACEHOLDER = "2:/placeholder"
LABEL_ID = 8
REFERENCES = {
    "2:/_N$background": "背景<Sprite>",
    "2:/_N$textLabel": "实际文本<Label>",
    "2:/_N$placeholderLabel": "占位文字<Label>",
}


def fixture():
    return [
        {"__type__": "cc.Prefab", "data": ui.ref(1)},
        ui.node("EditBox", components=(2,), children=(3, 5, 7)),
        {"__type__": "cc.EditBox", "node": ui.ref(1), "_enabled": True, "_string": "",
         "_N$background": ui.ref(4), "_N$textLabel": ui.ref(6), "_N$placeholderLabel": ui.ref(LABEL_ID)},
        ui.node("背景", parent=1, components=(4,)),
        {"__type__": "cc.Sprite", "node": ui.ref(3), "_enabled": True, "_spriteFrame": None},
        ui.node("实际文本", parent=1, components=(6,)),
        ui.label(5, ""),
        ui.node("占位文字", parent=1, components=(LABEL_ID,)),
        ui.label(7, "账号"),
    ]


def assert_placeholder_text(document, expected):
    assert document[LABEL_ID]["_string"] == document[LABEL_ID]["_N$string"] == expected, document[LABEL_ID]


def append_placeholder(frame, text):
    return (ui.click(frame, PLACEHOLDER) + key(frame + 2, "end") +
            [action(frame + 4, "text", value=text)] + key(frame + 5, "enter"))


def run_scenarios(exe, clipboard):
    def run(name, actions, data):
        return ui.run(exe, name, actions, data=data, frames=actions[-1]["frame"] + 8,
                      extra=("--node-clipboard-file", str(ui.OUT / "node-clipboard.json")))

    for field, expected in REFERENCES.items():
        report, before, after = run(field.split("$")[-1], ui.copy_text(5, field), fixture())
        labels = report["propertyLabels"]
        assert all(labels[key + ":value"] == value for key, value in REFERENCES.items()), labels
        if clipboard:
            assert report["clipboard"] == expected, (field, report["clipboard"])
        assert field + ":choose" in report["controls"] and not report["picker"]["open"]
        assert report["selected"] == 1 and not report["dirty"] and before == after

    data = fixture()
    del data[LABEL_ID]["_string"]
    edit = append_placeholder(5, "（必填）") + [
        action(14, "tree-checkpoint"), action(18, "undo"), action(21, "tree-checkpoint"),
        action(25, "redo"), action(28, "save")]
    report, before, after = run("edit_undo_redo_save", edit, data)
    assert PLACEHOLDER in report["controls"] and PLACEHOLDER + ":choose" not in report["controls"]
    edited, reverted = [event for event in report["events"] if event["op"] == "tree-checkpoint"]
    assert_placeholder_text(edited["document"], "账号（必填）")
    assert edited["dirty"] and reverted["document"] == data and not reverted["dirty"]
    saved = json.loads(after)
    assert_placeholder_text(saved, "账号（必填）")
    assert saved[2] == data[2] and saved[6] == data[6]
    assert before != after and not report["dirty"] and not report["error"]

    for legacy_text in ("", "旧版占位文字"):
        data = fixture()
        data[2]["_N$placeholder"] = legacy_text
        edit = append_placeholder(5, "已更新") + [
            action(15, "undo"), action(18, "tree-checkpoint"), action(22, "redo"), action(25, "save")]
        report, _, after = run(f"legacy_placeholder_{len(legacy_text)}", edit, data)
        reverted = next(event for event in report["events"] if event["op"] == "tree-checkpoint")
        assert reverted["document"] == data and not reverted["dirty"]
        saved = json.loads(after)
        expected = legacy_text + "已更新"
        assert_placeholder_text(saved, expected)
        assert "_N$placeholder" not in saved[2], saved[2]
        assert not report["dirty"] and not report["error"]

    for legacy_text in (None, "无绑定的旧文本"):
        data = fixture()
        data[2]["_N$placeholderLabel"] = None
        if legacy_text is not None:
            data[2]["_N$placeholder"] = legacy_text
        edit = ui.click(5, PLACEHOLDER) + [action(8, "tree-checkpoint"),
                                          action(10, "text", value="无引用时不能输入")]
        report, before, after = run(f"no_placeholder_label_{legacy_text is not None}", edit, data)
        assert PLACEHOLDER in report["controls"] and PLACEHOLDER + ":choose" not in report["controls"]
        checkpoint = next(event for event in report["events"] if event["op"] == "tree-checkpoint")
        assert not checkpoint["textInputActive"] and not report["drafts"] and not report["dirty"]
        assert report["document"] == data and before == after
        assert report["propertyLabels"]["2:/_N$placeholderLabel:value"] == "None"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--skip-system-clipboard", action="store_true",
                        help="Skip clipboard assertions when Windows denies clipboard access")
    args = parser.parse_args()
    os.environ.setdefault("PREFAB_TEST_DISABLE_SFX_WARMUP", "1")
    with TemporaryDirectory(prefix="dx-edit-box-") as workspace:
        ui.OUT = Path(workspace)
        ui.PROJECT = ui.OUT / "CocosCreator" / "project_hd"
        ui.PREFABS = ui.PROJECT / "assets" / "Fixtures"
        ui.PREFABS.mkdir(parents=True)
        write(ui.PROJECT / "project.json", {"version": "2.4.9", "ui_solution": "hd"})
        run_scenarios(args.exe.resolve(), not args.skip_system_clipboard)


if __name__ == "__main__":
    main()
