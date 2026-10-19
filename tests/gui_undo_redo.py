"""Undo/redo through real ImGui menus, shortcuts, inputs and shared workspace tabs."""
import argparse
import json
import os
from pathlib import Path

from PIL import Image
import gui_inspector_edit as ui
from gui_list_view import hover_click as click
from gui_workspace_tabs import key


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_undo_redo"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(ui.OUT / "clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")
    sprite = ui.PROJECT / "assets/PreviewSprite.png"
    Image.new("RGBA", (48, 32), (30, 180, 240, 255)).save(sprite)
    sprite.with_suffix(".png.meta").write_text(json.dumps({
        "uuid": ui.TEXTURE_UUID, "importer": "texture", "subMetas": {
            "InitialSprite": {"uuid": ui.INITIAL_SPRITE_UUID, "rawTextureUuid": ui.TEXTURE_UUID,
                "width": 48, "height": 32, "rawWidth": 48, "rawHeight": 32,
                "trimX": 0, "trimY": 0, "offsetX": 0, "offsetY": 0, "rotated": False, "sprite": "InitialSprite"}}}), encoding="utf-8")
    other = ui.PREFABS / "Other.prefab"
    other.write_text(json.dumps(ui.fixture()), encoding="utf-8")
    working = ui.PREFABS / "Working.prefab"

    def run(name, actions=(), **kwargs):
        return ui.run(args.exe, name, actions, frames=kwargs.pop("frames", 40), **kwargs)

    def menu(frame, operation):
        return click(frame, "menu-operation") + click(frame + 4, "menu-" + operation)

    def set_text(frame, value):
        return {"frame": frame, "op": "set", "id": 2, "path": "/_string", "value": value}

    def pages(report):
        return {page["id"]: page for page in report["workspaces"]}

    baseline, _, _ = run("baseline")
    assert not baseline["canUndo"] and not baseline["canRedo"]
    controls = baseline["controls"]
    assert controls["menu-file"][2] <= controls["menu-operation"][0] < controls["menu-view"][0]
    disabled, before, after = run("disabled_menu", menu(4, "undo") + click(13, "menu-redo"))
    assert not disabled["canUndo"] and not disabled["canRedo"] and not disabled["dirty"] and before == after

    changed = [set_text(2, "Changed")]
    undone, before, after = run("menu_undo", changed + menu(6, "undo"))
    assert undone["document"] == baseline["document"] and not undone["dirty"] and before == after
    assert not undone["canUndo"] and undone["canRedo"] and undone["imageHash"] == baseline["imageHash"]
    redone, before, after = run("menu_redo", changed + menu(6, "undo") + menu(18, "redo"))
    assert redone["document"][2]["_N$string"] == "Changed" and redone["canUndo"] and not redone["canRedo"] and before == after
    keyboard, _, _ = run("shortcut_undo_redo", changed + key(6, "ctrl+z") + key(10, "ctrl+y"))
    assert keyboard["document"] == redone["document"]
    boundary, _, _ = run("shortcut_history_boundary", changed + key(6, "ctrl+z") + key(10, "ctrl+z"))
    assert boundary["document"] == baseline["document"] and boundary["canRedo"]

    draft, before, after = run("menu_commits_draft", ui.text_edit(4, "2:/_string", "Draft", enter=False) + menu(14, "undo"))
    assert draft["document"] == baseline["document"] and not draft["drafts"] and not draft["dirty"] and before == after
    native_actions = [set_text(2, "Document")] + ui.text_edit(6, "2:/_string", "X", enter=False)
    native_actions += key(14, "ctrl+z") + key(18, "ctrl+y") + click(22, "back")
    native, _, _ = run("input_text_undo_redo", native_actions)
    assert native["document"][2]["_string"] == "X" and native["canUndo"] and not native["canRedo"]
    native_then_document, _, _ = run("input_then_document_undo", native_actions + key(28, "ctrl+z"))
    assert native_then_document["document"][2]["_string"] == "Document" and native_then_document["canUndo"]
    invalid, before, after = run("invalid_draft_blocks_menu", changed + ui.text_edit(6, "1:/_opacity", "999", enter=False) + menu(18, "undo"))
    assert invalid["document"][2]["_string"] == "Changed" and invalid["drafts"] and invalid["error"] and before == after
    assert invalid["canUndo"] and not invalid["canRedo"]

    saved_actions = changed + [{"frame": 4, "op": "save"}] + key(8, "ctrl+z")
    saved_undo, before, after = run("saved_undo", saved_actions)
    assert saved_undo["document"] == baseline["document"] and saved_undo["dirty"] and json.loads(after)[2]["_string"] == "Changed"
    saved_redo, _, after = run("saved_redo", saved_actions + key(12, "ctrl+y"))
    assert not saved_redo["dirty"] and saved_redo["document"] == json.loads(after)
    branched, _, _ = run("new_edit_clears_redo", changed + key(6, "ctrl+z") + [set_text(10, "Branch")] + key(14, "ctrl+y"))
    assert branched["document"][2]["_string"] == "Branch" and not branched["canRedo"]

    shared_actions = changed + [{"frame": 4, "op": "new-tab", "path": str(working)}] + key(10, "ctrl+z")
    shared, _, _ = run("shared_document_undo", shared_actions)
    assert len(pages(shared)) == 2 and all(page["document"] == baseline["document"] and page["canRedo"] for page in pages(shared).values())
    shared_redo, _, _ = run("shared_document_redo", shared_actions + [{"frame": 14, "op": "activate-tab", "tab": 1}] + key(20, "ctrl+y"))
    assert all(page["document"][2]["_string"] == "Changed" and not page["canRedo"] for page in pages(shared_redo).values())
    separate = changed + [{"frame": 4, "op": "new-tab", "path": str(other)}, set_text(8, "Other changed")] + key(12, "ctrl+z")
    isolated, _, _ = run("independent_document_history", separate)
    assert pages(isolated)[1]["document"][2]["_string"] == "Changed" and pages(isolated)[1]["canUndo"]
    assert pages(isolated)[2]["document"][2]["_string"] == "Original" and not pages(isolated)[2]["canUndo"] and pages(isolated)[2]["canRedo"]
    conflict_actions = [{"frame": 2, "op": "set", "id": 1, "path": "/_opacity", "value": 128}]
    conflict_actions += ui.text_edit(6, "1:/_opacity", "999", enter=False)
    conflict_actions += [{"frame": 16, "op": "new-tab", "path": str(working)}] + key(22, "ctrl+z")
    conflict_actions += [{"frame": 26, "op": "activate-tab", "tab": 1}] + menu(30, "undo")
    conflict, _, _ = run("other_page_draft_preserved", conflict_actions, frames=46)
    assert pages(conflict)[1]["drafts"] and "\u5176\u4ed6\u5206\u9875" in pages(conflict)[1]["error"]
    assert pages(conflict)[1]["document"][1]["_opacity"] == 255 and conflict["canRedo"]

    paste_actions = click(4, "node:8") + key(8, "ctrl+c") + key(12, "ctrl+v") + key(18, "ctrl+z")
    paste_undo, before, after = run("node_paste_undo", paste_actions, inspect=None)
    assert paste_undo["document"] == baseline["document"] and not paste_undo["dirty"] and before == after
    paste_redo, _, _ = run("node_paste_redo", paste_actions + key(24, "ctrl+y"), inspect=None)
    assert len(paste_redo["document"][8]["_children"]) == 1 and paste_redo["selected"] == 8
    deletion = click(4, "node:8") + key(8, "del") + key(14, "ctrl+z")
    delete_undo, _, _ = run("node_delete_undo", deletion, inspect=None)
    assert delete_undo["document"] == baseline["document"] and delete_undo["selected"] == 6
    delete_redo, _, _ = run("node_delete_redo", deletion + key(20, "ctrl+y"), inspect=None)
    assert delete_redo["document"][8] is None and delete_redo["selected"] == 6
    first_deletion = click(4, "node:6") + key(8, "del") + key(14, "ctrl+z")
    first_undo, _, _ = run("first_node_delete_undo", first_deletion, inspect=None)
    assert first_undo["document"] == baseline["document"] and first_undo["selected"] == 8
    first_redo, _, _ = run("first_node_delete_redo", first_deletion + key(20, "ctrl+y"), inspect=None)
    assert first_redo["document"][6] is None and first_redo["selected"] == 8

    sprite_data = ui.fixture(); sprite_data[1]["_components"] = [ui.ref(12)]
    sprite_actions = [{"frame": 2, "op": "scroll", "y": 10000}] + click(6, "12:/_sizeMode") + click(10, "12:/_sizeMode:option:RAW")
    sprite_changed, _, _ = run("sprite_linked_edit", sprite_actions, data=sprite_data)
    assert sprite_changed["document"][12]["_sizeMode"] == 2 and sprite_changed["document"][1]["_contentSize"]["width"] == 48
    sprite_undo, _, _ = run("sprite_linked_undo", sprite_actions + key(16, "ctrl+z"), data=sprite_data)
    assert sprite_undo["document"] == sprite_data and not sprite_undo["canUndo"] and sprite_undo["canRedo"]
    for scale in (1.5, 2):
        dpi, _, _ = run(f"menu_dpi_{scale}", changed + menu(6, "undo"), scale=scale)
        assert not dpi["dirty"] and dpi["canRedo"]
    print("PASS undo/redo GUI scenarios")


if __name__ == "__main__":
    main()
