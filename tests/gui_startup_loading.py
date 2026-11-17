"""Exercise the interactive startup path, including its first presented frame.

No fixed timing threshold: the active workspace must finish loading while the
window is hidden. Fixtures, state and clipboard are isolated.
"""
import copy
import os
from pathlib import Path
import json

import gui_workspace_loading as loading


def main():
    os.environ["PREFAB_TEST_DISABLE_SFX_WARMUP"] = "1"
    loading.OUT = loading.ROOT / "tests/out/gui_startup_loading"
    root, first, second, large, empty = loading.make_fixtures()
    runner = loading.Runner(loading.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    state = loading.state_for(root, [large, second])
    state["workspaces"][0].update(selected=2, inspector=True, zoom=0.8, pan=[12, 34])

    def run(name, saved, extra=(), actions=(), startup=True):
        report = runner.run(name, saved, actions, frames=10,
                            extra=(("--startup-shot",) if startup else ()) + tuple(extra))
        if startup:
            log = (loading.OUT / name / "process.log").read_text(encoding="utf-8", errors="replace")
            assert "startup-before-show ready=1 loading=0 visible=0" in log, log
            assert "startup-first-frame ready=1 loading=0 worker=1" in log, log
            active = loading.pages(report)[report["activeWorkspace"]]
            assert active["ready"], active
            phases = [row["phase"] for row in report["workspaceLoads"]
                      if row["workspace"] == report["activeWorkspace"]]
            assert phases.count("directory-search") == 1, phases
        return report

    # The same restored preview must match the existing synchronous path.
    baseline = run("baseline", state, startup=False)
    restored = run("restored", state)
    before, after = loading.pages(baseline)[1], loading.pages(restored)[1]
    assert before["image_hash"] == after["image_hash"]
    assert restored["selected"] == 2 and Path(restored["current"]) == large
    for field in ("zoom", "pan", "document"):
        assert before[field] == after[field], (field, before[field], after[field])

    # Saving on the first visible frame must retain the restored/explicit path.
    early_save = [{"frame": 0, "op": "wait-workspace-ready", "tab": 1},
                  {"frame": 0, "op": "save-session"}]
    run("legacy", {"prefab_root": str(root), "last_prefab": str(first)}, actions=early_save)
    saved = json.loads((loading.OUT / "legacy/state.json").read_text(encoding="utf-8"))
    assert Path(saved["workspaces"][0]["current"]) == first
    run("explicit_open", state, ("--prefab-root", str(root), "--open", str(first)), early_save)
    saved = json.loads((loading.OUT / "explicit_open/state.json").read_text(encoding="utf-8"))
    assert Path(saved["workspaces"][0]["current"]) == first

    directory = run("directory_only", {}, ("--prefab-root", str(root)))
    assert not directory["current"]
    blank = run("empty_directory", {}, ("--prefab-root", str(empty)))
    assert not blank["current"]
    invalid = run("unavailable_directory", {}, ("--prefab-root", str(loading.OUT / "does_not_exist")))
    assert not invalid["current"]
    missing = copy.deepcopy(state)
    missing["workspaces"][0]["current"] = str(root / "Deleted.prefab")
    skipped = run("deleted_current", missing)
    assert not skipped["current"]
    skipped = run("deleted_current_invalidated", missing,
                  actions=[{"frame": 0, "op": "workspace-load-invalidate"}, loading.ready(1)])
    assert not skipped["current"]
    corrupt = loading.OUT / "Corrupt.prefab"
    corrupt.write_text("{invalid json", encoding="utf-8")
    missing["workspaces"][0]["current"] = str(corrupt)
    skipped = run("corrupt_current", missing)
    assert not skipped["current"]
    corrupt.write_text("[]", encoding="utf-8")
    skipped = run("invalid_document", missing)
    assert not skipped["current"]
    missing["workspaces"][0]["current"] = str(root / "Deleted.prefab")
    # The skipped file must not prevent a subsequent ordinary open.
    opened = run("open_after_deleted", missing,
                 actions=[{"frame": 2, "op": "new-tab", "path": str(first)}, loading.ready(3)])
    assert Path(opened["current"]) == first
    print("PASS loading finishes before showing; restored pixels/state, legacy/CLI, first-frame save and missing paths")


if __name__ == "__main__":
    main()
