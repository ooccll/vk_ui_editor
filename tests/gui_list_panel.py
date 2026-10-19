"""Actual ImGui inputs for list collapse, scroll restoration and workspace state."""
import argparse
import json
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture, text_edit
from gui_workspace_tabs import click, key

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_list_panel"
PREFABS = OUT / "project" / "assets" / "Prefab"
WORKING = PREFABS / "Working.prefab"
OTHER = PREFABS / "Other.prefab"
TOGGLE = "list-panel-toggle"


def write_prefab(path, text="Original", script=None):
    path.parent.mkdir(parents=True, exist_ok=True)
    data = fixture()
    data[2]["_string"] = data[2]["_N$string"] = text
    if script:
        data[4]["scriptPath"] = script
        data[10]["name"] = "container"
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")


def run(exe, name, actions=(), scale=1, frames=28, source=WORKING, root=PREFABS,
        index=None, state=None, restore=False, extra=()):
    before = {path: path.read_bytes() for path in root.rglob("*.prefab")}
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    args = [str(exe), "--no-auto-index", "--ui-scale", str(scale), "--shot", str(OUT / (name + ".png")),
            "--shot-frames", str(frames), "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--prefab-root", str(root)]
        if source:
            args += ["--open", str(source), "--inspect-node", "1"]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    if index:
        args += ["--index", str(index)]
    args += list(extra)
    process = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert process.returncode == 0 and report.exists(), (name, process.returncode, process.stdout.decode("utf-8", errors="replace"))
    result = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in result["events"] if event["error"]], (name, result["events"])
    assert all(path.read_bytes() == data for path, data in before.items()), name + ": prefab changed on disk"
    print("PASS", name, flush=True)
    return result


def pages(report):
    return {page["id"]: page for page in report["workspaces"]}


def hidden_controls(report):
    assert report["listPanelCollapsed"]
    controls = report["controls"]
    assert not any(name.startswith(("search-", "result:", "dynamic:")) for name in controls), controls
    assert "results-table" not in controls and "dynamic-table" not in controls
    assert "list-splitter" not in controls
    assert "left-tab-prefabs" not in controls and "left-tab-ai" not in controls
    panel, button = controls["list-panel"], controls[TOGGLE]
    assert panel[0] <= button[0] < button[2] <= panel[2]
    assert panel[1] <= button[1] < button[3] <= panel[3]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    args = parser.parse_args()
    exe = args.exe
    write_prefab(WORKING)
    write_prefab(OTHER, "Other")
    for i in range(80):
        write_prefab(PREFABS / f"Item{i:03}.prefab")

    for scale in [1, 1.5, 2]:
        setup = [{"frame": 1, "op": "list-panel", "width": 360 * scale},
                 {"frame": 2, "op": "list-scroll", "results": 240}]
        baseline = run(exe, f"expanded_{scale}", setup, scale=scale)
        hidden = run(exe, f"hidden_{scale}", setup + click(4, TOGGLE), scale=scale)
        hidden_controls(hidden)
        assert hidden["focusPanel"] == 2 and not hidden["dirty"] and not hidden["unsavedPopup"]
        assert hidden["canvasSize"][0] > baseline["canvasSize"][0] + 200 * scale
        assert hidden["canvasSize"][1] == baseline["canvasSize"][1]
        assert hidden["imageHash"] == baseline["imageHash"]
        assert hidden["listScroll"] == baseline["listScroll"] and baseline["listScroll"][0] == 240
        assert hidden["selected"] == baseline["selected"] and hidden["listSelection"] == baseline["listSelection"]
        restored = run(exe, f"restored_{scale}", setup + click(4, TOGGLE) + click(10, TOGGLE) +
                       click(14, TOGGLE) + click(18, TOGGLE), scale=scale)
        assert not restored["listPanelCollapsed"] and restored["listPanelWidth"] == 360 * scale
        assert restored["listScroll"] == baseline["listScroll"] and restored["canvasSize"] == baseline["canvasSize"]
        assert abs(restored["zoom"] - baseline["zoom"]) < 1e-5
        assert all(abs(a - b) < 1e-5 for a, b in zip(restored["pan"], baseline["pan"]))
        narrow = run(exe, f"narrow_{scale}", [{"frame": 1, "op": "list-panel", "width": 160 * scale}] +
                     click(4, TOGGLE) + click(10, TOGGLE), scale=scale)
        c = narrow["controls"]
        assert "list-panel-title" not in c
        assert c["left-tab-prefabs"][2] <= c["left-tab-ai"][0] <= c["left-tab-ai"][2] <= c[TOGGLE][0]
        assert c[TOGGLE][2] <= c["list-panel"][2]
        header_center = (c[TOGGLE][1] + c[TOGGLE][3]) / 2
        for name in ("left-tab-prefabs", "left-tab-ai"):
            assert abs((c[name][1] + c[name][3]) / 2 - header_center) <= scale
        row = ("list-view-flat", "list-view-directory", "search-query", "search-options-button", "search-button")
        for left, right in zip(row, row[1:]):
            assert c[left][2] <= c[right][0]
            assert abs(c[left][1] - c[right][1]) <= scale
        assert c["search-query"][2] - c["search-query"][0] >= 80 * scale - 1
        assert c["list-view-flat"][1] >= c[TOGGLE][3]
        assert c["search-query"][2] <= c["search-options-button"][0] and c["search-button"][2] <= c["list-panel"][2]

    both = run(exe, "both_hidden", click(4, TOGGLE) + click(8, "node-panel-toggle"))
    hidden_controls(both)
    assert both["nodePanelCollapsed"] and "node-panel-splitter" not in both["controls"]
    one = run(exe, "left_restored_right_hidden", click(4, TOGGLE) + click(8, "node-panel-toggle") + click(12, TOGGLE))
    assert not one["listPanelCollapsed"] and one["nodePanelCollapsed"]
    manual_view = [{"frame": 2, "op": "view", "zoom": 2.25, "x": 15, "y": 8}]
    view = run(exe, "manual_view", manual_view)
    restored_view = run(exe, "manual_view_restored", manual_view + click(4, TOGGLE) + click(10, TOGGLE))
    assert abs(view["zoom"] - restored_view["zoom"]) < 1e-5 and view["pan"] == restored_view["pan"]

    keyboard = [{"frame": 2, "op": "list-scroll", "results": 240}] + click(4, TOGGLE) + key(8, "down")
    pending = run(exe, "selection_while_hidden", keyboard, source=PREFABS / "Item060.prefab")
    hidden_controls(pending)
    # Hidden lists have no navigation focus; arrows must preserve file selection.
    assert not pending["listScrollPending"] and Path(pending["current"]).name == "Item060.prefab"
    shown = run(exe, "selection_revealed", keyboard + click(12, TOGGLE), source=PREFABS / "Item060.prefab")
    assert not shown["listScrollPending"] and shown["listScroll"][0] == 240
    choose = run(exe, "choose_current_file", source=PREFABS / "Item060.prefab")
    assert "choose-file" in choose["controls"]
    chosen = run(exe, "choose_current_file_revealed", click(4, "choose-file"), source=PREFABS / "Item060.prefab")
    assert "choose-file" not in chosen["controls"]
    assert chosen["listScroll"][0] > 0 and Path(chosen["current"]).name == "Item060.prefab"
    collapsed_choose = run(exe, "choose_current_file_from_collapsed",
                           click(4, TOGGLE) + click(10, "choose-file"), source=PREFABS / "Item060.prefab")
    assert not collapsed_choose["listPanelCollapsed"] and "choose-file" not in collapsed_choose["controls"]
    assert collapsed_choose["listScroll"][0] > 0 and Path(collapsed_choose["current"]).name == "Item060.prefab"
    collapsed_visible = run(exe, "choose_current_file_stays_hidden_after_collapsing_visible_row",
                            click(4, TOGGLE), source=PREFABS / "Item000.prefab")
    assert collapsed_visible["listPanelCollapsed"] and "choose-file" not in collapsed_visible["controls"]
    picked = run(exe, "canvas_selection_hidden", click(4, TOGGLE) + click(8, "preview-canvas"))
    assert picked["selected"] >= 0 and picked["listPanelCollapsed"]

    index = OUT / "search.pbi"
    built = subprocess.run([str(ROOT / "prefab_preview_c++.exe"), "search", "--build-index", "--prefab-root", str(PREFABS), "--out", str(index)],
                           cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    assert built.returncode == 0, built.stdout.decode("utf-8", errors="replace")
    search = [{"frame": 2, "op": "search", "query": "Other"}]
    searched = run(exe, "search_retained", search + click(4, TOGGLE) + click(10, TOGGLE), index=index)
    assert pages(searched)[1]["search"] == "Other" and Path(searched["current"]) == OTHER
    assert [Path(path) for path in pages(searched)[1]["results"]] == [OTHER]
    filters = click(2, "search-options-button") + click(6, "search-options-function:背包")
    filtered = run(exe, "filter_selected", filters, index=index)
    restored_filter = run(exe, "filter_retained", filters + click(10, TOGGLE) + click(16, TOGGLE), index=index)
    assert pages(restored_filter)[1]["function"] == "背包"
    for field in ["search", "structure", "function", "result_mode", "results", "list_selection"]:
        assert pages(restored_filter)[1][field] == pages(filtered)[1][field], field
    for query in ["Other", "NoSuchPrefabUnique987654"]:
        actions = [{"frame": 2, "op": "list-scroll", "results": 240}] + click(4, TOGGLE) + [{"frame": 8, "op": "search", "query": query}]
        pending = run(exe, "search_hidden_" + query, actions, index=index)
        hidden_controls(pending)
        assert pending["listTopPending"] and pending["listScroll"][0] == 240
        shown = run(exe, "search_shown_" + query, actions + click(12, TOGGLE), index=index)
        assert not shown["listTopPending"] and shown["listScroll"][0] == 0
        if query.startswith("NoSuch"):
            assert not pages(shown)[1]["results"]
    switched = run(exe, "prefab_switch_hidden", click(4, TOGGLE) + [{"frame": 8, "op": "open", "path": str(OTHER)}])
    assert switched["listPanelCollapsed"] and Path(switched["current"]) == OTHER
    for actions, name in [(click(4, TOGGLE), "blank_hidden"), (click(4, TOGGLE) + click(10, TOGGLE), "blank_restored")]:
        blank = run(exe, name, actions, source=None)
        assert not blank["current"]
    empty_root = OUT / "empty"
    empty_root.mkdir(exist_ok=True)
    empty = run(exe, "empty_directory", click(4, TOGGLE) + click(10, TOGGLE), source=None, root=empty_root)
    assert not empty["listPanelCollapsed"] and not pages(empty)[1]["results"]
    dirty = run(exe, "unsaved_retained", [{"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "Unsaved"}] +
                click(4, TOGGLE) + click(10, TOGGLE))
    assert dirty["dirty"] and dirty["document"][2]["_string"] == "Unsaved" and not dirty["unsavedPopup"]
    invalid = run(exe, "invalid_draft_retained", text_edit(2, "1:/_contentSize/width", "1.2.3", enter=False) + click(10, TOGGLE) + click(16, TOGGLE))
    assert invalid["drafts"] and invalid["error"] and not invalid["unsavedPopup"]

    state = OUT / "session.json"
    saved = run(exe, "save_independent_state", [{"frame": 1, "op": "list-panel", "width": 360}] + click(4, TOGGLE) +
                [{"frame": 8, "op": "new-tab"}, {"frame": 12, "op": "save-session"}], state=state)
    assert pages(saved)[1]["list_panel_collapsed"] and not pages(saved)[2]["list_panel_collapsed"]
    restored = run(exe, "restore_active_expanded", state=state, restore=True)
    assert restored["activeWorkspace"] == 2 and not restored["listPanelCollapsed"]
    first = run(exe, "restore_inactive_collapsed", [{"frame": 2, "op": "activate-tab", "tab": 1}], state=state, restore=True)
    hidden_controls(first)
    assert first["listPanelWidth"] == 360
    toggled = run(exe, "tab_switch_preserves_state", click(4, TOGGLE) + [{"frame": 8, "op": "new-tab"},
                  {"frame": 12, "op": "activate-tab", "tab": 1}])
    assert toggled["listPanelCollapsed"] and not pages(toggled)[2]["list_panel_collapsed"]
    last = run(exe, "last_tab_default_expanded", click(4, TOGGLE) + [{"frame": 8, "op": "close-tab"}])
    assert not last["listPanelCollapsed"] and not last["current"]
    stored = json.loads(state.read_text(encoding="utf-8"))
    legacy = OUT / "old_session.json"
    for page in stored["workspaces"]:
        page.pop("list_panel_collapsed", None)
    stored["active_workspace"] = 1
    legacy.write_text(json.dumps(stored), encoding="utf-8")
    old = run(exe, "old_session_default_expanded", state=legacy, restore=True)
    assert not old["listPanelCollapsed"] and all(not page.get("list_panel_collapsed", False) for page in old["workspaces"])
    stored["workspaces"][0]["list_panel_collapsed"] = "true"
    malformed = OUT / "malformed_session.json"
    malformed.write_text(json.dumps(stored), encoding="utf-8")
    valid = run(exe, "invalid_state_skipped", state=malformed, restore=True)
    assert 1 not in pages(valid) and 2 in pages(valid)

    dynamic_root = OUT / "dynamic" / "tools" / "CocosCreator" / "project" / "assets" / "Prefab"
    mui = OUT / "dynamic" / "client" / "mui" / "Lua"
    (mui / "Def").mkdir(parents=True, exist_ok=True)
    (mui / "Tab").mkdir(exist_ok=True)
    names = [f"Widget{i:02}" for i in range(18)]
    (mui / "Def" / "PREFAB_ID.lua").write_text("\n".join(f"{name} = {i}" for i, name in enumerate(names, 1)), encoding="utf-8")
    (mui / "Tab" / "UIPrefabTab.lua").write_text("\n".join(f'[{i}] = {{["szFilePath"] = "{name}.prefab.ccreator", ["szPrefabName"] = "{name}"}}' for i, name in enumerate(names, 1)), encoding="utf-8")
    (mui / "host.lua").write_text("\n".join(f"UIHelper.AddPrefab(PREFAB_ID.{name}, self.container)" for name in names), encoding="utf-8")
    for name in names:
        write_prefab(dynamic_root / (name + ".prefab"), name)
    dynamic_source = dynamic_root / "Working.prefab"
    write_prefab(dynamic_source, script="Lua/host.lua")
    dynamic_actions = click(2, "dynamic:0") + [{"frame": 6, "op": "list-scroll", "dynamic": 100}]
    options = {"root": dynamic_root, "source": dynamic_source, "extra": ["--lua"]}
    dynamic = run(exe, "dynamic_scrolled", dynamic_actions, **options)
    hidden = run(exe, "dynamic_hidden", dynamic_actions + click(10, TOGGLE), **options)
    hidden_controls(hidden)
    shown = run(exe, "dynamic_restored", dynamic_actions + click(10, TOGGLE) + click(16, TOGGLE), **options)
    assert shown["listScroll"] == dynamic["listScroll"] and dynamic["listScroll"][1] == 100
    assert shown["dynamicSelection"] == dynamic["dynamicSelection"] == 0 and shown["selected"] == dynamic["selected"]
    assert shown["imageHash"] == dynamic["imageHash"] and "dynamic-table" in shown["controls"]
    background = run(exe, "background_index_hidden", click(4, TOGGLE) + [{"frame": 6, "op": "rebuild-index"}] +
                     [{"frame": frame, "op": "wait", "ms": 30} for frame in range(8, 40)],
                     frames=44, index=OUT / "background.pbi")
    assert background["listPanelCollapsed"] and any("重建完成" in line or "索引无需重建" in line for line in pages(background)[1]["log"])
    print("All list panel scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
