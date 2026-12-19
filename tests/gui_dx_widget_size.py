"""Exercise the DX Widget size target through the inspector and the CLI state pipeline."""
import argparse
import json
import math
import os
import subprocess
from pathlib import Path

import gui_inspector_edit as ui
from gui_ai_commands import action, values
from gui_ai_node_query import query, selected
from gui_list_view import hover_click
from layout_component_parity import node, ref


OUT = ui.ROOT / "tests/out/dx_widget_size"


def project(dx):
    directory = OUT / "Tools/CocosCreator" / ("project_hd" if dx else "project")
    fixtures = directory / "assets/Fixtures"
    fixtures.mkdir(parents=True, exist_ok=True)
    profile = {"version": "2.4.9"}
    if dx:
        profile["ui_solution"] = "hd"
        for asset in ("UIAtlas", "Texture", "Fonts"):
            (directory / "assets" / asset).mkdir(exist_ok=True)
    (directory / "project.json").write_text(json.dumps(profile), encoding="utf-8")
    return fixtures


def attach_widget(data, owner, **fields):
    component = ui.fixture()[3]
    component.update(node=ref(owner), **fields)
    data[owner]["_components"].append(ref(len(data)))
    data.append(component)
    return component


def fixture():
    data = [
        {"__type__": "cc.Prefab", "data": ref(1)},
        node("Root", children=(2,), width=400, height=300),
        node("Wnd_All", parent=1, children=(3,), width=30, height=40),
        node("WndFlexContainer_Msg", parent=2, children=(4,), width=80, height=60),
        node("Text", parent=3, width=150, height=70, scale=2),
    ]
    attach_widget(data, 2)
    return data


def test_layout(exe, dx, vk):
    def state(data, folder=dx):
        source = folder / "Layout.prefab"
        source.write_text(json.dumps(data), encoding="utf-8")
        result = subprocess.run([exe, "state", source], capture_output=True, encoding="utf-8",
                                check=True, timeout=30)
        return {int(item["sourceId"]): item for item in json.loads(result.stdout)["nodes"]}

    def size(nodes, node_id, width, height):
        actual = nodes[node_id]["contentSize"]
        expected = (width, height)
        assert (actual["width"], actual["height"]) == expected, (node_id, actual, expected)

    data = fixture()
    widget = data[5]
    widget.update(sizeAnchorTarget=ref(3), sizeAnchorWidth=True, sizeAnchorHeight=True,
                  sizeAnchorWidthOffset=0, sizeAnchorHeightOffset=20)
    size(state(data), 2, 80, 80)
    size(state(data, vk), 2, 30, 40)

    inner = attach_widget(data, 3, sizeAnchorTarget=ref(4), sizeAnchorWidth=True,
                          sizeAnchorHeight=True, sizeAnchorWidthOffset=-7, sizeAnchorHeightOffset=3)
    widget.update(_alignFlags=45, _left=7, _right=14, _bottom=9, _top=18)
    calculated = state(data)
    size(calculated, 3, 143, 73)  # Target content size, independent of its scale of 2.
    size(calculated, 2, 143, 93)
    position = calculated[2]["position"]
    assert position["x"] - 143 / 2 == -200 + 7 and position["y"] - 93 / 2 == -150 + 9, position
    size(state(data, vk), 2, 400 - 7 - 14, 300 - 9 - 18)

    widget["sizeAnchorWidth"] = False
    size(state(data), 2, 400 - 7 - 14, 93)
    widget.update(_alignFlags=0, sizeAnchorWidth=True, sizeAnchorWidthOffset=-500)
    size(state(data), 2, 0, 93)
    widget["sizeAnchorWidthOffset"] = 0

    # A cycle affects only the width; height still follows the independent target axis.
    inner.update(sizeAnchorTarget=ref(2), sizeAnchorHeight=False)
    calculated = state(data)
    size(calculated, 2, 30, 80)
    size(calculated, 3, 80, 60)
    inner.update(sizeAnchorWidth=False, sizeAnchorHeight=True, sizeAnchorHeightOffset=4)
    widget.update(sizeAnchorWidthOffset=5, sizeAnchorHeight=False)
    calculated = state(data)
    size(calculated, 2, 85, 40)
    size(calculated, 3, 80, 44)
    widget.update(sizeAnchorWidthOffset=0, sizeAnchorHeight=True)
    for target in (None, ref(2), ref(999), ref(5)):
        widget["sizeAnchorTarget"] = target
        size(state(data), 2, 30, 40)
    widget.update(sizeAnchorTarget=ref(3), _enabled=False)
    size(state(data), 2, 30, 40)

    # The followed node's own Layout calculates height from its children.
    data = fixture()
    data[5].update(sizeAnchorTarget=ref(3), sizeAnchorHeight=True, sizeAnchorHeightOffset=20)
    data[3]["_components"].append(ref(6))
    data.append({"__type__": "cc.Layout", "node": ref(3), "_enabled": True, "_resize": 1,
                 "_N$layoutType": 2, "_N$paddingTop": 5, "_N$paddingBottom": 7})
    calculated = state(data)
    size(calculated, 3, 80, 82)
    size(calculated, 2, 30, 102)
    # A follower wins over an own Layout that resizes the container and a parent Layout
    # that resizes its children. Keep the ordinary child's width different in each case.
    data = fixture()
    data[5].update(sizeAnchorTarget=ref(4), sizeAnchorWidth=True, sizeAnchorWidthOffset=10)
    data[2]["_components"].append(ref(6))
    data.append({"__type__": "cc.Layout", "node": ref(2), "_enabled": True, "_resize": 1,
                 "_N$layoutType": 1})
    calculated = state(data)
    size(calculated, 2, 160, 40)
    data[6]["_resize"] = 2
    attach_widget(data, 3, sizeAnchorTarget=ref(4), sizeAnchorWidth=True, sizeAnchorWidthOffset=5)
    calculated = state(data)
    size(calculated, 2, 160, 40)
    size(calculated, 3, 155, 60)
    data = fixture()
    widget = data[5]
    widget.update({"_N$targetType": 1, "_alignFlags": 45, "_target": ref(3)})
    calculated = state(data)
    size(calculated, 2, 1280, 960)
    assert calculated[2]["position"]["x"] == 640 and calculated[2]["position"]["y"] == 480
    widget.update({"_N$targetType": 0, "_target": None, "_alignFlags": 8, "_left": 10,
                   "_N$sizeAnchorTargetType": 1, "sizeAnchorWidth": True, "sizeAnchorHeight": True})
    calculated = state(data)
    size(calculated, 2, 1280, 960)
    assert calculated[2]["position"]["x"] == -200 + 10 + 640
    widget.update({"_N$targetType": 1, "_N$sizeAnchorTargetType": 0, "sizeAnchorTarget": ref(3)})
    calculated = state(data)
    size(calculated, 2, 80, 60)
    assert calculated[2]["position"]["x"] == 50
    widget.update({"_N$sizeAnchorTargetType": 1, "_alignFlags": 0, "sizeAnchorWidthOffset": 20})
    data[1]["_trs"]["array"][7:9] = [2, 2]
    data[2]["_trs"]["array"][7] = -2
    size(state(data), 2, 325, 480)
    data[1]["_eulerAngles"]["z"] = 90
    rotated = state(data)[2]["contentSize"]
    assert math.isclose(rotated["width"], 245) and math.isclose(rotated["height"], 640), rotated
    print("PASS DX and VK layout, independent axes, dependency chain, stretch, cycle and Layout")


def test_inspector(exe, dx, vk):
    ui.OUT = OUT
    ui.PREFABS = dx
    header = "5:widget-size-follow"
    target = "5:/sizeAnchorTarget"
    width = "5:/sizeAnchorWidth"
    height = "5:/sizeAnchorHeight"
    scroll = action(3, "scroll", y=1600)

    def run(name, actions, data):
        return ui.run(exe, name, actions, inspect=2, data=data,
                      frames=max((a["frame"] for a in actions), default=5) + 8)

    data = fixture()
    idle, before, after = run("dx_unconfigured", [scroll], data)
    assert header in idle["controls"] and target + ":choose" not in idle["controls"]
    assert not idle["dirty"] and before == after
    actions = [scroll] + hover_click(8, header) + [action(12, "scroll", y=1600)]
    actions += hover_click(17, target + ":choose") + ui.text_edit(24, "reference-search", "WndFlex", enter=False)
    actions += hover_click(35, "node-choice:3") + hover_click(42, "reference-confirm")
    actions += hover_click(50, width) + hover_click(57, height) + [action(62, "scroll", y=1600)]
    actions += ui.text_edit(67, height + "Offset", "20")
    actions += [action(79, "undo"), action(83, "tree-checkpoint"), action(87, "redo"), action(92, "save")]
    edited, _, after = run("dx_edit_save", actions, data)
    assert not edited["dirty"] and not edited["error"], edited["error"]
    reverted = next(e["document"][5] for e in edited["events"] if e["op"] == "tree-checkpoint")
    assert reverted.get("sizeAnchorHeightOffset", 0) == 0 and reverted["sizeAnchorHeight"]
    saved = json.loads(after)
    assert saved[5]["sizeAnchorTarget"] == ref(3)
    assert saved[5]["sizeAnchorWidth"] and saved[5]["sizeAnchorHeight"]
    assert saved[5].get("sizeAnchorWidthOffset", 0) == 0 and saved[5]["sizeAnchorHeightOffset"] == 20
    assert saved[5]["_target"] is None and saved[2]["_contentSize"] == data[2]["_contentSize"]
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")
    reopened, before, after = run("dx_reopen", [scroll, action(4, "ai-test-begin"),
        query(7, selected(2, include=["layoutSources", "positionControl"]))], saved)
    assert not reopened["dirty"] and before == after
    assert width + "Offset" in reopened["controls"] and height + "Offset" in reopened["controls"]
    assert reopened["propertyLabels"][target + ":value"] == "WndFlexContainer_Msg"
    result, = values(reopened)
    assert result["ok"], result
    sources = result["nodes"][0]["layoutSources"]
    assert sources["declared"]["height"] == 40 and sources["effective"]["height"] == 80, sources
    final = sources["finalSource"]["height"]
    assert final["stage"] == "widget-size-anchor" and final["triggerPath"] == "/sizeAnchorHeightOffset", final
    control = result["nodes"][0]["positionControl"]
    assert not control["width"]["directEditable"] and not control["height"]["directEditable"]
    controller, = control["height"]["controllers"]
    assert controller["target"]["id"] == 3
    def select_screen(frame, key):
        return hover_click(frame, key) + hover_click(frame + 5, key + ":option:全屏")
    position_type, size_type = "5:/_N$targetType", "5:/_N$sizeAnchorTargetType"
    toggled, _, screen_file = run("dx_fullscreen", [scroll] + select_screen(8, position_type) +
        select_screen(20, size_type) + [action(33, "undo"), action(36, "redo"), action(40, "save")], saved)
    screen = json.loads(screen_file)
    assert screen[5]["_N$targetType"] == screen[5]["_N$sizeAnchorTargetType"] == 1, toggled["error"]
    shown, before, after = run("dx_fullscreen_reopen", [scroll], screen)
    assert before == after and target + ":choose" not in shown["controls"]
    assert "5:/_target:choose" not in shown["controls"] and target + ":warning" not in shown["controls"]
    cleared, _, after = run("dx_clear_disable", [scroll] + hover_click(8, height) +
        hover_click(16, target + ":clear") + [action(23, "save")], saved)
    assert not cleared["dirty"] and not cleared["error"]
    assert height + "Offset" not in cleared["controls"] and target + ":warning" in cleared["controls"]
    cleared_widget = json.loads(after)[5]
    assert cleared_widget["sizeAnchorTarget"] is None and cleared_widget["sizeAnchorWidth"]
    assert cleared_widget["sizeAnchorHeight"] is False and cleared_widget["sizeAnchorHeightOffset"] == 20
    ui.PREFABS = vk
    legacy, before, after = run("vk_with_dx_fields", [scroll], saved)
    assert header not in legacy["controls"] and width not in legacy["controls"] and before == after


def test_position_target(exe, dx, vk):
    ui.OUT, ui.PREFABS = OUT, dx
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")
    data = [
        {"__type__": "cc.Prefab", "data": ref(1)},
        node("Root", children=(2, 3), width=400, height=300),
        node("Aligner", parent=1, children=(4,), x=15, y=7, width=20, height=20),
        node("SiblingTarget", parent=1, x=120, width=80, height=20),
        node("ChildTarget", parent=2, x=40, width=30, height=20),
    ]
    attach_widget(data, 2, _alignFlags=8, _left=205)

    def pick_target(name, target):
        return [action(3, "scroll", y=10000)] + hover_click(8, "5:/_target:choose") + \
            ui.text_edit(13, "reference-search", name, enter=False) + hover_click(23, f"node-choice:{target}") + \
            hover_click(30, "reference-confirm")

    def position_after(report):
        result, = values(report)
        assert result["ok"], result
        return result["nodes"][0]["layoutSources"]["effective"]

    def query_position(frame):
        return [action(frame, "ai-test-begin"), query(frame + 3, selected(2, include=["layoutSources"]))]

    actions = pick_target("SiblingTarget", 3) + [action(36, "save")] + query_position(40)
    sibling, _, after = ui.run(exe, "dx_widget_sibling", actions, inspect=2, data=data, frames=50)
    saved = json.loads(after)
    assert saved[5]["_target"] == ref(3) and saved[5]["_left"] == -75
    assert "_descendantBaseline" not in saved[5] and position_after(sibling)["x"] == 15

    actions = pick_target("ChildTarget", 4) + [action(34, "tree-checkpoint"), action(37, "undo"),
        action(40, "tree-checkpoint"), action(43, "redo"),
        action(46, "set", id=4, path="/@position", value={"__type__": "cc.Vec3", "x": 54, "y": 0, "z": 0}),
        action(50, "save")] + query_position(54)
    descendant, _, after = ui.run(exe, "dx_widget_descendant", actions, inspect=2, data=data, frames=64)
    aligned, undone = [e["document"] for e in descendant["events"] if e["op"] == "tree-checkpoint"]
    assert undone == data
    saved = json.loads(after)
    assert saved[5] == aligned[5] and saved[5]["_target"] == ref(4) and saved[5]["_left"] == -35
    assert saved[5]["_descendantBaseline"] == {"x": 15, "y": 7, "width": 20, "height": 20}
    assert position_after(descendant)["x"] == 29
    restored, before, after = ui.run(exe, "dx_widget_descendant_reopen", query_position(4), data=saved,
                                     inspect=2, frames=14)
    assert before == after and position_after(restored)["x"] == 29

    ui.PREFABS = vk
    blocked, before, after = ui.run(exe, "vk_widget_sibling_unchanged", pick_target("SiblingTarget", 3),
                                     inspect=2, data=data, frames=40)
    assert before == after and blocked["document"][5]["_target"] is None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--stage", choices=("layout", "inspector", "position"))
    parser.add_argument("--cli", type=Path, default=ui.ROOT / "prefab_preview_c++.exe")
    parser.add_argument("--gui", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    dx, vk = project(True), project(False)
    if args.stage in (None, "layout"):
        test_layout(args.cli.resolve(), dx, vk)
    if args.stage in (None, "inspector"):
        test_inspector(args.gui.resolve(), dx, vk)
    if args.stage in (None, "position"):
        test_position_target(args.gui.resolve(), dx, vk)


if __name__ == "__main__":
    main()
