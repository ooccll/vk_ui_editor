"""Resize the log panel through actual ImGui mouse input and restore per-tab heights."""
import argparse
import copy
import json
import math
from pathlib import Path
import subprocess

from PIL import Image

from gui_inspector_edit import fixture
from gui_list_view import hover_click
from gui_workspace_tabs import key

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_log_resize"
PREFABS = OUT / "project" / "assets" / "Prefab"
SOURCE = PREFABS / "LogResize.prefab"


def drag(frame, delta_base):
    # The six-pixel hit strip scales with DPI; positive delta enlarges the footer.
    return [
        {"frame": frame - 1, "op": "hover", "target": "log-splitter"},
        {"frame": frame, "op": "click", "target": "log-splitter"},
        {"frame": frame + 1, "op": "hover", "target": "log-splitter",
         "y": 0.5 - delta_base / 6},
        {"frame": frame + 2, "op": "release", "target": "log-splitter"},
    ]


def run(exe, name, actions=(), scale=1, frames=24, state=None, restore=False,
        source=SOURCE, root=PREFABS, extra=()):
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    before = {path: path.read_bytes() for path in root.rglob("*.prefab")}
    args = [str(exe), "--no-auto-index", "--ui-scale", str(scale),
            "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--prefab-root", str(root)]
        if source:
            args += ["--open", str(source), "--inspect-node", "1"]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    args += list(extra)
    result = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=90)
    assert result.returncode == 0 and report.exists(), (
        name, result.returncode, result.stdout.decode("utf-8", errors="replace"))
    data = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in data["events"] if event.get("error")], (name, data["events"])
    assert all(path.read_bytes() == value for path, value in before.items()), name
    assert not data["dirty"] and not data["unsavedPopup"], name
    print("PASS", name, flush=True)
    return data


def pages(report):
    return {page["id"]: page for page in report["workspaces"]}


def height(rect):
    return rect[3] - rect[1]


def near(actual, expected):
    assert math.isclose(actual, expected, abs_tol=2), (actual, expected)


def check_layout(report, scale):
    controls = report["controls"]
    bar, panel, text = [controls[name] for name in ("log-splitter", "log-panel", "log-text")]
    near(height(bar), 6 * scale)
    assert bar[3] <= panel[1] and panel[1] <= text[1] < text[3] <= panel[3] + 1, controls
    assert height(text) >= 19 * scale - 1, (scale, text)
    canvas = controls["preview-canvas"]
    assert height(canvas) >= 60 * scale - 2 and canvas[3] <= bar[1], controls
    near(bar[0], panel[0])
    near(bar[2], panel[2])
    if not report["nodePanelCollapsed"]:
        assert bar[2] <= controls["node-panel"][0], controls


def check_bar_color(name, report, expected):
    rect = report["controls"]["log-splitter"]
    with Image.open(OUT / (name + ".png")) as shot:
        pixel = shot.convert("RGB").getpixel((int((rect[0] + rect[2]) / 2),
                                              int((rect[1] + rect[3]) / 2)))
    assert pixel == expected, (name, pixel, expected)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe
    SOURCE.parent.mkdir(parents=True, exist_ok=True)
    SOURCE.write_text(json.dumps(fixture(), ensure_ascii=False), encoding="utf-8")

    hovered = run(exe, "hover_highlight", [
        {"frame": 7, "op": "hover", "target": "log-splitter"}], frames=8)
    check_bar_color("hover_highlight", hovered, (0x35, 0x80, 0xB8))
    held = run(exe, "drag_highlight", drag(4, 180)[:-1], frames=6)
    check_bar_color("drag_highlight", held, (0x2A, 0x64, 0x96))

    for scale in [1, 1.5, 2]:
        baseline = run(exe, f"default_{scale}", scale=scale)
        near(baseline["logPanelHeight"], 82 * scale)
        enlarged = run(exe, f"drag_up_{scale}", drag(4, 180), scale=scale)
        near(enlarged["logPanelHeight"], 262 * scale)
        check_layout(enlarged, scale)
        for control in ["list-panel", "preview-canvas"]:
            near(height(baseline["controls"][control]) - height(enlarged["controls"][control]), 180 * scale)
        assert baseline["controls"]["node-panel"] == enlarged["controls"]["node-panel"]
        assert baseline["imageHash"] == enlarged["imageHash"]
        shrunk = run(exe, f"drag_down_{scale}", drag(4, 180) + drag(10, -100), scale=scale)
        near(shrunk["logPanelHeight"], 162 * scale)
        check_layout(shrunk, scale)
        minimum = run(exe, f"minimum_{scale}", drag(4, -2000), scale=scale)
        assert minimum["logPanelHeight"] < baseline["logPanelHeight"]
        check_layout(minimum, scale)
        maximum = run(exe, f"maximum_{scale}", drag(4, 2000), scale=scale)
        assert maximum["logPanelHeight"] > enlarged["logPanelHeight"]
        check_layout(maximum, scale)
        assert height(maximum["controls"]["results-table"]) >= 60 * scale - 1

    stopped = run(exe, "release_stops_resize", drag(4, 180) + [
        {"frame": 10, "op": "hover", "target": "log-splitter", "y": -20}])
    near(stopped["logPanelHeight"], 262)
    for name, actions in [
        ("left_hidden", hover_click(3, "list-panel-toggle")),
        ("right_hidden", hover_click(3, "node-panel-toggle")),
        ("both_hidden", hover_click(3, "list-panel-toggle") + hover_click(7, "node-panel-toggle")),
    ]:
        report = run(exe, name, actions + drag(12, 180))
        near(report["logPanelHeight"], 262)
        check_layout(report, 1)

    copy_actions = (drag(4, 180) + hover_click(10, "log-text") + key(14, "ctrl+a") +
                    key(17, "ctrl") + key(17, "c"))
    copied = run(exe, "copy_after_resize", copy_actions)
    assert copied["clipboard"] == "\n".join(pages(copied)[1]["log"]), copied["clipboard"]

    scaled = run(exe, "scale_after_resize", drag(4, 180), extra=["--key", "ctrl+plus"])
    near(pages(scaled)[1]["log_height"], 262)
    near(scaled["logPanelHeight"], 262 * 1.1)

    state = OUT / "session.json"
    state.unlink(missing_ok=True)
    saved = run(exe, "independent_tabs", drag(4, 180) + [
        {"frame": 8, "op": "new-tab", "path": str(SOURCE)}] + drag(12, -100) + [
        {"frame": 18, "op": "activate-tab", "tab": 1}], state=state)
    near(pages(saved)[1]["log_height"], 262)
    near(pages(saved)[2]["log_height"], 162)
    near(saved["logPanelHeight"], 262)
    # Shot mode does not save on exit: this file must have been written on mouse release.
    stored = json.loads(state.read_text(encoding="utf-8"))
    assert stored["active_workspace"] == 2 and len(stored["workspaces"]) == 2, stored
    near(stored["workspaces"][0]["log_height"], 262)
    near(stored["workspaces"][1]["log_height"], 162)
    restored = run(exe, "restore_active_tab", state=state, restore=True, scale=1.5)
    near(restored["logPanelHeight"], 162 * 1.5)
    first = run(exe, "restore_other_tab", [{"frame": 3, "op": "activate-tab", "tab": 1}],
                state=state, restore=True, scale=1.5)
    near(first["logPanelHeight"], 262 * 1.5)
    inherited = run(exe, "new_tab_inherits", drag(4, 180) + [{"frame": 8, "op": "new-tab"}])
    near(pages(inherited)[2]["log_height"], 262)
    last = run(exe, "last_tab_inherits", drag(4, 180) + [{"frame": 8, "op": "close-tab"}])
    near(last["logPanelHeight"], 262)

    legacy = copy.deepcopy(stored)
    for page in legacy["workspaces"]:
        page.pop("log_height", None)
    legacy_state = OUT / "legacy.json"
    legacy_state.write_text(json.dumps(legacy), encoding="utf-8")
    old = run(exe, "legacy_default", state=legacy_state, restore=True)
    near(old["logPanelHeight"], 82)
    assert all(page.get("log_height", 82) == 82 for page in old["workspaces"])
    malformed = copy.deepcopy(stored)
    malformed["workspaces"][0]["log_height"] = "invalid"
    malformed_state = OUT / "malformed.json"
    malformed_state.write_text(json.dumps(malformed), encoding="utf-8")
    valid = run(exe, "invalid_tab_skipped", state=malformed_state, restore=True)
    assert 1 not in pages(valid) and 2 in pages(valid)
    large = copy.deepcopy(stored)
    large["workspaces"][1]["log_height"] = 2000
    large_state = OUT / "large.json"
    large_state.write_text(json.dumps(large), encoding="utf-8")
    bounded = run(exe, "window_clamps_without_losing_preference", state=large_state, restore=True)
    assert bounded["logPanelHeight"] < 2000 and pages(bounded)[2]["log_height"] == 2000
    check_layout(bounded, 1)

    dynamic_root = OUT / "dynamic" / "tools" / "CocosCreator" / "project" / "assets" / "Prefab"
    mui = OUT / "dynamic" / "client" / "mui" / "Lua"
    for path in [dynamic_root, mui / "Def", mui / "Tab"]:
        path.mkdir(parents=True, exist_ok=True)
    (mui / "Def" / "PREFAB_ID.lua").write_text("Widget = 1", encoding="utf-8")
    (mui / "Tab" / "UIPrefabTab.lua").write_text(
        '[1] = {["szFilePath"] = "Widget.prefab.ccreator", ["szPrefabName"] = "Widget"}', encoding="utf-8")
    (mui / "host.lua").write_text("UIHelper.AddPrefab(PREFAB_ID.Widget, self.container)", encoding="utf-8")
    dynamic_source = dynamic_root / "Host.prefab"
    data = fixture()
    data[4]["scriptPath"] = "Lua/host.lua"
    data[10]["name"] = "container"
    dynamic_source.write_text(json.dumps(data), encoding="utf-8")
    (dynamic_root / "Widget.prefab").write_text(json.dumps(fixture()), encoding="utf-8")
    dynamic = run(exe, "dynamic_list_at_maximum", drag(4, 2000), source=dynamic_source,
                  root=dynamic_root, extra=["--lua"])
    check_layout(dynamic, 1)
    controls = dynamic["controls"]
    assert height(controls["results-table"]) >= 60
    assert height(controls["dynamic-table"]) >= 40
    assert controls["dynamic-table"][3] <= controls["list-panel"][3]
    print("All log resize scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
