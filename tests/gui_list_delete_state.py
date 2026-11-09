"""Deleting real disposable prefabs preserves the browser viewport and tree."""
import argparse
import os
from pathlib import Path

from gui_directory_refresh import Runner, write, document
from gui_list_files import Inputs
from gui_node_save_prefab import deny_replace


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=Path("gui_imgui/build/vk_ui_editor_debug.exe"))
    parser.add_argument("--case")
    args = parser.parse_args()
    runner = Runner(args.exe)
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(runner.folder / "bridge")

    for case in ("current", "current_key", "unopened", "active_shared_root", "inactive_tab",
                 "shared_document", "last_child", "folder", "cancel", "locked", "flat", "bottom"):
        if args.case and args.case != case:
            continue
        root, _ = runner.project("delete_view_" + case, fillers=80)
        source = root / "A/Item020.prefab"
        write(root / "0Keep/Other.prefab", document())
        if case == "last_child":
            source = root / "A/Sub/Only.prefab"
            write(source, document())
        target = root / "A/Item021.prefab" if case in ("unopened", "inactive_tab") else source
        if case == "folder":
            target = root / "A"
        write(Path(str(target) + ".meta"), {"uuid": "delete-view-test"})
        original = source.read_bytes()
        a = Inputs().add("wait-directory-refresh", idle=True)
        if case in ("active_shared_root", "inactive_tab", "shared_document"):
            other = root / "B/Other.prefab" if case == "active_shared_root" else target
            a.add("new-tab", path=str(other)).add("wait-workspace-ready", tab=2)
            a.add("activate-tab", tab=1).add("wait-workspace-ready", tab=1)
        if case != "flat":
            a.tree().add("list-scroll", results=0).click("result-dir:0Keep")
        a.add("list-scroll", results=100000 if case == "bottom" else 300)
        a.add("list-feedback-checkpoint", label="before")
        if case == "current_key":
            a.click("result:Item020").key("del")
        elif case in ("current", "unopened", "active_shared_root", "inactive_tab", "shared_document"):
            a.click("result:" + target.stem, button=1).click("result-menu-delete")
        else:
            a.add("list-file-action", kind="delete", path=str(target))
        a.click("result-file-cancel" if case == "cancel" else "result-file-confirm")
        # Observe every transition frame too: a transient jump to zero is a bug,
        # even if a later refresh restores the old offset.
        for offset in range(10):
            a.items.append(dict(frame=a.frame + offset, op="list-feedback-checkpoint", label=f"transition_{offset}"))
        a.frame += 10
        a.add("list-feedback-checkpoint", label="immediate")
        removed = case not in ("cancel", "locked")
        active = 3 if case == "shared_document" else 2 if case in (
            "current", "current_key", "active_shared_root", "last_child", "folder", "flat", "bottom") else 1
        check_path = source if case == "folder" else target
        a.add("wait-directory-refresh", tab=active, idle=True,
              **{"excludes" if removed else "contains": [str(check_path)]})
        a.add("list-feedback-checkpoint", label="refreshed")
        if case == "current":
            a.click("result:Item021").add("list-feedback-checkpoint", label="reopened")
        if case == "locked":
            with deny_replace(target):
                report = runner.run("delete_view_" + case, root, source, a.items, frames=a.frame + 8)
        else:
            report = runner.run("delete_view_" + case, root, source, a.items, frames=a.frame + 8)
        snapshots = {e["label"]: e for e in report["events"] if e["op"] == "list-feedback-checkpoint"}
        before = snapshots["before"]
        assert before["scroll"] > 0
        if case != "flat":
            assert {"0Keep", "A"} <= set(before["expandedDirectories"])
        for label in (*[f"transition_{offset}" for offset in range(10)], "immediate", "refreshed"):
            after = snapshots[label]
            assert after["expandedDirectories"] == before["expandedDirectories"], (case, label, after)
            if case in ("folder", "bottom"):
                # Content may shrink below the old offset. ImGui clamps only to
                # the new legal end, rather than issuing an explicit top reveal.
                assert 0 <= after["scroll"] <= before["scroll"]
                if case == "bottom":
                    assert 0 <= before["scroll"] - after["scroll"] <= 30
            else:
                assert after["scroll"] == before["scroll"], (case, label, before["scroll"], after["scroll"])
            assert after["ensureVisibleFrames"] == 0
        assert target.exists() != removed
        if removed:
            assert not Path(str(target) + ".meta").exists()
            if target == source or case == "folder":
                assert all(Path(page["current"]) != source for page in report["workspaces"])
        else:
            assert source.read_bytes() == original
        if case == "locked":
            assert report["listFiles"]["error"]
        else:
            assert not report["listFiles"]["error"]
        if case in ("unopened", "inactive_tab", "cancel", "locked"):
            assert Path(report["current"]) == source
        if case == "current":
            assert Path(snapshots["reopened"]["current"]) == root / "A/Item021.prefab"
        if case == "last_child":
            assert "A/Sub" in report["expandedDirectories"] and (root / "A/Sub").is_dir()
        if case == "active_shared_root":
            assert Path(report["current"]) == root / "B/Other.prefab"
        assert not report["dirty"] and not report["canUndo"]
    print("All selected deletion viewport checks passed:", runner.folder, flush=True)


if __name__ == "__main__":
    main()
