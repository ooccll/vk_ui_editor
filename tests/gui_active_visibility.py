"""One-way active -> preview visibility, using real ImGui controls and isolated files."""
import argparse
import os
from pathlib import Path

import gui_inspector_edit as ui
from gui_workspace_tabs import click, key


def fixture():
    data = ui.fixture()
    data[1]["_components"] = [ui.ref(2)]
    data[6]["_components"] = [ui.ref(13)]
    data.append(ui.label(6, "Initially inactive"))
    data[6]["_trs"]["array"][1] = -100
    data[8]["_trs"]["array"][1] = 100
    return data


def active(frame, node, value):
    return {"frame": frame, "op": "set", "id": node, "path": "/_active", "value": value}


def checkpoint(frame):
    return {"frame": frame, "op": "tree-checkpoint"}


def checkpoints(report):
    return [event for event in report["events"] if event["op"] == "tree-checkpoint"]


def visible(state, node):
    tree = state.get("tree", state.get("nodeTree"))
    return tree["previewVisible"][str(node)]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_active_visibility"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")

    def run(name, actions=(), **kwargs):
        actions = click(2, "node-arrow:1") + [dict(action, frame=action["frame"] + 4) for action in actions]
        report, before, after = ui.run(args.exe, name, actions, data=kwargs.pop("data", fixture()),
                                      frames=kwargs.pop("frames", 48) + 4, **kwargs)
        assert before == after, "Preview/unsaved edits wrote the prefab"
        return report

    baseline = run("baseline", inspect=None)
    # Hide an active node and show an inactive node without altering the document/history.
    independent = run("tree_visibility_only", click(4, "visibility:8") + click(10, "visibility:6"), inspect=None)
    assert independent["document"] == baseline["document"] and not independent["dirty"]
    assert not independent["canUndo"] and not independent["canRedo"]
    assert not visible(independent, 8) and visible(independent, 6)
    assert independent["imageHash"] != baseline["imageHash"]

    # Real inspector checkbox edits override a manual hide; later tree clicks remain independent.
    changes = click(4, "visibility:8") + [{"frame": 9, "op": "inspect", "id": 8}]
    changes += click(12, "8:/_active") + [checkpoint(16)]
    changes += click(19, "8:/_active") + [checkpoint(23)]
    changes += click(25, "back") + click(29, "visibility:8") + [checkpoint(33)]
    changed = run("inspector_active_overrides_hide", changes, inspect=None)
    off, on, hidden = checkpoints(changed)
    assert not off["document"][8]["_active"] and not visible(off, 8)
    assert on["document"][8]["_active"] and visible(on, 8)
    assert on["imageHash"] == baseline["imageHash"]
    assert hidden["document"] == on["document"] and not visible(hidden, 8)

    # Unrelated edits must not repeatedly impose active state on manually shown nodes.
    changes = click(4, "visibility:6") + [checkpoint(8),
        {"frame": 10, "op": "set", "id": 6, "path": "/_name", "value": "Renamed"}, checkpoint(14),
        active(17, 6, True), active(21, 6, False), checkpoint(25)]
    changes += click(29, "visibility:6") + [checkpoint(33)]
    changed = run("active_overrides_forced_show", changes, inspect=None)
    shown, renamed, off, reshown = checkpoints(changed)
    assert visible(shown, 6) and visible(renamed, 6) and renamed["imageHash"] == shown["imageHash"]
    assert not visible(off, 6) and off["imageHash"] == baseline["imageHash"]
    assert visible(reshown, 6) and not reshown["document"][6]["_active"]
    assert reshown["imageHash"] == shown["imageHash"]

    changes = click(4, "visibility:1") + [checkpoint(8), active(12, 6, True), checkpoint(16)]
    changes += click(20, "visibility:1") + [checkpoint(24)]
    parent = run("hidden_parent_stays_hidden", changes, inspect=None)
    hidden, activated, revealed = checkpoints(parent)
    assert activated["document"][6]["_active"] and not visible(activated, 6)
    assert not visible(activated, 1) and activated["imageHash"] == hidden["imageHash"]
    assert activated["tree"]["hiddenPreviewNodes"] == [1]
    assert visible(revealed, 6) and visible(revealed, 1)
    unrelated = run("other_node_override_preserved", click(4, "visibility:8") +
                    [active(10, 6, True)], inspect=None)
    assert visible(unrelated, 6) and not visible(unrelated, 8)

    changes = click(4, "visibility:6") + [active(10, 6, True), active(14, 6, False), checkpoint(18)]
    changes += key(21, "ctrl+z") + [checkpoint(25)] + key(28, "ctrl+y") + [checkpoint(32)]
    history = run("undo_redo_visibility", changes, inspect=None)
    off, undone, redone = checkpoints(history)
    assert not visible(off, 6) and visible(undone, 6) and not visible(redone, 6)
    assert undone["document"][6]["_active"] and not redone["document"][6]["_active"]
    assert redone["imageHash"] == off["imageHash"] == baseline["imageHash"]

    changes = click(4, "visibility:8") + [
        {"frame": 8, "op": "new-tab", "path": str(ui.PREFABS / "Working.prefab")}, checkpoint(13),
        active(16, 8, False), checkpoint(20), active(23, 8, True), checkpoint(27),
        {"frame": 30, "op": "activate-tab", "tab": 1}, checkpoint(34)]
    changes += key(37, "ctrl+z") + [checkpoint(41), {"frame": 44, "op": "activate-tab", "tab": 2}, checkpoint(48)]
    changes += key(51, "ctrl+y") + [{"frame": 55, "op": "activate-tab", "tab": 1}, checkpoint(59)]
    shared = run("shared_document_visibility", changes, inspect=None, frames=64)
    second, off, on, first, undo_first, undo_second, redo_first = checkpoints(shared)
    assert visible(second, 8), "Manual hide leaked into another workspace"
    assert not visible(off, 8) and visible(on, 8) and visible(first, 8)
    assert first["imageHash"] == on["imageHash"] == baseline["imageHash"]
    assert not visible(undo_first, 8) and not visible(undo_second, 8)
    assert undo_first["imageHash"] == undo_second["imageHash"]
    assert visible(redo_first, 8) and redo_first["imageHash"] == baseline["imageHash"]
    assert all(page["node_tree"]["hiddenPreviewNodes"] == [] for page in shared["workspaces"])

    # Selected SFX playback forces inactive SFX nodes visible. Attach a label so
    # the actual visibility gate is tested deterministically without a client DLL/PSS.
    sfx = fixture()
    sfx[6]["_components"].append(ui.ref(14))
    sfx.append({"__type__": "cc.SFX", "node": ui.ref(6), "_enabled": True,
                "pssPath": "missing.pss", "loop": True})
    client = ui.OUT / "empty_client"
    client.mkdir(exist_ok=True)
    extra = ["--sfx-play", "--sfx-root", str(client)]
    changes = click(4, "visibility:6") + [checkpoint(8), active(11, 6, True),
        active(15, 6, False), checkpoint(19)]
    changes += click(23, "visibility:6") + [checkpoint(27)]
    effect = run("sfx_forced_visibility", changes, data=sfx, inspect=None, extra=extra)
    assert effect["sfx"]["requested"] and effect["sfx"]["selectedId"] == 6
    shown, off, reshown = checkpoints(effect)
    assert visible(shown, 6) and not visible(off, 6) and visible(reshown, 6)
    assert off["imageHash"] == baseline["imageHash"], "SFX force-show defeated deactivation"
    assert shown["imageHash"] == reshown["imageHash"] != off["imageHash"]
    assert not reshown["document"][6]["_active"]
    print("PASS one-way active visibility, ancestors, shared tabs, history and SFX")


if __name__ == "__main__":
    main()
