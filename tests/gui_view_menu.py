"""Exercise view-menu panels, log layout and per-workspace restoration with real ImGui input."""
import argparse
import copy
import json
import math
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture, text_edit
from gui_list_view import hover_click
from gui_log_resize import drag
from gui_workspace_tabs import key

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_view_menu"
PREFABS = OUT / "project" / "assets" / "Prefab"
SOURCE = PREFABS / "ViewMenu.prefab"
OTHER = PREFABS / "Other.prefab"


def menu_click(frame, target):
    return hover_click(frame, "menu-view") + hover_click(frame + 4, target)


def run(exe, name, actions=(), scale=1, frames=32, state=None, restore=False, source=SOURCE):
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    before = {path: path.read_bytes() for path in PREFABS.rglob("*.prefab")}
    args = [str(exe), "--no-auto-index", "--ui-scale", str(scale),
            "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--prefab-root", str(PREFABS)]
        if source:
            args += ["--open", str(source), "--inspect-node", "1"]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    result = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert result.returncode == 0 and report.exists(), (
        name, result.returncode, result.stdout.decode("utf-8", errors="replace"))
    data = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in data["events"] if event.get("error")], (name, data["events"])
    assert all(path.read_bytes() == value for path, value in before.items()), name
    assert not data["unsavedPopup"], name
    print("PASS", name, flush=True)
    return data


def pages(report):
    return {page["id"]: page for page in report["workspaces"]}


def height(rect):
    return rect[3] - rect[1]


def near(actual, expected):
    assert math.isclose(actual, expected, abs_tol=2), (actual, expected)


def check_hidden_log(report):
    assert not report["logVisible"] and report["logPanelHeight"] == 0
    assert not {"log-panel", "log-text", "log-splitter"}.intersection(report["controls"])
    assert not pages(report)[report["activeWorkspace"]]["log_visible"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "prefab_gui_imgui.exe")
    exe = parser.parse_args().exe
    PREFABS.mkdir(parents=True, exist_ok=True)
    for path in [SOURCE, OTHER]:
        path.write_text(json.dumps(fixture(), ensure_ascii=False), encoding="utf-8")
    for i in range(40):
        (PREFABS / f"Item{i:03}.prefab").write_text(json.dumps(fixture()), encoding="utf-8")

    for scale in [1, 1.5, 2]:
        baseline = run(exe, f"default_{scale}", scale=scale)
        menu = run(exe, f"menu_{scale}", hover_click(4, "menu-view"), scale=scale)
        controls = menu["controls"]
        order = ["menu-show-ruler", "menu-show-guides", "menu-show-spacing", "menu-panel-separator",
                 "menu-list-panel", "menu-node-panel", "menu-log"]
        assert all(name in controls for name in order), controls
        assert all(controls[a][3] <= controls[b][1] for a, b in zip(order, order[1:])), controls
        assert menu["logVisible"] and not menu["listPanelCollapsed"] and not menu["nodePanelCollapsed"]

        for panel in ["list", "node"]:
            target, toggle = f"menu-{panel}-panel", f"{panel}-panel-toggle"
            field = "listPanelCollapsed" if panel == "list" else "nodePanelCollapsed"
            setup = [{"frame": 1, "op": "list-scroll", "results": 240}]
            hidden = run(exe, f"{panel}_menu_hidden_{scale}", setup + menu_click(4, target), scale=scale)
            arrow = run(exe, f"{panel}_arrow_hidden_{scale}", setup + hover_click(4, toggle), scale=scale)
            assert hidden[field] and hidden["focusPanel"] == 2
            splitter = "list-splitter" if panel == "list" else "node-panel-splitter"
            assert splitter not in hidden["controls"]
            for value in [field, "selected", "inspector", "listSelection", "listScroll", "treeScroll",
                          "canvasSize", "imageHash", "focusPanel", "dirty"]:
                assert hidden[value] == arrow[value], (panel, value)
            menu_then_arrow = run(exe, f"{panel}_menu_arrow_{scale}",
                                  setup + menu_click(4, target) + hover_click(12, toggle), scale=scale)
            arrow_then_menu = run(exe, f"{panel}_arrow_menu_{scale}",
                                  setup + hover_click(4, toggle) + menu_click(10, target), scale=scale)
            for shown in [menu_then_arrow, arrow_then_menu]:
                assert not shown[field] and shown["canvasSize"] == baseline["canvasSize"]
                assert shown["selected"] == baseline["selected"] and not shown["dirty"]
                assert shown["listScroll"] == hidden["listScroll"]

        resize = drag(4, 180)
        enlarged = run(exe, f"log_enlarged_{scale}", resize, scale=scale)
        hidden = run(exe, f"log_hidden_{scale}", resize + menu_click(10, "menu-log"), scale=scale)
        check_hidden_log(hidden)
        near(height(hidden["controls"]["preview-canvas"]) -
             height(enlarged["controls"]["preview-canvas"]), enlarged["logPanelHeight"])
        assert hidden["controls"]["node-panel"] == enlarged["controls"]["node-panel"]
        assert hidden["imageHash"] == enlarged["imageHash"]
        restored = run(exe, f"log_restored_{scale}",
                       resize + menu_click(10, "menu-log") + menu_click(20, "menu-log"), scale=scale)
        near(restored["logPanelHeight"], enlarged["logPanelHeight"])
        assert restored["logVisible"] and restored["canvasSize"] == enlarged["canvasSize"]
        assert pages(restored)[1]["log_height"] == pages(enlarged)[1]["log_height"]

    for target, field, expected in [("menu-show-ruler", "showRuler", False),
                                    ("menu-show-guides", "guidesVisible", False),
                                    ("menu-show-spacing", "showSpacing", True)]:
        changed = run(exe, "toggle_" + field, menu_click(4, target))
        assert changed[field] is expected
    guides = run(exe, "guides_shortcut", menu_click(4, "menu-show-guides") + key(14, "ctrl") + key(14, "h"))
    spacing = run(exe, "spacing_shortcut", menu_click(4, "menu-show-spacing") + key(14, "alt") + key(14, "h"))
    assert guides["guidesVisible"] and not spacing["showSpacing"]

    draft = text_edit(2, "2:/_string", "Menu draft", enter=False)
    committed = run(exe, "node_draft_hidden", draft + menu_click(10, "menu-node-panel"))
    assert committed["dirty"] and committed["document"][2]["_string"] == "Menu draft"
    assert committed["nodePanelCollapsed"] and committed["inspector"]
    restored = run(exe, "node_draft_restored", draft + menu_click(10, "menu-node-panel") +
                   hover_click(20, "node-panel-toggle"))
    assert restored["dirty"] and restored["inspector"] and "save" in restored["controls"]
    invalid = run(exe, "invalid_draft_retained", text_edit(2, "1:/_opacity", "999", enter=False) +
                  menu_click(10, "menu-node-panel") + hover_click(20, "node-panel-toggle"))
    assert invalid["drafts"] and invalid["error"] and invalid["document"][1]["_opacity"] == 255

    hidden_actions = menu_click(4, "menu-log") + [{"frame": 12, "op": "open", "path": str(OTHER)}]
    hidden = run(exe, "log_collects_while_hidden", hidden_actions)
    check_hidden_log(hidden)
    assert any(str(OTHER) in line for line in pages(hidden)[1]["log"])
    copied = run(exe, "log_copy_after_restore", hidden_actions + menu_click(18, "menu-log") +
                 hover_click(26, "log-text") + key(30, "ctrl+a") + key(34, "ctrl") + key(34, "c"), frames=40)
    assert copied["clipboard"] == "\n".join(pages(copied)[1]["log"])
    all_hidden = run(exe, "all_panels_hidden", menu_click(2, "menu-list-panel") +
                     menu_click(10, "menu-node-panel") + menu_click(18, "menu-log"))
    check_hidden_log(all_hidden)
    assert all_hidden["listPanelCollapsed"] and all_hidden["nodePanelCollapsed"]
    assert {"list-panel-toggle", "node-panel-toggle"}.issubset(all_hidden["controls"])
    blank = run(exe, "blank_log_hidden", menu_click(4, "menu-log"), source=None)
    check_hidden_log(blank)

    state = OUT / "session.json"
    saved = run(exe, "independent_tabs", drag(4, 180) + menu_click(10, "menu-log") +
                [{"frame": 18, "op": "new-tab"}, {"frame": 22, "op": "save-session"}], state=state)
    assert not pages(saved)[1]["log_visible"] and pages(saved)[2]["log_visible"]
    assert pages(saved)[1]["log_height"] == pages(saved)[2]["log_height"]
    switched = run(exe, "tab_switch_restores_hidden", state=state, restore=True,
                   actions=[{"frame": 3, "op": "activate-tab", "tab": 1}])
    check_hidden_log(switched)
    active = run(exe, "restart_active_tab", state=state, restore=True)
    assert active["activeWorkspace"] == 2 and active["logVisible"]
    stored = json.loads(state.read_text(encoding="utf-8"))
    assert not stored["workspaces"][0]["log_visible"]
    assert stored["workspaces"][0]["log_height"] == 262
    legacy = copy.deepcopy(stored)
    for page in legacy["workspaces"]:
        page.pop("log_visible", None)
    legacy["active_workspace"] = 1
    legacy_state = OUT / "legacy.json"
    legacy_state.write_text(json.dumps(legacy), encoding="utf-8")
    old = run(exe, "legacy_defaults_visible", state=legacy_state, restore=True)
    assert old["logVisible"] and all(page.get("log_visible", True) for page in pages(old).values())
    old_other = run(exe, "legacy_inactive_defaults_visible", state=legacy_state, restore=True,
                    actions=[{"frame": 3, "op": "activate-tab", "tab": 2}])
    assert old_other["logVisible"] and pages(old_other)[2]["log_visible"]
    malformed = copy.deepcopy(stored)
    malformed["workspaces"][0]["log_visible"] = "false"
    malformed_state = OUT / "malformed.json"
    malformed_state.write_text(json.dumps(malformed), encoding="utf-8")
    valid = run(exe, "invalid_tab_skipped", state=malformed_state, restore=True)
    assert 1 not in pages(valid) and 2 in pages(valid)
    last = run(exe, "last_tab_defaults_visible", menu_click(4, "menu-log") +
               [{"frame": 12, "op": "close-tab"}])
    assert last["logVisible"] and not last["current"]
    immediate_state = OUT / "immediate.json"
    immediate_state.unlink(missing_ok=True)
    run(exe, "toggle_saves_immediately", menu_click(4, "menu-log"), state=immediate_state)
    assert not json.loads(immediate_state.read_text(encoding="utf-8"))["workspaces"][0]["log_visible"]
    print("All view-menu scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
