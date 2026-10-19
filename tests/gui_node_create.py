"""Create empty children through real node-tree and canvas context menus."""
import argparse
import json
import os
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_node_move import fixture
from gui_workspace_tabs import key


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_create"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    history = ui.OUT / "clipboard.json"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(history)
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")
    history.write_text("{broken", encoding="utf-8")
    source = ui.PREFABS / "Working.prefab"
    original = fixture()

    def run(name, actions=(), **kwargs):
        prefix = hover_click(3, "back") if kwargs.pop("tree", True) else []
        report, before, after = ui.run(args.exe, name, prefix + list(actions),
            data=kwargs.pop("data", fixture()), inspect=8, frames=kwargs.pop("frames", 44), **kwargs)
        if not any(action.get("op") == "save" for action in actions):
            assert before == after, name + ": source changed before save"
        assert history.read_text(encoding="utf-8") == "{broken", "creation touched clipboard history"
        return report

    context = lambda frame, node: hover_click(frame, f"node:{node}", button=1)
    create = lambda frame, node: context(frame, node) + hover_click(frame + 5, "node-create")
    ids = lambda report, node: [ref["__id__"] for ref in report["document"][node]["_children"]]

    layout = run("menu_layout", context(8, 6))
    controls = layout["controls"]
    assert controls["node-create"][3] <= controls["node-create-separator"][1]
    assert controls["node-create-separator"][3] <= controls["node-copy"][1]
    for parent in (1, 6, 8):
        created = run(f"create_{parent}", create(8, parent))
        new = created["selected"]
        node = created["document"][new]
        assert new == ids(created, parent)[-1] and new >= len(original) and created["dirty"]
        assert node["_name"] == "New Node" and node["_parent"] == ui.ref(parent)
        assert not node["_components"] and not node["_children"]
        assert created["nodeTree"]["open"][str(parent)] and f"node:{new}" in created["controls"]
        assert len(created["document"]) == len(original) + 2
    repeated = run("repeat", create(8, 6) + create(20, 6))
    assert len(ids(repeated, 6)) == 3 and repeated["selected"] == ids(repeated, 6)[-1]
    nested = run("nested", create(8, 6) + create(20, len(original)))
    assert ids(nested, len(original)) == [nested["selected"]]
    canvas = run("canvas", hover_click(8, "preview-canvas", button=1) + hover_click(13, "node-create"), data=ui.fixture())
    assert canvas["document"][canvas["selected"]]["_parent"] == ui.ref(8)
    docked = run("docked_inspector", hover_click(8, "inspector-toggle") + create(13, 6))
    assert docked["inspectorDocked"] and docked["inspector"]
    assert f"{docked['selected']}:/_name" in docked["controls"] and f"node:{docked['selected']}" in docked["controls"]

    undo = run("undo", create(8, 6) + key(20, "ctrl+z"))
    assert undo["document"] == original and not undo["dirty"] and not undo["canUndo"] and undo["canRedo"] and undo["selected"] == 6
    redo = run("redo", create(8, 6) + key(20, "ctrl+z") + key(25, "ctrl+y"))
    assert len(ids(redo, 6)) == 2 and redo["dirty"] and redo["canUndo"] and not redo["canRedo"]
    invalid = run("invalid_draft", ui.text_edit(4, "8:/_opacity", "999", enter=False) +
        hover_click(12, "back") + create(17, 8), tree=False)
    assert invalid["document"] == original and invalid["drafts"] and not invalid["dirty"]
    edited = run("valid_draft", ui.text_edit(4, "8:/_opacity", "123", enter=False) +
        hover_click(12, "back") + create(17, 8), tree=False)
    assert edited["document"][8]["_opacity"] == 123 and edited["selected"] == ids(edited, 8)[-1]
    saved = run("saved", create(8, 6) + [{"frame": 20, "op": "save"}])
    assert not saved["dirty"] and json.loads(source.read_text(encoding="utf-8")) == saved["document"]
    reloaded = run("reloaded", data=saved["document"])
    assert reloaded["document"] == saved["document"] and not reloaded["dirty"]

    shared = run("shared", hover_click(8, "node:16") + [
        {"frame": 12, "op": "new-tab", "path": str(source)}, {"frame": 17, "op": "inspect", "id": 6}] +
        hover_click(20, "back") + create(25, 6) + [{"frame": 37, "op": "activate-tab", "tab": 1}], frames=54)
    pages = {page["id"]: page for page in shared["workspaces"]}
    assert shared["selected"] == 16 and pages[1]["selected"] == 16
    assert pages[2]["selected"] == ids(shared, 6)[-1] and pages[1]["document"] == pages[2]["document"]
    for scale in (1.5, 2):
        scaled = run(f"scale_{scale}", create(8, 6), scale=scale)
        assert scaled["selected"] == ids(scaled, 6)[-1] and scaled["dirty"]
    print("All node create GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
