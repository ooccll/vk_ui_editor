"""Node ordering, reparenting and positioning through actual ImGui inputs."""
import argparse
from copy import deepcopy
import json
import math
import os
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_workspace_tabs import key


def fixture():
    data = ui.fixture()
    data[1]["_children"] = [ui.ref(6), ui.ref(8), ui.ref(16)]
    data[6] = ui.node("Branch", parent=1, components=(13,), children=(14,))
    data += [ui.label(6, "BRANCH"), ui.node("Nested", parent=6, components=(15,)),
             ui.label(14, "NESTED"), ui.node("Last", parent=1, components=(17,)), ui.label(16, "LAST")]
    data[6]["_trs"]["array"][0] = 23
    data[6]["_trs"]["array"][7] = -1.5
    data[6]["_skewX"] = 11
    return data


def hover(frame, target, y=0.5, x=0.5):
    return {"frame": frame, "op": "hover", "target": target, "x": x, "y": y}


def key_state(frame, name, down):
    return {"frame": frame, "op": "key", "key": name, "down": down}


def checkpoint(frame):
    return {"frame": frame, "op": "move-checkpoint"}


def position(report, node=8):
    return report["document"][node]["_trs"]["array"][:2]


def position_checkpoints(report):
    return [position(event) for event in report["events"] if event["op"] == "move-checkpoint"]


def drag(frame, node, target, y=0.5):
    source, destination = f"node:{node}", f"node-row:{target}"
    return [hover(frame - 1, source), {"frame": frame, "op": "click", "target": source}] + [
        hover(frame + offset, destination, y) for offset in range(1, 5)] + [
        {"frame": frame + 5, "op": "release", "target": destination, "y": y}]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_move"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(ui.OUT / "clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")
    source = ui.PREFABS / "Working.prefab"
    other = ui.PREFABS / "Other.prefab"
    other.write_text(json.dumps(fixture()), encoding="utf-8")
    original = fixture()

    def run(name, actions=(), **kwargs):
        prefix = hover_click(3, "back") if kwargs.pop("tree", True) else []
        result, before, after = ui.run(args.exe, name, prefix + list(actions),
            data=kwargs.pop("data", fixture()), inspect=8, frames=kwargs.pop("frames", 52), **kwargs)
        if not any(action.get("op") == "save" for action in actions):
            assert before == after, name + ": unsaved movement wrote the source file"
        return result

    def children(report, parent, expected):
        assert report["document"][parent]["_children"] == [ui.ref(i) for i in expected], (parent, report["document"][parent])

    def context(frame, node):
        return hover_click(frame, f"node:{node}", button=1)

    def menu_move(node, direction):
        return context(8, node) + hover_click(13, "node-move-" + direction)

    baseline = run("baseline")
    assert baseline["nodeTree"]["open"]["1"] and not baseline["nodeTree"]["open"]["6"]
    up = run("menu_up", menu_move(8, "up"))
    children(up, 1, [8, 6, 16])
    down = run("menu_down", menu_move(8, "down"))
    children(down, 1, [6, 16, 8])
    assert up["selected"] == down["selected"] == 8 and up["dirty"] and up["canUndo"]
    assert up["imageHash"] != baseline["imageHash"]
    for direction, expected in (("up", up), ("down", down)):
        keyboard = run("key_" + direction, hover_click(8, "node:8") + key(13, "ctrl+" + direction))
        assert keyboard["document"] == expected["document"] and keyboard["selected"] == 8
        assert keyboard["current"] == baseline["current"] and keyboard["listSelection"] == baseline["listSelection"]

    def canvas_focus(frame):
        # Middle-click gives the preview focus without changing the selected node.
        return hover_click(frame, "preview-view", button=2)

    def click_last_node(frame, button=0):
        # Click the lower half of the label, clear of the selected node's X handle.
        return [dict(action, y=0.512) for action in hover_click(frame, "preview-view", button=button)]

    def assert_translation(report, node, dx, dy, data=original):
        expected = deepcopy(data)
        transform = expected[node]["_trs"]["array"]
        transform[0] += dx
        transform[1] += dy
        assert report["document"] == expected, (node, position(report, node), transform[:2])

    def assert_canvas_translation(report, node, dx, dy, data=original):
        assert_translation(report, node, dx, dy, data)
        assert report["selected"] == node and report["dirty"] and report["canUndo"]
        assert report["focusPanel"] == 2 and not report["nodeTree"]["focused"]
        assert report["current"] == baseline["current"] and report["listSelection"] == baseline["listSelection"]

    for mode in ("tree", "inspector", "collapsed", "docked"):
        setup = hover_click(8, "node-panel-toggle") if mode == "collapsed" else []
        if mode == "docked":
            setup = hover_click(8, "inspector-toggle")
        for direction, expected in (("up", up), ("down", down)):
            actions = setup + canvas_focus(13) + key(18, "ctrl+" + direction)
            keyboard = run(f"canvas_{mode}_move_{direction}", actions, tree=mode != "inspector")
            assert keyboard["document"] == expected["document"] and keyboard["selected"] == 8
            assert keyboard["dirty"] and keyboard["canUndo"]
            assert keyboard["focusPanel"] == 2 and not keyboard["nodeTree"]["focused"]
            assert keyboard["current"] == baseline["current"] and keyboard["listSelection"] == baseline["listSelection"]
            undone = run(f"canvas_{mode}_undo_{direction}", actions + key(23, "ctrl+z"), tree=mode != "inspector")
            assert undone["document"] == original and not undone["dirty"] and undone["canRedo"]
            assert undone["selected"] == 8 and undone["focusPanel"] == 2
    clicked_move = run("canvas_left_click_move", click_last_node(8) + key(13, "ctrl+up"))
    assert clicked_move["document"] == down["document"] and clicked_move["selected"] == 16
    assert clicked_move["dirty"] and clicked_move["canUndo"] and clicked_move["focusPanel"] == 2

    for node, direction in ((6, "up"), (16, "down"), (1, "up"), (1, "down")):
        boundary = run(f"boundary_{node}_{direction}", hover_click(8, f"node:{node}") + key(13, "ctrl+" + direction))
        assert boundary["document"] == original and not boundary["dirty"] and not boundary["canUndo"]
    for node, direction in ((6, "up"), (16, "down"), (1, "up"), (1, "down")):
        disabled = run(f"disabled_menu_{node}_{direction}", menu_move(node, direction))
        assert disabled["document"] == original and not disabled["dirty"]
    text = run("text_arrows", hover_click(8, "search-query") + key(13, "down"))
    assert text["document"] == original and text["current"] == baseline["current"]
    popup = run("popup_arrows", context(8, 8) + key(13, "up") + key(17, "escape"))
    assert popup["document"] == original and not popup["dirty"]
    invalid_draft = run("invalid_draft_blocks_move", ui.text_edit(4, "8:/_opacity", "999", enter=False) +
        hover_click(12, "back") + hover_click(17, "node:8") + key(21, "ctrl+up"), tree=False)
    assert invalid_draft["document"] == original and invalid_draft["drafts"] and not invalid_draft["dirty"]
    result_list = run("list_arrows", hover_click(8, "result:Other") + key(13, "down"))
    assert result_list["focusPanel"] == 1 and result_list["current"] == str(source)

    def selection(name, actions, selected, data=None, frames=52):
        report = run(name, actions, data=fixture() if data is None else data, frames=frames)
        assert report["selected"] == selected, (name, report["selected"], selected)
        assert report["document"] == (original if data is None else data), name
        assert not report["dirty"] and not report["canUndo"], name
        assert report["current"] == baseline["current"] and report["listSelection"] == baseline["listSelection"], name
        return report

    for direction, selected, dy in (("up", 6, 1), ("down", 16, -1)):
        chosen = selection("select_" + direction, hover_click(8, "node:8") + key(13, direction), selected)
        assert chosen["nodeTree"]["open"] == baseline["nodeTree"]["open"] and not chosen["inspector"]
        assert chosen["nodeTree"]["scroll"] == baseline["nodeTree"]["scroll"]
        for mode in ("tree", "inspector", "collapsed", "docked"):
            setup = hover_click(8, "node-panel-toggle") if mode == "collapsed" else []
            if mode == "docked":
                setup = hover_click(8, "inspector-toggle")
            nudged = run(f"canvas_{mode}_nudge_{direction}", setup + canvas_focus(13) + key(18, direction),
                         tree=mode != "inspector")
            assert_canvas_translation(nudged, 8, 0, dy)
            if mode != "inspector":
                assert nudged["nodeTree"]["open"] == baseline["nodeTree"]["open"]
            assert nudged["nodePanelCollapsed"] == (mode == "collapsed")
    for node, direction in ((1, "up"), (16, "down")):
        chosen = selection(f"canvas_order_boundary_{node}_{direction}", hover_click(8, f"node:{node}") +
                           canvas_focus(13) + key(18, "ctrl+" + direction), node)
        assert chosen["focusPanel"] == 2
    clicked = run("canvas_left_click_nudge", click_last_node(8) + key(13, "up"))
    assert_canvas_translation(clicked, 16, 0, 1)
    selection("select_parent", hover_click(8, "node:6") + key(13, "up"), 1)
    selection("select_root_boundary", hover_click(8, "node:1") + key(13, "up"), 1)
    selection("select_last_boundary", hover_click(8, "node:16") + key(13, "down"), 16)
    clear = [dict(action, x=0.1, y=0.2) for action in hover_click(8, "preview-canvas")]
    focus_empty_tree = [dict(action, y=0.8) for action in hover_click(13, "node-tree")]
    for direction, selected in (("down", 1), ("up", 16)):
        selection("select_from_none_" + direction, clear + focus_empty_tree + key(18, direction), selected)
        chosen = selection("canvas_select_from_none_" + direction, clear + key(13, direction), selected)
        assert chosen["focusPanel"] == 2
    no_selection = selection("enter_without_selection", clear + focus_empty_tree + key(18, "enter"), -1)
    assert not no_selection["inspector"]
    expanded = hover_click(8, "node-arrow:6")
    selection("select_expanded_child", expanded + hover_click(13, "node:6") + key(18, "down"), 14)
    selection("select_expanded_previous", expanded + hover_click(13, "node:8") + key(18, "up"), 14)
    selection("select_after_subtree", expanded + hover_click(13, "node:14") + key(18, "down"), 8)
    for collapsed in (False, True):
        setup = hover_click(18, "node-panel-toggle") if collapsed else []
        nudged = run(f"canvas_nudge_expanded_branch_{collapsed}", expanded + hover_click(13, "node:6") +
                     setup + canvas_focus(23) + key(28, "down"))
        assert_canvas_translation(nudged, 6, 0, -1)
        assert nudged["nodePanelCollapsed"] == collapsed and nudged["nodeTree"]["open"]["6"]
    for direction, selected in (("up", 1), ("down", 8)):
        hidden_selection = expanded + hover_click(13, "node:14") + hover_click(18, "node-arrow:6")
        chosen = selection("select_hidden_" + direction, hidden_selection + key(23, direction), selected)
        assert not chosen["nodeTree"]["open"]["6"]

    fractional = fixture()
    fractional[8]["_trs"]["array"][:3] = [50.25, -20.75, 7]
    for zoom in (0.6, 2.0):
        actions = key(8, "w") + canvas_focus(12) + [{"frame": 15, "op": "view", "zoom": zoom}]
        expected = []
        x, y = fractional[8]["_trs"]["array"][:2]
        for index, (direction, dx, dy) in enumerate((("left", -1, 0), ("up", 0, 1),
                                                       ("right", 1, 0), ("down", 0, -1)) * 2):
            frame = 18 + index * 3
            if index == 4:
                actions.append(key_state(frame - 1, "shift", True))
            actions += key(frame, direction) + [checkpoint(frame + 2)]
            step = 10 if index >= 4 else 1
            x += dx * step
            y += dy * step
            expected.append([x, y])
        actions.append(key_state(42, "shift", False))
        moved = run(f"arrow_steps_zoom_{zoom}", actions, data=fractional)
        assert not moved["moveGizmo"]["enabled"] and math.isclose(moved["zoom"], zoom, rel_tol=1e-6)
        assert position_checkpoints(moved) == expected and moved["selected"] == 8
        assert moved["document"] == fractional

    transformed = deepcopy(fractional)
    transformed[1]["_trs"]["array"][7:9] = [2, 4]
    moved = run("arrow_scaled_parent", canvas_focus(12) + key(17, "right") + key(20, "up"), data=transformed)
    assert_canvas_translation(moved, 8, 0.5, 0.25, transformed)

    # Delays are observed by the Win32 backend on the following frame. Capture
    # each modifier phase and allow another repeat interval after key release.
    held = canvas_focus(12) + [key_state(16, "right", True), checkpoint(17),
        {"frame": 17, "op": "wait", "ms": 500}, checkpoint(19), key_state(19, "shift", True),
        {"frame": 20, "op": "wait", "ms": 240}, checkpoint(22), key_state(22, "shift", False),
        {"frame": 23, "op": "wait", "ms": 65}, checkpoint(25),
        {"frame": 25, "op": "wait", "ms": 110}, checkpoint(27), key_state(27, "right", False),
        {"frame": 28, "op": "wait", "ms": 300}, checkpoint(30)]
    repeated = run("arrow_hold_shift_release", held + key(32, "ctrl+z") + [checkpoint(35)] + key(37, "ctrl+y"))
    initial, plain, shifted, fine, released_shift, released, undone_hold = position_checkpoints(repeated)
    assert initial == [1, 0] and plain[0] > initial[0]
    assert shifted[0] >= plain[0] + 10 and (shifted[0] - plain[0]) % 10 == 0
    assert shifted[0] < fine[0] < released_shift[0] and released == released_shift
    assert any((point[0] - shifted[0]) % 10 for point in (fine, released_shift))
    assert undone_hold == original[8]["_trs"]["array"][:2]
    assert_canvas_translation(repeated, 8, released[0], 0)

    nudge = canvas_focus(12) + key(17, "right")
    undone = run("arrow_undo", nudge + key(22, "ctrl+z"))
    assert undone["document"] == original and not undone["dirty"] and undone["canRedo"]
    saved = run("arrow_redo_save", nudge + key(22, "ctrl+z") + key(27, "ctrl+y") +
                ui.copy_text(32, "8:/@position/x") + [{"frame": 42, "op": "save"}], tree=False)
    assert_translation(saved, 8, 1, 0)
    assert float(saved["clipboard"]) == 1 and not saved["dirty"]
    assert json.loads(source.read_text(encoding="utf-8")) == saved["document"]

    for enter in ("enter", "keypad-enter"):
        opened = selection("open_" + enter, hover_click(8, "node:8") + key(13, "up") + key(18, enter), 6)
        assert opened["inspector"] and not opened["inspectorDocked"] and "6:/_name" in opened["controls"]
        docked = selection("dock_" + enter, hover_click(8, "inspector-toggle") +
            hover_click(13, "node:8") + key(18, "up") + key(23, enter), 6)
        assert docked["inspector"] and docked["inspectorDocked"] and "6:/_name" in docked["controls"]
        assert "node:6" in docked["controls"]
    popup_enter = selection("popup_enter", context(8, 8) + key(13, "enter") + key(18, "escape"), 8)
    assert not popup_enter["inspector"]
    for shortcut in ("up", "down", "left", "right", "ctrl+up", "ctrl+down", "enter", "keypad-enter"):
        text_input = run("input_blocks_" + shortcut.replace("+", "_"),
            ui.click(8, "8:/_opacity") + key(13, shortcut), tree=False)
        assert text_input["document"] == original and not text_input["dirty"] and text_input["selected"] == 8
    for shortcut in ("up", "down", "ctrl+up", "ctrl+down"):
        chosen = selection("canvas_popup_blocks_" + shortcut, canvas_focus(8) +
                           click_last_node(13, button=1) + key(18, shortcut) + key(23, "escape"), 16)
        assert chosen["focusPanel"] == 2
        dragging = canvas_focus(8) + [{"frame": 13, "op": "click", "target": "preview-view", "button": 2}] + [
            hover(frame, "preview-view", x=0.6) for frame in (14, 15)] + key(18, shortcut) + [
            {"frame": 23, "op": "release", "target": "preview-view", "button": 2}]
        selection("canvas_drag_blocks_" + shortcut, dragging, 8)
    renamed = run("rename_enter_only", ui.tree_rename(8, "node:8", "Renamed"))
    assert renamed["document"][8]["_name"] == "Renamed" and not renamed["inspector"] and renamed["selected"] == 8
    for shortcut in ("up", "down", "ctrl+up", "ctrl+down"):
        rename_keys = ui.tree_rename(8, "node:8", "Renamed")[:-2] + key(20, shortcut) + key(25, "escape")
        selection("rename_blocks_" + shortcut.replace("+", "_"), rename_keys, 8)

    drag_up = run("drag_before", drag(8, 8, 6, 0.1))
    drag_down = run("drag_after", drag(8, 8, 16, 0.9))
    assert drag_up["document"] == up["document"] and drag_down["document"] == down["document"]
    indicator = run("drag_indicator", [hover(7, "node:8"), {"frame": 8, "op": "click", "target": "node:8"}] + [
        hover(frame, "node-row:6", 0.1) for frame in range(9, 24)], frames=24)
    assert indicator["nodeTree"]["dragActive"] and not indicator["dirty"]
    assert indicator["nodeTree"]["dragCursor"] == "grab" and indicator["nodeTree"]["dragCursorApplied"]
    for scale in (1, 1.5, 2):
        held = [hover(7, "node:8"), {"frame": 8, "op": "click", "target": "node:8"}] + [
            hover(frame, "node-row:1", 0.1) for frame in range(9, 16)]
        forbidden = run(f"cursor_forbidden_{scale}", held, frames=16, scale=scale)
        assert forbidden["nodeTree"]["dragCursor"] == "not-allowed" and forbidden["nodeTree"]["dragCursorApplied"]
        allowed = run(f"cursor_allowed_again_{scale}", held + [
            hover(frame, "node-row:6", 0.1) for frame in range(16, 23)], frames=23, scale=scale)
        assert allowed["nodeTree"]["dragCursor"] == "grab" and allowed["nodeTree"]["dragCursorApplied"]
        assert allowed["nodeTree"]["grabCursorLoaded"] and allowed["nodeTree"]["dragCursorSize"] == round(32 * scale)
        assert forbidden["document"] == allowed["document"] == original
    child = run("drag_subtree_as_child", drag(8, 6, 8))
    children(child, 1, [8, 16]); children(child, 8, [6]); children(child, 6, [14])
    expected_branch = dict(original[6], _parent=ui.ref(8))
    assert child["document"][6] == expected_branch and child["document"][14] == original[14]
    assert child["document"][4] == original[4] and child["document"][10] == original[10]
    assert child["selected"] == 8 and child["nodeTree"]["open"]["8"] and not child["nodeTree"]["open"]["6"]
    append = run("drag_root_append", drag(8, 8, 1))
    assert append["document"] == down["document"]
    for y, order in ((0.1, [16, 14]), (0.9, [14, 16])):
        inserted = run(f"cross_parent_{y}", hover_click(8, "node-arrow:6") + drag(13, 16, 14, y))
        children(inserted, 1, [6, 8]); children(inserted, 6, order)
        assert inserted["document"][16] == dict(original[16], _parent=ui.ref(6)) and inserted["selected"] == 8
    preserved = run("expanded_branch_moves", hover_click(8, "node-arrow:6") + drag(13, 6, 16, 0.9))
    assert preserved["nodeTree"]["open"]["6"] and "node:14" in preserved["controls"]
    children(preserved, 1, [8, 16, 6])

    noop = run("drag_same_position", drag(8, 8, 16, 0.1))
    assert noop["document"] == original and not noop["dirty"] and not noop["canUndo"]
    for name, actions in (("root_source", drag(8, 1, 8)),
                          ("before_root", drag(8, 8, 1, 0.1)),
                          ("own_descendant", hover_click(8, "node-arrow:6") + drag(13, 6, 14))):
        invalid = run("drag_invalid_" + name, actions)
        assert invalid["document"] == original and not invalid["dirty"] and not invalid["canUndo"]
    outside = run("drag_cancel_outside", [hover(7, "node:8"), {"frame": 8, "op": "click", "target": "node:8"},
        hover(9, "preview-view"), hover(10, "preview-view"), {"frame": 12, "op": "release", "target": "preview-view"}])
    assert outside["document"] == original and not outside["dirty"] and not outside["nodeTree"]["dragActive"]
    assert outside["nodeTree"]["dragCursor"] == "default"
    escape_actions = drag(8, 8, 6)
    escape_actions = [a for a in escape_actions if a["frame"] != 13] + key(11, "escape") + [
        {"frame": 14, "op": "release", "target": "node-row:6"}]
    escaped = run("drag_cancel_escape", escape_actions)
    assert escaped["document"] == original and not escaped["dirty"] and not escaped["nodeTree"]["dragActive"]
    assert escaped["nodeTree"]["dragCursor"] == "default"
    tab_cancel = run("drag_cancel_tab", [hover(7, "node:8"), {"frame": 8, "op": "click", "target": "node:8"},
        hover(9, "node-row:6"), hover(10, "node-row:6"), {"frame": 11, "op": "new-tab", "path": str(source)},
        {"frame": 16, "op": "release", "target": "node-panel"}])
    assert all(page["document"] == original and not page["dirty"] for page in tab_cancel["workspaces"])
    deleted_source = run("drag_source_deleted", [hover(7, "node:8"), {"frame": 8, "op": "click", "target": "node:8"},
        hover(9, "node-row:6"), hover(10, "node-row:6")] + key(11, "del") + [
        {"frame": 15, "op": "release", "target": "node-row:6"}])
    assert deleted_source["document"][8] is None and not deleted_source["nodeTree"]["dragActive"]
    assert deleted_source["nodeTree"]["dragCursor"] == "default"
    children(deleted_source, 1, [6, 16])

    auto_open = run("drag_auto_expand", [hover(7, "node:8"), {"frame": 8, "op": "click", "target": "node:8"},
        hover(9, "node-row:6"), hover(10, "node-row:6"), hover(11, "node-row:6"),
        {"frame": 12, "op": "wait", "ms": 650}, hover(12, "node-row:6"), hover(13, "node-row:6"),
        hover(14, "node-row:6"), {"frame": 15, "op": "tree-checkpoint"},
        {"frame": 17, "op": "release", "target": "node-row:6"}])
    tree_checkpoint = next(event for event in auto_open["events"] if event["op"] == "tree-checkpoint")
    assert tree_checkpoint["tree"]["dragActive"] and tree_checkpoint["tree"]["open"]["6"]
    children(auto_open, 6, [14, 8])
    long_tree = fixture()
    for i in range(60):
        node_id = len(long_tree)
        long_tree[1]["_children"].append(ui.ref(node_id))
        long_tree.append(ui.node("Extra " + str(i), parent=1))
    # Shot mode disables VSync; pace frames so time-based scrolling advances whole pixels.
    scrolling = run("drag_auto_scroll", [hover(7, "node:8"), {"frame": 8, "op": "click", "target": "node:8"}] + [
        action for frame in range(9, 34) for action in (
            {"frame": frame, "op": "wait", "ms": 16}, hover(frame, "node-panel", 0.98))] + [
        {"frame": 35, "op": "release", "target": "preview-view"}], data=long_tree)
    assert scrolling["nodeTree"]["scroll"][1] > 0 and scrolling["document"] == long_tree
    last = len(long_tree) - 1
    navigation = hover_click(8, "node:16") + [a for i in range(60) for a in key(13 + i * 3, "down")]
    scrolled = selection("select_auto_scroll", navigation, last, data=long_tree, frames=205)
    assert scrolled["nodeTree"]["scroll"][1] > 0
    row, tree = scrolled["controls"][f"node-row:{last}"], scrolled["controls"]["node-tree"]
    assert tree[1] <= row[1] < row[3] <= tree[3]
    back_up = navigation + [a for i in range(63) for a in key(200 + i * 3, "up")]
    scrolled_up = selection("select_auto_scroll_up", back_up, 1, data=long_tree, frames=400)
    assert scrolled_up["nodeTree"]["scroll"][1] == 0

    undo = run("undo_move", menu_move(8, "up") + key(19, "ctrl+z"))
    assert undo["document"] == original and not undo["dirty"] and undo["canRedo"] and undo["selected"] == 8
    redo = run("redo_reparent", drag(8, 6, 8) + key(19, "ctrl+z") + key(24, "ctrl+y"))
    assert redo["document"] == child["document"] and redo["selected"] == 8
    saved = run("save_move", menu_move(8, "up") + [{"frame": 20, "op": "save"}])
    assert not saved["dirty"] and json.loads(source.read_text(encoding="utf-8")) == up["document"]
    # Each page keeps its own selected node and expansion, including selections inside a moved subtree.
    shared_actions = [{"frame": 8, "op": "inspect", "id": 14}] + hover_click(11, "back") + [
        {"frame": 15, "op": "new-tab", "path": str(source)}, {"frame": 19, "op": "inspect", "id": 8}] + hover_click(22, "back") + [
        {"frame": 26, "op": "inspect", "id": 6}] + hover_click(29, "back") + drag(34, 6, 8) + [
        {"frame": 42, "op": "activate-tab", "tab": 1}]
    shared = run("shared_reparent_selection", shared_actions, frames=65)
    pages = {page["id"]: page for page in shared["workspaces"]}
    assert shared["document"] == child["document"] and pages[1]["selected"] == 14 and pages[2]["selected"] == 6
    assert pages[1]["node_tree"]["open"]["6"] and not pages[2]["node_tree"]["open"]["6"]
    assert shared["selected"] == 14 and not pages[1]["node_tree"]["open"]["8"]
    revealed = run("shared_reparent_reveal", shared_actions + hover_click(47, "node-arrow:8"), frames=65)
    assert revealed["selected"] == 14 and "node:14" in revealed["controls"]
    for scale in (1.5, 2):
        scaled_menu = run(f"menu_scale_{scale}", menu_move(8, "up"), scale=scale)
        scaled_drag = run(f"drag_scale_{scale}", drag(8, 6, 8), scale=scale)
        assert scaled_menu["document"] == up["document"] and scaled_drag["document"] == child["document"]
    print("All node movement GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
