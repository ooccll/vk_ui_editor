"""Create sibling duplicates through real ImGui menus/keys without changing clipboard state."""
import argparse
import copy
import json
import os
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_node_move import fixture
from gui_workspace_tabs import key


def comparable(document):
    result = copy.deepcopy(document)
    for obj in result:
        if isinstance(obj, dict) and obj.get("__type__") == "cc.PrefabInfo":
            obj.pop("fileId", None)
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_duplicate"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    history = ui.OUT / "clipboard.json"
    bridge = ui.OUT / "bridge/prefab_preview_node.json"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(history)
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(bridge.parent)
    history.unlink(missing_ok=True)
    bridge.unlink(missing_ok=True)
    source = ui.PREFABS / "Working.prefab"
    other = ui.PREFABS / "Other.prefab"
    other.write_text(json.dumps(fixture()), encoding="utf-8")
    original = fixture()

    def run(name, actions=(), **kwargs):
        prefix = hover_click(3, "back") if kwargs.pop("tree", True) else []
        report, before, after = ui.run(args.exe, name, prefix + list(actions),
            data=kwargs.pop("data", fixture()), inspect=8, frames=kwargs.pop("frames", 44), **kwargs)
        if not any(action.get("op") == "save" for action in actions):
            assert before == after, name + ": source file changed before save"
        return report

    select = lambda frame, node: hover_click(frame, f"node:{node}")
    context = lambda frame, node: hover_click(frame, f"node:{node}", button=1)
    menu = lambda node: context(8, node) + hover_click(13, "node-duplicate")
    ids = lambda report, node: [ref["__id__"] for ref in report["document"][node]["_children"]]

    layout = run("menu_layout", context(8, 6))
    controls = layout["controls"]
    assert controls["node-copy"][3] <= controls["node-duplicate"][1] < controls["node-paste"][1]
    duplicate = run("menu_subtree", menu(6))
    clone = ids(duplicate, 1)[1]
    assert ids(duplicate, 1) == [6, clone, 8, 16] and duplicate["selected"] == 6 and duplicate["dirty"]
    nested = ids(duplicate, clone)[0]
    assert duplicate["document"][clone]["_name"] == "Branch" and duplicate["document"][nested]["_name"] == "Nested"
    assert duplicate["document"][clone]["_trs"] == original[6]["_trs"] and duplicate["document"][nested]["_parent"] == ui.ref(clone)
    shortcut = run("shortcut_subtree", select(8, 6) + key(13, "ctrl+d"))
    assert comparable(shortcut["document"]) == comparable(duplicate["document"]) and shortcut["selected"] == 6
    leaf = run("menu_leaf", menu(8))
    assert ids(leaf, 1) == [6, 8, ids(leaf, 1)[2], 16] and leaf["selected"] == 8
    repeated = run("repeat_keeps_source", select(8, 6) + key(13, "ctrl+d") + key(18, "ctrl+d"))
    assert repeated["selected"] == 6 and ids(repeated, 1) == [6, ids(repeated, 1)[1], clone, 8, 16]
    held = run("held_key_creates_once", select(8, 6) + [
        {"frame": 13, "op": "key", "key": "ctrl+d", "down": True},
        {"frame": 40, "op": "key", "key": "ctrl+d", "down": False}], frames=48)
    assert len(ids(held, 1)) == 4 and held["selected"] == 6
    expanded = run("expanded_source_preserved", hover_click(8, "node-arrow:6") + select(12, 6) + key(17, "ctrl+d"))
    assert expanded["nodeTree"]["open"]["6"] and "node:14" in expanded["controls"] and expanded["selected"] == 6
    canvas = run("canvas_shortcut", hover_click(8, "preview-canvas") + key(13, "ctrl+d"), data=ui.fixture())
    assert canvas["focusPanel"] == 2 and canvas["selected"] == 8 and len(ids(canvas, 1)) == 3
    canvas_menu = run("canvas_menu", hover_click(8, "preview-canvas", button=1) + hover_click(13, "node-duplicate"), data=ui.fixture())
    assert canvas_menu["focusPanel"] == 2 and canvas_menu["selected"] == 8
    assert comparable(canvas_menu["document"]) == comparable(canvas["document"])

    seeded = run("copy_seed", select(8, 8) + key(13, "ctrl+c"))
    stored_history, stored_bridge = history.read_bytes(), bridge.read_bytes()
    kept = run("clipboard_unchanged", menu(6))
    assert kept["clipboard"] == seeded["clipboard"] == "Secondary"
    assert kept["nodeClipboard"]["entries"] == seeded["nodeClipboard"]["entries"]
    assert history.read_bytes() == stored_history and bridge.read_bytes() == stored_bridge
    pasted = run("old_copy_still_pastes", select(8, 6) + key(13, "ctrl+d") + key(18, "ctrl+v"))
    assert pasted["document"][ids(pasted, 6)[-1]]["_name"] == "Secondary" and len(ids(pasted, 1)) == 4
    assert history.read_bytes() == stored_history and bridge.read_bytes() == stored_bridge
    history.write_text("{broken", encoding="utf-8")
    corrupt = run("corrupt_clipboard_does_not_block", menu(6))
    assert len(ids(corrupt, 1)) == 4 and history.read_text(encoding="utf-8") == "{broken"
    history.write_bytes(stored_history)

    for name, actions in (("root_shortcut", select(8, 1) + key(13, "ctrl+d")),
                          ("root_menu", menu(1)),
                          ("input_keeps_key", hover_click(8, "search-query") + key(13, "ctrl+d")),
                          ("popup_keeps_key", context(8, 6) + key(13, "ctrl+d") + key(18, "escape")),
                          ("list_keeps_key", hover_click(8, "result:Other") + key(13, "ctrl+d"))):
        blocked = run(name, actions)
        assert blocked["document"] == original and not blocked["dirty"] and not blocked["canUndo"]
    invalid = run("invalid_draft_blocks", ui.text_edit(4, "8:/_opacity", "999", enter=False) +
                  hover_click(12, "back") + select(17, 8) + key(21, "ctrl+d"), tree=False)
    assert invalid["document"] == original and invalid["drafts"] and not invalid["dirty"]
    updated = run("unsaved_value_copied", [{"frame": 8, "op": "set", "id": 9, "path": "/_string", "value": "未保存文本"}] +
                  select(12, 8) + key(17, "ctrl+d"))
    updated_clone = ids(updated, 1)[2]
    component = updated["document"][updated_clone]["_components"][0]["__id__"]
    assert updated["document"][component]["_string"] == "未保存文本"
    undo = run("undo_subtree", menu(6) + key(19, "ctrl+z"))
    assert undo["document"] == original and not undo["dirty"] and not undo["canUndo"] and undo["canRedo"] and undo["selected"] == 6
    redo = run("redo_subtree", menu(6) + key(19, "ctrl+z") + key(24, "ctrl+y"))
    assert comparable(redo["document"]) == comparable(duplicate["document"]) and redo["selected"] == 6
    saved = run("save_duplicate", menu(6) + [{"frame": 20, "op": "save"}])
    assert not saved["dirty"] and json.loads(source.read_text(encoding="utf-8")) == saved["document"]

    shared = run("shared_selection_preserved", select(8, 16) + [
        {"frame": 12, "op": "new-tab", "path": str(source)}, {"frame": 17, "op": "inspect", "id": 6}] +
        hover_click(20, "back") + key(25, "ctrl+d") + [{"frame": 31, "op": "activate-tab", "tab": 1}], frames=52)
    pages = {page["id"]: page for page in shared["workspaces"]}
    assert shared["selected"] == 16 and pages[1]["selected"] == 16 and pages[2]["selected"] == 6
    assert pages[1]["document"] == pages[2]["document"] and len(ids(shared, 1)) == 4
    for scale in (1.5, 2):
        scaled = run(f"menu_scale_{scale}", menu(6), scale=scale)
        assert comparable(scaled["document"]) == comparable(duplicate["document"]) and scaled["selected"] == 6
    print("All node duplicate GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
