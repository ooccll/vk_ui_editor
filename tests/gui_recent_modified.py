"""Exercise recent-modified history with real ImGui menus and isolated prefab/state files."""
import argparse
import json
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture, click, text_edit
from gui_add_component import choose

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_recent_modified"
PREFABS = OUT / "工程甲/assets/Prefab"
OTHER_ROOT = OUT / "工程乙/assets/Prefab"
SOURCE = PREFABS / "编辑.prefab"
OTHER = OTHER_ROOT / "编辑.prefab"


def hover_click(frame, target):
    return [{"frame": frame - 1, "op": "hover", "target": target}] + click(frame, target)


def menu(frame=4, index=None):
    actions = hover_click(frame, "menu-file") + hover_click(frame + 4, "menu-recent-modified")
    if index is not None:
        actions += hover_click(frame + 8, f"recent-modified:{index}")
    return actions


def entry(path, root=PREFABS):
    return {"prefab_path": str(path), "prefab_root": str(root)}


def history(report):
    return [Path(value["prefab_path"]) for value in report["recentModified"]]


def set_text(frame, value):
    return {"frame": frame, "op": "set", "id": 2, "path": "/_string", "value": value}


def run(exe, name, actions=(), state=None, seed=None, restore=False, scale=1, allow_errors=False, extra=()):
    OUT.mkdir(parents=True, exist_ok=True)
    for path in [SOURCE, OTHER]:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(fixture(), ensure_ascii=False), encoding="utf-8")
    if seed is not None:
        state = OUT / (name + "_state.json")
        state.write_text(json.dumps({"recent_modified": seed}, ensure_ascii=False), encoding="utf-8")
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    frames = max(24, max((action["frame"] for action in actions), default=0) + 5)
    args = [str(exe), "--no-auto-index", "--ui-scale", str(scale), "--shot", str(OUT / (name + ".png")),
            "--shot-frames", str(frames), "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--prefab-root", str(PREFABS), "--open", str(SOURCE), "--inspect-node", "1"]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    args += list(extra)
    result = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert result.returncode == 0 and report.exists(), (name, result.returncode, result.stdout.decode("utf-8", errors="replace"))
    data = json.loads(report.read_text(encoding="utf-8"))
    if not allow_errors:
        assert not [event for event in data["events"] if event["error"]], (name, data["events"])
    print("PASS", name, flush=True)
    return data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe

    empty = run(exe, "empty_menu", menu())
    assert history(empty) == [] and "recent-modified-empty" in empty["controls"]
    browse = run(exe, "browse_only", [{"frame": 2, "op": "new-tab", "path": str(OTHER)}])
    assert history(browse) == []
    invalid = run(exe, "noop_and_invalid", [set_text(2, "Original"),
        {"frame": 4, "op": "set", "id": 1, "path": "/_opacity", "value": 999}], allow_errors=True)
    assert history(invalid) == [] and len([event for event in invalid["events"] if event["error"]]) == 1
    external = fixture()
    external[2]["_string"] = external[2]["_N$string"] = "External"
    reloaded = run(exe, "edit_after_external_reload", [{"frame": 2, "op": "external-write", "document": external}] +
        hover_click(5, "result:编辑") + [set_text(9, "Edited after reload")])
    assert history(reloaded) == [SOURCE] and reloaded["document"][2]["_string"] == "Edited after reload"
    restored_value = run(exe, "restore_original", [set_text(2, "Changed"), set_text(4, "Original")])
    assert history(restored_value) == [SOURCE] and not restored_value["dirty"]

    for scale in [1, 1.5, 2]:
        edited = run(exe, f"typed_property_{scale}", text_edit(2, "1:/_contentSize/width", "400") + menu(12), scale=scale)
        assert history(edited) == [SOURCE] and "recent-modified:0" in edited["controls"] and edited["dirty"]
        assert json.loads(SOURCE.read_text(encoding="utf-8"))[1]["_contentSize"]["width"] == 320

    arrays = run(exe, "array_edit", [{"frame": 2, "op": "add", "id": 4, "path": "/variables", "type": "cc.LuaVariable"}])
    assert history(arrays) == [SOURCE]
    added = run(exe, "component_add", choose("cc.LabelOutline"))
    assert history(added) == [SOURCE]
    referenced = run(exe, "resource_reference", [{"frame": 2, "op": "set", "id": 12,
        "path": "/_spriteFrame", "value": {"__uuid__": "11111111-1111-4111-8111-111111111111"}}])
    assert history(referenced) == [SOURCE]

    order = [set_text(2, "First"), {"frame": 4, "op": "new-tab", "path": str(OTHER)}, set_text(6, "Second"),
             {"frame": 8, "op": "activate-tab", "tab": 1}, set_text(10, "Latest")]
    ordered = run(exe, "last_edit_order", order)
    assert history(ordered) == [SOURCE, OTHER]
    noop_order = run(exe, "noop_keeps_order", order[:4] + [set_text(10, "First")])
    assert history(noop_order) == [OTHER, SOURCE]
    reopened = run(exe, "reopen_does_not_reorder", order + [{"frame": 12, "op": "activate-tab", "tab": 2}])
    assert history(reopened) == [SOURCE, OTHER]
    alias = str(SOURCE).upper().replace("\\", "/")
    shared = run(exe, "shared_path_dedup", [set_text(2, "First"), {"frame": 4, "op": "new-tab", "path": alias}, set_text(6, "Second")])
    assert history(shared) == [SOURCE] and len(shared["workspaces"]) == 2

    saved = run(exe, "saved_history", [set_text(2, "Saved"), {"frame": 4, "op": "save"}])
    assert history(saved) == [SOURCE] and not saved["dirty"]
    reused = run(exe, "reuse_open_page", order + menu(14, 1))
    assert len(reused["workspaces"]) == 2 and reused["activeWorkspace"] == 2 and history(reused) == [SOURCE, OTHER]
    assert reused["document"][2]["_string"] == "Second" and reused["dirty"]

    state = OUT / "persisted.json"
    state.unlink(missing_ok=True)
    discarded = run(exe, "discard_keeps_history", [set_text(2, "Unsaved"), {"frame": 4, "op": "close-tab"}] +
                    hover_click(8, "confirm-discard"), state=state)
    assert history(discarded) == [SOURCE] and not discarded["current"]
    persisted = json.loads(state.read_text(encoding="utf-8"))
    assert [Path(value["prefab_path"]) for value in persisted["recent_modified"]] == [SOURCE]
    restored = run(exe, "restart_history", state=state, restore=True)
    assert history(restored) == [SOURCE]
    override = run(exe, "explicit_open_keeps_history", state=state)
    assert history(override) == [SOURCE]
    disabled = run(exe, "no_state", [set_text(2, "Session only")], state=state, extra=["--no-state"])
    assert history(disabled) == [SOURCE] and json.loads(state.read_text(encoding="utf-8")) == persisted

    cross = run(exe, "cross_root_new_page", menu(index=0), seed=[entry(OTHER, OTHER_ROOT)])
    assert len(cross["workspaces"]) == 2 and Path(cross["current"]) == OTHER
    active = next(page for page in cross["workspaces"] if page["id"] == cross["activeWorkspace"])
    assert Path(active["prefab_root"]) == OTHER_ROOT and history(cross) == [OTHER]
    missing = OUT / "已删除.prefab"
    gone = run(exe, "missing_file_removed", menu(index=0), seed=[entry(missing)])
    assert history(gone) == [] and len(gone["workspaces"]) == 1 and Path(gone["current"]) == SOURCE
    assert json.loads((OUT / "missing_file_removed_state.json").read_text(encoding="utf-8"))["recent_modified"] == []

    seeded = [entry(PREFABS / f"历史{i:02}.prefab") for i in range(25)]
    capped = run(exe, "history_limit", [set_text(2, "Newest")], seed=seeded)
    assert len(history(capped)) == 20 and history(capped) == [SOURCE] + [Path(value["prefab_path"]) for value in seeded[:19]]
    malformed = [None, {}, {"prefab_path": 3}, entry(Path("relative.prefab")), entry(SOURCE), entry(Path(alias)), entry(OTHER, OTHER_ROOT)]
    sanitized = run(exe, "malformed_and_duplicate_state", seed=malformed)
    assert history(sanitized) == [SOURCE, OTHER]
    legacy_state = OUT / "legacy_state.json"
    legacy_state.write_text(json.dumps({"prefab_root": str(PREFABS), "last_prefab": str(SOURCE)}), encoding="utf-8")
    legacy = run(exe, "legacy_state", state=legacy_state, restore=True)
    assert history(legacy) == []
    print("recent modified: all scenarios passed", flush=True)


if __name__ == "__main__":
    main()
