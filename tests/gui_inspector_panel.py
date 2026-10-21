"""Side-by-side inspector: real ImGui input, resize, drafts and session restoration."""
import argparse
import copy
import json
from pathlib import Path
import subprocess

from PIL import Image
from gui_inspector_edit import fixture, node, ref, text_edit, tree_rename
from gui_workspace_tabs import click, key, right_click
from gui_node_move import drag as drag_node, fixture as move_fixture

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_inspector_panel"
PREFABS = OUT / "project/assets/Prefab"
SOURCE = PREFABS / "Working.prefab"
OTHER = PREFABS / "Other.prefab"
TOGGLE = "inspector-toggle"


def drag_width(frame, delta):
    return [{"frame": frame - 1, "op": "hover", "target": "inspector-splitter"},
            {"frame": frame, "op": "click", "target": "inspector-splitter"},
            {"frame": frame + 1, "op": "hover", "target": "inspector-splitter", "x": 0.5 - delta / 6},
            {"frame": frame + 2, "op": "release", "target": "inspector-splitter"}]


def run(exe, name, actions=(), scale=1, frames=32, state=None, restore=False, data=None, blank=False):
    SOURCE.write_text(json.dumps(fixture() if data is None else data), encoding="utf-8")
    OTHER.write_text(json.dumps(fixture()), encoding="utf-8")
    before = {p: p.read_bytes() for p in PREFABS.glob("*.prefab")}
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions), encoding="utf-8")
    args = [str(exe), "--no-auto-index", "--ui-scale", str(scale), "--shot", str(OUT / (name + ".png")),
            "--shot-frames", str(frames), "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--prefab-root", str(PREFABS)]
        if not blank:
            args += ["--open", str(SOURCE)]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    result = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert result.returncode == 0, (name, result.stdout.decode("utf-8", errors="replace"))
    report = json.loads(report.read_text(encoding="utf-8"))
    assert not [e for e in report["events"] if e.get("error")], (name, report["events"])
    assert all(p.read_bytes() == value for p, value in before.items()), name
    print("PASS", name, flush=True)
    return report


def layout(report, name):
    c = report["controls"]
    assert report["inspector"] and report["inspectorDocked"] and "node:1" in c
    assert c["preview-canvas"][2] <= c["node-panel"][0]
    assert c["node-panel"][2] <= c["inspector-splitter"][0] < c["inspector-panel"][0]
    with Image.open(OUT / (name + ".png")) as shot:
        assert c["inspector-panel"][2] <= shot.width
    for field in ("inspectorPanelWidth", "nodePanelWidth"):
        assert report[field] > 0


def shortcut_scenarios(exe):
    def unchanged(name, actions, **kwargs):
        report = run(exe, name, actions, **kwargs)
        assert report["document"] == kwargs.get("data", fixture()), name
        assert not report["dirty"] and not report["canUndo"], name
        return report

    def returned(report, docked=False, selected=8):
        assert report["selected"] == selected and report["nodeTree"]["focused"]
        assert report["inspector"] == docked and report["inspectorDocked"] == docked
        assert not report["nodePanelCollapsed"]

    canvas = click(8, "preview-view")
    for scale in (1, 1.5, 2):
        for enter in ("enter", "keypad-enter"):
            for docked in (False, True):
                prefix = f"shortcut_{scale}_{enter}_{docked}"
                setup = (click(4, TOGGLE) if docked else []) + canvas + key(12, enter)
                opened = unchanged(prefix + "_open", setup, scale=scale)
                assert opened["selected"] == 8 and opened["inspector"]
                assert opened["inspectorDocked"] == docked and "8:/_opacity" in opened["controls"]
                returned(unchanged(prefix + "_canvas_back", setup + key(18, "backspace"), scale=scale), docked)
                title = "inspector-title" if docked else "panel-title"
                actions = setup + click(17, title) + key(21, "backspace")
                returned(unchanged(prefix + "_inspector_back", actions, scale=scale), docked)
    returned(unchanged("shortcut_canvas_tree_back", canvas + key(12, "backspace")))
    for docked in (False, True):
        setup = (click(4, TOGGLE) if docked else []) + canvas + key(12, "enter")
        collapsed = setup + click(16, "node-panel-toggle")
        returned(unchanged(f"shortcut_collapsed_back_{docked}", collapsed + key(22, "backspace")), docked)
        reopened = unchanged(f"shortcut_collapsed_enter_{docked}", collapsed + key(22, "enter"))
        assert reopened["inspector"] and not reopened["nodePanelCollapsed"] and reopened["selected"] == 8
    blank_canvas = [dict(action, x=0.1, y=0.2) for action in canvas]
    no_selection = unchanged("shortcut_no_selection_enter", blank_canvas + key(12, "enter"))
    assert no_selection["selected"] == -1 and not no_selection["inspector"]
    returned(unchanged("shortcut_no_selection_back", blank_canvas + key(12, "backspace")), selected=-1)
    returned(run(exe, "shortcut_no_document_back", canvas + key(12, "backspace"), blank=True), selected=-1)
    for shortcut, selected in (("up", 6), ("down", 16), ("enter", 8), ("keypad-enter", 8)):
        actions = click(4, "node:8") + click(6, "node:8") + key(12, "backspace") + key(17, shortcut)
        report = unchanged("shortcut_return_then_" + shortcut, actions, data=move_fixture())
        assert report["selected"] == selected
        assert report["inspector"] == (shortcut in ("enter", "keypad-enter"))
        if not report["inspector"]:
            assert report["nodeTree"]["focused"]
    for field, value, expected in (("_name", "Edited", "Edite"), ("_opacity", "128", 12)):
        setup = click(4, "node:8") + click(6, "node:8")
        actions = setup + text_edit(10, "8:/" + field, value, enter=False) + key(18, "backspace") + key(22, "enter")
        report = run(exe, "shortcut_input_delete_" + field, actions)
        assert report["inspector"] and not report["nodeTree"]["focused"]
        assert report["document"][8][field] == expected and report["dirty"]
    renamed = run(exe, "shortcut_rename_delete", tree_rename(4, "node:8", "Renamed")[:-2] +
                  key(15, "backspace") + key(19, "enter"))
    assert renamed["document"][8]["_name"] == "Rename" and not renamed["inspector"]
    setup = canvas + key(12, "enter")
    invalid = setup + text_edit(16, "8:/_opacity", "999", enter=False) + click(24, "panel-title") + key(28, "backspace")
    report = unchanged("shortcut_invalid_draft_back", invalid, frames=38)
    returned(report)
    assert report["drafts"] and report["error"]
    restored = unchanged("shortcut_invalid_draft_restore", invalid + key(32, "enter"), frames=42)
    assert restored["inspector"] and restored["drafts"] and restored["error"]
    # Focus routing must not survive clicking an unrelated panel.
    for source, actions in (("canvas", canvas), ("inspector", setup + click(16, "panel-title"))):
        report = unchanged("shortcut_search_focus_" + source, actions + click(20, "search-query") + key(24, "backspace"))
        assert not report["nodeTree"]["focused"] and report["inspector"] == (source == "inspector")
    for modifier in ("ctrl", "alt", "shift"):
        for shortcut in ("enter", "backspace"):
            actions = canvas + [{"frame": 11, "op": "key", "key": modifier, "down": True}] + key(14, shortcut) + [
                {"frame": 17, "op": "key", "key": modifier, "down": False}]
            report = unchanged(f"shortcut_modifier_{modifier}_{shortcut}", actions)
            assert not report["inspector"] and not report["nodeTree"]["focused"]
    for shortcut in ("enter", "backspace"):
        report = unchanged("shortcut_popup_" + shortcut, right_click(8, "preview-canvas") + key(14, shortcut))
        assert not report["inspector"] and not report["nodeTree"]["focused"]
        assert "node-delete" in report["controls"]
        report = unchanged("shortcut_drag_" + shortcut, drag_node(8, 8, 6, 0.1)[:-1] + key(16, shortcut), data=move_fixture())
        assert report["nodeTree"]["dragActive"] and not report["inspector"]
    held = setup + [{"frame": 16, "op": "key", "key": "backspace", "down": True}] + click(20, "preview-canvas")
    report = unchanged("shortcut_backspace_no_repeat", held, frames=65)
    assert not report["inspector"] and not report["nodeTree"]["focused"] and report["focusPanel"] == 2


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe
    PREFABS.mkdir(parents=True, exist_ok=True)
    shortcut_scenarios(exe)
    baseline = run(exe, "default_hidden")
    assert not baseline["inspector"] and "inspector-panel" not in baseline["controls"]
    opened = click(4, TOGGLE)
    for scale in (1, 1.5, 2):
        name = f"opened_{scale}"
        shown = run(exe, name, opened + click(10, "node:1"), scale=scale)
        layout(shown, name)
        button = shown["controls"][TOGGLE]
        assert abs((button[2] - button[0]) - (button[3] - button[1])) <= 1
        assert shown["selected"] == 1 and "1:/_opacity" in shown["controls"]
        assert shown["inspectorWidth"] == 360 * scale
        wider_name = f"drag_wider_{scale}"
        wider = run(exe, wider_name, opened + drag_width(10, 80 * scale), scale=scale)
        layout(wider, wider_name)
        assert abs(wider["inspectorWidth"] - 440 * scale) <= 1
        assert wider["nodePanelWidth"] == shown["nodePanelWidth"]
        assert wider["canvasSize"][0] < shown["canvasSize"][0]
        minimum = run(exe, f"drag_minimum_{scale}", opened + drag_width(10, -2000), scale=scale)
        assert abs(minimum["inspectorWidth"] - 240 * scale) <= 1
        hidden = run(exe, f"hide_again_{scale}", opened + click(12, TOGGLE), scale=scale)
        assert not hidden["inspector"] and "inspector-panel" not in hidden["controls"]
    for scale in (1, 1.5, 2):
        name = f"narrow_window_{scale}"
        narrow = run(exe, name, opened + [{"frame": 12, "op": "viewport-size", "width": 1280, "height": 800}], scale=scale)
        layout(narrow, name)
        assert abs(narrow["inspectorWidth"] - narrow["panelRatios"][2] * narrow["layoutReferenceWidth"]) <= 1
        for panel, keys in [("node-panel", [TOGGLE, "node-panel-toggle"]),
                            ("inspector-panel", ["inspector-language-zh", "inspector-language-en"])]:
            c = narrow["controls"]
            for control in keys:
                assert c[panel][0] <= c[control][0] < c[control][2] <= c[panel][2], (name, control)
    picked = run(exe, "single_click_hidden_node", opened + click(10, "node:6"))
    assert picked["selected"] == 6 and "6:/_opacity" in picked["controls"]
    canvas = run(exe, "canvas_selection", opened + click(10, "preview-canvas"))
    assert canvas["selected"] == 8 and "8:/_opacity" in canvas["controls"]
    blank_click = click(10, "preview-canvas")
    for action in blank_click:
        action.update(x=0.1, y=0.2)
    empty = run(exe, "clear_selection_keeps_panel", opened + blank_click)
    assert empty["inspector"] and empty["selected"] == -1
    blank = run(exe, "no_document", opened, blank=True)
    assert blank["inspector"] and blank["selected"] == -1
    double = run(exe, "double_click", click(4, "node:1") + click(6, "node:1"))
    assert double["inspector"] and not double["inspectorDocked"]
    assert "back" in double["controls"] and "node:1" not in double["controls"]
    assert "inspector-panel" not in double["controls"]
    blank_double = run(exe, "double_click_row_blank", [
        {"frame": 4, "op": "click", "target": "node-row:1", "x": 0.95},
        {"frame": 5, "op": "release", "target": "node-row:1", "x": 0.95},
        {"frame": 6, "op": "click", "target": "node-row:1", "x": 0.95},
        {"frame": 7, "op": "release", "target": "node-row:1", "x": 0.95},
    ])
    assert blank_double["inspector"] and blank_double["selected"] == 1
    assert "back" in blank_double["controls"] and "node:1" not in blank_double["controls"]
    legacy_back = run(exe, "legacy_back", click(4, "node:1") + click(6, "node:1") + click(12, "back"))
    assert not legacy_back["inspector"] and "node:1" in legacy_back["controls"]
    assert legacy_back["nodeTree"]["focused"] and legacy_back["selected"] == 1
    legacy_right = run(exe, "legacy_right_click", click(4, "node:1") + click(6, "node:1") + right_click(12, "panel-title"))
    assert not legacy_right["inspector"] and "node:1" in legacy_right["controls"]
    assert legacy_right["nodeTree"]["focused"] and legacy_right["selected"] == 1
    for method, return_click, target in (("right", right_click, "panel-title"), ("button", click, "back")):
        enter_inspector = click(4, "node:8") + click(6, "node:8")
        returned = enter_inspector + return_click(12, target)
        for shortcut, selected in (("up", 6), ("down", 16), ("enter", 8), ("keypad-enter", 8),
                                   ("ctrl+up", 8), ("ctrl+down", 8)):
            report = run(exe, f"return_{method}_{shortcut}", returned + key(15, shortcut), data=move_fixture())
            assert report["selected"] == selected
            assert report["inspector"] == (shortcut in ("enter", "keypad-enter"))
            expected = move_fixture()
            if shortcut.startswith("ctrl+"):
                expected[1]["_children"] = [ref(i) for i in ([8, 6, 16] if shortcut == "ctrl+up" else [6, 16, 8])]
            assert report["document"] == expected
            assert report["dirty"] == shortcut.startswith("ctrl+")
            if not report["inspector"]:
                assert report["nodeTree"]["focused"]
        draft = enter_inspector + text_edit(10, "8:/_opacity", "128", enter=False) + return_click(18, target)
        report = run(exe, f"return_{method}_active_input", draft + key(21, "up"), data=move_fixture())
        assert report["nodeTree"]["focused"] and report["selected"] == 6 and not report["inspector"]
        assert report["document"][8]["_opacity"] == 128 and report["dirty"] and not report["drafts"]
        # Once restored, tree focus must not be reclaimed after the user clicks elsewhere.
        report = run(exe, f"return_{method}_focus_once", returned + click(18, "search-query"), data=move_fixture())
        assert not report["nodeTree"]["focused"]
    fallback = run(exe, "disabled_dock_restores_double_click", opened + click(10, TOGGLE) + click(16, "node:1") + click(18, "node:1"))
    assert fallback["inspector"] and not fallback["inspectorDocked"] and "back" in fallback["controls"]
    dock_double = run(exe, "docked_double_click", opened + click(10, "node:1") + click(12, "node:1"))
    layout(dock_double, "docked_double_click")
    right = run(exe, "right_click_keeps_panel", opened + right_click(10, "inspector-title"))
    assert right["inspector"]
    collapsed = run(exe, "collapse_restore", opened + click(10, "node-panel-toggle") + click(17, "node-panel-toggle"))
    layout(collapsed, "collapse_restore")
    switched = run(exe, "switch_prefab", opened + [{"frame": 10, "op": "open", "path": str(OTHER)}])
    assert switched["inspector"] and Path(switched["current"]) == OTHER
    edit = opened + click(9, "node:1") + text_edit(14, "1:/_opacity", "128", enter=False)
    modified = run(exe, "draft_switch_node", edit + click(22, "node:6"), frames=38)
    assert modified["selected"] == 6 and modified["document"][1]["_opacity"] == 128
    invalid = opened + click(9, "node:1") + text_edit(14, "1:/_opacity", "999", enter=False)
    kept = run(exe, "invalid_draft_hide_restore", invalid + click(22, TOGGLE) + click(28, TOGGLE), frames=38)
    assert kept["drafts"] and kept["error"] and kept["document"][1]["_opacity"] == 255
    assert "1:/_opacity" in kept["controls"]
    undone = run(exe, "undo_in_parallel_panel", edit + click(22, "node:6") + key(27, "ctrl+z"), frames=38)
    assert undone["inspector"] and undone["document"][1]["_opacity"] == 255
    redo = run(exe, "redo_in_parallel_panel", edit + click(22, "node:6") + key(27, "ctrl+z") + key(32, "ctrl+y"), frames=42)
    assert redo["inspector"] and redo["document"][1]["_opacity"] == 128
    moved = run(exe, "node_drag_with_inspector", opened + drag_node(12, 8, 6, 0.1), data=move_fixture())
    assert moved["inspector"] and moved["document"][1]["_children"] == [ref(8), ref(6), ref(16)]
    context = run(exe, "tree_context_with_inspector", opened + right_click(12, "node:8"))
    assert context["inspector"] and "node-delete" in context["controls"]
    tree = [{"__type__": "cc.Prefab", "data": ref(1)}, node("Root", children=range(2, 62))]
    tree += [node(f"Child{i:02d}_long_name_for_horizontal_scroll", parent=1) for i in range(2, 62)]
    for method, return_click, target in (("right", right_click, "panel-title"), ("button", click, "back")):
        actions = [{"frame": 4, "op": "tree-scroll", "x": 30, "y": 400},
                   {"frame": 6, "op": "tree-checkpoint"}]
        actions += click(8, "node:20") + click(10, "node:20") + return_click(16, target)
        report = run(exe, f"return_{method}_preserves_tree", actions, data=tree)
        before_tree = next(event["tree"] for event in report["events"] if event["op"] == "tree-checkpoint")
        assert report["nodeTree"]["focused"] and report["selected"] == 20 and not report["inspector"]
        assert report["nodeTree"]["scroll"] == before_tree["scroll"] and before_tree["scroll"][1] > 0
        assert report["nodeTree"]["open"] == before_tree["open"]
    scrolled = run(exe, "independent_tree_scroll", opened + [{"frame": 12, "op": "tree-scroll", "x": 30, "y": 400}], data=tree)
    restored_scroll = run(exe, "toggle_preserves_tree_scroll", opened + [{"frame": 12, "op": "tree-scroll", "x": 30, "y": 400}] +
                         click(18, TOGGLE) + click(24, TOGGLE), data=tree)
    assert scrolled["treeScroll"] == restored_scroll["treeScroll"] and scrolled["treeScroll"][1] > 0
    state = OUT / "session.json"
    state.unlink(missing_ok=True)
    saved = run(exe, "save_resized_state", opened + drag_width(10, 80), state=state)
    persisted = json.loads(state.read_text(encoding="utf-8"))
    assert persisted["workspaces"][0]["inspector"] and persisted["workspaces"][0]["inspector_width"] == 440
    restored = run(exe, "restore_state", state=state, restore=True)
    assert restored["inspector"] and restored["inspectorWidth"] == saved["inspectorWidth"]
    tabs = run(exe, "new_tab_defaults_hidden", opened + [{"frame": 10, "op": "new-tab", "path": str(OTHER)}])
    assert not tabs["inspector"] and tabs["workspaces"][0]["inspector"]
    per_tab = run(exe, "tab_state_independent", opened + drag_width(10, 80) + [
        {"frame": 16, "op": "new-tab", "path": str(OTHER)}] + click(22, TOGGLE) + drag_width(27, -120) + [
        {"frame": 34, "op": "activate-tab", "tab": 1}], frames=44)
    assert per_tab["inspector"] and per_tab["inspectorWidth"] == 440
    assert per_tab["workspaces"][1]["inspector_width"] == 320
    legacy = copy.deepcopy(persisted)
    legacy["workspaces"][0].pop("inspector_width")
    legacy["workspaces"][0].pop("inspector_docked")
    for field in ("left_ratio", "right_ratio", "inspector_ratio"):
        legacy["workspaces"][0].pop(field, None)
    state.write_text(json.dumps(legacy), encoding="utf-8")
    old = run(exe, "legacy_width_default", state=state, restore=True)
    assert old["inspector"] and old["inspectorWidth"] == 360 and not old["inspectorDocked"]
    assert "back" in old["controls"]
    oversized = copy.deepcopy(persisted)
    oversized["workspaces"][0]["inspector_width"] = 10000
    oversized["workspaces"][0].pop("inspector_ratio", None)
    state.write_text(json.dumps(oversized), encoding="utf-8")
    bounded = run(exe, "bounded_without_losing_preference", state=state, restore=True)
    layout(bounded, "bounded_without_losing_preference")
    assert 0 < bounded["inspectorPanelWidth"] < bounded["layoutReferenceWidth"]
    assert 0 < bounded["panelRatios"][2] < 1
    print("All parallel inspector scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
