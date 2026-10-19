"""Shared prefab guides: real ruler input, independent files and durable session state."""
import argparse
import copy
import json
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture
from gui_workspace_tabs import click, key, pages, right_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_shared_guides"
PREFABS = OUT / "工程/assets/Prefab"
SOURCE = PREFABS / "Shared.prefab"
OTHER = PREFABS / "子目录/Shared.prefab"


def drag(frame, start, end, x=0.3, y=0.35, start_x=0.5, start_y=0.5):
    return [
        {"frame": frame - 1, "op": "hover", "target": start, "x": start_x, "y": start_y},
        {"frame": frame, "op": "click", "target": start, "x": start_x, "y": start_y},
        {"frame": frame + 1, "op": "hover", "target": end, "x": x, "y": y},
        {"frame": frame + 2, "op": "release", "target": end, "x": x, "y": y},
    ]


ADD = drag(4, "guide-top-ruler", "preview-view") + drag(10, "guide-left-ruler", "preview-view", x=0.7)


def guides(page):
    return page["horizontal_guides"], page["vertical_guides"], page["guides_visible"]


def run(exe, name, actions=(), state=None, restore=False, frames=32, extra=()):
    script, report = OUT / f"{name}_script.json", OUT / f"{name}.json"
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    before = {path: path.read_bytes() for path in PREFABS.rglob("*.prefab")}
    args = [str(exe), "--no-auto-index", "--ui-scale", "1", "--shot", str(OUT / f"{name}.png"),
            "--shot-frames", str(frames), "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--prefab-root", str(PREFABS), "--open", str(SOURCE)]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    proc = subprocess.run(args + list(extra), cwd=ROOT, capture_output=True, timeout=90)
    assert proc.returncode == 0, (name, proc.stdout, proc.stderr)
    data = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in data["events"] if event.get("error")], (name, data["events"])
    assert all(path.read_bytes() == value for path, value in before.items()), name
    assert not any(page["dirty"] for page in data["workspaces"]), name
    print("PASS", name, flush=True)
    return data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe
    for path in [SOURCE, OTHER]:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(fixture()), encoding="utf-8")

    baseline = run(exe, "create", ADD)
    expected = guides(pages(baseline)[1])
    assert len(expected[0]) == len(expected[1]) == 1 and expected[2]
    # Path case and dot segments still address the same prefab.
    alias = str(SOURCE.parent / "子目录" / ".." / SOURCE.name).upper()
    shared_actions = ADD + [{"frame": 15, "op": "new-tab", "path": alias}]
    shared = run(exe, "shared_alias", shared_actions)
    assert all(guides(page) == expected for page in pages(shared).values())
    for name, actions, visible in [
        ("corner", click(19, "guide-corner"), False),
        ("shortcut", key(19, "ctrl") + key(19, "h"), False),
        ("menu", click(19, "menu-view") + click(24, "menu-show-guides"), False),
    ]:
        result = run(exe, "shared_" + name, shared_actions + actions)
        assert all(guides(page) == (expected[0], expected[1], visible) for page in pages(result).values())

    moved = run(exe, "move_shared", shared_actions + drag(20, "preview-view", "preview-view",
                start_x=0.3, start_y=0.35, x=0.3, y=0.55))
    assert guides(pages(moved)[1]) == guides(pages(moved)[2])
    assert pages(moved)[1]["horizontal_guides"] != expected[0]
    deleted = run(exe, "delete_shared", shared_actions + drag(20, "preview-view", "guide-top-ruler",
                  start_x=0.3, start_y=0.35))
    assert all(guides(page) == ([], expected[1], True) for page in pages(deleted).values())
    clear_actions = right_click(19, "guide-top-ruler") + click(24, "guide-clear")
    cleared = run(exe, "clear_shared", shared_actions + clear_actions)
    assert all(guides(page) == ([], [], True) for page in pages(cleared).values())

    different = run(exe, "different_files", ADD + [{"frame": 15, "op": "new-tab", "path": str(OTHER)}])
    assert guides(pages(different)[1]) == expected and guides(pages(different)[2]) == ([], [], True)
    switched = run(exe, "switch_files", ADD + [
        {"frame": 15, "op": "open", "path": str(OTHER)},
        {"frame": 19, "op": "open", "path": str(SOURCE)}])
    assert guides(pages(switched)[1]) == expected
    zoomed = run(exe, "independent_view", shared_actions + [
        {"frame": 19, "op": "view", "zoom": 1.7, "x": 34, "y": -19}])
    assert guides(pages(zoomed)[1]) == guides(pages(zoomed)[2]) == expected
    assert pages(zoomed)[1]["zoom"] != pages(zoomed)[2]["zoom"]
    view = zoomed["controls"]["preview-view"]
    view_height = view[3] - view[1]
    line_y = 0.5 + (zoomed["pan"][1] + (expected[0][0] - zoomed["imageSize"][1] / 2) * zoomed["zoom"]) / view_height
    hovered = run(exe, "transformed_guide_hit", shared_actions + [
        {"frame": 19, "op": "view", "zoom": 1.7, "x": 34, "y": -19},
        {"frame": 24, "op": "hover", "target": "preview-view", "x": 0.2, "y": line_y}])
    assert hovered["guideHoverAxis"] == 1 and hovered["guideHoverIndex"] == 0

    state = OUT / "session.json"
    state.unlink(missing_ok=True)
    run(exe, "persist", shared_actions + key(19, "ctrl") + key(19, "h"), state=state)
    stored = json.loads(state.read_text(encoding="utf-8"))
    path_key = next(iter(stored["prefab_guides"]))
    assert stored["prefab_guides"][path_key]["guides_visible"] is False
    restored = run(exe, "restart", state=state, restore=True)
    assert all(guides(page) == (expected[0], expected[1], False) for page in pages(restored).values())
    closed = run(exe, "close_all_reopen", [
        {"frame": 3, "op": "close-tab", "tab": 1}, {"frame": 7, "op": "close-tab", "tab": 2},
        {"frame": 12, "op": "open", "path": str(SOURCE)}], state=state, restore=True)
    assert guides(closed["workspaces"][0]) == (expected[0], expected[1], False)
    run(exe, "close_last", [{"frame": 3, "op": "close-tab"}], state=state, restore=True)
    reopened = run(exe, "restart_explicit_open", state=state)
    assert guides(reopened["workspaces"][0]) == (expected[0], expected[1], False)
    unchanged = state.read_bytes()
    isolated = run(exe, "no_state", ADD, state=state, extra=["--no-state"])
    assert guides(isolated["workspaces"][0]) == expected and state.read_bytes() == unchanged

    # Migrate old per-page state: active page wins, then first valid record.
    legacy = copy.deepcopy(stored)
    legacy.pop("prefab_guides")
    legacy["active_workspace"] = 2
    legacy["workspaces"][0].update(horizontal_guides=[11], vertical_guides=[22], guides_visible=True)
    legacy["workspaces"][1].update(horizontal_guides=[33], vertical_guides=[44], guides_visible=False)
    state.write_text(json.dumps(legacy), encoding="utf-8")
    migrated = run(exe, "migrate_active", state=state, restore=True)
    assert all(guides(page) == ([33], [44], False) for page in migrated["workspaces"])
    legacy["active_workspace"] = 99
    state.write_text(json.dumps(legacy), encoding="utf-8")
    migrated = run(exe, "migrate_first", state=state, restore=True)
    assert all(guides(page) == ([11], [22], True) for page in migrated["workspaces"])
    invalid_legacy = copy.deepcopy(legacy)
    invalid_legacy["active_workspace"] = 2
    invalid_legacy["workspaces"][1]["horizontal_guides"] = ["bad"]
    state.write_text(json.dumps(invalid_legacy), encoding="utf-8")
    recovered = run(exe, "migrate_invalid_active", state=state, restore=True)
    assert all(guides(page) == ([11], [22], True) for page in recovered["workspaces"])

    # A cleared shared record takes precedence over stale per-page copies.
    modern = copy.deepcopy(legacy)
    modern["active_workspace"] = 1
    modern["prefab_guides"] = {path_key: {"horizontal_guides": [], "vertical_guides": [], "guides_visible": True},
                               str(OTHER): {"horizontal_guides": [1e100]}}
    state.write_text(json.dumps(modern), encoding="utf-8")
    authoritative = run(exe, "shared_beats_stale", state=state, restore=True)
    assert all(guides(page) == ([], [], True) for page in authoritative["workspaces"])
    state.write_text(json.dumps(modern), encoding="utf-8")
    lazy = run(exe, "lazy_page_does_not_overwrite", ADD + [{"frame": 17, "op": "activate-tab", "tab": 2}],
               state=state, restore=True)
    assert all(guides(page) == expected for page in lazy["workspaces"])
    run(exe, "clear_persisted", right_click(4, "guide-top-ruler") + click(9, "guide-clear"),
        state=state, restore=True)
    restarted = run(exe, "cleared_restart", state=state, restore=True)
    assert all(guides(page) == ([], [], True) for page in restarted["workspaces"])
    damaged = run(exe, "damaged_record_isolated", [{"frame": 4, "op": "open", "path": str(OTHER)}],
                  state=state, restore=True)
    assert guides(pages(damaged)[damaged["activeWorkspace"]]) == ([], [], True)

    # Switching while the mouse is held must finish the old page's interaction.
    interrupted = run(exe, "switch_mid_drag", ADD + [
        {"frame": 16, "op": "hover", "target": "guide-top-ruler"},
        {"frame": 17, "op": "click", "target": "guide-top-ruler"},
        {"frame": 18, "op": "new-tab", "path": str(SOURCE)},
        {"frame": 20, "op": "release", "target": "preview-view"},
        {"frame": 23, "op": "activate-tab", "tab": 1}])
    assert interrupted["guideDragAxis"] == 0
    assert guides(pages(interrupted)[1]) == guides(pages(interrupted)[2])
    drag_state = OUT / "close_drag.json"
    drag_state.unlink(missing_ok=True)
    run(exe, "close_mid_drag", [
        {"frame": 3, "op": "hover", "target": "guide-top-ruler"},
        {"frame": 4, "op": "click", "target": "guide-top-ruler"},
        {"frame": 5, "op": "hover", "target": "preview-view"},
        {"frame": 6, "op": "close-tab"},
        {"frame": 10, "op": "release", "target": "preview-view"}], state=drag_state)
    after_close = run(exe, "restore_closed_drag", state=drag_state)
    assert len(after_close["horizontalGuides"]) == 1 and after_close["guideDragAxis"] == 0

    created_path = PREFABS / "Created.prefab"
    created_path.unlink(missing_ok=True)
    created = run(exe, "untitled_first_save", [{"frame": 2, "op": "new-prefab"}] +
        drag(7, "guide-top-ruler", "preview-view") + [
            {"frame": 13, "op": "save-dialog", "path": str(created_path)},
            {"frame": 14, "op": "save"}, {"frame": 18, "op": "new-tab", "path": str(created_path)}], state=state)
    assert pages(created)[1]["horizontal_guides"] == []
    assert len(pages(created)[2]["horizontal_guides"]) == 1
    assert guides(pages(created)[2]) == guides(pages(created)[3])
    print("PASS shared prefab guides and persistence", flush=True)


if __name__ == "__main__":
    main()
