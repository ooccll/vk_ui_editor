"""Node deletion through the context menu and Del, using isolated prefabs and actual ImGui inputs."""
import argparse
import json
import os
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_workspace_tabs import key


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_delete"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(ui.OUT / "history.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")

    def run(name, actions, **kwargs):
        return ui.run(args.exe, name, actions, inspect=None, frames=44, **kwargs)

    select = lambda frame, node: hover_click(frame, f"node:{node}")
    context = lambda frame, node: hover_click(frame, f"node:{node}", button=1)
    menu = context(4, 8) + hover_click(9, "node-delete")
    menu_layout, before, after = run("menu_layout", context(4, 8))
    controls = menu_layout["controls"]
    assert controls["node-paste-more"][3] <= controls["node-delete"][1]
    deleted, before, after = run("menu_leaf", menu)
    assert deleted["dirty"] and deleted["document"][8] is None and deleted["document"][9] is None
    assert deleted["document"][1]["_children"] == [ui.ref(6)] and deleted["document"][10]["_node"] is None
    assert deleted["selected"] == 6 and before == after and not deleted["treeScrollPending"]
    keyboard, before, after = run("del_leaf", select(4, 8) + key(9, "del"))
    assert keyboard["document"] == deleted["document"] and keyboard["selected"] == 6 and before == after

    # Del follows tree order rather than object IDs, including inactive siblings.
    siblings = ui.fixture()
    siblings[1]["_children"] = [ui.ref(13), ui.ref(8), ui.ref(6)]
    siblings.append(ui.node("First", parent=1))
    for node, selected, remaining in ((13, 8, [8, 6]), (8, 6, [13, 6]), (6, 8, [13, 8])):
        adjacent, before, after = run(f"del_sibling_{node}", select(4, node) + key(9, "del"), data=siblings)
        assert adjacent["selected"] == selected and adjacent["document"][node] is None and before == after
        assert adjacent["document"][1]["_children"] == [ui.ref(i) for i in remaining]
        assert adjacent["nodeTree"]["focused"] and not adjacent["treeScrollPending"]
    first_menu, before, after = run("menu_first_sibling", context(4, 13) + hover_click(9, "node-delete"), data=siblings)
    assert first_menu["selected"] == 8 and first_menu["document"][13] is None and before == after
    consecutive, before, after = run("consecutive_del", select(4, 13) + key(9, "del") + [
        {"frame": 13, "op": "tree-checkpoint"}] + key(17, "del") + [
        {"frame": 21, "op": "tree-checkpoint"}] + key(25, "del") + [
        {"frame": 29, "op": "tree-checkpoint"}] + key(33, "del"), data=siblings)
    checkpoints = [event for event in consecutive["events"] if event["op"] == "tree-checkpoint"]
    assert [event["tree"]["selected"] for event in checkpoints] == [8, 6, 1]
    assert all(event["tree"]["focused"] for event in checkpoints)
    assert consecutive["selected"] == 1 and consecutive["document"][1]["_children"] == [] and before == after

    hidden = ui.fixture()
    hidden[6]["_active"] = True
    hidden_selection, before, after = run("hidden_sibling_selection", hover_click(4, "visibility:6") +
        select(8, 8) + key(13, "del"), data=hidden)
    assert hidden_selection["selected"] == 6 and hidden_selection["document"][6]["_active"] and before == after

    long_tree = list(siblings)
    long_tree[1] = dict(siblings[1], _children=siblings[1]["_children"] + [ui.ref(i) for i in range(14, 64)])
    long_tree += [ui.node(f"Extra{i}", parent=1) for i in range(14, 64)]
    scrolled, before, after = run("delete_preserves_scroll", select(4, 8) + [
        {"frame": 8, "op": "tree-scroll", "y": 180}, {"frame": 11, "op": "tree-checkpoint"}] +
        key(15, "del") + [{"frame": 20, "op": "tree-checkpoint"}], data=long_tree)
    checkpoints = [event["tree"] for event in scrolled["events"] if event["op"] == "tree-checkpoint"]
    assert checkpoints[0]["scroll"][1] > 0 and checkpoints[0]["scroll"] == checkpoints[1]["scroll"]
    assert all(tree["focused"] for tree in checkpoints) and scrolled["selected"] == 6 and before == after

    branch = list(siblings) + [ui.node("Nested", parent=13)]
    branch[13] = dict(siblings[13], _children=[ui.ref(14)])
    branch_selection, before, after = run("subtree_next_sibling", select(4, 13) + key(9, "del"), data=branch)
    assert branch_selection["selected"] == 8 and all(branch_selection["document"][i] is None for i in (13, 14))
    assert branch_selection["document"][1]["_children"] == [ui.ref(8), ui.ref(6)] and before == after

    nested = ui.fixture()
    nested[1]["_children"] = [ui.ref(6)]
    nested[6]["_active"] = True
    nested[6]["_children"] = [ui.ref(8)]
    nested[8]["_parent"] = ui.ref(6)
    subtree, before, after = run("del_subtree", select(4, 6) + key(9, "del"), data=nested)
    assert subtree["document"][1]["_children"] == [] and all(subtree["document"][i] is None for i in (6, 8, 9))
    assert subtree["selected"] == 1 and before == after
    only_child, before, after = run("only_child_selects_parent", [{"frame": 2, "op": "inspect", "id": 8}] +
        hover_click(6, "back") + key(11, "del"), data=nested)
    assert only_child["selected"] == 6 and only_child["document"][6]["_children"] == [] and before == after
    protected, before, after = run("root_protected", select(4, 1) + key(9, "del"))
    assert not protected["dirty"] and protected["document"] == ui.fixture() and before == after
    menu_root, _, _ = run("root_menu_protected", context(4, 1) + hover_click(9, "node-delete"))
    assert not menu_root["dirty"] and menu_root["document"] == ui.fixture()

    text, before, after = run("text_del_keeps_node", [{"frame": 2, "op": "inspect", "id": 1}] +
        hover_click(6, "2:/_string") + key(10, "ctrl+a") + key(14, "del") + hover_click(18, "back"))
    assert text["document"][2]["_string"] == "" and text["document"][1]["_children"] == [ui.ref(6), ui.ref(8)] and before == after
    blocked, before, after = run("invalid_draft_blocks_delete", [{"frame": 2, "op": "inspect", "id": 8}] +
        ui.text_edit(6, "8:/_opacity", "999", enter=False) + hover_click(14, "back") + key(18, "del"))
    assert blocked["drafts"] and not blocked["dirty"] and blocked["document"][8] is not None and before == after

    copied, before, after = run("copied_node_survives_delete", select(4, 8) + key(8, "ctrl+c") + key(12, "del") +
        select(17, 1) + key(21, "ctrl+v"))
    assert copied["document"][8] is None and len(copied["document"][1]["_children"]) == 2 and before == after
    restored_id = copied["document"][1]["_children"][-1]["__id__"]
    assert copied["document"][restored_id]["_name"] == "Secondary" and copied["nodeClipboard"]["latest"] == "Secondary"
    saved, before, after = run("save_deletion", menu + [{"frame": 15, "op": "save"}])
    assert not saved["dirty"] and json.loads(after)[8] is None and before != after
    discarded, before, after = run("discard_deletion", menu + [{"frame": 14, "op": "open", "path": str(ui.PREFABS / "Working.prefab")}] +
        hover_click(19, "confirm-discard"))
    assert not discarded["dirty"] and discarded["document"] == ui.fixture() and before == after

    source = ui.PREFABS / "Working.prefab"
    # A shared view's surviving selected sibling changes path after an earlier sibling is removed.
    shared, before, after = run("shared_surviving_selection", select(4, 8) + [
        {"frame": 8, "op": "new-tab", "path": str(source)}] + hover_click(11, "node-arrow:1") + select(14, 6) + key(18, "del") + [
        {"frame": 24, "op": "activate-tab", "tab": 1}])
    pages = {page["id"]: page for page in shared["workspaces"]}
    assert shared["selected"] == 8 and pages[1]["selected"] == 8 and pages[2]["selected"] == 8 and before == after
    assert shared["document"][1]["_children"] == [ui.ref(8)]
    shared_deleted, before, after = run("shared_deleted_selection", select(4, 8) + [
        {"frame": 8, "op": "new-tab", "path": str(source)}] + hover_click(11, "node-arrow:1") + select(14, 8) + key(18, "del") + [
        {"frame": 24, "op": "activate-tab", "tab": 1}])
    assert shared_deleted["selected"] == 6 and all(page["selected"] == 6 for page in shared_deleted["workspaces"]) and before == after
    deep = ui.fixture()
    deep[8]["_children"] = [ui.ref(13)]
    deep += [ui.node("Deep", parent=8, components=(14,)), ui.label(13, "Deep")]
    deep_selection, before, after = run("shared_deep_selection", [{"frame": 2, "op": "inspect", "id": 13}] +
        hover_click(6, "back") + [{"frame": 10, "op": "new-tab", "path": str(source)}] +
        hover_click(13, "node-arrow:1") + select(16, 6) + key(20, "del") + [
        {"frame": 26, "op": "activate-tab", "tab": 1}], data=deep)
    assert deep_selection["selected"] == 13 and "node:13" in deep_selection["controls"] and before == after
    assert not deep_selection["treeScrollPending"]
    removed_descendant, before, after = run("shared_removed_descendant", [{"frame": 2, "op": "inspect", "id": 13}] +
        hover_click(6, "back") + [{"frame": 10, "op": "new-tab", "path": str(source)}] +
        hover_click(13, "node-arrow:1") + select(16, 8) + key(20, "del") + [
        {"frame": 26, "op": "activate-tab", "tab": 1}], data=deep)
    assert all(page["selected"] == 6 for page in removed_descendant["workspaces"]) and before == after
    assert all(removed_descendant["document"][i] is None for i in (8, 9, 13, 14))
    # Visible content changes as well as tree state, without saving the file.
    baseline, _, _ = run("baseline", [])
    assert deleted["imageHash"] != baseline["imageHash"]
    for scale in (1.5, 2):
        dpi, before, after = run(f"menu_del_scale_{scale}", menu, scale=scale)
        assert dpi["document"][8] is None and dpi["selected"] == 6 and before == after
    print("All node deletion GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
