"""Node cut through the context menu and Ctrl+X, including paste and text-input precedence."""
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
    ui.OUT = ui.ROOT / "tests/out/gui_node_cut"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    source = ui.PREFABS / "Working.prefab"
    def run(name, actions, data=None, frames=34, save=False):
        history = ui.OUT / (name + ".history.json")
        history.unlink(missing_ok=True)
        bridge = ui.OUT / (name + ".bridge")
        bridge.mkdir(parents=True, exist_ok=True)
        for path in bridge.iterdir():
            if path.is_file(): path.unlink()
        os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(bridge)
        os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(history)
        result, before, after = ui.run(args.exe, name, actions, inspect=None, frames=frames,
            source=source, data=data, open_prefab=True)
        if not save:
            assert before == after, name + ": unsaved cut changed the source file"
        return result, before, after

    select = lambda frame, node: hover_click(frame, f"node:{node}")
    context = lambda frame, node: hover_click(frame, f"node:{node}", button=1)
    cut_menu = context(4, 8) + hover_click(9, "node-cut")

    menu, before, after = run("menu_cut", cut_menu)
    assert menu["dirty"] and menu["document"][8] is None and menu["document"][9] is None
    assert menu["document"][1]["_children"] == [ui.ref(6)] and menu["selected"] == 6
    assert menu["nodeClipboard"]["latest"] == "Secondary" and menu["clipboard"] == "Secondary"

    keyboard, before, after = run("shortcut_cut", select(4, 8) + key(9, "ctrl+x"))
    assert keyboard["document"] == menu["document"] and keyboard["nodeClipboard"]["latest"] == "Secondary"
    assert keyboard["dirty"] and keyboard["selected"] == 6

    for name, actions in (("menu_cut_first", context(4, 6) + hover_click(9, "node-cut")),
                          ("shortcut_cut_first", select(4, 6) + key(9, "ctrl+x"))):
        first, _, _ = run(name, actions)
        assert first["selected"] == 8 and first["document"][6] is None
        assert first["nodeClipboard"]["latest"] == "Hidden"
    consecutive, _, _ = run("consecutive_cut", select(4, 6) + key(9, "ctrl+x") + [
        {"frame": 13, "op": "tree-checkpoint"}] + key(17, "ctrl+x"))
    checkpoint = next(event["tree"] for event in consecutive["events"] if event["op"] == "tree-checkpoint")
    assert checkpoint["selected"] == 8 and checkpoint["focused"]
    assert consecutive["selected"] == 1 and consecutive["document"][1]["_children"] == []
    assert consecutive["nodeClipboard"]["latest"] == "Secondary" and len(consecutive["nodeClipboard"]["entries"]) == 2

    pasted, before, after = run("cut_then_paste", select(4, 8) + key(9, "ctrl+x") + select(14, 1) + key(18, "ctrl+v"))
    pasted_id = pasted["document"][1]["_children"][-1]["__id__"]
    assert len(pasted["document"][1]["_children"]) == 2 and pasted["document"][pasted_id]["_name"] == "Secondary"
    assert pasted["nodeClipboard"]["latest"] == "Secondary" and pasted["dirty"]

    history, before, after = run("cut_undo_redo", select(4, 8) + key(9, "ctrl+x") + key(14, "ctrl+z") + key(19, "ctrl+y"))
    assert history["document"] == menu["document"] and history["dirty"] and history["canUndo"]
    assert history["nodeClipboard"]["latest"] == "Secondary" and history["selected"] == 6

    root, before, after = run("root_cut_disabled", context(4, 1) + hover_click(9, "node-cut") + key(14, "ctrl+x"))
    assert root["document"] == ui.fixture() and not root["dirty"] and not root["nodeClipboard"]["entries"]
    assert root["controls"]["node-cut"][3] <= root["controls"]["node-delete"][1]

    invalid, before, after = run("invalid_draft_blocks_cut", [{"frame": 2, "op": "inspect", "id": 8}] +
        ui.text_edit(6, "8:/_opacity", "999", enter=False) + hover_click(14, "back") +
        context(18, 8) + hover_click(23, "node-cut"))
    assert invalid["drafts"] and not invalid["dirty"] and invalid["document"][8] is not None
    assert not invalid["nodeClipboard"]["entries"]

    text, before, after = run("text_input_keeps_cut", [{"frame": 2, "op": "inspect", "id": 1}] +
        hover_click(6, "2:/_string") + key(10, "ctrl+a") + key(14, "ctrl+x") + hover_click(18, "back"))
    assert text["document"][2]["_string"] == "" and text["document"][1]["_children"] == [ui.ref(6), ui.ref(8)]
    assert not text["nodeClipboard"]["entries"] and text["clipboard"] == "Original"

    saved, before, after = run("save_cut", cut_menu + [{"frame": 15, "op": "save"}], save=True)
    assert not saved["dirty"] and json.loads(after)[8] is None and json.loads(after)[1]["_children"] == [ui.ref(6)]

    for scale in (1.5, 2):
        scaled, before, after = run(f"cut_scale_{scale}", cut_menu, frames=38)
        assert scaled["document"][8] is None and scaled["nodeClipboard"]["latest"] == "Secondary" and scaled["selected"] == 6
    print("All node cut GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
