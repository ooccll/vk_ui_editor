"""Proportional workspace panels: native resizing, real splitters and saved sessions."""
import argparse
import copy
import json
import math
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture
from gui_workspace_tabs import click, key

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_panel_resize"
PREFABS = OUT / "project/assets/Prefab"
SOURCE = PREFABS / "Resize.prefab"
RATIO_KEYS = ("left_ratio", "right_ratio", "inspector_ratio")


def resize(frame, width, scale=1):
    return {"frame": frame, "op": "viewport-size", "width": round(width * scale), "height": round(900 * scale)}


def checkpoint(frame):
    return {"frame": frame, "op": "layout-checkpoint"}


def setup(scale=1, docked=False):
    actions = [resize(2, 1800, scale)]
    if docked:
        actions += click(4, "inspector-toggle")
    return actions + [{"frame": 8, "op": op, "width": width * scale}
                      for op, width in (("list-panel", 400), ("panel", 300), ("inspector-panel", 320))]


def drag(frame, target, delta):
    sign = 1 if target == "list-splitter" else -1
    return [{"frame": frame - 1, "op": "hover", "target": target},
            {"frame": frame, "op": "click", "target": target},
            {"frame": frame + 1, "op": "hover", "target": target, "x": 0.5 + sign * delta / 6},
            {"frame": frame + 2, "op": "release", "target": target}]


def run(exe, name, actions=(), scale=1, frames=44, state=None, restore=False):
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions), encoding="utf-8")
    before = SOURCE.read_bytes()
    args = [str(exe), "--no-auto-index", "--ui-scale", str(scale), "--shot", str(OUT / (name + ".png")),
            "--shot-frames", str(frames), "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--prefab-root", str(PREFABS), "--open", str(SOURCE)]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    process = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert process.returncode == 0 and report.exists(), (name, process.stdout.decode("utf-8", errors="replace"))
    result = json.loads(report.read_text(encoding="utf-8"))
    errors = [event for event in result["events"] if event.get("error")]
    assert not errors, (name, errors)
    assert SOURCE.read_bytes() == before and not result["dirty"] and not result["unsavedPopup"], name
    print("PASS", name, flush=True)
    return result


def points(report):
    return [event for event in report["events"] if event["op"] == "layout-checkpoint"]


def near(actual, expected, tolerance=2):
    assert math.isclose(actual, expected, abs_tol=tolerance), (actual, expected)


def same_ratios(a, b):
    for actual, expected in zip(a["ratios"], b["ratios"]):
        near(actual, expected, 1e-6)


def proportional(a, b):
    same_ratios(a, b)
    factor = b["referenceWidth"] / a["referenceWidth"]
    for actual, expected in zip(b["widths"], a["widths"]):
        near(actual, expected * factor)


def bounds(point, viewport_width, docked=True, collapsed=()):
    c = point["controls"]
    panels = ["list-panel", "preview-canvas", "node-panel", "inspector-panel"] if docked else ["list-panel", "preview-canvas", "node-panel"]
    panels = [panel for panel in panels if panel not in collapsed]
    for name in panels:
        r = c[name]
        assert 0 <= r[0] < r[2] <= viewport_width + 1, (name, r, viewport_width)
    for left, right in zip(panels, panels[1:]):
        assert c[left][2] <= c[right][0] + 1, (left, right, c[left], c[right])
    for name, index in (("list-panel", 0), ("preview-canvas", 1), ("node-panel", 2), ("inspector-panel", 3)):
        if name in panels:
            near(c[name][2] - c[name][0], point["widths"][index])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe
    PREFABS.mkdir(parents=True, exist_ok=True)
    SOURCE.write_text(json.dumps(fixture()), encoding="utf-8")
    for scale in (1, 1.5, 2):
        for docked in (False, True):
            result = run(exe, f"roundtrip_{scale}_{docked}", setup(scale, docked) + [
                checkpoint(12), resize(16, 1500, scale), checkpoint(21),
                resize(24, 2200, scale), checkpoint(29), resize(32, 1800, scale), checkpoint(38)], scale=scale)
            initial, small, large, restored = points(result)
            for point, width in ((initial, 1800), (small, 1500), (large, 2200), (restored, 1800)):
                proportional(initial, point)
                bounds(point, width * scale, docked)
            for a, b in zip(initial["widths"], restored["widths"]):
                near(a, b)
        constrained = run(exe, f"tiny_restores_{scale}", setup(scale, True) + [
            checkpoint(12), resize(16, 800, scale), checkpoint(21),
            resize(24, 320), checkpoint(29), resize(32, 1800, scale), checkpoint(38)], scale=scale)
        initial, narrow, tiny, restored = points(constrained)
        for point, width in ((narrow, 800 * scale), (tiny, 320)):
            same_ratios(initial, point)
            bounds(point, width)
            assert all(width > 0 for width in point["widths"])
        proportional(initial, restored)

    for target, changed in (("list-splitter", 0), ("node-panel-splitter", 2), ("inspector-splitter", 3)):
        state = OUT / (target + "_session.json")
        state.unlink(missing_ok=True)
        result = run(exe, "drag_" + target, setup(docked=True) + [checkpoint(12)] + drag(16, target, 90) + [
            checkpoint(22), resize(25, 2200), checkpoint(31)])
        initial, dragged, larger = points(result)
        near(dragged["widths"][changed], initial["widths"][changed] + 90)
        for index in (0, 2, 3):
            if index != changed:
                near(dragged["widths"][index], initial["widths"][index])
        near(dragged["widths"][1], initial["widths"][1] - 90)
        proportional(dragged, larger)
        # Mouse release alone must save, including the left-list splitter.
        saved = run(exe, "save_" + target, setup(docked=True) + drag(16, target, 90), state=state)
        stored = json.loads(state.read_text(encoding="utf-8"))
        ratios = [stored["workspaces"][0][key] for key in RATIO_KEYS]
        for a, b in zip(ratios, saved["panelRatios"]):
            near(a, b, 1e-6)
        restored = run(exe, "restore_" + target, [resize(2, 2200), checkpoint(10)], state=state, restore=True)
        proportional(dragged, points(restored)[0])

    for target, index in (("list-splitter", 0), ("node-panel-splitter", 2)):
        result = run(exe, "large_drag_" + target, setup(docked=True) + [resize(10, 3000), checkpoint(14)] +
                     drag(18, target, 800) + [checkpoint(26)])
        before, after = points(result)
        near(after["widths"][index], before["widths"][index] + 800)
        assert after["widths"][index] > 900
        bounds(after, 3000)

    result = run(exe, "drag_constrained_preserves_other_panels", setup(docked=True) + [
        {"frame": 10, "op": "list-panel", "width": 700}, resize(14, 1250), checkpoint(20)] +
        drag(24, "list-splitter", -60) + [checkpoint(31)])
    before, after = points(result)
    near(after["widths"][0], before["widths"][0] - 60)
    for index in (2, 3):
        near(after["widths"][index], before["widths"][index])

    hidden = run(exe, "collapsed_resize_restore", setup(docked=True) + [checkpoint(12)] +
        click(16, "list-panel-toggle") + click(20, "node-panel-toggle") + [checkpoint(25), resize(28, 2200), checkpoint(33)] +
        click(36, "list-panel-toggle") + click(40, "node-panel-toggle") + [checkpoint(46)], frames=50)
    initial, both_hidden, resized_hidden, expanded = points(hidden)
    for point, width in ((both_hidden, 1800), (resized_hidden, 2200)):
        same_ratios(initial, point)
        bounds(point, width, collapsed=("list-panel", "node-panel", "inspector-panel"))
        assert point["widths"][0] == point["widths"][2] == point["widths"][3] == 0
    proportional(initial, expanded)

    toggled = run(exe, "toggle_preserves_width", setup() + [checkpoint(12)] + click(16, "inspector-toggle") +
        [checkpoint(22)] + click(26, "inspector-toggle") + [checkpoint(33)])
    initial, docked, undocked = points(toggled)
    for point in (docked, undocked):
        for index in (0, 2):
            near(initial["widths"][index], point["widths"][index])
    same_ratios(initial, undocked)

    for last in (False, True):
        name = "last_tab_inherits" if last else "tabs_independent"
        actions = setup(docked=True) + [checkpoint(12), {"frame": 16, "op": "close-tab" if last else "new-tab"}, checkpoint(22)]
        if not last:
            actions += drag(26, "list-splitter", 60) + [{"frame": 32, "op": "activate-tab", "tab": 1},
                resize(36, 2200), checkpoint(42), {"frame": 46, "op": "activate-tab", "tab": 2}, checkpoint(52)]
        result = run(exe, name, actions, frames=58)
        first, inherited, *others = points(result)
        for index in (0, 2):
            near(first["widths"][index], inherited["widths"][index])
        if not last:
            proportional(first, others[0])
            assert others[1]["widths"][0] > inherited["widths"][0] * (others[1]["referenceWidth"] / inherited["referenceWidth"]) + 30

    state = OUT / "migration.json"
    state.unlink(missing_ok=True)
    run(exe, "migration_seed", setup(docked=True) + [{"frame": 16, "op": "save-session"}], state=state)
    stored = json.loads(state.read_text(encoding="utf-8"))
    for invalid in (None, "bad", -0.2, 0, 1, 1e100):
        data = copy.deepcopy(stored)
        for ratio_key in RATIO_KEYS:
            if invalid is None:
                data["workspaces"][0].pop(ratio_key)
            else:
                data["workspaces"][0][ratio_key] = invalid
        state.write_text(json.dumps(data), encoding="utf-8")
        result = run(exe, "legacy_" + str(invalid), [checkpoint(8), resize(12, 2600), checkpoint(20)], state=state, restore=True)
        first, larger = points(result)
        proportional(first, larger)
        assert all(0 < value < 1 for value in first["ratios"])

    scaled = run(exe, "ui_scale_keeps_ratios", setup() + [checkpoint(12)] + key(16, "ctrl+plus") +
        [checkpoint(24)] + key(28, "ctrl+0") + [checkpoint(36)])
    initial, enlarged, reset = points(scaled)
    same_ratios(initial, enlarged)
    same_ratios(initial, reset)
    print("All proportional panel scenarios passed:", OUT)


if __name__ == "__main__":
    main()
