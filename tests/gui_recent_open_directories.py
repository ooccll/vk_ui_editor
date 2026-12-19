"""Exercise directory history through the ImGui submenu and an isolated GUI state file."""
import argparse
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from gui_recent_modified import hover_click

ROOT = Path(__file__).resolve().parents[1]
HISTORY_KEY = "recent_open_directories"
MIGRATED_KEY = "recent_open_directories_migrated"


def menu(frame=8, index=None):
    actions = hover_click(frame, "menu-file") + hover_click(frame + 4, "menu-open-directory")
    if index is not None:
        actions += hover_click(frame + 8, f"recent-open-directory:{index}")
    return actions


def run(exe, state, name, actions, root=None):
    script = state.with_name(name + "_script.json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    report = state.with_name(name + "_report.json")
    args = [str(exe), "--state-file", str(state), "--no-auto-index", "--ui-scale", "1",
            "--index", str(state.with_suffix(".pbi")),
            "--node-clipboard-file", str(state.with_name("clipboard.json")),
            "--shot", str(state.with_name(name + ".png")), "--shot-frames", "32",
            "--edit-script", str(script), "--edit-report", str(report)]
    if root is not None:
        args += ["--prefab-root", str(root)]
    result = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert result.returncode == 0 and report.is_file(), (name, result.stdout.decode("utf-8", errors="replace"))
    data = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in data["events"] if event["error"]], (name, data["events"])
    return data


def active_root(report):
    active = next(page for page in report["workspaces"] if page["id"] == report["activeWorkspace"])
    return Path(active["prefab_root"])


def read_state(state):
    return json.loads(state.read_text(encoding="utf-8"))


def persisted_history(state):
    return [Path(path) for path in read_state(state)[HISTORY_KEY]]


def save_history(state, entries, **fields):
    state.write_text(json.dumps({HISTORY_KEY: entries, **fields}, ensure_ascii=False), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()

    with TemporaryDirectory(prefix="prefab-recent-directories-") as tmp:
        folder = Path(tmp).resolve()
        first, second, third = [folder / name / "预制" for name in ("工程甲", "工程乙", "工程丙")]
        for directory in (first, second, third):
            directory.mkdir(parents=True)
        state = folder / "state.json"

        empty = run(exe, state, "empty", menu(), root=first)
        assert {"menu-pick-directory", "recent-open-directory-empty"} <= empty["controls"].keys()

        legacy_root = folder / "旧版目录"
        legacy_root.mkdir()
        state.write_text(json.dumps({"prefab_root": str(legacy_root)}, ensure_ascii=False), encoding="utf-8")
        save_session = [{"frame": 20, "op": "save-session"}]
        legacy = run(exe, state, "migrate_legacy_directory", menu() + save_session)
        assert "recent-open-directory:0" in legacy["controls"]
        assert persisted_history(state) == [legacy_root] and read_state(state)[MIGRATED_KEY] is True

        legacy_root.rmdir()
        cleared = run(exe, state, "discard_last_migrated_directory", menu(index=0), root=first)
        assert "directory-open-error-ok" in cleared["controls"]
        assert persisted_history(state) == [] and read_state(state)[MIGRATED_KEY] is True
        reopened = run(exe, state, "keep_removed_history_empty", menu() + save_session)
        assert active_root(reopened) == first and "recent-open-directory-empty" in reopened["controls"]
        assert persisted_history(state) == []

        offline = folder / "暂不可用"
        saved_workspaces = [
            {"id": 1, "prefab_root": str(first)},
            {"id": 2, "prefab_root": str(second)},
            {"id": 3, "prefab_root": str(offline)},
        ]
        for name, history, expected in (
            ("migrate_empty_history", [], [second, first, offline]),
            ("complete_existing_history", [offline, first], [offline, first, second]),
        ):
            save_history(state, list(map(str, history)), version=2, prefab_root=str(second),
                         active_workspace=2, workspaces=saved_workspaces)
            migrated = run(exe, state, name, menu() + save_session)
            assert active_root(migrated) == second and "recent-open-directory:2" in migrated["controls"]
            assert persisted_history(state) == expected and read_state(state)[MIGRATED_KEY] is True

        alias = str(second).upper().replace("\\", "/") + "/."
        save_history(state, [str(first), str(second), alias, str(third), None, "relative/预制"])
        actions = [{"frame": 2, "op": "new-tab", "root": str(second)},
                   {"frame": 5, "op": "activate-tab", "tab": 1}]
        reused = run(exe, state, "reuse_and_reorder", actions + menu(index=1), root=first)
        assert len(reused["workspaces"]) == 2 and reused["activeWorkspace"] == 2 and active_root(reused) == second
        assert persisted_history(state) == [second, first, third]

        restarted = run(exe, state, "restart_current_directory", menu(index=0))
        assert len(restarted["workspaces"]) == 2 and restarted["activeWorkspace"] == 2 and active_root(restarted) == second
        assert persisted_history(state) == [second, first, third]

        switched = run(exe, state, "switch_directory", menu(index=2))
        assert len(switched["workspaces"]) == 2 and active_root(switched) == third
        assert persisted_history(state) == [third, second, first]

        missing = first.parent / "已删除"
        save_history(state, [str(missing), str(second)])
        gone = run(exe, state, "deleted_directory", menu(index=0), root=first)
        assert len(gone["workspaces"]) == 1 and active_root(gone) == first
        assert "directory-open-error-ok" in gone["controls"]
        assert persisted_history(state) == [second]

        paths = [folder / f"历史{i:02}" for i in range(25)]
        save_history(state, [str(first), *map(str, paths)])
        run(exe, state, "history_limit", menu() + save_session, root=first)
        assert persisted_history(state) == [first, *paths[:19]]

        hd_project = folder / "HD" / "CocosCreator" / "project_hd"
        hd = hd_project / "assets" / "Prefab"
        hd.mkdir(parents=True)
        (hd_project / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}', encoding="utf-8")
        save_history(state, [str(first), str(hd)])
        cross_project = run(exe, state, "cross_project", menu(index=1), root=first)
        assert len(cross_project["workspaces"]) == 2 and active_root(cross_project) == hd
        assert persisted_history(state) == [hd, first]

        vk = folder / "VK" / "CocosCreator" / "project" / "assets" / "Prefab"
        vk_subdirectory = vk / "子目录"
        vk_subdirectory.mkdir(parents=True)
        command_state = folder / "command_state.json"
        actions = [
            {"frame": 2, "op": "ai-prompt", "text": f'切换到 "{vk_subdirectory}"，然后打开 "{hd}"'},
            {"frame": 3, "op": "ai-test-begin"},
        ]
        for frame, directory in ((6, vk_subdirectory), (12, hd)):
            actions.append({"frame": frame, "op": "ai-test-call", "tool": "prefab_execute_command",
                            "args": {"command": "workspace.directory", "parameters": {"path": str(directory)}},
                            "recordAs": "opened_directory"})
        actions += [
            {"frame": 15, "op": "wait-workspace-ready", "tab": 2},
            {"frame": 19, "op": "ai-test-call", "tool": "prefab_wait_job", "jobFrom": "opened_directory"},
        ]
        command_run = run(exe, command_state, "workspace_directory_history", actions, root=vk)
        local, cross, job = [event["result"] for event in command_run["events"] if event["op"] == "ai-test-call"]
        assert local["ok"] and "jobId" not in local
        assert cross["ok"] and cross["jobId"] == job["jobId"] and job["status"] == "succeeded"
        assert job["result"]["workspaceId"] == command_run["activeWorkspace"] and active_root(command_run) == hd
        assert persisted_history(command_state) == [hd, vk_subdirectory]

    print("recent open directories: all scenarios passed", flush=True)


if __name__ == "__main__":
    main()
