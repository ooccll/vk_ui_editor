"""Exercise the move gizmo through real ImGui mouse events on isolated prefabs."""
import argparse
import json
import math
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture, ref, text_edit
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_move_gizmo"
PREFABS = OUT / "project/assets/Prefab"
SOURCE = PREFABS / "Move.prefab"


def make_fixture():
    data = fixture()
    data[1]["_contentSize"] = {"__type__": "cc.Size", "width": 500, "height": 300}
    data[8]["_trs"]["array"][:3] = [50, 20, 7]
    data[8]["_contentSize"]["width"] = 100
    data[8]["_contentSize"]["height"] = 60
    return data


def toggle(frame=4):
    return hover_click(frame, "menu-view") + hover_click(frame + 4, "menu-move-tool")


def run(exe, name, actions=(), data=None, inspect=8, scale=1, state=None, restore=False,
        frames=44, save=False):
    if not restore:
        SOURCE.write_text(json.dumps(data if data is not None else make_fixture(), ensure_ascii=False), encoding="utf-8")
    before = SOURCE.read_bytes()
    script, report = OUT / f"{name}_script.json", OUT / f"{name}.json"
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    args = [str(exe), "--no-auto-index", "--ui-scale", str(scale), "--shot", str(OUT / f"{name}.png"),
            "--shot-frames", str(frames), "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--prefab-root", str(PREFABS), "--open", str(SOURCE), "--inspect-node", str(inspect)]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    result = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert result.returncode == 0 and report.exists(), (name, result.stdout.decode("utf-8", errors="replace"))
    value = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in value["events"] if event.get("error")], (name, value["events"])
    if not save:
        assert SOURCE.read_bytes() == before, name
    assert not value["unsavedPopup"], name
    print("PASS", name, flush=True)
    return value


def near(a, b, tolerance=0.05):
    assert math.isclose(a, b, abs_tol=tolerance), (a, b)


def pointer(frame, point, down=None):
    action = {"frame": frame, "op": "pointer", "x": point[0], "y": point[1]}
    if down is not None:
        action["down"] = down
    return action


def drag(report, handle="xy", delta=(40, -25), frame=16, back=False, release=True):
    rect = report["controls"]["move-" + handle]
    start = [(rect[0] + rect[2]) / 2, (rect[1] + rect[3]) / 2]
    end = [start[0] + delta[0], start[1] + delta[1]]
    actions = [pointer(frame - 1, start), pointer(frame, start, True), pointer(frame + 2, end),
               {"frame": frame + 4, "op": "move-checkpoint"}]
    if back:
        actions += [pointer(frame + 5, start), pointer(frame + 7, start, False)]
    elif release:
        actions += [pointer(frame + 5, end, False)]
    return actions


def anchor_delta(before, after, dx, dy):
    a, b = before["moveGizmo"]["anchor"], after["moveGizmo"]["anchor"]
    near(b[0] - a[0], dx)
    near(b[1] - a[1], dy)


def skeleton_node(report, node_id):
    def find(node):
        if node["itemIndex"] == node_id:
            return node
        for child in node.get("children", []):
            found = find(child)
            if found is not None:
                return found
    result = find(report["skeleton"])
    assert result is not None, node_id
    return result


def local_position(report, node_id, linear):
    transform = skeleton_node(report, node_id)["transform"]
    x, y = transform["anchorWorldX"], transform["anchorWorldY"]
    parent = report["document"][node_id]["_parent"]
    if parent is None:
        px, py = report["moveGizmo"]["placement"]
        px += report["imageSize"][0] / 2
        py += report["imageSize"][1] / 2
    else:
        transform = skeleton_node(report, parent["__id__"])["transform"]
        px, py = transform["anchorWorldX"], transform["anchorWorldY"]
    a, b, c, d = linear
    determinant = a * d - b * c
    return ((d * (x - px) - c * (y - py)) / determinant,
            (a * (y - py) - b * (x - px)) / determinant)


def snapped_move(before, after, delta=(40, -25), handle="xy", linear=(1, 0, 0, 1)):
    node_id = before["selected"]
    original = before["document"][node_id]["_trs"]["array"]
    base = list(original[:2])
    # Widget 的生效位置可能不同于序列化位置，使用布局报告中的世界锚点还原。
    effective = local_position(before, node_id, linear)
    for component in before["document"][node_id]["_components"]:
        widget = before["document"][component["__id__"]]
        if widget["__type__"] == "cc.Widget" and widget.get("_enabled", True):
            flags = widget["_alignFlags"]
            if flags & 56:
                base[0] = effective[0]
            if flags & 7:
                base[1] = effective[1]
    wx = 0 if handle == "y" else delta[0] / before["zoom"]
    wy = 0 if handle == "x" else -delta[1] / before["zoom"]
    a, b, c, d = linear
    determinant = a * d - b * c
    target = (base[0] + (d * wx - c * wy) / determinant,
              base[1] + (a * wy - b * wx) / determinant)
    expected = [math.copysign(math.floor(abs(value) + 0.5), value) for value in target]
    pos = after["document"][node_id]["_trs"]["array"]
    assert pos[:2] == expected, (pos[:2], expected, target)
    assert pos[2:] == original[2:]
    dx, dy = expected[0] - base[0], expected[1] - base[1]
    anchor_delta(before, after, (a * dx + c * dy) * before["zoom"],
                 -(b * dx + d * dy) * before["zoom"])
    for actual, wanted in zip(local_position(after, node_id, linear), expected):
        near(actual, wanted)
    for event in after["events"]:
        if event["op"] == "move-checkpoint":
            assert event["active"]
            values = event["document"][node_id]["_trs"]["array"][:2]
            assert all(float(value).is_integer() for value in values), values


def widget_fixture(flags=9, percent=False, target=False, root=False):
    data = make_fixture()
    owner = 1 if root else 8
    if not root:
        data[1]["_components"].remove(ref(3))
        data[8]["_components"].append(ref(3))
    data[3]["node"] = ref(owner)
    data[3]["_alignFlags"] = flags
    data[3].update(_left=0.2 if percent else 60, _right=0.3 if percent else 80,
                   _bottom=0.1 if percent else 30, _top=0.2 if percent else 40,
                   _horizontalCenter=0.1 if percent else 15, _verticalCenter=0.1 if percent else 10)
    if percent:
        for key in list(data[3]):
            if key.startswith("_isAbs"):
                data[3][key] = False
    if target:
        data[6]["_active"] = True
        data[1]["_children"] = [ref(6)]
        data[6]["_children"] = [ref(8)]
        data[8]["_parent"] = ref(6)
        data[6]["_trs"]["array"][7:9] = [-2, 0.5]
        data[3]["_target"] = ref(1)
    return data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe
    PREFABS.mkdir(parents=True, exist_ok=True)
    for scale in (1, 1.5, 2):
        base = run(exe, f"disabled_{scale}", toggle(), scale=scale)
        assert not base["moveGizmo"]["enabled"] and not base["moveGizmo"]["visible"]
        assert not {"move-x", "move-y", "move-xy"}.intersection(base["controls"])
        enabled = run(exe, f"default_enabled_{scale}", scale=scale)
        assert enabled["moveGizmo"]["enabled"] and enabled["moveGizmo"]["visible"]
        assert not enabled["dirty"] and not enabled["canUndo"] and enabled["imageHash"] == base["imageHash"]
        for handle, delta in (("x", (40, -25)), ("y", (40, -25)), ("xy", (40, -25))):
            moved = run(exe, f"move_{handle}_{scale}", drag(enabled, handle, delta), scale=scale)
            pos = moved["document"][8]["_trs"]["array"]
            snapped_move(enabled, moved, delta, handle)
            assert pos[2] == 7 and moved["selected"] == 8 and moved["dirty"] and moved["canUndo"]
            assert pos[3:] == enabled["document"][8]["_trs"]["array"][3:]
            middle = next(event for event in moved["events"] if event["op"] == "move-checkpoint")
            assert middle["active"] and middle["dirty"] and middle["document"][8]["_trs"] == moved["document"][8]["_trs"]
        actions = drag(enabled)
        undone = run(exe, f"undo_{scale}", actions + [{"frame": 27, "op": "undo"}], scale=scale)
        assert undone["document"] == enabled["document"] and not undone["dirty"] and not undone["canUndo"]
        anchor_delta(enabled, undone, 0, 0)
        redone = run(exe, f"redo_{scale}", actions + [{"frame": 27, "op": "undo"}, {"frame": 31, "op": "redo"}], scale=scale)
        snapped_move(enabled, redone)
        returned = run(exe, f"return_{scale}", drag(enabled, back=True), scale=scale)
        assert returned["document"] == enabled["document"] and not returned["dirty"] and not returned["canUndo"]

    base = run(exe, "base")
    disabled = run(exe, "toggle_off", toggle())
    assert not disabled["moveGizmo"]["enabled"] and not disabled["dirty"]
    reenabled = run(exe, "toggle_on", toggle() + toggle(16))
    assert reenabled["moveGizmo"]["enabled"] and reenabled["moveGizmo"]["visible"]
    assert not reenabled["dirty"] and not reenabled["canUndo"]
    shortcut = run(exe, "w_shortcut", toggle() + [{"frame": 16, "op": "key", "key": "w", "down": True},
                                      {"frame": 17, "op": "key", "key": "w", "down": False}])
    assert shortcut["moveGizmo"]["enabled"] and shortcut["moveGizmo"]["visible"]

    root = run(exe, "root_base", inspect=1)
    root_moved = run(exe, "root_move", drag(root), inspect=1)
    snapped_move(root, root_moved)
    assert not root_moved["workspaces"][0]["preview"]["cocos_canvas"]

    transformed = make_fixture()
    transformed[1]["_eulerAngles"]["z"] = 90
    transformed[1]["_trs"]["array"][3:7] = [0, 0, math.sqrt(0.5), math.sqrt(0.5)]
    transformed[1]["_trs"]["array"][7:9] = [-2, 0.5]
    rotated = run(exe, "rotated_base", data=transformed)
    moved = run(exe, "rotated_move", drag(rotated), data=transformed)
    snapped_move(rotated, moved, linear=(0, -2, -0.5, 0))
    off = run(exe, "rotated_off", toggle(), data=transformed)
    assert off["imageHash"] == rotated["imageHash"]

    for flags, percent, target, is_root in [(9, False, False, False), (36, True, False, False),
            (18, True, False, False), (45, False, False, False), (9, True, True, False),
            (9, True, False, True)]:
        data = widget_fixture(flags, percent, target, is_root)
        name = f"widget_{flags}_{percent}_{target}_{is_root}"
        inspect = 1 if is_root else 8
        before = run(exe, name + "_base", data=data, inspect=inspect)
        off = run(exe, name + "_off", toggle(), data=data, inspect=inspect)
        assert off["imageHash"] == before["imageHash"]
        after = run(exe, name, drag(before), data=data, inspect=inspect)
        snapped_move(before, after, linear=(-2, 0, 0, 0.5) if target else (1, 0, 0, 1))
        assert after["dirty"] and after["canUndo"]
        offsets_before, offsets_after = before["document"][3], after["document"][3]
        if flags == 45:
            near(offsets_after["_left"] + offsets_after["_right"], offsets_before["_left"] + offsets_before["_right"])
            near(offsets_after["_bottom"] + offsets_after["_top"], offsets_before["_bottom"] + offsets_before["_top"])
        restored = run(exe, name + "_undo", drag(before) + [{"frame": 27, "op": "undo"}], data=data, inspect=inspect)
        assert restored["document"] == before["document"] and not restored["dirty"] and not restored["canUndo"]
        returned = run(exe, name + "_return", drag(before, back=True), data=data, inspect=inspect)
        assert returned["document"] == before["document"] and not returned["dirty"] and not returned["canUndo"]

    # 原有小数：单轴移动也校正另一轴；无位移和回到起点则保留原始小数。
    fractional = make_fixture()
    fractional[8]["_trs"]["array"][:2] = [50.25, -20.75]
    unit_view = [{"frame": 12, "op": "view", "zoom": 1, "x": 0, "y": 0}]
    before = run(exe, "fractional_base", unit_view, data=fractional)
    for handle in ("x", "y", "xy"):
        actions = unit_view + drag(before, handle, delta=(1, -1))
        moved = run(exe, "fractional_" + handle, actions, data=fractional)
        snapped_move(before, moved, delta=(1, -1), handle=handle)
    restored = run(exe, "fractional_undo", actions + [{"frame": 27, "op": "undo"}], data=fractional)
    assert restored["document"] == before["document"] and not restored["dirty"] and not restored["canUndo"]
    redone = run(exe, "fractional_redo", actions + [{"frame": 27, "op": "undo"},
                 {"frame": 31, "op": "redo"}], data=fractional)
    assert redone["document"] == moved["document"]
    for name, options in (("click", {"delta": (0, 0)}), ("return", {"back": True})):
        restored = run(exe, "fractional_" + name, unit_view + drag(before, **options), data=fractional)
        assert restored["document"] == before["document"] and not restored["dirty"] and not restored["canUndo"]

    # 使用整数屏幕位移和单位缩放，精确检查正负半值及半值两侧。
    for fraction, expected in ((0.49, [52, -22]), (0.5, [53, -23]), (0.51, [53, -23])):
        data = make_fixture()
        data[8]["_trs"]["array"][:2] = [50 + fraction, -20 - fraction]
        before = run(exe, f"rounding_{fraction}_base", unit_view, data=data)
        moved = run(exe, f"rounding_{fraction}", unit_view + drag(before, delta=(2, 2)), data=data)
        snapped_move(before, moved, delta=(2, 2))
        assert moved["document"][8]["_trs"]["array"][:2] == expected

    # 多帧小幅移动按起点累计计算，不能逐帧舍弃位移或叠加取整偏移。
    fine_view = [{"frame": 12, "op": "view", "zoom": 4, "x": 0, "y": 0}]
    before = run(exe, "fine_base", fine_view)
    unmoved = run(exe, "fine_below_threshold", fine_view + drag(before, delta=(1, -1)))
    assert unmoved["document"] == before["document"] and not unmoved["dirty"] and not unmoved["canUndo"]
    actions = drag(before, delta=(2, -2))
    start = before["moveGizmo"]["anchor"]
    actions.insert(2, pointer(17, (start[0] + 1, start[1] - 1)))
    moved = run(exe, "fine_accumulated", fine_view + actions)
    snapped_move(before, moved, delta=(2, -2))
    assert moved["document"][8]["_trs"]["array"][:2] == [51, 21]

    layout = make_fixture()
    layout[1]["_components"].append(ref(len(layout)))
    layout.append({"__type__": "cc.Layout", "node": ref(1), "_enabled": True, "_N$layoutType": 1, "_resize": 0})
    blocked = run(exe, "layout_blocked_base", data=layout)
    assert "Layout" in blocked["moveGizmo"]["error"]
    after = run(exe, "layout_blocked", drag(blocked), data=layout)
    assert after["document"] == blocked["document"] and not after["dirty"]
    singular = make_fixture(); singular[1]["_trs"]["array"][7] = 0
    blocked = run(exe, "singular", data=singular)
    assert "不可逆" in blocked["moveGizmo"]["error"] and not blocked["dirty"]
    zero_target = widget_fixture(8, percent=True)
    zero_target[1]["_components"].remove(ref(2))
    zero_target[2]["_enabled"] = False
    zero_target[12]["_enabled"] = False
    zero_target[1]["_contentSize"]["width"] = 0
    blocked = run(exe, "zero_percent_target", data=zero_target)
    assert "尺寸为零" in blocked["moveGizmo"]["error"] and not blocked["dirty"]

    zoom_actions = [{"frame": 12, "op": "view", "zoom": 0.6, "x": 60, "y": -30}]
    zoomed = run(exe, "zoom_base", zoom_actions)
    after = run(exe, "zoom_move", zoom_actions + drag(zoomed))
    snapped_move(zoomed, after)
    near(after["zoom"], 0.6)
    start = base["moveGizmo"]["anchor"]
    end = [start[0] + 40, start[1] - 25]
    pan_actions = [pointer(15, start), pointer(16, start, True), pointer(18, end), pointer(21, end, False)]
    for action in pan_actions:
        if "down" in action:
            action["button"] = 1
    panned = run(exe, "pan_over_handle", pan_actions)
    assert not panned["dirty"] and panned["document"] == base["document"]
    near(panned["workspaces"][0]["pan"][0], 40); near(panned["workspaces"][0]["pan"][1], -25)
    wheel = run(exe, "zoom_over_handle", [pointer(15, start),
                {"frame": 16, "op": "key", "key": "ctrl", "down": True},
                {"frame": 17, "op": "wheel", "ticks": 1},
                {"frame": 19, "op": "key", "key": "ctrl", "down": False}])
    near(wheel["zoom"], base["zoom"] * 1.15)
    assert not wheel["dirty"] and wheel["document"] == base["document"]
    outside = run(exe, "outside_canvas", drag(base, delta=(1800, 30)))
    assert outside["dirty"] and outside["canUndo"] and not outside["moveGizmo"]["active"]
    snapped_move(base, outside, delta=(1800, 30))
    assert outside["workspaces"][0]["pan"] == base["workspaces"][0]["pan"]
    click_only = run(exe, "no_movement", drag(base, delta=(0, 0)))
    assert not click_only["dirty"] and not click_only["canUndo"]

    invalid = text_edit(12, "8:/_opacity", "999", enter=False)
    after = run(exe, "invalid_draft", invalid + drag(base, frame=25), frames=50)
    assert after["drafts"] and after["error"] and not after["dirty"]
    lost = run(exe, "focus_lost", drag(base, release=False) +
               [{"frame": 23, "op": "focus-event", "focused": False}])
    assert lost["dirty"] and lost["canUndo"] and not lost["moveGizmo"]["active"]

    state = OUT / "workspace_state.json"
    state.unlink(missing_ok=True)
    session = run(exe, "session", [{"frame": 24, "op": "save-session"}], state=state)
    assert json.loads(state.read_text(encoding="utf-8"))["workspaces"][0]["move_tool"]
    restored = run(exe, "session_restore", state=state, restore=True)
    assert restored["moveGizmo"]["enabled"] and restored["moveGizmo"]["visible"]
    new = run(exe, "new_tab_on", toggle() + [{"frame": 20, "op": "new-tab"},
        {"frame": 28, "op": "save-session"}], state=state)
    assert new["moveGizmo"]["enabled"]
    assert not new["workspaces"][0]["move_tool"] and new["workspaces"][1]["move_tool"]
    new_restored = run(exe, "mixed_session_restore", state=state, restore=True)
    assert not new_restored["workspaces"][0]["move_tool"] and new_restored["workspaces"][1]["move_tool"]
    disabled_restored = run(exe, "disabled_session_restore",
        [{"frame": 20, "op": "activate-tab", "tab": 1}], state=state, restore=True)
    assert not disabled_restored["moveGizmo"]["enabled"] and not disabled_restored["moveGizmo"]["visible"]
    shared = run(exe, "shared_switch_during_drag", drag(base, release=False) +
                 [{"frame": 23, "op": "new-tab", "path": str(SOURCE)},
                  {"frame": 28, "op": "activate-tab", "tab": 1},
                  pointer(30, base["moveGizmo"]["anchor"], False)])
    assert shared["moveGizmo"]["enabled"] and not shared["moveGizmo"]["active"] and shared["canUndo"]
    pages = shared["workspaces"]
    assert pages[0]["move_tool"] and pages[1]["move_tool"]
    assert pages[0]["document"] == pages[1]["document"] and pages[0]["dirty"] and pages[1]["dirty"]
    legacy_state = json.loads(state.read_text(encoding="utf-8"))
    for page in legacy_state["workspaces"]:
        page.pop("move_tool", None)
    legacy = OUT / "legacy_state.json"
    legacy.write_text(json.dumps(legacy_state), encoding="utf-8")
    old = run(exe, "legacy_on", state=legacy, restore=True)
    assert old["moveGizmo"]["enabled"]
    saved = run(exe, "save_move", drag(base) + [{"frame": 28, "op": "save"}], save=True)
    snapped_move(base, saved)
    assert not saved["dirty"] and saved["canUndo"]
    disk = json.loads(SOURCE.read_text(encoding="utf-8"))
    assert disk[8]["_trs"] == saved["document"][8]["_trs"]
    reopened = run(exe, "saved_reopened", data=disk)
    assert reopened["document"][8]["_trs"] == saved["document"][8]["_trs"] and not reopened["dirty"]
    root_state = OUT / "root_workspace_state.json"
    root_state.unlink(missing_ok=True)
    root_saved = run(exe, "root_session_saved", drag(root) +
                     [{"frame": 28, "op": "save"}, {"frame": 32, "op": "save-session"}],
                     inspect=1, state=root_state, save=True)
    root_restored = run(exe, "root_session_restored", state=root_state, restore=True)
    assert root_restored["moveGizmo"]["placement"] == root_saved["moveGizmo"]["placement"]
    anchor_delta(root_saved, root_restored, 0, 0)
    assert root_restored["imageHash"] == root_saved["imageHash"] and not root_restored["dirty"]
    print("All move gizmo scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
