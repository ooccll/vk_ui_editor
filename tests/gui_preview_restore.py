"""Restore relative preview size across real Win32 resizes and independent tabs."""
import argparse
import copy
import json
import math
from pathlib import Path

from gui_preview_zoom import OUT, ROOT, WORKING, prepare_fixture, run


def write(path, state):
    path.write_text(json.dumps(state, ensure_ascii=False, indent=2), encoding="utf-8")


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def fit(size, image):
    return min(size[0] / image[0], size[1] / image[1])


def near(actual, expected):
    assert math.isclose(actual, expected, rel_tol=1e-5, abs_tol=1e-5), (actual, expected)


def relative_view(saved, report):
    ratio = fit(report["canvasSize"], report["imageSize"]) / fit(saved["canvas_size"], report["imageSize"])
    near(report["zoom"], saved["zoom"] * ratio)
    for actual, original in zip(report["pan"], saved["pan"]):
        near(actual, original * ratio)
    # The image coordinate under the viewport center also remains unchanged.
    for actual, original in zip(report["pan"], saved["pan"]):
        near(actual / report["zoom"], original / saved["zoom"])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    prepare_fixture()
    state = OUT / "relative_session.json"
    state.unlink(missing_ok=True)
    large_size = {"frame": 2, "op": "viewport-size", "width": 3000, "height": 1800}
    large_actions = [large_size, {"frame": 6, "op": "view", "zoom": 1.4, "x": 120, "y": -60}]
    large = run(args.exe, "relative_large_save", state=state, actions=large_actions +
                [{"frame": 12, "op": "save-session"}])
    original = read(state)
    saved = original["workspaces"][0]
    assert saved["canvas_size"] == large["canvasSize"]
    near(saved["zoom"], 1.4)
    assert saved["pan"] == [120, -60]
    rect = large["controls"]["preview-view"]
    assert saved["canvas_size"] == [rect[2] - rect[0], rect[3] - rect[1]]

    restored = run(args.exe, "relative_default_restore", state=state, restore=True,
                   actions=[{"frame": 18, "op": "save-session"}])
    relative_view(saved, restored)
    assert restored["zoom"] < saved["zoom"]
    assert restored["imageHash"] == large["imageHash"]
    for i in range(3):
        again = run(args.exe, f"relative_repeat_{i}", state=state, restore=True,
                    actions=[{"frame": 18, "op": "save-session"}])
        relative_view(saved, again)
        near(again["zoom"], restored["zoom"])
        assert again["canvasSize"] == restored["canvasSize"]

    write(state, original)
    same = run(args.exe, "relative_same_size", state=state, restore=True, actions=[large_size])
    assert same["canvasSize"] == large["canvasSize"]
    relative_view(saved, same)
    write(state, original)
    scaled = run(args.exe, "relative_ui_scale", state=state, restore=True, scale=1.5)
    relative_view(saved, scaled)

    # Invalid optional metadata must not discard a valid workspace or its view.
    invalid_sizes = [None, "invalid", [], [900], [900, "bad"], [0, 900], [-1, 900],
                     [900, 16], [1e100, 900], {"width": 900, "height": 600}]
    for i, size in enumerate(["missing", *invalid_sizes]):
        legacy = copy.deepcopy(original)
        page = legacy["workspaces"][0]
        if size == "missing":
            page.pop("canvas_size")
        else:
            page["canvas_size"] = size
        write(state, legacy)
        report = run(args.exe, f"relative_legacy_{i}", state=state, restore=True)
        assert Path(report["current"]) == WORKING and len(report["workspaces"]) == 1
        near(report["zoom"], saved["zoom"])
        assert report["pan"] == saved["pan"]

    # A fully loaded background page must retain the old baseline until first shown,
    # including when the session is saved before that first activation.
    multiple = copy.deepcopy(original)
    second = copy.deepcopy(saved)
    second.update(id=2, zoom=0.65, pan=[-35, 80], canvas_size=[800, 600])
    multiple["workspaces"].append(second)
    write(state, multiple)
    run(args.exe, "relative_background_save", state=state, restore=True, actions=[
        {"frame": 2, "op": "wait-workspace-ready", "tab": 2},
        {"frame": 8, "op": "save-session"}])
    background = next(page for page in read(state)["workspaces"] if page["id"] == 2)
    near(background["zoom"], second["zoom"])
    for key in ("pan", "canvas_size"):
        assert background[key] == second[key], (key, background, second)
    switched = run(args.exe, "relative_background_activate", state=state, restore=True, actions=[
        {"frame": 2, "op": "wait-workspace-ready", "tab": 2},
        {"frame": 5, "op": "activate-tab", "tab": 2},
        {"frame": 8, "op": "activate-tab", "tab": 1},
        {"frame": 11, "op": "activate-tab", "tab": 2},
        {"frame": 18, "op": "save-session"}])
    assert switched["activeWorkspace"] == 2
    relative_view(second, switched)
    second_restored = run(args.exe, "relative_background_reopen", state=state, restore=True)
    relative_view(second, second_restored)

    # Failed/unready background pages keep their original restoration record.
    pending = copy.deepcopy(multiple)
    pending["workspaces"][1]["current"] = str(WORKING.with_name("Missing.prefab"))
    write(state, pending)
    run(args.exe, "relative_pending_save", state=state, restore=True,
        actions=[{"frame": 18, "op": "save-session"}])
    unready = next(page for page in read(state)["workspaces"] if page["id"] == 2)
    for key in ("zoom", "pan", "canvas_size", "current"):
        assert unready[key] == pending["workspaces"][1][key]

    state.unlink(missing_ok=True)
    minimized = run(args.exe, "relative_minimized_save", state=state, actions=large_actions + [
        {"frame": 10, "op": "minimize-window"}, {"frame": 14, "op": "save-session"}])
    assert minimized["canvasSize"] == large["canvasSize"]
    near(minimized["zoom"], 1.4)
    for key in ("zoom", "pan", "canvas_size"):
        assert read(state)["workspaces"][0][key] == saved[key]
    unminimized = run(args.exe, "relative_after_minimized_close", state=state, restore=True)
    relative_view(saved, unminimized)
    print("All relative preview restoration checks passed; reports and screenshots:", OUT)


if __name__ == "__main__":
    main()
