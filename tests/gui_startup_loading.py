"""Exercise the interactive startup path, including its first presented frame.

No fixed timing threshold: the active workspace must finish loading while the
window is hidden. Fixtures, state and clipboard are isolated.
"""
import copy
import os
from pathlib import Path
import json

import gui_workspace_loading as loading


def check_startup_search_index(run):
    root = loading.OUT / "search_project/assets/Prefab"
    original = root / "Original.prefab"
    arrival = root / "ArrivedAtStartup.prefab"
    later = root / "ArrivedAfterStartup.prefab"
    index = loading.OUT / "startup_search.pbi"
    loading.write(original, loading.fixture())
    for path in (index, arrival, later):
        path.unlink(missing_ok=True)
    state = loading.state_for(root, [original])
    state["workspaces"][0].update(index_path=str(index), index_explicit=True)
    idle = {"frame": 1, "op": "wait-directory-refresh", "idle": True}

    def indexed(name, actions, checks):
        report = run(name, state, actions=actions, auto_index=True)
        page = loading.pages(report)[1]
        starts = [s for s in page["log"] if s.startswith(("开始检查搜索索引（后台）", "开始重建索引（后台）"))]
        assert len(starts) == checks, (name, page["log"])
        assert all(Path(s.split("→", 1)[1].strip()) == index for s in starts)
        assert Path(page["index_path"]) == index and index.is_file()
        return page

    indexed("startup_index_missing", [idle], 1)
    initial = (loading.sha(index), index.stat().st_mtime_ns)
    unchanged = indexed("startup_index_unchanged", [idle], 1)
    assert any("1 个 prefab 均未变化" in line for line in unchanged["log"])
    assert (loading.sha(index), index.stat().st_mtime_ns) == initial

    # Frame zero runs after the saved page is prepared, before the watcher takes
    # its first inventory. The later write occurs only after that check settles.
    doc = loading.fixture()
    needle = "StartupIndexArrival_257032"
    doc[2]["_string"] = doc[2]["_N$string"] = needle
    changed = indexed("startup_index_real_changes", [
        {"frame": 0, "op": "external-write", "path": str(arrival), "document": doc},
        {**idle, "contains": [str(arrival)]},
        {"frame": 2, "op": "external-write", "path": str(later), "document": doc},
        {**idle, "frame": 3, "contains": [str(later)]},
        {"frame": 4, "op": "search", "query": needle},
        {**idle, "frame": 5, "expectedCount": 2, "contains": [str(arrival), str(later)]},
    ], 2)
    assert {Path(path) for path in changed["results"]} == {arrival, later}


def check_offline_asset_change(run, state, textures, original_hash):
    # Keep both PNGs intact but exchange the SpriteFrame UUIDs while the GUI
    # is closed. An old index and a corrected index now produce different pixels.
    metas = [textures / f"image_{i:03d}.png.meta" for i in (17, 18)]
    left, right = [meta.read_bytes() for meta in metas]
    checkpoint = {"frame": 0, "op": "preview-checkpoint"}
    wait = {"frame": 1, "op": "wait-directory-refresh", "resourceRefreshes": 0}
    try:
        metas[0].write_bytes(right)
        metas[1].write_bytes(left)
        rename = {"frame": 1, "op": "set", "id": 1, "path": "/_name", "value": "UnsavedRootName"}
        corrected = run("offline_asset_change", state, actions=[checkpoint, rename, wait])
        published = next(event for event in corrected["events"] if event["op"] == "preview-checkpoint")
        assert published["imageHash"] == original_hash, "first preview did not reuse the saved index"
        assert any(row["phase"] == "asset-cache-validated" and row["changed"]
                   for row in corrected["workspaceLoads"])
        current = loading.pages(corrected)[1]
        assert current["image_hash"] != original_hash, "offline asset change never reached the visible preview"
        assert current["dirty"] and current["canUndo"] and current["document"][1]["_name"] == "UnsavedRootName"
        assert corrected["selected"] == 2
        assert Path(current["results"][current["list_selection"]]) == Path(current["current"])

        reopened = run("corrected_cache_after_restart", state, actions=[checkpoint, wait])
        persisted = next(event for event in reopened["events"] if event["op"] == "preview-checkpoint")
        assert persisted["imageHash"] == current["image_hash"] == loading.pages(reopened)[1]["image_hash"]
        assert any(row["phase"] == "asset-cache-validated" and not row["changed"]
                   for row in reopened["workspaceLoads"])
    finally:
        metas[0].write_bytes(left)
        metas[1].write_bytes(right)


def main():
    os.environ["PREFAB_TEST_DISABLE_SFX_WARMUP"] = "1"
    loading.OUT = loading.ROOT / "tests/out/gui_startup_loading"
    os.environ["LOCALAPPDATA"] = str(loading.OUT / "userdata")
    root, first, second, large, empty = loading.make_fixtures()
    runner = loading.Runner(loading.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    state = loading.state_for(root, [large, second])
    state["workspaces"][0].update(selected=2, inspector=True, zoom=0.8, pan=[12, 34])

    def run(name, saved, extra=(), actions=(), startup=True, auto_index=False):
        report = runner.run(name, saved, actions, frames=10,
                            extra=(("--startup-shot",) if startup else ()) + tuple(extra), auto_index=auto_index)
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

    check_startup_search_index(run)

    # The same restored preview must match the existing synchronous path.
    baseline = run("baseline", state, startup=False)
    restored = run("restored", state, actions=[
        {"frame": 1, "op": "wait-directory-refresh", "resourceRefreshes": 0}])
    before, after = loading.pages(baseline)[1], loading.pages(restored)[1]
    assert before["image_hash"] == after["image_hash"]
    assert restored["selected"] == 2 and Path(restored["current"]) == large
    for field in ("zoom", "pan", "document"):
        assert before[field] == after[field], (field, before[field], after[field])
    assert any(row["phase"] == "asset-cache-validated" and not row["changed"]
               for row in restored["workspaceLoads"])
    assert after["synchronousRenders"] == 0, "unchanged asset index triggered another render"
    check_offline_asset_change(run, state, root.parent / "Textures", after["image_hash"])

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
    assert restored["resultPathIndexBuilds"] > 0 and restored["resultIdentityScans"] == 0
    # Opening a hard link outside the listed root must still locate the in-root file.
    alias = root.parent / "LinkedFirst.prefab"
    alias.unlink(missing_ok=True)
    os.link(first, alias)
    try:
        linked = run("hard_link_current", loading.state_for(root, [alias]))
        selected = linked["listSelection"]
        assert Path(linked["current"]) == alias and selected >= 0
        assert Path(loading.pages(linked)[1]["results"][selected]) == first
        assert 1 <= linked["resultIdentityScans"] <= linked["resultPathIndexBuilds"]
    finally:
        alias.unlink()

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
