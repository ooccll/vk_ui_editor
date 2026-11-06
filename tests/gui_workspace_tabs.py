"""Actual ImGui inputs and isolated files for workspace tabs and shared documents."""
import argparse
import json
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture, click as editor_click, text_edit

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_workspace_tabs"
PREFABS = OUT / "工程甲" / "assets" / "Prefab"
OTHER_ROOT = OUT / "工程乙" / "assets" / "Prefab"
WORKING = PREFABS / "Working.prefab"
OTHER = PREFABS / "Other.prefab"
REMOTE = OTHER_ROOT / "Working.prefab"


def reset_files():
    for path, text in [(WORKING, "Original"), (OTHER, "Other"), (REMOTE, "Remote")]:
        path.parent.mkdir(parents=True, exist_ok=True)
        data = fixture()
        data[2]["_string"] = data[2]["_N$string"] = text
        path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")


def run(exe, name, actions=(), scale=1, frames=28, state=None, restore=False, reset=True, index=None, root=PREFABS, source=WORKING, extra=()):
    if reset:
        reset_files()
    OUT.mkdir(parents=True, exist_ok=True)
    script = OUT / (name + "_script.json")
    report = OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    args = [str(exe), "--no-auto-index", "--ui-scale", str(scale), "--shot", str(OUT / (name + ".png")),
            "--shot-frames", str(frames), "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--prefab-root", str(root), "--open", str(source), "--inspect-node", "1"]
    if state:
        args += ["--state-file", str(state)]
    else:
        args += ["--no-state"]
    if index:
        args += ["--index", str(index)]
    args += list(extra)
    process = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert process.returncode == 0 and report.exists(), (name, process.returncode, process.stdout.decode("utf-8", errors="replace"))
    result = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in result["events"] if event["error"]], (name, result["events"])
    print("PASS", name)
    return result


def pages(report):
    return {page["id"]: page for page in report["workspaces"]}


def key(frame, value):
    return [{"frame": frame, "op": "key", "key": value, "down": True},
            {"frame": frame + 1, "op": "key", "key": value, "down": False}]


def click(frame, target):
    # Native tabs and overlapping result rows require hover before pressing.
    return [{"frame": frame - 1, "op": "hover", "target": target}] + editor_click(frame, target)


def right_click(frame, target):
    return [{"frame": frame - 1, "op": "hover", "target": target},
            {"frame": frame, "op": "click", "target": target, "button": 1},
            {"frame": frame + 1, "op": "release", "target": target, "button": 1}]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    args = parser.parse_args()
    exe = args.exe
    for scale in [1, 1.5, 2]:
        menu = run(exe, "tab_context_menu_" + str(scale), right_click(4, "tab:1"), scale=scale)
        assert all(target in menu["controls"] for target in ["tab-menu-copy-path", "tab-menu-open-directory"])
        copied = run(exe, "tab_copy_path_" + str(scale), right_click(4, "tab:1") +
                     click(9, "tab-menu-copy-path"), scale=scale)
        assert copied["clipboard"] == str(WORKING.resolve())
        assert not copied["dirty"] and any("已复制绝对路径" in line for line in pages(copied)[1]["log"])

        for target in [1, 2]:
            active = 3 - target
            target_path = WORKING if target == 1 else OTHER
            active_path = OTHER if target == 1 else WORKING
            suffix = str(target) + "_" + str(scale)
            setup = [{"frame": 2, "op": "new-tab", "path": str(OTHER)},
                     {"frame": 4, "op": "activate-tab", "tab": active},
                     {"frame": 6, "op": "view", "zoom": 2.25, "x": 15, "y": 8}]
            context = setup + right_click(9, "tab:" + str(target))

            def assert_active_kept(report):
                assert report["activeWorkspace"] == active
                assert Path(report["current"]) == active_path
                assert report["zoom"] == 2.25 and report["pan"] == [15, 8]
                assert len(pages(report)) == 2 and all(not page["dirty"] for page in pages(report).values())

            # Hold long enough to detect focus queued on press before release.
            pressed = run(exe, "inactive_tab_press_" + suffix, context[:-1], scale=scale)
            assert_active_kept(pressed)
            menu = run(exe, "inactive_tab_menu_" + suffix, context, scale=scale)
            assert_active_kept(menu)
            assert "tab-menu-copy-path" in menu["controls"]
            # The popup padding can cover the tab center; dismiss above it.
            dismiss = [{**action, "y": 0.1} for action in click(15, "tab:" + str(active))]
            cancelled = run(exe, "inactive_tab_cancel_" + suffix, context + dismiss, scale=scale)
            assert_active_kept(cancelled)
            assert "tab-menu-copy-path" not in cancelled["controls"]

            for command, expected in [("tab-menu-copy-path", str(target_path.resolve())),
                                      ("tab-menu-copy-name", target_path.stem)]:
                copied = run(exe, "inactive_" + command + "_" + suffix,
                             context + click(15, command), scale=scale)
                assert_active_kept(copied)
                assert copied["clipboard"] == expected

            switched = run(exe, "inactive_tab_left_click_" + suffix,
                           context + dismiss + click(19, "tab:" + str(target)), scale=scale)
            assert switched["activeWorkspace"] == target and Path(switched["current"]) == target_path
            opened = run(exe, "inactive_tab_open_new_" + suffix,
                         context + click(15, "tab-menu-open-new-tab"), scale=scale)
            assert len(pages(opened)) == 3 and opened["activeWorkspace"] == 3
            assert Path(opened["current"]) == target_path

    relative = run(exe, "tab_copy_relative_path", right_click(4, "tab:1") + click(9, "tab-menu-copy-path"),
                   source=WORKING.relative_to(ROOT))
    assert relative["clipboard"] == str(WORKING.resolve())
    spaced = OUT / "中文 工程" / "assets" / "Prefab" / "中文 预制.prefab"
    spaced.parent.mkdir(parents=True, exist_ok=True)
    spaced.write_text(json.dumps(fixture(), ensure_ascii=False), encoding="utf-8")
    copied = run(exe, "tab_copy_chinese_spaces", right_click(4, "tab:1") + click(9, "tab-menu-copy-path"),
                 root=spaced.parent, source=spaced, reset=False)
    assert copied["clipboard"] == str(spaced.resolve())

    for operation in ["new-tab", "new-prefab"]:
        for command in ["tab-menu-open-new-tab", "tab-menu-copy-name", "tab-menu-copy-path", "tab-menu-open-directory"]:
            disabled = run(exe, operation + "_disabled_" + command, [{"frame": 2, "op": operation}] +
                           [{"frame": 4, "op": "activate-tab", "tab": 1}] +
                           right_click(6, "tab:2") + click(11, command))
            assert disabled["activeWorkspace"] == 1 and Path(disabled["current"]) == WORKING
            assert len(pages(disabled)) == 2 and not pages(disabled)[2]["current"] and command in disabled["controls"]
            assert not any("已复制" in line or "已打开预制所在目录" in line for line in pages(disabled)[2]["log"])

    original_actions = [{"frame": 2, "op": "view", "zoom": 2.25, "x": 15, "y": 8}]
    blank = run(exe, "new_blank", original_actions + click(4, "tab-new"))
    assert len(pages(blank)) == 2 and blank["activeWorkspace"] == 2 and not blank["current"]
    assert pages(blank)[1]["zoom"] == 2.25 and pages(blank)[1]["pan"] == [15, 8]
    assert pages(blank)[2]["prefab_root"] == str(PREFABS)

    switched = run(exe, "switch_preserves_view", original_actions + click(4, "tab-new") + click(9, "tab:1"))
    assert switched["activeWorkspace"] == 1 and switched["zoom"] == 2.25 and switched["pan"] == [15, 8]

    shared = run(exe, "shared_edit_and_save", [
        {"frame": 2, "op": "new-tab", "path": str(WORKING)},
        {"frame": 4, "op": "set", "id": 2, "path": "/_string", "value": "Shared"},
        {"frame": 6, "op": "save"}, {"frame": 8, "op": "activate-tab", "tab": 1}])
    assert shared["document"][2]["_string"] == "Shared" and not shared["dirty"]
    assert all(page["document"][2]["_string"] == "Shared" and not page["dirty"] for page in pages(shared).values())
    assert pages(shared)[1]["image_hash"] == pages(shared)[2]["image_hash"]
    assert json.loads(WORKING.read_text(encoding="utf-8"))[2]["_string"] == "Shared"

    shared_closed = run(exe, "close_one_shared_view", [
        {"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "Kept"},
        {"frame": 4, "op": "new-tab", "path": str(WORKING)}, {"frame": 6, "op": "close-tab", "tab": 1}])
    assert len(pages(shared_closed)) == 1 and shared_closed["activeWorkspace"] == 2
    assert shared_closed["dirty"] and shared_closed["document"][2]["_string"] == "Kept" and not shared_closed["unsavedPopup"]
    assert json.loads(WORKING.read_text(encoding="utf-8"))[2]["_string"] == "Original"

    for response in ["cancel", "discard", "save"]:
        closed = run(exe, "last_close_" + response, [
            {"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "Last"},
            {"frame": 4, "op": "close-tab"}] + click(7, "confirm-" + response))
        assert len(pages(closed)) == 1 and closed["running"] and not closed["unsavedPopup"]
        assert bool(closed["current"]) == (response == "cancel")
        assert (json.loads(WORKING.read_text(encoding="utf-8"))[2]["_string"] == "Last") == (response == "save")

    middle = run(exe, "middle_open", [{"frame": 1, "op": "hover", "target": "result:Other"},
                                      {"frame": 2, "op": "click", "target": "result:Other", "button": 2},
                                      {"frame": 3, "op": "release", "target": "result:Other", "button": 2}])
    assert len(pages(middle)) == 2 and Path(middle["current"]) == OTHER
    ctrl_open = run(exe, "ctrl_open", [{"frame": 2, "op": "key", "key": "ctrl", "down": True}] +
                    click(3, "result:Other") + [{"frame": 5, "op": "key", "key": "ctrl", "down": False}])
    assert len(pages(ctrl_open)) == 2 and Path(ctrl_open["current"]) == OTHER
    single = run(exe, "single_open_current", click(2, "result:Other"))
    assert len(pages(single)) == 1 and Path(single["current"]) == OTHER

    shortcuts = run(exe, "keyboard_tabs", [{"frame": 2, "op": "key", "key": "ctrl", "down": True}] +
                    key(3, "t") + key(7, "tab") + key(11, "w") +
                    [{"frame": 15, "op": "key", "key": "ctrl", "down": False}])
    assert len(pages(shortcuts)) == 1 and shortcuts["activeWorkspace"] == 2 and not shortcuts["current"]
    previous = run(exe, "keyboard_previous_tab", [{"frame": 2, "op": "new-tab"},
        {"frame": 4, "op": "key", "key": "ctrl", "down": True},
        {"frame": 5, "op": "key", "key": "shift", "down": True}] + key(6, "tab") + [
        {"frame": 8, "op": "key", "key": "shift", "down": False},
        {"frame": 9, "op": "key", "key": "ctrl", "down": False}])
    assert previous["activeWorkspace"] == 1

    conflict_actions = text_edit(2, "1:/_contentSize/width", "1.2.3", enter=False) + [
        {"frame": 8, "op": "new-tab", "path": str(WORKING)},
        {"frame": 10, "op": "set", "id": 1, "path": "/_contentSize/width", "value": 400},
        {"frame": 12, "op": "activate-tab", "tab": 1},
        # Conflicts are detected when the retained draft is committed again.
        {"frame": 14, "op": "activate-tab", "tab": 2},
        {"frame": 16, "op": "activate-tab", "tab": 1}]
    invalid = run(exe, "invalid_draft_and_conflict", conflict_actions)
    assert invalid["drafts"] and invalid["document"][1]["_contentSize"]["width"] == 400
    assert "其他分页" in invalid["error"]
    recovered_draft = run(exe, "conflict_restore_current", conflict_actions + [
        {"frame": 18, "op": "hover", "target": "1:/_contentSize/width"},
        {"frame": 19, "op": "click", "target": "1:/_contentSize/width", "button": 1},
        {"frame": 20, "op": "release", "target": "1:/_contentSize/width", "button": 1}] +
        click(23, "draft-restore:1:/_contentSize/width"))
    assert recovered_draft["inspector"] and not recovered_draft["drafts"] and not recovered_draft["error"]
    assert recovered_draft["document"][1]["_contentSize"]["width"] == 400

    exit_actions = [{"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "First"},
                    {"frame": 4, "op": "new-tab", "path": str(OTHER)},
                    {"frame": 6, "op": "set", "id": 2, "path": "/_string", "value": "Second"},
                    {"frame": 8, "op": "close"}]
    exited = run(exe, "exit_saves_all", exit_actions + click(11, "confirm-save") +
                 [{"frame": 14, "op": "wait-ccreator"}] + click(18, "confirm-save"))
    assert not exited["running"] and all(not page["dirty"] for page in pages(exited).values())
    assert json.loads(WORKING.read_text(encoding="utf-8"))[2]["_string"] == "First"
    assert json.loads(OTHER.read_text(encoding="utf-8"))[2]["_string"] == "Second"
    cancelled = run(exe, "exit_cancel_second", exit_actions + click(11, "confirm-save") + click(16, "confirm-cancel"))
    assert cancelled["running"] and pages(cancelled)[2]["dirty"] and not pages(cancelled)[1]["dirty"]

    external = fixture()
    external[2]["_string"] = external[2]["_N$string"] = "External"
    failed_save = run(exe, "save_conflict_keeps_tabs", [
        {"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "Unsaved"},
        {"frame": 4, "op": "new-tab", "path": str(WORKING)},
        {"frame": 6, "op": "external-write", "path": str(WORKING), "document": external},
        {"frame": 8, "op": "close"}] + click(11, "confirm-save"))
    assert failed_save["running"] and failed_save["unsavedPopup"] and len(pages(failed_save)) == 2
    assert all(page["dirty"] for page in pages(failed_save).values()) and "外部修改" in failed_save["error"]
    assert json.loads(WORKING.read_text(encoding="utf-8"))[2]["_string"] == "External"

    dragged = run(exe, "drag_reorder", [{"frame": 2, "op": "new-tab"}, {"frame": 4, "op": "new-tab"},
        {"frame": 7, "op": "hover", "target": "tab:3", "x": 0.25},
        {"frame": 8, "op": "click", "target": "tab:3", "x": 0.25},
        {"frame": 9, "op": "hover", "target": "tab:1", "x": 0.05},
        {"frame": 11, "op": "release", "target": "tab:1", "x": 0.05}])
    order = [page["id"] for page in dragged["workspaces"]]
    assert order.index(3) < order.index(1), order

    reset_files()
    index = OUT / "search.pbi"
    built = subprocess.run([str(ROOT / "prefab_preview_c++.exe"), "search", "--build-index", "--prefab-root", str(PREFABS), "--out", str(index)],
                           cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    assert built.returncode == 0, built.stdout.decode("utf-8", errors="replace")
    search_actions = [{"frame": 2, "op": "search", "query": "Other"}, {"frame": 4, "op": "new-tab"},
                      {"frame": 6, "op": "search", "query": "Original"}, {"frame": 9, "op": "activate-tab", "tab": 1}]
    searched = run(exe, "independent_search", search_actions, index=index)
    assert Path(searched["current"]) == OTHER and pages(searched)[1]["search"] == "Other"
    assert pages(searched)[2]["search"] == "Original" and Path(pages(searched)[2]["current"]) == WORKING

    search_state = OUT / "search_session.json"
    saved_search = run(exe, "save_search", search_actions + [{"frame": 12, "op": "save-session"}], index=index, state=search_state)
    assert pages(saved_search)[1]["search"] == "Other" and pages(saved_search)[2]["search"] == "Original"
    assert [Path(path) for path in pages(saved_search)[1]["results"]] == [OTHER]
    for page in json.loads(search_state.read_text(encoding="utf-8"))["workspaces"]:
        assert page["result_mode"] == "directory"
        assert not any(page.get(key) for key in ("search", "executed_query", "structure", "function", "similar_source"))
    restored_search = run(exe, "restore_search", state=search_state, restore=True, reset=False)
    assert pages(restored_search)[1]["search"] == "" and Path(restored_search["current"]) == OTHER
    assert {Path(path) for path in pages(restored_search)[1]["results"]} == {WORKING, OTHER}

    filter_state = OUT / "filter_session.json"
    filtered = run(exe, "save_keeps_live_filter", [
        {"frame": 2, "op": "search", "query": ""}, {"frame": 4, "op": "save-session"}],
        index=index, state=filter_state, extra=["--struct-kw", "滚动区"])
    assert pages(filtered)[1]["structure"] == "滚动区" and pages(filtered)[1]["result_mode"] == "query"
    assert not pages(filtered)[1]["results"]
    stored_filter = json.loads(filter_state.read_text(encoding="utf-8"))["workspaces"][0]
    assert not stored_filter.get("structure") and stored_filter["result_mode"] == "directory"

    task_actions = [{"frame": 2, "op": "rebuild-index"}, {"frame": 3, "op": "export-slices"},
                    {"frame": 4, "op": "new-tab"}, {"frame": 6, "op": "directory", "path": str(OTHER_ROOT)},
                    {"frame": 7, "op": "rebuild-index"}]
    task_actions += [{"frame": frame, "op": "wait", "ms": 30} for frame in range(8, 45)]
    tasks = run(exe, "task_ownership", task_actions, frames=48)
    assert pages(tasks)[1]["index_path"] != pages(tasks)[2]["index_path"]
    assert any("切图完成" in line for line in pages(tasks)[1]["log"])
    assert not any("切图完成" in line for line in pages(tasks)[2]["log"])
    assert all(any("重建完成" in line or "索引无需重建" in line for line in page["log"]) for page in pages(tasks).values())

    closed_task = run(exe, "closed_task_owner", [{"frame": 2, "op": "export-slices"}, {"frame": 3, "op": "new-tab"},
        {"frame": 4, "op": "close-tab", "tab": 1}] + [{"frame": frame, "op": "wait", "ms": 20} for frame in range(6, 25)])
    assert len(pages(closed_task)) == 1 and closed_task["activeWorkspace"] == 2
    assert not any("切图完成" in line for line in pages(closed_task)[2]["log"])

    dynamic_repo = OUT / "dynamic"
    dynamic_root = dynamic_repo / "tools" / "CocosCreator" / "project" / "assets" / "Prefab"
    dynamic_root.mkdir(parents=True, exist_ok=True)
    mui = dynamic_repo / "client" / "mui"
    (mui / "Lua" / "Def").mkdir(parents=True, exist_ok=True)
    (mui / "Lua" / "Tab").mkdir(parents=True, exist_ok=True)
    (mui / "Lua" / "Def" / "PREFAB_ID.lua").write_text("Other = 1", encoding="utf-8")
    (mui / "Lua" / "Tab" / "UIPrefabTab.lua").write_text('[1] = {["szFilePath"] = "Other.prefab.ccreator", ["szPrefabName"] = "Other"}', encoding="utf-8")
    (mui / "Lua" / "host.lua").write_text("UIHelper.AddPrefab(PREFAB_ID.Other, self.container)", encoding="utf-8")
    data = fixture()
    data[4]["scriptPath"] = "Lua/host.lua"
    data[10]["name"] = "container"
    (dynamic_root / "Working.prefab").write_text(json.dumps(data), encoding="utf-8")
    (dynamic_root / "Other.prefab").write_text(json.dumps(fixture()), encoding="utf-8")
    dynamic = run(exe, "dynamic_opens_tab", [{"frame": 2, "op": "hover", "target": "dynamic:0"},
        {"frame": 3, "op": "click", "target": "dynamic:0", "button": 1},
        {"frame": 4, "op": "release", "target": "dynamic:0", "button": 1}] + click(7, "dynamic-open"),
        root=dynamic_root, source=dynamic_root / "Working.prefab", extra=["--lua"])
    assert len(pages(dynamic)) == 2 and Path(dynamic["current"]) == dynamic_root / "Other.prefab"
    assert pages(dynamic)[2]["preview"]["lua"]

    state = OUT / "session.json"
    state.unlink(missing_ok=True)
    saved = run(exe, "save_session", original_actions + [
        {"frame": 4, "op": "new-tab", "path": str(OTHER)},
        {"frame": 6, "op": "new-tab"}, {"frame": 8, "op": "directory", "path": str(OTHER_ROOT)},
        {"frame": 10, "op": "open", "path": str(REMOTE)},
        {"frame": 12, "op": "reorder-tabs", "tabs": [3, 1, 2]},
        {"frame": 14, "op": "save-session"}], state=state)
    stored = json.loads(state.read_text(encoding="utf-8"))
    assert [page["id"] for page in stored["workspaces"]] == [3, 1, 2]
    assert stored["active_workspace"] == 3
    restored = run(exe, "restore_session", state=state, restore=True, reset=False)
    assert [page["id"] for page in restored["workspaces"]] == [3, 1, 2] and restored["activeWorkspace"] == 3
    assert Path(restored["current"]) == REMOTE
    restored_first = run(exe, "restore_first_view", [{"frame": 2, "op": "activate-tab", "tab": 1}],
                         state=state, restore=True, reset=False)
    assert restored_first["zoom"] == 2.25 and restored_first["pan"] == [15, 8]

    lazy_state = OUT / "lazy_shared_session.json"
    same_file_page = stored["workspaces"][1].copy()
    second_view = same_file_page.copy()
    second_view["id"] = 2
    lazy_state.write_text(json.dumps({"version": 2, "active_workspace": 1, "workspaces": [same_file_page, second_view]}), encoding="utf-8")
    lazy_shared = run(exe, "lazy_view_retains_shared_edits", [
        {"frame": 2, "op": "set", "id": 2, "path": "/_string", "value": "RetainedForLazyPage"},
        {"frame": 4, "op": "close-tab", "tab": 1}], state=lazy_state, restore=True, reset=False)
    assert len(pages(lazy_shared)) == 1 and lazy_shared["activeWorkspace"] == 2 and lazy_shared["dirty"]
    assert lazy_shared["document"][2]["_string"] == "RetainedForLazyPage" and not lazy_shared["unsavedPopup"]

    partial = OUT / "partial_session.json"
    damaged = stored.copy()
    damaged["workspaces"] = [{"id": 88, "prefab_root": False}] + stored["workspaces"]
    damaged["active_workspace"] = 88
    partial.write_text(json.dumps(damaged), encoding="utf-8")
    recovered = run(exe, "skip_bad_page", state=partial, restore=True, reset=False)
    assert len(pages(recovered)) == 3 and recovered["activeWorkspace"] == 3
    REMOTE.unlink()
    missing = run(exe, "missing_file", state=state, restore=True, reset=False)
    assert len(pages(missing)) == 3 and not missing["current"]
    legacy = OUT / "legacy_session.json"
    legacy.write_text(json.dumps({"prefab_root": str(PREFABS), "last_prefab": str(WORKING), "index_path": ""}), encoding="utf-8")
    migrated = run(exe, "legacy_single_page", state=legacy, restore=True, reset=False)
    assert len(pages(migrated)) == 1 and Path(migrated["current"]) == WORKING

    for scale in [1, 1.5, 2]:
        layout = run(exe, "many_tabs_" + str(scale), [{"frame": frame, "op": "new-tab"} for frame in range(2, 18, 2)], scale=scale)
        assert len(pages(layout)) == 9 and "tab-new" in layout["controls"]
        assert layout["controls"]["tab-new"][2] <= layout["controls"]["node-panel"][2]
    print("All workspace scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
