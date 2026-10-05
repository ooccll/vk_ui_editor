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
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/prefab_gui_imgui.exe")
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
    assert deleted["selected"] == 1 and before == after and not deleted["treeScrollPending"]
    keyboard, before, after = run("del_leaf", select(4, 8) + key(9, "del"))
    assert keyboard["document"] == deleted["document"] and keyboard["selected"] == 1 and before == after

    nested = ui.fixture()
    nested[1]["_children"] = [ui.ref(6)]
    nested[6]["_active"] = True
    nested[6]["_children"] = [ui.ref(8)]
    nested[8]["_parent"] = ui.ref(6)
    subtree, before, after = run("del_subtree", select(4, 6) + key(9, "del"), data=nested)
    assert subtree["document"][1]["_children"] == [] and all(subtree["document"][i] is None for i in (6, 8, 9))
    assert subtree["selected"] == 1 and before == after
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

    copied, before, after = run("copied_node_survives_delete", select(4, 8) + key(8, "ctrl+c") + key(12, "del") + key(17, "ctrl+v"))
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
    assert shared["selected"] == 8 and pages[1]["selected"] == 8 and pages[2]["selected"] == 1 and before == after
    assert shared["document"][1]["_children"] == [ui.ref(8)]
    shared_deleted, before, after = run("shared_deleted_selection", select(4, 8) + [
        {"frame": 8, "op": "new-tab", "path": str(source)}] + hover_click(11, "node-arrow:1") + select(14, 8) + key(18, "del") + [
        {"frame": 24, "op": "activate-tab", "tab": 1}])
    assert shared_deleted["selected"] == 1 and all(page["selected"] == 1 for page in shared_deleted["workspaces"]) and before == after
    deep = ui.fixture()
    deep[8]["_children"] = [ui.ref(13)]
    deep += [ui.node("Deep", parent=8, components=(14,)), ui.label(13, "Deep")]
    deep_selection, before, after = run("shared_deep_selection", [{"frame": 2, "op": "inspect", "id": 13}] +
        hover_click(6, "back") + [{"frame": 10, "op": "new-tab", "path": str(source)}] +
        hover_click(13, "node-arrow:1") + select(16, 6) + key(20, "del") + [
        {"frame": 26, "op": "activate-tab", "tab": 1}], data=deep)
    assert deep_selection["selected"] == 13 and "node:13" in deep_selection["controls"] and before == after
    assert not deep_selection["treeScrollPending"]
    # Visible content changes as well as tree state, without saving the file.
    baseline, _, _ = run("baseline", [])
    assert deleted["imageHash"] != baseline["imageHash"]
    for scale in (1.5, 2):
        dpi, before, after = run(f"menu_del_scale_{scale}", menu, scale=scale)
        assert dpi["document"][8] is None and dpi["selected"] == 1 and before == after
    print("All node deletion GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
