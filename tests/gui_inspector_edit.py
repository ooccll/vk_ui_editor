"""Exercise actual ImGui inputs, document transitions and persistence on isolated prefabs."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_inspector"
PROJECT = OUT / "project"
PREFABS = PROJECT / "assets" / "Prefab"


def ref(i):
    return {"__id__": i}


def node(name, parent=None, components=(), children=(), active=True):
    return {"__type__": "cc.Node", "_name": name, "_objFlags": 0, "_parent": ref(parent) if parent else None,
            "_children": [ref(i) for i in children], "_active": active, "_components": [ref(i) for i in components],
            "_opacity": 255, "_color": {"__type__": "cc.Color", "r": 255, "g": 255, "b": 255, "a": 255},
            "_contentSize": {"__type__": "cc.Size", "width": 320, "height": 180},
            "_anchorPoint": {"__type__": "cc.Vec2", "x": 0.5, "y": 0.5},
            "_trs": {"__type__": "TypedArray", "ctor": "Float64Array", "array": [0, 0, 0, 0, 0, 0, 1, 1, 1, 1]},
            "_eulerAngles": {"__type__": "cc.Vec3", "x": 0, "y": 0, "z": 0},
            "_skewX": 0, "_skewY": 0, "_is3DNode": False, "_groupIndex": 0, "groupIndex": 0, "_id": ""}


def label(owner, text):
    return {"__type__": "cc.Label", "_name": "", "_objFlags": 0, "node": ref(owner), "_enabled": True,
            "_string": text, "_N$string": text, "_fontSize": 24, "_lineHeight": 28, "_enableWrapText": True,
            "_isSystemFontUsed": True, "_N$fontFamily": "Arial", "_N$horizontalAlign": 1,
            "_N$verticalAlign": 1, "_N$overflow": 0, "_N$cacheMode": 0, "_spacingX": 0,
            "_styleFlags": 0, "_underlineHeight": 0, "_N$file": None, "_id": ""}


def fixture():
    return [{"__type__": "cc.Prefab", "data": ref(1)}, node("Root", components=(2, 3, 4, 12), children=(6, 8)),
            label(1, "Original"),
            {"__type__": "cc.Widget", "node": ref(1), "_enabled": True, "_target": None,
             "_alignFlags": 0, "_left": 0, "_right": 0, "_top": 0, "_bottom": 0,
             "_horizontalCenter": 0, "_verticalCenter": 0, "_isAbsLeft": True, "_isAbsRight": True,
             "_isAbsTop": True, "_isAbsBottom": True, "_isAbsHorizontalCenter": True,
             "_isAbsVerticalCenter": True, "alignMode": 1},
            {"__type__": "cc.LuaBind", "node": ref(1), "_enabled": True, "scriptPath": "original.lua",
             "bFirstOnEnter": True, "variables": [ref(10)], "constVariables": [], "variablesTable": [],
             "animNode": None, "fadeInClips": [], "fadeOutClips": []},
            {"__type__": "cc.PrefabInfo", "root": ref(1), "asset": ref(0), "fileId": "root"},
            node("Hidden", parent=1, active=False),
            {"__type__": "cc.PrefabInfo", "root": ref(1), "asset": ref(0), "fileId": "hidden"},
            node("Secondary", parent=1, components=(9,)), label(8, "Secondary"),
            {"__type__": "cc.LuaVariable", "_node": ref(8), "name": "Existing", "type": 0},
            {"__type__": "cc.PrefabInfo", "root": ref(1), "asset": ref(0), "fileId": "secondary"},
            {"__type__": "cc.Sprite", "_name": "", "_objFlags": 0, "node": ref(1), "_enabled": True,
             "_spriteFrame": {"__uuid__": INITIAL_SPRITE_UUID}, "_type": 0, "_sizeMode": 0, "_fillType": 0,
             "_fillCenter": {"__type__": "cc.Vec2", "x": 0, "y": 0}, "_fillStart": 0, "_fillRange": 0,
             "_isTrimmedMode": True, "_atlas": None, "_id": ""}]


def widget_fixture(flags=0):
    data = fixture()
    data[1]["_components"] = [ref(2), ref(4), ref(12)]
    data[1]["_children"] = [ref(6)]
    data[6]["_active"] = True
    data[6]["_children"] = [ref(8)]
    data[8]["_parent"] = ref(6)
    data[8]["_components"] = [ref(3), ref(9)]
    data[3]["node"] = ref(8)
    data[3]["_alignFlags"] = flags
    return data


INITIAL_SPRITE_UUID = "20000000-0000-4000-8000-000000000000"
SPRITE_UUID = "20000000-0000-4000-8000-000000000001"
TEXTURE_UUID = "30000000-0000-4000-8000-000000000001"


def click(frame, target):
    return [{"frame": frame, "op": "click", "target": target},
            {"frame": frame + 1, "op": "release", "target": target}]


def text_edit(frame, target, value, enter=True):
    actions = click(frame, target)
    actions += [{"frame": frame + 2, "op": "key", "key": "ctrl+a", "down": True},
                {"frame": frame + 3, "op": "key", "key": "ctrl+a", "down": False},
                {"frame": frame + 4, "op": "text", "value": value}]
    if enter:
        actions += [{"frame": frame + 5, "op": "key", "key": "enter", "down": True},
                    {"frame": frame + 6, "op": "key", "key": "enter", "down": False}]
    return actions


def tree_rename(frame, target, value, commit=True):
    actions = click(frame, target) + [
        {"frame": frame + 3, "op": "key", "key": "f2", "down": True},
        {"frame": frame + 4, "op": "key", "key": "f2", "down": False},
        {"frame": frame + 5, "op": "key", "key": "ctrl+a", "down": True},
        {"frame": frame + 6, "op": "key", "key": "ctrl+a", "down": False},
    ]
    if value:
        actions.append({"frame": frame + 7, "op": "text", "value": value})
        submit_frame = frame + 8
    else:
        actions += [{"frame": frame + 7, "op": "key", "key": "backspace", "down": True},
                    {"frame": frame + 8, "op": "key", "key": "backspace", "down": False}]
        submit_frame = frame + 9
    key = "enter" if commit else "escape"
    actions += [{"frame": submit_frame, "op": "key", "key": key, "down": True},
                {"frame": submit_frame + 1, "op": "key", "key": key, "down": False}]
    return actions


def clear_text(frame, target):
    return click(frame, target) + [
        {"frame": frame + 2, "op": "key", "key": "ctrl+a", "down": True},
        {"frame": frame + 3, "op": "key", "key": "ctrl+a", "down": False},
        {"frame": frame + 4, "op": "key", "key": "backspace", "down": True},
        {"frame": frame + 5, "op": "key", "key": "backspace", "down": False},
        {"frame": frame + 6, "op": "key", "key": "enter", "down": True},
        {"frame": frame + 7, "op": "key", "key": "enter", "down": False}]


def wheel(frame, target, ticks, horizontal=0):
    return [{"frame": frame, "op": "hover", "target": target},
            {"frame": frame, "op": "wheel", "ticks": ticks, "horizontal": horizontal}]


def copy_text(frame, target):
    return click(frame, target) + [
        {"frame": frame + 2, "op": "key", "key": "ctrl+a", "down": True},
        {"frame": frame + 3, "op": "key", "key": "ctrl+a", "down": False},
        {"frame": frame + 4, "op": "key", "key": "ctrl", "down": True},
        {"frame": frame + 5, "op": "key", "key": "c", "down": True},
        {"frame": frame + 6, "op": "key", "key": "c", "down": False},
        {"frame": frame + 7, "op": "key", "key": "ctrl", "down": False}]


def run(exe, name, actions=(), inspect=1, scale=1, frames=24, source=None, data=None, open_prefab=True, extra=()):
    source = source or PREFABS / "Working.prefab"
    source.write_text(json.dumps(fixture() if data is None else data, ensure_ascii=False, indent=2), encoding="utf-8")
    original = source.read_bytes()
    script = OUT / (name + "_script.json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    report = OUT / (name + ".json")
    args = [str(exe), "--prefab-root", str(PREFABS), "--no-state", "--no-auto-index",
            "--ui-scale", str(scale), "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report)]
    # These overlapping fixtures expect Secondary to be picked and its ancestors expanded.
    # Pin their selection mode; gui_hit_modes.py covers the product's small-bounds default.
    args += ["--preview-state", json.dumps({"prefer_visible_renderable": True})]
    if open_prefab:
        args += ["--open", str(source)]
    if inspect is not None:
        args += ["--inspect-node", str(inspect)]
    args += list(extra)
    proc = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    if proc.returncode or not report.exists():
        raise AssertionError(f"{name}: GUI failed {proc.returncode}: {proc.stdout.decode('utf-8', errors='replace')}")
    result = json.loads(report.read_text(encoding="utf-8"))
    failures = [e for e in result["events"] if e["error"]]
    assert not failures, (name, failures)
    print(f"PASS {name}")
    return result, original, source.read_bytes()


def main():
    global OUT, PROJECT, PREFABS
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    parser.add_argument("--widget-only", action="store_true")
    parser.add_argument("--panel-only", action="store_true")
    parser.add_argument("--wheel-only", action="store_true")
    parser.add_argument("--lua-only", action="store_true")
    parser.add_argument("--text-only", action="store_true")
    args = parser.parse_args()
    if args.widget_only:
        OUT = ROOT / "tests" / "out" / "gui_widget"
        PROJECT = OUT / "project"
        PREFABS = PROJECT / "assets" / "Prefab"
    elif args.panel_only:
        OUT = ROOT / "tests" / "out" / "gui_node_panel"
        PROJECT = OUT / "project"
        PREFABS = PROJECT / "assets" / "Prefab"
    elif args.wheel_only:
        OUT = ROOT / "tests" / "out" / "gui_numeric_wheel"
        PROJECT = OUT / "project"
        PREFABS = PROJECT / "assets" / "Prefab"
    elif args.lua_only:
        OUT = ROOT / "tests" / "out" / "gui_lua_bind"
        PROJECT = OUT / "project"
        PREFABS = PROJECT / "assets" / "Prefab"
    PREFABS.mkdir(parents=True, exist_ok=True)
    (PROJECT / "settings").mkdir(exist_ok=True)
    (PROJECT / "settings" / "project.json").write_text(json.dumps({"group-list": ["default", "UI"]}), encoding="utf-8")
    preview_png = PROJECT / "assets" / "PreviewSprite.png"
    preview_png.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGBA", (48, 32), (30, 180, 240, 255)).save(preview_png)
    (PROJECT / "assets" / "PreviewSprite.png.meta").write_text(json.dumps({
        "uuid": TEXTURE_UUID, "importer": "texture", "subMetas": {"PreviewSprite": {
            "uuid": SPRITE_UUID, "rawTextureUuid": TEXTURE_UUID, "width": 48, "height": 32,
            "rawWidth": 48, "rawHeight": 32, "trimX": 0, "trimY": 0, "offsetX": 0,
            "offsetY": 0, "rotated": False, "sprite": "PreviewSprite"}, "InitialSprite": {
            "uuid": INITIAL_SPRITE_UUID, "rawTextureUuid": TEXTURE_UUID, "width": 48, "height": 32,
            "rawWidth": 48, "rawHeight": 32, "trimX": 0, "trimY": 0, "offsetX": 0,
            "offsetY": 0, "rotated": False, "sprite": "InitialSprite"}}}), encoding="utf-8")
    other = PREFABS / "Other.prefab"
    other.write_text(json.dumps(fixture()), encoding="utf-8")
    fonts = PROJECT / "assets" / "Fonts"
    fonts.mkdir(exist_ok=True)
    font = fonts / "TestFont.ttf"
    shutil.copy2(Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts" / "arial.ttf", font)
    font_uuid = "10000000-0000-4000-8000-000000000001"
    (fonts / "TestFont.ttf.meta").write_text(json.dumps({"uuid": font_uuid, "importer": "ttf-font"}), encoding="utf-8")

    if args.text_only:
        run_live_text_tests(args)
        return
    if args.lua_only:
        run_lua_tests(args)
        return
    if args.widget_only:
        run_widget_tests(args)
        return
    if not args.panel_only:
        run_wheel_tests(args)
    if args.wheel_only:
        return
    run_panel_tests(args)
    if args.panel_only:
        return

    run_live_text_tests(args)
    baseline, before, after = run(args.exe, "baseline")
    assert not baseline["dirty"] and before == after and "save" not in baseline["controls"]
    assert baseline["selected"] == 1 and baseline["inspector"]
    assert "2:/_N$overflow" in baseline["controls"] and "1:/@position/x" in baseline["controls"]

    double, _, _ = run(args.exe, "double_click", click(2, "node:1") + click(4, "node:1"), inspect=None)
    assert double["inspector"] and double["selected"] == 1
    circle, before, after = run(args.exe, "visibility", click(2, "visibility:1"), inspect=None)
    assert not circle["inspector"] and not circle["dirty"] and before == after
    arrows, _, _ = run(args.exe, "arrow", click(2, "node-arrow:1") + click(4, "node-arrow:1"), inspect=None)
    assert not arrows["inspector"]
    collapsed, _, _ = run(args.exe, "collapse_selected_parent",
        click(2, "node:8") + click(6, "node-arrow:1"), inspect=None)
    assert collapsed["selected"] == 8 and "node:8" not in collapsed["controls"], collapsed["controls"]
    reopened, _, _ = run(args.exe, "reopen_selected_parent",
        click(2, "node:8") + click(6, "node-arrow:1") + click(10, "node-arrow:1"), inspect=None)
    assert "node:8" in reopened["controls"]
    back, _, _ = run(args.exe, "back", click(2, "back"))
    assert not back["inspector"] and back["selected"] == 1

    edit = text_edit(2, "2:/_string", "中文修改内容", enter=False) + click(9, "1:/_opacity")
    modified, before, after = run(args.exe, "text_unsaved", edit)
    assert modified["document"][2]["_string"] == "中文修改内容", modified["document"][2]
    assert modified["document"][2]["_N$string"] == "中文修改内容" and modified["dirty"] and before == after
    assert modified["imageHash"] != baseline["imageHash"] and "save" in modified["controls"]
    saved_data = fixture()
    legacy = {"_writingMode": 1, "_verticalCharacterSpacing": 7.5, "_clampSize": 42,
              "_batchAsBitmap": True, "unknownData": {"keep": [1, 2]}}
    saved_data[2].update(legacy)
    saved, before, after = run(args.exe, "text_saved", edit + click(14, "save"), data=saved_data)
    assert not saved["dirty"] and before != after and json.loads(after)[2]["_N$string"] == "中文修改内容"
    assert all(json.loads(after)[2][key] == val for key, val in legacy.items())
    restored, before, after = run(args.exe, "restore_value", edit + text_edit(13, "2:/_string", "Original", False) + click(20, "1:/_opacity"), frames=28)
    assert not restored["dirty"] and "save" not in restored["controls"] and before == after
    renamed, _, after = run(args.exe, "rename_saved", text_edit(2, "1:/_name", "改名节点") + click(12, "save"))
    assert not renamed["dirty"] and renamed["selected"] == 1 and json.loads(after)[1]["_name"] == "改名节点"

    tree_renamed, _, after = run(args.exe, "tree_rename", tree_rename(2, "node:8", "树上改名") + [
        {"frame": 14, "op": "key", "key": "ctrl+z", "down": True},
        {"frame": 15, "op": "key", "key": "ctrl+z", "down": False},
        {"frame": 17, "op": "key", "key": "ctrl+y", "down": True},
        {"frame": 18, "op": "key", "key": "ctrl+y", "down": False},
        {"frame": 20, "op": "click", "target": "save"},
        {"frame": 21, "op": "release", "target": "save"},
    ], inspect=None, frames=28)
    assert not tree_renamed["dirty"] and tree_renamed["selected"] == 8
    assert json.loads(after)[8]["_name"] == "树上改名"
    blur_actions = tree_rename(2, "node:8", "失焦提交")[:-2] + click(13, "node:1")
    blurred, _, _ = run(args.exe, "tree_rename_blur", blur_actions, inspect=None)
    assert blurred["dirty"] and blurred["selected"] == 1 and blurred["document"][8]["_name"] == "失焦提交"
    cancelled, before, after = run(args.exe, "tree_rename_cancel", tree_rename(2, "node:8", "不应保存", commit=False),
        inspect=None)
    assert not cancelled["dirty"] and json.loads(after)[8]["_name"] == "Secondary" and before == after
    empty, _, _ = run(args.exe, "tree_rename_empty", tree_rename(2, "node:8", ""), inspect=None)
    assert empty["dirty"] and empty["document"][8]["_name"] == ""

    invalid, before, after = run(args.exe, "invalid_number", text_edit(2, "1:/_opacity", "999"))
    assert invalid["document"][1]["_opacity"] == 255 and invalid["error"] and before == after
    valid_again, _, _ = run(args.exe, "fix_invalid", text_edit(2, "1:/_opacity", "999") + text_edit(12, "1:/_opacity", "128"), frames=28)
    assert valid_again["document"][1]["_opacity"] == 128 and not valid_again["error"]
    fractional, _, _ = run(args.exe, "fractional_size", text_edit(2, "1:/_contentSize/width", "123.5"))
    assert fractional["document"][1]["_contentSize"]["width"] == 123.5 and not fractional["error"]
    implicit_data = fixture()
    del implicit_data[2]["_N$horizontalAlign"]
    align = "2:/_N$horizontalAlign"
    select_right = click(2, align) + click(6, align + ":option:RIGHT")
    changed, before, after = run(args.exe, "set_implicit_alignment", select_right, data=implicit_data)
    assert changed["dirty"] and changed["document"][2]["_N$horizontalAlign"] == 2 and before == after
    implicit, before, after = run(args.exe, "restore_implicit_default", select_right +
        click(12, align) + click(16, align + ":option:LEFT"), data=implicit_data)
    assert not implicit["dirty"] and "_N$horizontalAlign" not in implicit["document"][2] and before == after
    hidden, before, after = run(args.exe, "hidden_node", text_edit(2, "6:/_name", "HiddenEdited"), inspect=6)
    assert hidden["selected"] == 6 and hidden["document"][6]["_name"] == "HiddenEdited" and before == after

    for response, expected_open in [("cancel", False), ("discard", True), ("save", True)]:
        actions = [{"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "Pending"},
                   {"frame": 4, "op": "open", "path": str(other)}] + click(7, "confirm-" + response)
        result, before, after = run(args.exe, "switch_" + response, actions)
        assert (Path(result["current"]) == other) == expected_open and not result["unsavedPopup"]
        assert (before != after) == (response == "save")
        if response == "cancel":
            assert result["dirty"] and result["document"][2]["_string"] == "Pending"
    for response in ["cancel", "discard", "save"]:
        actions = [{"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "Pending"},
                   {"frame": 4, "op": "close"}] + click(7, "confirm-" + response)
        result, before, after = run(args.exe, "close_" + response, actions)
        assert result["running"] == (response == "cancel") and (before != after) == (response == "save")

    view, before, after = run(args.exe, "preserve_view", [{"frame": 2, "op": "view", "zoom": 0.75, "x": 37, "y": 23},
        {"frame": 4, "op": "set", "id": 2, "path": "/_string", "value": "Changed"}])
    assert view["zoom"] == 0.75 and view["pan"] == [37.0, 23.0] and before == after
    selected, _, _ = run(args.exe, "selection_follow", [{"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "Changed"},
        {"frame": 4, "op": "inspect", "id": 8}])
    assert selected["selected"] == 8 and selected["document"][2]["_string"] == "Changed" and selected["dirty"]

    # Node/component references use the hierarchy picker: the tree keeps disabled
    # context nodes visible, while the selected item exposes path details instead
    # of the old empty image preview and duplicate log panel.
    node_pending, before, after = run(args.exe, "node_reference_pending", [{"frame": 2, "op": "scroll", "y": 1400}] +
        click(6, "4:/animNode:choose") + click(10, "node-choice:8"), frames=24)
    assert node_pending["picker"]["open"] and not node_pending["dirty"] and before == after
    assert node_pending["document"][4]["animNode"] is None
    controls = node_pending["controls"]
    assert "reference-current" not in controls and "reference-pending" not in controls
    assert "reference-preview" not in controls and "reference-log" not in controls
    tree_bottom = controls["reference-choices"][3]
    clear = controls["reference-clear"]
    button_height = clear[3] - clear[1]
    assert 0 <= clear[1] - tree_bottom < button_height
    assert 0 <= tree_bottom - controls["reference-selected-path"][3] < button_height
    node_copied, before, after = run(args.exe, "node_reference_copy_tip", [{"frame": 2, "op": "scroll", "y": 1400}] +
        click(6, "4:/animNode:choose") + click(10, "node-choice:8") + click(14, "reference-copy-path"), frames=28)
    assert before == after and not node_copied["dirty"] and node_copied["picker"]["open"]
    assert node_copied["clipboard"] == "Root\\Secondary"
    assert node_copied["picker"]["copyTip"] == "已成功复制：Root\\Secondary"
    assert "copy-success-tip" in node_copied["controls"]
    node_double, _, _ = run(args.exe, "node_reference_double", [{"frame": 2, "op": "scroll", "y": 1400}] +
        click(6, "4:/animNode:choose") + click(10, "node-choice:8") + click(12, "node-choice:8"), frames=24)
    assert node_double["document"][4]["animNode"] == ref(8) and node_double["dirty"]
    assert not node_double["picker"]["open"]

    # Open an actual reference popup and choose a type-filtered node.
    node_ref, _, _ = run(args.exe, "node_reference", [{"frame": 2, "op": "scroll", "y": 1400}] +
        click(6, "4:/animNode:choose") + click(10, "node-choice:8") + click(14, "reference-confirm"), frames=28)
    assert node_ref["document"][4]["animNode"] == ref(8)
    font_data = fixture()
    font_data[1]["_components"] = [ref(2)]
    font_ref, _, _ = run(args.exe, "font_reference", click(2, "1:section") + click(6, "2:/_N$file") +
        text_edit(70, "reference-search", font_uuid, enter=False) + click(100, "asset-choice:" + font_uuid) +
        click(104, "reference-confirm"), frames=112, data=font_data)
    assert font_ref["document"][2]["_N$file"] == {"__uuid__": font_uuid}
    assert not font_ref["document"][2]["_isSystemFontUsed"]

    sprite_data = fixture()
    sprite_data[1]["_components"] = [ref(12)]
    sprite_field = "12:/_spriteFrame"

    def sprite_case(name, actions, scale=1, frames=120):
        return run(args.exe, name, click(2, "1:section") + actions, scale=scale, frames=frames, data=sprite_data)

    sprite_copy, before, after = sprite_case("sprite_frame_input_copy", copy_text(60, sprite_field), frames=100)
    assert before == after and not sprite_copy["dirty"]
    assert sprite_copy["clipboard"] == sprite_copy["propertyLabels"][sprite_field + ":value"] == "InitialSprite"
    assert sprite_copy["controls"][sprite_field][2] < sprite_copy["controls"][sprite_field + ":choose"][0]

    for name, actions in [
        ("edit", text_edit(60, sprite_field, "PreviewSprite/PreviewSprite")),
        ("clear", clear_text(60, sprite_field)),
    ]:
        result, before, after = sprite_case("sprite_frame_readonly_" + name, actions, frames=100)
        assert result["document"] == sprite_data and not result["dirty"] and not result["error"] and before == after

    sprite_picker = click(6, sprite_field + ":choose")
    sprite_open = sprite_picker + click(100, "asset-choice:" + SPRITE_UUID)
    pending_actions = sprite_open + click(102, "reference-details") + copy_text(106, "reference-pending")
    pending, before, after = sprite_case("sprite_pending", pending_actions)
    assert pending["document"][12]["_spriteFrame"] == {"__uuid__": INITIAL_SPRITE_UUID} and not pending["dirty"] and before == after
    assert pending["pickerPreview"]["active"] and pending["pickerPreview"]["width"] == 48
    assert "reference-preview" in pending["controls"]
    assert "PreviewSprite" in pending["clipboard"]
    assert "/" not in pending["clipboard"] and "\\" in pending["clipboard"]
    controls = pending["controls"]
    assert controls["reference-confirm"][2] < controls["reference-close"][0]
    assert controls["reference-close"][1] == controls["reference-confirm"][1]
    assert controls["reference-log"][3] <= controls["reference-close"][1]
    assert controls["reference-log"][1] > controls["reference-search"][3]
    expected_log = str(preview_png).replace("/", "\\") + "\n" + SPRITE_UUID
    assert pending["referenceLog"] == expected_log
    for scale in [1, 1.5, 2]:
        log_actions = sprite_open + click(102, "reference-details") + click(108, "reference-copy")
        log, before, after = sprite_case(f"sprite_hover_log_{scale}", log_actions, scale=scale)
        assert log["referenceLog"] == expected_log and log["clipboard"] == expected_log
        assert log["document"][12]["_spriteFrame"] == {"__uuid__": INITIAL_SPRITE_UUID}
        assert not log["dirty"] and before == after
        controls = log["controls"]
        assert "reference-preview" in controls and log["pickerPreview"]["width"] == 48
        assert controls["reference-search"][1] == controls["reference-search-clear"][1]
        assert controls["reference-search"][2] < controls["reference-search-clear"][0]
        assert controls["reference-confirm"][2] < controls["reference-close"][0]
        assert controls["reference-close"][1] == controls["reference-confirm"][1]
        assert controls["reference-log"][3] <= controls["reference-close"][1]
    confirmed, before, after = sprite_case("sprite_pending_confirm", sprite_open + click(104, "reference-confirm"))
    assert confirmed["document"][12]["_spriteFrame"] == {"__uuid__": SPRITE_UUID} and confirmed["dirty"]
    closed, before, after = sprite_case("sprite_pending_close", sprite_open + click(104, "reference-close"))
    assert closed["document"][12]["_spriteFrame"] == {"__uuid__": INITIAL_SPRITE_UUID} and not closed["dirty"] and before == after
    sprite_clear = sprite_picker + click(100, "reference-clear")
    cleared, before, after = sprite_case("sprite_pending_clear", sprite_clear)
    assert cleared["document"][12]["_spriteFrame"] == {"__uuid__": INITIAL_SPRITE_UUID} and not cleared["dirty"]
    cleared_confirmed, _, _ = sprite_case("sprite_clear_confirmed", sprite_clear + click(104, "reference-confirm"))
    assert cleared_confirmed["document"][12]["_spriteFrame"] is None and cleared_confirmed["dirty"]

    arrays, before, after = run(args.exe, "lua_array", [{"frame": 2, "op": "scroll", "y": 2000}] +
        click(10, "4:/variables:add") + text_edit(18, "13:/name", "NewBinding"), frames=30)
    assert len(arrays["document"][4]["variables"]) == 2 and arrays["document"][13]["name"] == "NewBinding"
    assert before == after and arrays["dirty"]
    removed, _, _ = run(args.exe, "lua_array_revert", [{"frame": 2, "op": "scroll", "y": 2000}] +
        click(10, "4:/variables:add") +
        click(16, "4:/variables/1:remove"), frames=28)
    assert not removed["dirty"] and len(removed["document"]) == len(fixture())
    exported, before, after = run(args.exe, "export_unsaved", [{"frame": 2, "op": "set", "id": 2,
        "path": "/_string", "value": "ExportedDraft"}, {"frame": 4, "op": "export", "path": str(OUT / "exported")}])
    manifest = json.loads((OUT / "exported" / "manifest.json").read_text(encoding="utf-8"))
    assert manifest["layers"][0]["text"]["contents"] == "ExportedDraft" and before == after

    for scale in [1.5, 2]:
        result, before, after = run(args.exe, f"dpi_{scale}", scale=scale)
        assert not result["dirty"] and before == after
    for scale in [1, 1.5, 2]:
        result, _, _ = run(args.exe, f"narrow_{scale}", [{"frame": 2, "op": "panel", "width": 200 * scale},
            {"frame": 3, "op": "set", "id": 2, "path": "/_string", "value": "Changed"}], scale=scale)
        controls = result["controls"]
        assert controls["back"][2] <= controls["save"][0]
        if "panel-title" in controls:
            assert controls["panel-title"][2] <= controls["save"][0]
    run_lua_tests(args)
    run_widget_tests(args)
    print("All inspector GUI scenarios passed; screenshots and reports:", OUT)


def run_lua_tests(args):
    from gui_node_reference import drag
    from gui_list_view import hover_click as click

    data = fixture()
    data[1]["_components"] = [ref(4)]
    data[10]["type"] = 2  # Hidden Type must survive edits and save, including non-Node values.
    data[4]["fadeInClips"] = [{"__uuid__": "lua-fade-in"}]
    data[4]["fadeOutClips"] = [{"__uuid__": "lua-fade-out"}]
    setup = click(3, "1:section")

    def case(name, actions=(), scale=1, source_data=None, frames=36):
        result, before, after = run(args.exe, "lua_" + name, setup + list(actions),
            data=data if source_data is None else source_data, scale=scale, frames=frames)
        if not any(a["op"] == "save" for a in actions):
            assert before == after, name
        if len(result["document"]) > 10 and isinstance(result["document"][10], dict):
            assert result["document"][10]["type"] == 2, name
        return result

    def assert_row(report, scale=1):
        c = report["controls"]
        keys = ["4:/variables/0:remove", "4:/variables/0:label", "10:/name", "10:/_node", "10:/_node:choose"]
        assert all(k in c for k in keys), [k for k in keys if k not in c]
        centers = [(c[k][1] + c[k][3]) / 2 for k in keys]
        assert max(centers) - min(centers) <= scale, (keys, centers)
        for left, right in zip(keys, keys[1:]):
            assert c[left][2] <= c[right][0], (left, right, c[left], c[right])
        bounds = c["node-panel"]
        assert all(bounds[0] <= c[k][0] < c[k][2] <= bounds[2] for k in keys), (bounds, c)
        assert "4:/variables/0:expand" not in c and "10:/type" not in c and "10:/type:label" not in c
        assert "10:/name:label" not in c and "10:/_node:label" not in c
        for header, value in [("4:/variables:name-header", "10:/name"), ("4:/variables:node-header", "10:/_node")]:
            assert abs(c[header][0] - c[value][0]) <= scale and c[header][3] <= c[value][1], (header, value, c)
        assert report["propertyLabels"]["4:/variables/0:label"] == "[0]"

    for scale in (1, 1.5, 2):
        for width in (360, 200):
            long_data = json.loads(json.dumps(data))
            long_data[10]["name"] = "VeryLongBindingName" * 20
            report = case(f"layout_{width}_{scale}", [{"frame": 1, "op": "panel", "width": width * scale}],
                          scale=scale, source_data=long_data)
            assert_row(report, scale)
            assert all(f"4:/{p}/0" in report["controls"] for p in ("fadeInClips", "fadeOutClips"))
            assert report["document"] == long_data and not report["dirty"] and not report["canUndo"]
            assert report["propertyLabels"]["4:/variables:name-header"] == "Name"
            assert report["propertyLabels"]["4:/variables:node-header"] == "Node"

    many_data = json.loads(json.dumps(data))
    for index in range(1, 16):
        variable = len(many_data)
        many_data[4]["variables"].append(ref(variable))
        many_data.append({"__type__": "cc.LuaVariable", "_node": ref(8), "name": f"Binding{index}", "type": 0})
    many = case("many_bindings", source_data=many_data)
    assert_row(many)
    for index, reference in enumerate(many_data[4]["variables"]):
        name_control = many["controls"][f'{reference["__id__"]}:/name']
        assert name_control[0] == many["controls"]["10:/name"][0]
        assert many["propertyLabels"][f"4:/variables/{index}:label"] == f"[{index}]"
    assert many["document"] == many_data and not many["dirty"]

    collapsed_actions = (click(8, "4:/variables:expand") + click(12, "4:/fadeInClips:expand") +
                         click(16, "4:/fadeOutClips:expand"))
    collapsed = case("collapsed", collapsed_actions)
    assert not any(k in collapsed["controls"] for k in ("10:/name", "4:/fadeInClips/0", "4:/fadeOutClips/0"))
    assert "4:/variables:add" not in collapsed["controls"] and "4:/variables:count" not in collapsed["controls"]
    assert collapsed["document"] == data and not collapsed["dirty"]
    reopened = case("reopened", collapsed_actions + click(20, "4:/variables:expand"))
    assert_row(reopened)
    assert "4:/fadeInClips/0" not in reopened["controls"] and not reopened["dirty"]
    chinese = case("chinese", click(8, "inspector-language-zh"))
    assert_row(chinese)
    assert chinese["propertyLabels"]["4:/variables:name-header"] != "Name"
    assert chinese["propertyLabels"]["4:/variables:node-header"] != "Node"

    edit = text_edit(8, "10:/name", "RenamedBinding")
    renamed = case("rename", edit)
    assert renamed["document"][10]["name"] == "RenamedBinding" and renamed["dirty"]
    undone = case("rename_undo", edit + [{"frame": 20, "op": "undo"}])
    assert undone["document"] == data and not undone["dirty"]
    redone = case("rename_redo", edit + [{"frame": 20, "op": "undo"}, {"frame": 24, "op": "redo"}])
    assert redone["document"] == renamed["document"] and redone["dirty"]
    saved = case("save", edit + [{"frame": 20, "op": "save"}])
    saved_data = json.loads((PREFABS / "Working.prefab").read_text(encoding="utf-8"))
    assert not saved["dirty"] and saved_data == saved["document"]
    reloaded = case("reload", source_data=saved_data)
    assert reloaded["document"] == saved_data and not reloaded["dirty"]

    selection = click(8, "10:/_node:choose") + click(12, "node-choice:6")
    pending = case("node_pending", selection)
    assert pending["document"] == data and not pending["dirty"]
    pending = case("node_cancel", selection + click(16, "reference-close"))
    assert pending["document"] == data and not pending["dirty"]
    binding = selection + click(16, "reference-confirm")
    selected = case("node_select", binding)
    expected = json.loads(json.dumps(data))
    expected[10].update(_node=ref(6), name="Hidden")
    assert selected["document"] == expected and selected["dirty"]
    undone = case("node_select_undo", binding + [{"frame": 24, "op": "undo"}])
    assert undone["document"] == data and not undone["dirty"] and not undone["canUndo"]
    redone = case("node_select_redo", binding + [{"frame": 24, "op": "undo"}, {"frame": 28, "op": "redo"}])
    assert redone["document"] == expected and redone["dirty"]
    edited = case("node_name_edit", binding + text_edit(24, "10:/name", "CustomBinding"), frames=44)
    edited_expected = json.loads(json.dumps(expected))
    edited_expected[10]["name"] = "CustomBinding"
    assert edited["document"] == edited_expected and edited["dirty"]
    saved = case("node_select_save", binding + [{"frame": 24, "op": "save"}])
    saved_data = json.loads((PREFABS / "Working.prefab").read_text(encoding="utf-8"))
    assert saved["document"] == saved_data == expected and not saved["dirty"]
    reloaded = case("node_select_reload", source_data=saved_data)
    assert reloaded["document"] == expected and not reloaded["dirty"]

    for name, node_id, old_name, node_name in [
        ("empty_name", 6, "", "Hidden"),
        ("chinese_name", 6, "Existing", "确认按钮_中文"),
        ("same_node", 8, "Existing", "Secondary"),
        ("empty_node_name", 6, "Existing", ""),
    ]:
        source_data = json.loads(json.dumps(data))
        source_data[10]["name"] = old_name
        source_data[node_id]["_name"] = node_name
        actions = click(8, "10:/_node:choose") + click(12, f"node-choice:{node_id}") + click(16, "reference-confirm")
        report = case(name, actions, source_data=source_data)
        expected_data = json.loads(json.dumps(source_data))
        expected_data[10].update(_node=ref(node_id), name=node_name)
        assert report["document"] == expected_data and report["dirty"], name

    clear = click(8, "10:/_node:choose") + click(12, "reference-clear")
    cancelled = case("node_clear_cancel", clear + click(16, "reference-close"))
    assert cancelled["document"] == data and not cancelled["dirty"]
    cleared = case("node_clear", clear + click(16, "reference-confirm"))
    cleared_expected = json.loads(json.dumps(data))
    cleared_expected[10]["_node"] = None
    assert cleared["document"] == cleared_expected and cleared["dirty"]

    drop_setup = (click(3, "back") + click(8, "inspector-toggle") + [{"frame": 12, "op": "inspect", "id": 1}] +
                  click(16, "1:section"))
    for name, node_id, history in [
        ("drop", 6, []),
        ("drop_undo", 6, [{"frame": 38, "op": "undo"}]),
        ("drop_redo", 6, [{"frame": 38, "op": "undo"}, {"frame": 42, "op": "redo"}]),
        ("drop_same_node", 8, []),
    ]:
        dropped, before, after = run(args.exe, "lua_node_" + name,
            drop_setup + drag(24, node_id, "10:/_node") + history, inspect=8, data=data, frames=54)
        expected_data = json.loads(json.dumps(data))
        if name != "drop_undo":
            expected_data[10].update(_node=ref(node_id), name=data[node_id]["_name"])
        assert dropped["document"] == expected_data, name
        assert dropped["selected"] == 1 and dropped["dirty"] == (name != "drop_undo") and before == after
        if name == "drop_undo":
            assert not dropped["canUndo"]

    nested_data = json.loads(json.dumps(data))
    nested_data[4]["variables"] = []
    nested_data[4]["variablesTable"] = [ref(13)]
    nested_data.append({"__type__": "cc.LuaVariableTable", "tableName": "Nested", "luaVariableTable": [ref(10)]})
    nested_actions = (click(8, "10:/_node:choose") + click(12, "node-choice:6") + click(16, "reference-confirm"))
    nested = case("nested_node_select", nested_actions, source_data=nested_data, frames=54)
    nested_expected = json.loads(json.dumps(nested_data))
    nested_expected[10]["_node"] = ref(6)
    assert nested["document"] == nested_expected and nested["dirty"]

    added = case("add", click(8, "4:/variables:add") + text_edit(14, "13:/name", "NewBinding"))
    assert added["document"][4]["variables"] == [ref(10), ref(13)]
    assert added["document"][13]["name"] == "NewBinding" and added["document"][13]["type"] == 0
    reverted = case("add_remove", click(8, "4:/variables:add") + click(14, "4:/variables/1:remove"))
    assert reverted["document"] == data and not reverted["dirty"]
    removed = case("remove", click(8, "4:/variables/0:remove"))
    assert removed["document"][4]["variables"] == [] and removed["dirty"]
    restored = case("remove_undo", click(8, "4:/variables/0:remove") + [{"frame": 14, "op": "undo"}])
    assert restored["document"] == data and not restored["dirty"]
    print("PASS LuaBind compact rows, default expansion, edits, references, history and save/reload")


def run_wheel_tests(args):
    baseline, _, _ = run(args.exe, "wheel_baseline")
    for target, field, expected in [
        ("1:/_anchorPoint/x", lambda d: d[1]["_anchorPoint"]["x"], 0.6),
        ("1:/_anchorPoint/y", lambda d: d[1]["_anchorPoint"]["y"], 0.6),
        ("1:/@scale/x", lambda d: d[1]["_trs"]["array"][7], 1.1),
        ("1:/@scale/y", lambda d: d[1]["_trs"]["array"][8], 1.1),
        ("1:/@position/x", lambda d: d[1]["_trs"]["array"][0], 1),
        ("1:/_contentSize/width", lambda d: d[1]["_contentSize"]["width"], 321),
    ]:
        result, before, after = run(args.exe, "wheel_" + target.split("/")[-2].lstrip("_@") + "_" + target.split("/")[-1],
                                   click(2, target) + wheel(5, target, 1))
        assert field(result["document"]) == expected and result["dirty"] and before == after, result
        assert result["inspectorScroll"] == baseline["inspectorScroll"] and not result["error"]

    target = "1:/@scale/x"
    shifted, _, _ = run(args.exe, "wheel_shift_scale", click(2, target) + [
        {"frame": 5, "op": "key", "key": "shift", "down": True}] + wheel(5, target, 1))
    assert shifted["document"][1]["_trs"]["array"][7] == 2
    assert shifted["inspectorScroll"] == baseline["inspectorScroll"] and not shifted["error"]
    shifted, _, _ = run(args.exe, "wheel_shift_integer", click(2, "1:/_opacity") + [
        {"frame": 5, "op": "key", "key": "shift", "down": True}] + wheel(5, "1:/_opacity", -2))
    assert shifted["document"][1]["_opacity"] == 235 and not shifted["error"]
    assert shifted["imageHash"] != baseline["imageHash"]
    data = fixture(); data[1]["_is3DNode"] = True
    z, _, _ = run(args.exe, "wheel_scale_z", click(2, "1:/@scale/z") + wheel(5, "1:/@scale/z", 1), data=data)
    assert z["document"][1]["_trs"]["array"][9] == 1.1

    fractional, _, _ = run(args.exe, "wheel_fractional_value",
        text_edit(2, "1:/_contentSize/width", "123.25", False) + wheel(9, "1:/_contentSize/width", -1))
    assert fractional["document"][1]["_contentSize"]["width"] == 122.25 and not fractional["error"]
    precise, _, _ = run(args.exe, "wheel_decimal_display", click(2, "1:/_anchorPoint/x") +
        sum((wheel(5 + n, "1:/_anchorPoint/x", 1) for n in range(3)), []) + copy_text(12, "1:/_anchorPoint/x"))
    assert precise["document"][1]["_anchorPoint"]["x"] == 0.8 and precise["clipboard"] == "0.8"
    data = fixture(); data[1]["_trs"]["array"][7] = 0.3
    zero, _, _ = run(args.exe, "wheel_zero_without_float_noise", click(2, target) +
        wheel(5, target, -3) + copy_text(10, target), data=data)
    assert zero["document"][1]["_trs"]["array"][7] == 0 and zero["clipboard"] == "0"
    restored, before, after = run(args.exe, "wheel_restore_original", click(2, target) +
        wheel(5, target, 1) + wheel(7, target, -1))
    assert restored["document"][1]["_trs"]["array"][7] == 1 and not restored["dirty"] and before == after
    partial_actions = click(2, target) + sum((wheel(5 + n, target, 0.25) for n in range(3)), [])
    partial, _, _ = run(args.exe, "wheel_partial_tick", partial_actions)
    assert not partial["dirty"] and partial["document"][1]["_trs"]["array"][7] == 1
    complete, _, _ = run(args.exe, "wheel_accumulate_tick", partial_actions + wheel(8, target, 0.25))
    assert complete["document"][1]["_trs"]["array"][7] == 1.1

    for name, actions in [
        ("unfocused", wheel(5, "1:/_opacity", -1)),
        ("outside", click(2, "1:/_opacity") + wheel(5, "1:/_opacity:label", -1)),
        ("other_input", click(2, "1:/_opacity") + wheel(5, "1:/_anchorPoint/x", -1)),
        ("string", click(2, "1:/_name") + wheel(5, "1:/_name", -1)),
    ]:
        result, before, after = run(args.exe, "wheel_" + name, actions)
        assert result["document"] == baseline["document"] and not result["dirty"] and before == after
        assert result["inspectorScroll"] > baseline["inspectorScroll"], result
    horizontal, _, _ = run(args.exe, "wheel_horizontal", click(2, target) + wheel(5, target, 0, -1))
    assert not horizontal["dirty"]
    after_scroll, _, _ = run(args.exe, "wheel_after_panel_scroll", wheel(2, "1:/_opacity", -0.01) +
        click(5, "1:/_opacity") + wheel(8, "1:/_opacity", -1))
    assert after_scroll["document"][1]["_opacity"] == 254 and not after_scroll["error"]
    trickled, _, _ = run(args.exe, "wheel_native_event_trickle", [
        {"frame": 1, "op": "input-trickle", "enabled": True}] + click(3, "1:/@scale/x") + wheel(8, "1:/@scale/x", 1))
    assert trickled["document"][1]["_trs"]["array"][7] == 1.1 and not trickled["error"]
    trickled, _, _ = run(args.exe, "wheel_native_shift_trickle", [
        {"frame": 1, "op": "input-trickle", "enabled": True}] + click(3, "1:/@scale/x") + [
        {"frame": 8, "op": "key", "key": "shift", "down": True}] + wheel(8, "1:/@scale/x", 1))
    assert trickled["document"][1]["_trs"]["array"][7] == 2 and not trickled["error"]
    trickled, _, _ = run(args.exe, "wheel_native_outside_trickle", [
        {"frame": 1, "op": "input-trickle", "enabled": True}] + click(3, "1:/_opacity") + wheel(8, "1:/_opacity:label", -1))
    assert not trickled["dirty"] and trickled["inspectorScroll"] > baseline["inspectorScroll"]
    conflicted, _, _ = run(args.exe, "wheel_conflicted_draft",
        text_edit(2, "1:/_contentSize/width", "321.25", False) + [
        {"frame": 9, "op": "set", "id": 1, "path": "/_contentSize/width", "value": 400}] +
        wheel(10, "1:/_contentSize/width", 1) + copy_text(13, "1:/_contentSize/width"))
    assert conflicted["document"][1]["_contentSize"]["width"] == 400 and conflicted["error"]
    assert conflicted["clipboard"] == "321.25" and conflicted["drafts"]
    for value in ("e", "999"):
        invalid, before, after = run(args.exe, "wheel_invalid_" + value,
            text_edit(2, "1:/_opacity", value, False) + wheel(9, "1:/_opacity", -1) + copy_text(12, "1:/_opacity"))
        assert invalid["document"][1]["_opacity"] == 255 and invalid["error"] and before == after
        assert invalid["clipboard"] == value
    for name, current, ticks, expected in [
        ("upper", 254, 10, 255), ("lower", 1, -10, 0),
    ]:
        data = fixture(); data[1]["_opacity"] = current
        bounded, _, _ = run(args.exe, "wheel_bound_" + name,
            click(2, "1:/_opacity") + wheel(5, "1:/_opacity", ticks), data=data)
        assert bounded["document"][1]["_opacity"] == expected and not bounded["error"]
    for name, current, ticks, expected, overflow in [
        ("uint_precise", 18446744073709551615, -1, 18446744073709551614, False),
        ("uint_overflow", 18446744073709551615, 1, 18446744073709551615, True),
        ("int_overflow", -9223372036854775808, -1, -9223372036854775808, True),
        ("negative", 0, -1, -1, False),
    ]:
        data = fixture(); data[1]["_components"] = [ref(13)]
        data.append({"__type__": "CustomCounter", "node": ref(1), "_enabled": True, "customNumber": current})
        target = "13:/customNumber"
        integer, _, _ = run(args.exe, "wheel_" + name,
            click(2, "1:section") + click(5, target) + wheel(8, target, ticks), data=data)
        assert integer["document"][13]["customNumber"] == expected and bool(integer["error"]) == overflow

    for name, type_name, key, start, ticks, fast, expected in [
        ("progress", "cc.ProgressBar", "_N$progress", 0.5, 1, False, 0.6),
        ("progress_upper", "cc.ProgressBar", "_N$progress", 0.5, 1, True, 1),
        ("progress_lower", "cc.ProgressBar", "_N$progress", 0.5, -1, True, 0),
        ("slider", "cc.Slider", "_N$progress", 0.5, 1, False, 0.6),
        ("fill_start", "cc.Sprite", "_fillStart", 0.5, 1, False, 0.6),
        ("fill_range", "cc.Sprite", "_fillRange", 0.5, -1, False, 0.4),
    ]:
        data = fixture(); data[1]["_components"] = [ref(13)]
        data.append({"__type__": type_name, "node": ref(1), "_enabled": True, key: start})
        if type_name == "cc.Sprite": data[13]["_type"] = 3
        target = "13:/" + key
        actions = [{"frame": 2, "op": "scroll", "y": 300}] + click(5, target)
        if fast: actions.append({"frame": 8, "op": "key", "key": "shift", "down": True})
        result, _, _ = run(args.exe, "wheel_" + name, actions + wheel(8, target, ticks), data=data)
        assert result["document"][13][key] == expected and not result["error"], result

    for fill_type, mode, expected in [(0, "horizontal", 0.5), (1, "vertical", 0.5), (2, "radial", 0.6)]:
        data = fixture(); data[1]["_components"] = [ref(13)]
        data.append({"__type__": "cc.Sprite", "node": ref(1), "_enabled": True, "_type": 3, "_fillType": fill_type,
                     "_fillCenter": {"__type__": "cc.Vec2", "x": 0.5, "y": 0.5}})
        target = "13:/_fillCenter/x"
        centered, _, _ = run(args.exe, "wheel_fill_center_" + mode, [{"frame": 2, "op": "scroll", "y": 300}] +
            click(5, target) + wheel(8, target, 1), data=data)
        assert "13:/_fillCenter:label" in centered["controls"] and target in centered["controls"], mode
        assert centered["document"][13]["_fillCenter"]["x"] == expected and not centered["error"], mode

    for name, text, ticks, fast, expected, absolute in [
        ("pixels", "-2.5px", 1, False, -1.5, True),
        ("percent", "25%", 1, False, 0.26, False),
        ("percent_shift", "25%", -1, True, 0.15, False),
    ]:
        target = "3:/_left"
        actions = [{"frame": 2, "op": "scroll", "y": 350}] + click(4, "3:/@isAlignLeft") + text_edit(8, target, text, False)
        if fast: actions.append({"frame": 15, "op": "key", "key": "shift", "down": True})
        result, _, _ = run(args.exe, "wheel_widget_" + name, actions + wheel(15, target, ticks),
                           inspect=8, data=widget_fixture(), frames=32)
        assert result["document"][3]["_left"] == expected and result["document"][3]["_isAbsLeft"] == absolute
        assert not result["error"], result

    target = "1:/@scale/x"
    saved, before, after = run(args.exe, "wheel_saved", click(2, target) + wheel(5, target, 1) + click(9, "save"))
    assert not saved["dirty"] and before != after and json.loads(after)[1]["_trs"]["array"][7] == 1.1
    reloaded, before, after = run(args.exe, "wheel_reloaded", data=json.loads(after))
    assert not reloaded["dirty"] and before == after and reloaded["document"][1]["_trs"]["array"][7] == 1.1
    for scale in (1, 1.5, 2):
        actions = [{"frame": 1, "op": "panel", "width": 200 * scale}] + click(3, target) + wheel(6, target, 1)
        result, _, _ = run(args.exe, f"wheel_narrow_{scale}", actions, scale=scale)
        assert result["document"][1]["_trs"]["array"][7] == 1.1 and not result["error"]
    print("All numeric wheel GUI scenarios passed; screenshots and reports:", OUT)


def run_panel_tests(args):
    toggle = "node-panel-toggle"
    for scale in [1, 1.5, 2]:
        width = [{"frame": 1, "op": "panel", "width": 360 * scale}]
        baseline, _, _ = run(args.exe, f"panel_tree_{scale}", width, inspect=None, scale=scale)
        hidden, before, after = run(args.exe, f"panel_hidden_{scale}", width + click(4, toggle),
                                    inspect=None, scale=scale)
        assert hidden["nodePanelCollapsed"] and before == after and not hidden["dirty"]
        assert hidden["focusPanel"] == 2 and "node-panel-splitter" not in hidden["controls"]
        assert not any(key.startswith("node:") for key in hidden["controls"])
        assert hidden["canvasSize"][0] > baseline["canvasSize"][0] + 200 * scale
        assert hidden["canvasSize"][1] == baseline["canvasSize"][1]
        assert hidden["imageHash"] == baseline["imageHash"]
        rect, button = hidden["controls"]["node-panel"], hidden["controls"][toggle]
        assert rect[0] <= button[0] < button[2] <= rect[2]
        reopened, before, after = run(args.exe, f"panel_reopened_{scale}",
            width + click(4, toggle) + click(10, toggle) + click(14, toggle) + click(18, toggle),
            inspect=None, scale=scale)
        assert not reopened["nodePanelCollapsed"] and before == after
        assert reopened["nodePanelWidth"] == 360 * scale and reopened["canvasSize"] == baseline["canvasSize"]
        assert reopened["selected"] == baseline["selected"] and reopened["treeScroll"] == baseline["treeScroll"]
        assert abs(reopened["zoom"] - baseline["zoom"]) < 1e-5
        assert all(abs(a - b) < 1e-5 for a, b in zip(reopened["pan"], baseline["pan"]))

        narrow = [{"frame": 1, "op": "panel", "width": 200 * scale},
                  {"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "Changed"}]
        layout, before, after = run(args.exe, f"panel_narrow_{scale}",
            narrow + click(4, toggle) + click(10, toggle), scale=scale)
        assert layout["inspector"] and not layout["nodePanelCollapsed"] and layout["dirty"] and before == after
        c = layout["controls"]
        keys = ["back", "save", "inspector-language-zh", "inspector-language-en", toggle]
        if "panel-title" in c:
            keys.append("panel-title")
        for key in keys:
            assert c["node-panel"][0] <= c[key][0] < c[key][2] <= c["node-panel"][2]
        for i, key in enumerate(keys):
            for other in keys[i + 1:]:
                a, b = c[key], c[other]
                assert a[2] <= b[0] or b[2] <= a[0] or a[3] <= b[1] or b[3] <= a[1], (key, other)
        assert c["inspector-language-zh"][2] <= c["inspector-language-en"][0]
        assert c["inspector-language-en"][2] <= c[toggle][0]
        assert c["inspector-language-zh"][1] == c["inspector-language-en"][1] == c[toggle][1]

    draft = text_edit(2, "2:/_string", "Panel draft", enter=False)
    hidden, before, after = run(args.exe, "panel_draft_hidden", draft + click(9, toggle))
    assert hidden["nodePanelCollapsed"] and hidden["inspector"] and hidden["dirty"] and before == after
    assert hidden["document"][2]["_string"] == "Panel draft" and "save" not in hidden["controls"]
    assert "2:/_string" not in hidden["controls"] and not hidden["unsavedPopup"]
    restored, before, after = run(args.exe, "panel_draft_restored", draft + click(9, toggle) + click(14, toggle))
    assert restored["inspector"] and restored["dirty"] and before == after
    assert restored["document"][2]["_string"] == "Panel draft" and "save" in restored["controls"]
    saved, before, after = run(args.exe, "panel_draft_saved",
        draft + click(9, toggle) + click(14, toggle) + click(18, "save"))
    assert not saved["dirty"] and before != after and json.loads(after)[2]["_string"] == "Panel draft"

    invalid = text_edit(2, "1:/_opacity", "999", enter=False) + click(9, toggle)
    bad, before, after = run(args.exe, "panel_invalid_hidden", invalid)
    assert bad["nodePanelCollapsed"] and bad["drafts"] and bad["error"] and before == after
    assert bad["document"][1]["_opacity"] == 255 and not bad["unsavedPopup"]
    kept, before, after = run(args.exe, "panel_invalid_restored",
        invalid + click(12, toggle) + copy_text(16, "1:/_opacity"), frames=28)
    assert kept["clipboard"] == "999" and kept["drafts"] and before == after
    fixed, before, after = run(args.exe, "panel_invalid_fixed",
        invalid + click(12, toggle) + text_edit(16, "1:/_opacity", "128"), frames=28)
    assert not fixed["error"] and fixed["document"][1]["_opacity"] == 128 and before == after

    scroll = [{"frame": 2, "op": "scroll", "y": 350}]
    base, _, _ = run(args.exe, "panel_inspector_scroll", scroll)
    restored, _, _ = run(args.exe, "panel_inspector_scroll_restored", scroll + click(6, toggle) + click(12, toggle))
    assert base["inspectorScroll"] > 0 and restored["inspectorScroll"] == base["inspectorScroll"]

    tree = [{"__type__": "cc.Prefab", "data": ref(1)}, node("Root", children=range(2, 62))]
    tree += [node(f"Child{i:02d}_with_a_long_name_for_horizontal_scrolling", parent=1) for i in range(2, 62)]
    # Shot mode selects an overlapping child and already opens the root.
    tree_scroll = [{"frame": 5, "op": "tree-scroll", "x": 40, "y": 400}]
    base, _, _ = run(args.exe, "panel_tree_scroll", tree_scroll, inspect=None, data=tree)
    restored, before, after = run(args.exe, "panel_tree_scroll_restored",
        tree_scroll + click(8, toggle) + click(14, toggle), inspect=None, data=tree)
    assert all(v > 0 for v in base["treeScroll"]) and restored["treeScroll"] == base["treeScroll"]
    assert "node:61" in restored["controls"] and before == after

    # 预览图可选中节点；节点树收起后预览图不再响应选择（不改选、也不清空），
    # 展开后原选中节点重新高亮并出现在树里。
    picked = click(2, "preview-canvas")
    hidden, _, _ = run(args.exe, "panel_canvas_selection_hidden",
                       picked + click(6, toggle) + click(10, "preview-canvas"), inspect=None)
    assert hidden["nodePanelCollapsed"] and hidden["selected"] == 8
    shown, _, _ = run(args.exe, "panel_canvas_selection_shown",
                      picked + click(6, toggle) + click(10, "preview-canvas") + click(14, toggle), inspect=None)
    assert not shown["nodePanelCollapsed"] and shown["selected"] == 8 and "node:8" in shown["controls"]
    assert not shown["treeRevealPending"] and not shown["treeScrollPending"]
    blank = click(10, "preview-canvas")
    for action in blank:
        action.update(x=0.01, y=0.01)
    # 收起态下画布空白点击同样不生效：既不清空选中（也不改选）。展开后仍是原选中节点。
    cleared, _, _ = run(args.exe, "panel_canvas_clear",
                        picked + click(6, toggle) + blank + click(14, toggle), inspect=None)
    assert not cleared["nodePanelCollapsed"] and cleared["selected"] == 8

    other = PREFABS / "Other.prefab"
    switched, before, after = run(args.exe, "panel_switch_prefab",
        click(2, toggle) + [{"frame": 6, "op": "open", "path": str(other)}], inspect=None)
    assert switched["nodePanelCollapsed"] and Path(switched["current"]) == other and before == after
    empty, _, _ = run(args.exe, "panel_no_prefab_hidden", click(2, toggle), inspect=None, open_prefab=False)
    assert empty["nodePanelCollapsed"] and not empty["current"]
    empty_shown, _, _ = run(args.exe, "panel_no_prefab_shown",
        click(2, toggle) + click(8, toggle), inspect=None, open_prefab=False)
    assert not empty_shown["nodePanelCollapsed"] and not empty_shown["current"]
    print("All node panel scenarios passed; screenshots and reports:", OUT)


def check_widget_scrollbar_layout(exe):
    def diagram_size(controls):
        left, top, right, bottom = controls["3:widget-diagram"]
        return right - left, bottom - top

    def content_width(controls):
        left, _, right, _ = controls["3:widget-panel"]
        return right - left

    data = widget_fixture(9)
    data[8]["_components"] = [ref(3)]
    data[3]["_target"] = ref(6)
    width = 1400
    setup = [{"frame": 2, "op": "viewport-size", "width": width, "height": 1000}]
    setup += click(6, "inspector-toggle") + [
        {"frame": 10, "op": "inspector-panel", "width": 280},
        {"frame": 10, "op": "inspect", "id": 8},
    ]
    name = "widget_scrollbar_baseline"
    widths = setup + [
        {"frame": 16, "op": "reference-checkpoint", "label": "normal"},
        {"frame": 18, "op": "inspector-panel", "width": 314},
        {"frame": 24, "op": "reference-checkpoint", "label": "wide"},
        {"frame": 26, "op": "viewport-size", "width": 880, "height": 1000},
        {"frame": 32, "op": "reference-checkpoint", "label": "narrow"},
        {"frame": 34, "op": "viewport-size", "width": 880, "height": 760},
        {"frame": 40, "op": "reference-checkpoint", "label": "narrow-overflow"},
        {"frame": 42, "op": "viewport-size", "width": width, "height": 1000},
        {"frame": 46, "op": "inspector-panel", "width": 280},
        {"frame": 50, "op": "scroll", "y": 100},
    ]
    baseline, _, _ = run(exe, name, widths, inspect=None, data=data, frames=56)
    assert baseline["inspectorDocked"] and baseline["selected"] == 8
    assert baseline["inspectorScroll"] == 0
    width_samples = {event["label"]: event["controls"] for event in baseline["events"]
                     if event["op"] == "reference-checkpoint"}
    narrow, normal, wide = (width_samples[label] for label in ("narrow", "normal", "wide"))
    assert content_width(narrow) < content_width(normal) < content_width(wide)
    assert diagram_size(normal) == diagram_size(wide), (diagram_size(normal), diagram_size(wide))
    assert 0 < diagram_size(narrow)[0] < diagram_size(normal)[0]
    narrow_overflow = width_samples["narrow-overflow"]
    assert content_width(narrow_overflow) < content_width(narrow)
    assert diagram_size(narrow_overflow) == diagram_size(narrow)

    controls = baseline["controls"]
    bottom = controls["component-add"][3]
    viewport_bottom = controls["inspector-content"][3]
    assert bottom < viewport_bottom
    with Image.open(OUT / (name + ".png")) as shot:
        fitting_height = round(shot.height - viewport_bottom + bottom)

    # Leave a short overflow. The old layout shrank the Widget diagram by the
    # scrollbar width on alternating frames, fitting it again and hiding the bar.
    actions = setup + [
        {"frame": 20, "op": "viewport-size", "width": width, "height": fitting_height - 6},
        *[{"frame": frame, "op": "reference-checkpoint"} for frame in range(25, 31)],
        {"frame": 32, "op": "scroll", "y": 100},
    ]
    result, before, after = run(exe, "widget_scrollbar_layout_stable", actions, inspect=None, data=data, frames=38)
    samples = [event["controls"] for event in result["events"] if event["op"] == "reference-checkpoint"]
    assert len(samples) == 6
    for key in ("3:widget-diagram", "3:widget-panel", "component-add"):
        assert all(sample[key] == samples[0][key] for sample in samples), (key, [sample[key] for sample in samples])
    assert diagram_size(samples[0]) == diagram_size(controls)
    assert content_width(samples[0]) < content_width(controls)
    assert result["inspectorScroll"] > 0
    assert before == after and not result["dirty"]


def run_widget_tests(args):
    check_widget_scrollbar_layout(args.exe)
    widget_scroll = [{"frame": 2, "op": "scroll", "y": 500}]
    idle, before, after = run(args.exe, "widget_idle", widget_scroll, inspect=8, data=widget_fixture())
    assert not idle["dirty"] and before == after
    assert all(f"3:/_{edge}" not in idle["controls"] for edge in ["left", "right", "top", "bottom"])
    edges = widget_scroll + click(4, "3:/@isAlignLeft") + click(8, "3:/@isAlignRight") + \
        click(12, "3:/@isAlignTop") + click(16, "3:/@isAlignBottom")
    active, _, _ = run(args.exe, "widget_edges", edges, inspect=8, data=widget_fixture())
    assert active["document"][3]["_alignFlags"] == 45
    assert all(f"3:/_{edge}" in active["controls"] for edge in ["left", "right", "top", "bottom"])
    centered, _, _ = run(args.exe, "widget_centers", edges + click(20, "3:/@isAlignHorizontalCenter") +
        click(24, "3:/@isAlignVerticalCenter"), inspect=8, data=widget_fixture(), frames=32)
    assert centered["document"][3]["_alignFlags"] == 18
    assert all(f"3:/_{edge}" not in centered["controls"] for edge in ["left", "right", "top", "bottom"])
    assert "3:/_horizontalCenter" in centered["controls"] and "3:/_verticalCenter" in centered["controls"]
    active_data = widget_fixture(45)
    active_data[3]["_left"] = -2.5
    active_data[3]["_bottom"] = 642
    for scale in [1, 1.5, 2]:
        for narrow in [False, True]:
            actions = [{"frame": 2, "op": "scroll", "y": 350 * scale}]
            if narrow:
                actions.insert(0, {"frame": 1, "op": "panel", "width": 200 * scale})
            layout, before, after = run(args.exe, f"widget_layout_{scale}_{narrow}", actions, inspect=8,
                data=active_data, scale=scale)
            assert before == after and not layout["dirty"]
            c = layout["controls"]
            square = c["3:widget-diagram"]
            assert c["3:/@isAlignLeft"][2] <= square[0] and c["3:/@isAlignRight"][0] >= square[2]
            assert c["3:/@isAlignTop"][3] < square[1] and c["3:/@isAlignBottom"][1] > square[3]
            assert c["3:/_left"][1] >= c["3:/@isAlignLeft"][3] and c["3:/_right"][1] >= c["3:/@isAlignRight"][3]
            assert c["3:/@isAlignHorizontalCenter"][1] > c["3:/@isAlignBottom"][3]
            assert c["3:/_target"][1] > c["3:/@isAlignVerticalCenter"][3] and c["3:/alignMode"][1] > c["3:/_target"][3]
            bounds = c["3:widget-panel"]
            for key, rect in c.items():
                if key.startswith("3:") and key != "3:/_enabled":
                    assert bounds[0] - 1 <= rect[0] <= rect[2] <= bounds[2] + 1, (key, rect, bounds)
            assert "3:/_isAbsLeft" not in c and "3:/_isAbsTop" not in c
            assert c["3:/@isAlignTop"][1] > c["back"][3]
    pixel, before, after = run(args.exe, "widget_pixels", widget_scroll + text_edit(4, "3:/_left", "-2.5px"),
        inspect=8, data=widget_fixture(8))
    assert pixel["document"][3]["_left"] == -2.5 and pixel["document"][3]["_isAbsLeft"] and before == after
    percent, before, after = run(args.exe, "widget_percent", widget_scroll + text_edit(4, "3:/_left", "25%"),
        inspect=8, data=widget_fixture(8))
    assert percent["document"][3]["_left"] == 0.25 and not percent["document"][3]["_isAbsLeft"] and before == after
    assert percent["imageHash"] != idle["imageHash"]
    percent_data = widget_fixture(8)
    percent_data[3]["_left"] = 0.25
    percent_data[3]["_isAbsLeft"] = False
    no_unit, _, _ = run(args.exe, "widget_preserve_unit", widget_scroll + text_edit(4, "3:/_left", "12.5"),
        inspect=8, data=percent_data)
    assert no_unit["document"][3]["_left"] == 0.125 and not no_unit["document"][3]["_isAbsLeft"]
    invalid, before, after = run(args.exe, "widget_invalid", widget_scroll + text_edit(4, "3:/_left", "25bad"),
        inspect=8, data=widget_fixture(8))
    assert invalid["error"] and invalid["document"][3]["_left"] == 0 and invalid["document"][3]["_isAbsLeft"] and before == after
    fixed, _, _ = run(args.exe, "widget_fix_invalid", widget_scroll + text_edit(4, "3:/_left", "25bad") +
        text_edit(14, "3:/_left", "7.5%"), inspect=8, data=widget_fixture(8), frames=28)
    assert not fixed["error"] and fixed["document"][3]["_left"] == 0.075
    restored, before, after = run(args.exe, "widget_restore", widget_scroll + text_edit(4, "3:/_left", "25%") +
        text_edit(14, "3:/_left", "0px"), inspect=8, data=widget_fixture(8), frames=28)
    assert not restored["dirty"] and "save" not in restored["controls"] and before == after
    hidden_margin, _, _ = run(args.exe, "widget_hide_margin", widget_scroll + text_edit(4, "3:/_left", "25%") +
        click(14, "3:/@isAlignLeft"), inspect=8, data=widget_fixture(8))
    assert hidden_margin["document"][3]["_left"] == 0.25 and "3:/_left" not in hidden_margin["controls"]
    target, _, _ = run(args.exe, "widget_target", widget_scroll + click(4, "3:/_target:choose") +
        click(8, "node-choice:6") + click(12, "reference-confirm"), inspect=8, data=widget_fixture())
    assert target["document"][3]["_target"] == ref(6) and "reference-confirm" not in target["controls"]
    none_data = widget_fixture()
    none_data[3]["_target"] = ref(6)
    none, _, _ = run(args.exe, "widget_target_none", widget_scroll + click(4, "3:/_target:choose") +
        click(8, "node-choice:None") + click(12, "reference-confirm"), inspect=8, data=none_data)
    assert none["document"][3]["_target"] is None
    for name, value in [("ONCE", 0), ("ON_WINDOW_RESIZE", 1), ("ALWAYS", 2)]:
        mode, _, _ = run(args.exe, f"widget_mode_{name}", widget_scroll + click(4, "3:/alignMode") +
            click(8, "3:/alignMode:option:" + name), inspect=8, data=widget_fixture())
        assert mode["document"][3]["alignMode"] == value
    saved, before, after = run(args.exe, "widget_saved", widget_scroll + text_edit(4, "3:/_left", "25%") +
        click(14, "save"), inspect=8, data=widget_fixture(8))
    assert not saved["dirty"] and before != after and json.loads(after)[3]["_left"] == 0.25
    loaded, before, after = run(args.exe, "widget_reloaded", widget_scroll, inspect=8, data=json.loads(after))
    assert not loaded["dirty"] and before == after and not loaded["document"][3]["_isAbsLeft"]
    extra_data = widget_fixture()
    extra_data[3]["customNote"] = "kept"
    extra, before, after = run(args.exe, "widget_unknown_field", widget_scroll, inspect=8, data=extra_data)
    assert "3:/customNote" not in extra["controls"] and extra["document"][3]["customNote"] == "kept" and before == after
    invalid_target_data = widget_fixture()
    invalid_target_data[3]["_target"] = ref(999)
    unresolved, before, after = run(args.exe, "widget_invalid_target", widget_scroll,
        inspect=8, data=invalid_target_data)
    assert unresolved["document"][3]["_target"] == ref(999) and before == after
    assert "3:/_target:warning" in unresolved["controls"]
    assert "3:/_target:choose" in unresolved["controls"]
    print("All Widget GUI scenarios passed; screenshots and reports:", OUT)


def run_live_text_tests(args):
    def key(frame, name):
        return [{"frame": frame, "op": "key", "key": name, "down": True},
                {"frame": frame + 1, "op": "key", "key": name, "down": False}]

    def checkpoint(frame):
        return {"frame": frame, "op": "tree-checkpoint"}

    def states(report):
        return [e for e in report["events"] if e["op"] == "tree-checkpoint"]

    for kind in ("label", "label_alias", "richtext"):
        data = fixture()
        data[1]["_components"] = [ref(2)]
        data[1]["_children"] = []
        if kind == "label_alias":
            del data[2]["_string"]
        elif kind == "richtext":
            data[2] = {"__type__": "cc.RichText", "node": ref(1), "_enabled": True,
                       "_N$string": "Original", "_N$fontSize": 24, "_N$lineHeight": 28,
                       "_N$maxWidth": 320, "_isSystemFontUsed": True, "_fontFamily": "Arial"}
        storage = "_string" if kind == "label" else "_N$string"
        field = "2:/" + storage
        typed = text_edit(3, field, "中", enter=False) + [checkpoint(10),
            {"frame": 13, "op": "text", "value": "文"}, checkpoint(16)]
        typed += key(19, "backspace") + [checkpoint(22),
            {"frame": 25, "op": "text", "value": "粘贴内容"}, checkpoint(28)]
        typed += key(31, "ctrl+a") + key(35, "backspace") + [checkpoint(38)]
        report, before, after = run(args.exe, kind + "_live_text", [checkpoint(2)] + typed + [
            {"frame": 41, "op": "undo"}, checkpoint(44),
            {"frame": 47, "op": "redo"}, checkpoint(50)], data=data, frames=54)
        observed = states(report)
        assert before == after and not report["error"] and not report["drafts"]
        for index, expected in enumerate(("中", "中文", "中", "中粘贴内容", ""), 1):
            state = observed[index]
            assert state["textInputActive"], (kind, index, state)
            assert state["document"][2][storage] == expected and state["dirty"]
            if kind == "label":
                assert state["document"][2]["_N$string"] == expected
            assert state["revision"] > observed[index - 1]["revision"]
            assert state["renderedRevision"] == state["revision"]
            assert state["imageHash"] != observed[index - 1]["imageHash"]
        assert observed[6]["document"] == data and not observed[6]["dirty"], "one undo restores all continuous input"
        assert observed[7]["document"][2][storage] == "" and report["canUndo"] and not report["canRedo"]

        # Enter inserts a newline, then starts a new undo group for subsequent input.
        newline = text_edit(3, field, "第一行", enter=False) + key(11, "enter") + [checkpoint(15),
            {"frame": 18, "op": "text", "value": "第二行"}, checkpoint(21),
            {"frame": 24, "op": "undo"}, checkpoint(27)]
        report, before, after = run(args.exe, kind + "_live_newline", newline, data=data, frames=30)
        observed = states(report)
        assert observed[0]["document"][2][storage] == "第一行\n" and observed[0]["textInputActive"]
        assert observed[1]["document"][2][storage] == "第一行\n第二行"
        assert observed[2]["document"][2][storage] == "第一行\n" and before == after

        saved = text_edit(3, field, "保存内容", enter=False) + [{"frame": 11, "op": "save"},
            {"frame": 15, "op": "text", "value": "追加"}, checkpoint(18),
            {"frame": 21, "op": "undo"}, checkpoint(24)]
        report, before, after = run(args.exe, kind + "_live_save", saved, data=data, frames=28)
        observed = states(report)
        assert observed[0]["document"][2][storage] == "保存内容追加" and observed[0]["textInputActive"]
        assert observed[1]["document"][2][storage] == "保存内容" and not report["dirty"]
        assert before != after and json.loads(after)[2][storage] == "保存内容"

        separated = text_edit(3, field, "First", enter=False) + click(11, "1:/_opacity")
        separated += text_edit(15, field, "Second", enter=False) + [
            {"frame": 23, "op": "undo"}, checkpoint(26),
            {"frame": 29, "op": "undo"}, checkpoint(32)]
        report, before, after = run(args.exe, kind + "_live_blur", separated, data=data, frames=36)
        observed = states(report)
        assert observed[0]["document"][2][storage] == "First"
        assert observed[1]["document"] == data and not report["canUndo"] and before == after

    # Partially typed RichText markup must be accepted and rendered during editing.
    markup = "<color=#ff0000>红色"
    report, before, after = run(args.exe, "richtext_live_markup",
        text_edit(3, "2:/_N$string", markup, enter=False) + [checkpoint(11),
            {"frame": 14, "op": "text", "value": "</color>"}, checkpoint(18),
            {"frame": 21, "op": "undo"}, checkpoint(25)], data=data, frames=28)
    observed = states(report)
    assert observed[0]["document"][2]["_N$string"] == markup and observed[0]["textInputActive"]
    assert observed[1]["document"][2]["_N$string"] == markup + "</color>" and observed[1]["textInputActive"]
    assert observed[2]["document"] == data and not report["error"] and before == after

    report, before, after = run(args.exe, "live_text_conflict",
        text_edit(3, "2:/_string", "Local", enter=False) + [
            {"frame": 11, "op": "set", "id": 2, "path": "/_string", "value": "External"},
            {"frame": 15, "op": "text", "value": " append"}, checkpoint(19)])
    assert states(report)[0]["textInputActive"] and report["document"][2]["_string"] == "External"
    assert report["drafts"] and "其他分页" in report["error"] and before == after

    shared = text_edit(3, "2:/_string", "First tab", enter=False) + [
        {"frame": 11, "op": "new-tab", "path": str(PREFABS / "Working.prefab")},
        {"frame": 15, "op": "inspect", "id": 1}]
    shared += text_edit(19, "2:/_string", "Second tab", enter=False) + [
        {"frame": 27, "op": "undo"}, checkpoint(31),
        {"frame": 35, "op": "activate-tab", "tab": 1},
        {"frame": 39, "op": "undo"}, checkpoint(43)]
    report, before, after = run(args.exe, "live_text_shared_tabs", shared, frames=46)
    observed = states(report)
    assert observed[0]["document"][2]["_string"] == "First tab"
    assert observed[1]["document"] == fixture() and not report["canUndo"] and before == after

    # Non-text properties retain their existing deferred submission behavior.
    for target, object_id, storage, value in (("1:/_name", 1, "_name", "Pending"),
                                               ("1:/_opacity", 1, "_opacity", "128")):
        report, before, after = run(args.exe, "text_scope_" + storage,
            text_edit(3, target, value, enter=False) + [checkpoint(12)])
        assert states(report)[0]["textInputActive"] and report["drafts"] and not report["dirty"]
        assert report["document"][object_id][storage] == fixture()[object_id][storage] and before == after
    print("All live text GUI scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
