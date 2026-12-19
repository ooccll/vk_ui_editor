"""Real ImGui modifier-click, selection lifetime and batch command regression."""
import argparse
import json
import os
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_workspace_tabs import key
from gui_node_move import fixture, drag, hover


def choose(frame, node, *modifiers, button=0):
    return ([{"frame": frame - 2, "op": "key", "key": mod, "down": True} for mod in modifiers]
            + hover_click(frame, f"node:{node}", button=button)
            + [{"frame": frame + 2, "op": "key", "key": mod, "down": False} for mod in modifiers])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--skip-system-clipboard", action="store_true",
                        help="Skip only the OS text clipboard assertion when Windows denies clipboard access")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_multiselect"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    source = ui.PREFABS / "Working.prefab"

    def run(name, actions=(), scale=1, history=None, data=None, frames=62, tree=True):
        history = history or ui.OUT / (name + ".history.json")
        if history.stem == name + ".history":
            history.unlink(missing_ok=True)
        bridge = ui.OUT / (name + ".bridge")
        bridge.mkdir(parents=True, exist_ok=True)
        for old in bridge.iterdir():
            if old.is_file():
                old.unlink()
        os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(history)
        os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(bridge)
        prefix = hover_click(3, "back") if tree else []
        report, before, after = ui.run(args.exe, name, prefix + list(actions), inspect=8,
            source=source, data=fixture() if data is None else data, scale=scale, frames=frames)
        if not any(a["op"] == "save" for a in actions):
            assert before == after, name + ": unsaved operation wrote source"
        return report

    def selection(report, ids, primary=None):
        assert report["nodeTree"]["selectedNodes"] == sorted(ids), report["nodeTree"]
        if primary is not None:
            assert report["selected"] == primary, report["nodeTree"]

    def children(report, parent):
        return [item["__id__"] for item in report["document"][parent]["_children"]]

    pair = choose(8, 6) + choose(14, 16, "ctrl")
    edit_shared = (pair + hover_click(22, "inspector-toggle") + hover_click(28, "multi-field") +
                   ui.text_edit(32, "multi-filter", "Font Size", enter=False) +
                   hover_click(42, "multi-option:cc.Label:/_fontSize") +
                   ui.text_edit(48, "multi-value", "37") + hover_click(60, "multi-apply"))
    batch = run("batch_component_font", edit_shared + [{"frame": 65, "op": "save"}], frames=78)
    assert [batch["document"][id_]["_fontSize"] for id_ in (13, 17, 9)] == [37, 37, 24]
    assert [json.loads(source.read_text("utf-8"))[id_]["_fontSize"] for id_ in (13, 17)] == [37, 37]
    reverted = run("batch_component_undo", edit_shared + key(66, "ctrl+z"), frames=78)
    assert [reverted["document"][id_]["_fontSize"] for id_ in (13, 17)] == [24, 24]
    selection(run("ctrl_add", pair), [6, 16], 16)
    selection(run("ctrl_remove", pair + choose(20, 16, "ctrl")), [6], 6)
    selection(run("ctrl_clear", choose(8, 6) + choose(14, 6, "ctrl")), [], -1)
    selection(run("ordinary_click_collapses", pair + choose(20, 6)), [6], 6)
    selection(run("shift_forward", choose(8, 6) + choose(14, 16, "shift")), [6, 8, 16], 16)
    selection(run("shift_reverse", choose(8, 16) + choose(14, 6, "shift")), [6, 8, 16], 6)
    selection(run("shift_shrinks", choose(8, 6) + choose(14, 16, "shift") + choose(20, 8, "shift")), [6, 8], 8)
    selection(run("ctrl_shift_add", choose(8, 1) + choose(14, 6, "ctrl") + choose(20, 16, "ctrl", "shift")), [1, 6, 8, 16], 16)
    expanded = hover_click(7, "node-arrow:6")
    selection(run("expanded_range", expanded + choose(13, 6) + choose(19, 16, "shift")), [6, 8, 14, 16], 16)
    selection(run("arrow_keeps_selection", pair + hover_click(20, "node-arrow:6")), [6, 16], 16)
    selection(run("hidden_anchor_resets", expanded + choose(13, 14) + hover_click(19, "node-arrow:6") + choose(25, 16, "shift")), [16], 16)
    selection(run("right_click_keeps", pair + choose(20, 6, button=1)), [6, 16], 6)
    selection(run("right_click_replaces", pair + choose(20, 8, button=1)), [8], 8)
    shifted_keys = choose(8, 6) + [{"frame": 12, "op": "key", "key": "shift", "down": True}] + key(14, "down") + key(18, "down") + [
        {"frame": 21, "op": "key", "key": "shift", "down": False}]
    selection(run("shift_keyboard", shifted_keys), [6, 8, 16], 16)
    selection(run("ordinary_keyboard", shifted_keys + key(25, "up")), [8], 8)

    copied = run("copy", pair + key(20, "ctrl+c"))
    selection(copied, [6, 16], 16)
    assert copied["nodeClipboard"]["latestBatch"] == ["Branch", "Last"]
    if args.skip_system_clipboard:
        print("SKIP OS text clipboard assertion (explicit flag); batch storage and paste remain tested.", flush=True)
    else:
        assert copied["clipboard"] == "Branch\nLast"
    pasted = run("paste", pair + key(20, "ctrl+c") + choose(26, 1) + key(32, "ctrl+v"))
    assert [pasted["document"][i]["_name"] for i in children(pasted, 1)] == ["Branch", "Secondary", "Last", "Branch", "Last"]
    selection(pasted, [1], 1)
    other = run("paste_another_process", choose(8, 1) + key(14, "ctrl+v"), history=ui.OUT / "copy.history.json")
    assert [other["document"][i]["_name"] for i in children(other, 1)][-2:] == ["Branch", "Last"]
    deleted = run("delete", pair + key(20, "del"))
    assert children(deleted, 1) == [8] and deleted["document"][6] is None and deleted["document"][14] is None
    selection(deleted, [8], 8)
    cut = run("cut", pair + key(20, "ctrl+x"))
    assert cut["document"] == deleted["document"] and cut["nodeClipboard"]["latestBatch"] == ["Branch", "Last"]
    undone = run("cut_undo", pair + key(20, "ctrl+x") + key(26, "ctrl+z"))
    assert undone["document"] == fixture() and not undone["canUndo"]
    redone = run("delete_redo", pair + key(20, "del") + key(26, "ctrl+z") + key(32, "ctrl+y"))
    assert redone["document"] == deleted["document"]
    duplicate = run("duplicate", pair + key(20, "ctrl+d"))
    assert [duplicate["document"][i]["_name"] for i in children(duplicate, 1)] == ["Branch", "Branch", "Secondary", "Last", "Last"]
    selection(duplicate, [6, 16], 16)
    duplicate_undo = run("duplicate_undo", pair + key(20, "ctrl+d") + key(26, "ctrl+z"))
    assert duplicate_undo["document"] == fixture() and not duplicate_undo["canUndo"]
    for command in ("ctrl+x", "ctrl+d", "del", "ctrl+up"):
        root = run("root_protected_" + command.replace("+", "_"), choose(8, 1) + choose(14, 6, "ctrl") + key(20, command))
        assert root["document"] == fixture() and not root["dirty"]
    ancestor = run("ancestor_copy", expanded + choose(13, 6) + choose(19, 14, "ctrl") + key(25, "ctrl+c"))
    assert ancestor["nodeClipboard"]["latestBatch"] == ["Branch"]

    for placement, y, expected in (("before", 0.1, [6, 16, 8]), ("after", 0.9, [8, 6, 16])):
        moved = run("drag_" + placement, pair + drag(21, 6, 8, y))
        assert children(moved, 1) == expected, (placement, children(moved, 1))
        selection(moved, [6, 16], 16)
    moved = run("drag_as_child", pair + drag(21, 6, 8))
    assert children(moved, 1) == [8] and children(moved, 8)[-2:] == [6, 16]
    selection(moved, [6, 16], 16)
    invalid = run("drag_to_selected", pair + drag(21, 6, 16))
    assert invalid["document"] == fixture() and not invalid["dirty"]
    step = run("step_up", pair + key(20, "ctrl+up"))
    assert children(step, 1) == [6, 16, 8]
    selection(step, [6, 16], 16)
    step_down = run("step_down", pair + key(20, "ctrl+down"))
    assert children(step_down, 1) == [8, 6, 16]
    menu = run("menu_delete", pair + choose(20, 6, button=1) + hover_click(26, "node-delete"))
    assert children(menu, 1) == [8]
    for operation, shortcut in (("copy", "ctrl+c"), ("cut", "ctrl+x"), ("duplicate", "ctrl+d"),
                                ("delete", "del"), ("move-up", "ctrl+up"), ("move-down", "ctrl+down")):
        result = run("batch_menu_" + operation, pair + choose(20, 16, button=1) + hover_click(26, "node-" + operation))
        if operation == "copy":
            assert result["nodeClipboard"]["latestBatch"] == ["Branch", "Last"]
        elif operation in ("delete", "cut"):
            assert result["document"] == deleted["document"]
        elif operation == "duplicate":
            assert len(children(result, 1)) == 5
        else:
            assert children(result, 1) == ([6, 16, 8] if operation == "move-up" else [8, 6, 16])
    canceled_drag = [a for a in drag(21, 6, 8) if a["frame"] != 26] + key(24, "escape") + [
        {"frame": 28, "op": "release", "target": "node-row:8"}]
    escaped = run("batch_drag_escape", pair + canceled_drag)
    assert escaped["document"] == fixture() and not escaped["nodeTree"]["dragActive"]
    selection(escaped, [6, 16])
    changed_tab = run("batch_drag_tab", pair + [hover(20, "node:6"),
        {"frame": 21, "op": "click", "target": "node:6"}, hover(22, "node-row:8"),
        {"frame": 24, "op": "new-tab", "path": str(source)},
        {"frame": 28, "op": "release", "target": "node-panel"}])
    assert all(page["document"] == fixture() for page in changed_tab["workspaces"])
    invalidated = run("batch_drag_deleted", pair + [hover(20, "node:6"),
        {"frame": 21, "op": "click", "target": "node:6"}, hover(22, "node-row:8")] + key(24, "del") + [
        {"frame": 28, "op": "release", "target": "node-row:8"}])
    assert children(invalidated, 1) == [8] and not invalidated["nodeTree"]["dragActive"]
    for command in ("ctrl+c", "ctrl+x", "ctrl+d", "del", "ctrl+up"):
        invalid = run("invalid_draft_" + command.replace("+", "_"),
            ui.text_edit(5, "8:/_opacity", "999", enter=False) + hover_click(13, "back") +
            choose(19, 6) + choose(25, 16, "ctrl") + key(31, command), tree=False)
        assert invalid["document"] == fixture() and not invalid["dirty"] and invalid["drafts"]
        assert not invalid["nodeClipboard"]["latestBatch"]
    text = run("text_priority", pair + hover_click(20, "inspector-toggle") +
        hover_click(26, "multi-field") + ui.text_edit(32, "multi-filter", "_name", enter=False) +
        hover_click(42, "multi-option:Node:/_name") + ui.text_edit(46, "multi-value", "Batch", enter=False) +
        key(54, "ctrl+a") + key(57, "ctrl+x"))
    assert children(text, 1) == [6, 8, 16] and not text["nodeClipboard"]["latestBatch"]
    selection(text, [6, 16])
    pages = run("independent_pages", pair + [{"frame": 20, "op": "new-tab", "path": str(source)},
        {"frame": 24, "op": "inspect", "id": 8}] + hover_click(27, "back") + choose(33, 8) + [
        {"frame": 39, "op": "activate-tab", "tab": 1}])
    by_id = {page["id"]: page for page in pages["workspaces"]}
    assert by_id[1]["node_tree"]["selectedNodes"] == [6, 16]
    assert by_id[2]["node_tree"]["selectedNodes"] == [8]
    shared = run("shared_delete_survivors", pair + [{"frame": 20, "op": "new-tab", "path": str(source)},
        {"frame": 24, "op": "inspect", "id": 8}] + hover_click(27, "back") + choose(33, 6) +
        choose(39, 8, "ctrl") + [{"frame": 45, "op": "activate-tab", "tab": 1}] + key(49, "del"), frames=68)
    assert all(page["node_tree"]["selectedNodes"] == [8] for page in shared["workspaces"])
    move_undo = run("batch_move_undo", pair + drag(21, 6, 8) + key(32, "ctrl+z"))
    assert move_undo["document"] == fixture() and not move_undo["canUndo"]
    selection(move_undo, [6, 16])
    saved = run("batch_save", pair + key(20, "del") + [{"frame": 26, "op": "save"}])
    # Saving compacts deleted objects on disk while live identifiers remain stable for undo.
    live = saved["document"]
    retained = [i for i, obj in enumerate(live) if obj is not None]
    compact_id = {old: new for new, old in enumerate(retained)}
    def on_disk(value):
        if isinstance(value, list):
            return [on_disk(item) for item in value]
        if isinstance(value, dict):
            if "__id__" in value:
                return ui.ref(compact_id[value["__id__"]])
            return {key: on_disk(item) for key, item in value.items()}
        return value
    assert not saved["dirty"]
    assert json.loads(source.read_text(encoding="utf-8")) == [on_disk(live[i]) for i in retained]
    long_tree = fixture()
    for i in range(65):
        node_id = len(long_tree)
        long_tree[1]["_children"].append(ui.ref(node_id))
        long_tree.append(ui.node("Extra " + str(i), parent=1))
    scrolled = run("range_beyond_viewport", choose(8, 16) + [
        {"frame": 12, "op": "key", "key": "shift", "down": True}] + [
        a for i in range(65) for a in key(15 + i * 3, "down")] + [
        {"frame": 213, "op": "key", "key": "shift", "down": False}], data=long_tree, frames=222)
    selection(scrolled, [16] + list(range(18, len(long_tree))), len(long_tree) - 1)
    assert scrolled["nodeTree"]["scroll"][1] > 0
    multi_gizmo = run("multi_disables_canvas_move", pair)
    assert multi_gizmo["moveGizmo"]["enabled"] and not multi_gizmo["moveGizmo"]["visible"]
    selection(multi_gizmo, [6, 16])
    inspector_return = run("inspector_return_keeps_selection", pair + key(20, "enter") + hover_click(26, "back"))
    selection(inspector_return, [6, 16])
    for scale in (1, 1.5, 2):
        scaled = run(f"scale_{scale}", pair + drag(21, 6, 8), scale=scale)
        assert children(scaled, 8)[-2:] == [6, 16]
        selection(scaled, [6, 16])
    print("All node multiselect GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
