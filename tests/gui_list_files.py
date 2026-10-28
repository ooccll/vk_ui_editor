"""Prefab list file operations on unique, disposable fixtures (including real recycling)."""
import argparse
import json
import os
import ctypes
from ctypes import wintypes
from pathlib import Path

from gui_directory_refresh import Runner, action, wait, write, document
from gui_node_rename import Actions


class Inputs(Actions):
    def click(self, target, x=0.5, button=0, y=0.5):
        return (self.add("hover", target=target, x=x, y=y)
                .add("click", target=target, x=x, y=y, button=button)
                .add("release", target=target, x=x, y=y, button=button))

    def tree(self):
        return self.click("list-view-directory")

    def checkpoint(self):
        return self.add("list-file-checkpoint")


def samples(report):
    return [x for x in report["events"] if x["op"] == "list-file-checkpoint"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=Path("gui_imgui/build/vk_ui_editor_debug.exe"))
    parser.add_argument("--case")
    args = parser.parse_args()
    runner = Runner(args.exe)
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(runner.folder / "bridge")

    def run(name, setup, check, *, tree=False, state=False, locked=None):
        if args.case and args.case not in name:
            return
        root, source = runner.project(name)
        write(Path(str(source) + ".meta"), {"uuid": "keep-file-uuid", "importer": "prefab"})
        write(Path(str(root / "A") + ".meta"), {"uuid": "keep-folder-uuid", "importer": "folder"})
        original = source.read_bytes()
        a = Inputs().add("wait-directory-refresh", contains=[str(source)], idle=True)
        if tree:
            a.tree()
        config = None
        if state:
            config = {"version": 2, "active_workspace": 1, "workspaces": [
                {"id": i, "prefab_root": str(root), "current": str(source), "result_mode": "directory"}
                for i in (1, 2)]}
            a.add("wait-workspace-ready", tab=2)
        setup(a, root, source)
        handle = None
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        if locked:
            kernel.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
            kernel.CreateFileW.restype = wintypes.HANDLE
            kernel.CloseHandle.argtypes = [wintypes.HANDLE]
            handle = kernel.CreateFileW(str(source) + (".meta" if locked == "meta" else ""), 0x80000000, 3, None, 3, 0, None)
            assert handle != wintypes.HANDLE(-1).value, ctypes.get_last_error()
        try:
            report = runner.run(name, root, source, a.items, state=config, frames=a.frame + 8)
        finally:
            if handle is not None:
                kernel.CloseHandle(handle)
        check(report, root, source, original)

    def menu_check(tree):
        def check(r, root, source, original):
            c = r["controls"]
            assert ("result-menu-new-folder" in c) == tree, c.keys()
            assert "result-menu-file-separator" in c
            assert c["result-menu-delete"][1] < c["result-menu-rename"][1]
            assert not [k for k in c if k.startswith("result-dir:")] if not tree else True
            assert Path(r["current"]) == source, "right click must not load clicked prefab"
        return check

    for tree in (False, True):
        run("menu_tree" if tree else "menu_flat",
            lambda a, root, s: a.click("result:Existing", button=1) if not tree else a.click("result:Middle", button=1),
            menu_check(tree), tree=tree)

    def renamed_check(r, root, source, original):
        target = root / "中文改名.prefab"
        assert target.read_bytes() == original and not source.exists()
        assert json.loads(Path(str(target) + ".meta").read_text())["uuid"] == "keep-file-uuid"
        assert Path(r["current"]) == target and Path(r["listFiles"]["documentPath"]) == target

    for tree in (False, True):
        run("rename_f2_tree" if tree else "rename_f2_flat",
            lambda a, root, s: a.click("result:Middle").key("f2").text("中文改名").key("enter"),
            renamed_check, tree=tree)

    run("rename_menu", lambda a, root, s: a.click("result:Middle", button=1)
        .click("result-menu-rename").text("中文改名").key("enter"), renamed_check, tree=True)

    for key in ("escape", "blur"):
        def cancel_setup(a, root, s, key=key):
            a.click("result:Middle").key("f2").text("不会保存")
            a.key("escape") if key == "escape" else a.click("search-query")
        run("rename_cancel_" + key, cancel_setup,
            lambda r, root, s, b: (assert_unchanged(s, b), assert_no_path(root / "不会保存.prefab")))

    for value in ("A/illegal", "CON", "bad.", "", "Existing"):
        def invalid_setup(a, root, s, value=value):
            write(root / "Existing.prefab", document("collision"))
            a.add("list-file-action", kind="rename", path=str(s), name=value, submit=True).checkpoint()
        run("rename_invalid_" + (value.replace("/", "_") or "empty"), invalid_setup,
            lambda r, root, s, b: (assert_unchanged(s, b), assert_error(r)))

    def create_setup(a, root, s):
        a.click("result-dir:A", button=1).click("result-menu-new-folder").text("空目录").key("enter")
    def create_check(r, root, s, b):
        assert (root / "A/空目录").is_dir()
        assert Path(r["listFiles"]["selectedDirectory"]) == root / "A/空目录"
        assert "result-dir:A/空目录" in r["controls"]
        # Relaunch: empty folders must be obtained from the disk/catalog, not a UI-only row.
        a = Inputs().tree().click("result-dir:A")
        restored = runner.run("empty_restart", root, s, a.items, frames=a.frame + 6)
        assert "result-dir:A/空目录" in restored["controls"]
    run("create_folder_menu", create_setup, create_check, tree=True)

    def directory_rename(a, root, s):
        a.click("result-dir:A", button=1).click("result-menu-rename").text("改名目录").key("enter")
    def directory_check(r, root, s, b):
        assert (root / "改名目录/Existing.prefab").exists() and not (root / "A").exists()
        assert json.loads((root / "改名目录.meta").read_text())["uuid"] == "keep-folder-uuid"
    run("rename_directory", directory_rename, directory_check, tree=True)
    run("rename_directory_f2", lambda a, root, s: a.click("result-dir:A").key("f2")
        .text("改名目录").key("enter"), directory_check, tree=True)

    def shared(a, root, s):
        a.add("set", id=2, path="/_string", value="Unsaved content")
        a.add("list-file-action", kind="rename", path=str(s), name="middle", submit=True).checkpoint()
    def shared_check(r, root, s, b):
        assert not r["listFiles"]["error"]
        assert r["dirty"] and r["document"][2]["_string"] == "Unsaved content"
        assert (root / "middle.prefab").read_bytes() == b
        assert (root / "middle.prefab").name in os.listdir(root)
        assert all(Path(v["current"]).name == "middle.prefab" for v in r["workspaces"])
    run("rename_case_shared_dirty", shared, shared_check, state=True)

    run("delete_cancel", lambda a, root, s: a.click("result:Middle").key("del").click("result-file-cancel"),
        lambda r, root, s, b: assert_unchanged(s, b))

    def delete_setup(a, root, s):
        a.click("result:Middle").key("del").click("result-file-confirm")
    def delete_check(r, root, s, b):
        assert not s.exists() and not Path(str(s) + ".meta").exists(), r["status"]
        assert all(v["current"] != str(s) for v in r["workspaces"])
    run("delete_recycle", delete_setup, delete_check)

    def dirty_delete(a, root, s, cancel):
        a.add("set", id=2, path="/_string", value="Unsaved content")
        delete_setup(a, root, s)
        a.click("result-file-cancel" if cancel else "result-delete-discard")
        if not cancel:
            a.click("result-delete-discard")
    run("delete_shared_dirty_cancel", lambda a, r, s: dirty_delete(a, r, s, True),
        lambda r, root, s, b: (assert_unchanged(s, b), assert_dirty(r)), state=True)
    run("delete_shared_dirty_discard", lambda a, r, s: dirty_delete(a, r, s, False), delete_check, state=True)

    run("delete_folder", lambda a, root, s: a.click("result-dir:A", button=1)
        .click("result-menu-delete").click("result-file-confirm"),
        lambda r, root, s, b: (assert_no_path(root / "A"), assert_no_path(root / "A.meta")), tree=True)
    run("delete_folder_key", lambda a, root, s: a.click("result-dir:A").key("del").click("result-file-confirm"),
        lambda r, root, s, b: (assert_no_path(root / "A"), assert_no_path(root / "A.meta")), tree=True)

    run("search_input_shortcuts", lambda a, root, s: a.click("search-query").key("f2").key("del"),
        lambda r, root, s, b: (assert_unchanged(s, b), assert_idle(r)))

    run("rename_locked_meta_rollback", lambda a, root, s: a.add("list-file-action", kind="rename", path=str(s), name="Rollback", submit=True),
        lambda r, root, s, b: (assert_unchanged(s, b), assert_no_path(root / "Rollback.prefab"), assert_error(r)), locked="meta")
    run("delete_locked_failure", delete_setup,
        lambda r, root, s, b: (assert_unchanged(s, b), assert_recycle_error(r, s)), locked="file")
    run("delete_locked_meta_failure", delete_setup,
        lambda r, root, s, b: assert_recycle_error(r, Path(str(s) + ".meta")), locked="meta")
    run("root_protected", lambda a, root, s: a.add("list-file-action", kind="rename", path=str(root), name="Wrong", submit=True),
        lambda r, root, s, b: (assert_unchanged(s, b), assert_root_error(r)))

    def blank_menu(a, root, s, tree):
        a.click("results-tree" if tree else "results-table", button=1, y=0.9)
        if tree:
            a.click("result-menu-new-folder").text("根目录新文件夹").key("enter")
    run("create_blank_tree", lambda a, r, s: blank_menu(a, r, s, True),
        lambda r, root, s, b: assert_directory(root / "根目录新文件夹"), tree=True)
    run("blank_flat_no_create", lambda a, r, s: blank_menu(a, r, s, False),
        lambda r, root, s, b: assert_no_create(r))
    run("create_file_parent", lambda a, root, s: a.click("result:Middle", button=1)
        .click("result-menu-new-folder").text("同级文件夹").key("enter"),
        lambda r, root, s, b: assert_directory(root / "同级文件夹"), tree=True)

    def save_after_rename(a, root, s):
        a.add("set", id=2, path="/_string", value="Save at new path")
        a.add("list-file-action", kind="rename", path=str(s), name="SavedRenamed", submit=True)
        a.add("save")
    run("rename_dirty_then_save", save_after_rename,
        lambda r, root, s, b: (assert_no_path(s), assert_saved(root / "SavedRenamed.prefab", "Save at new path")))

    def inline_layout(r, root, s, b):
        row, field = r["controls"]["result:Middle"], r["controls"]["result-rename-input"]
        assert row[0] <= field[0] < field[2] <= row[2] + 1, (row, field)
        assert row[1] <= field[1] < field[3] <= row[3] + 1, (row, field)
        assert abs((field[1] + field[3]) - (row[1] + row[3])) < 2, (row, field)
        assert_unchanged(s, b)
    for tree in (False, True):
        run("inline_layout_tree" if tree else "inline_layout_flat",
            lambda a, root, s: a.click("result:Middle").key("f2"), inline_layout, tree=tree)
    run("rename_folder_view_switch_cancel", lambda a, root, s: a.click("result-dir:A").key("f2")
        .click("list-view-flat"), lambda r, root, s, b: assert_idle(r), tree=True)
    print("ALL LIST FILE TESTS PASSED", runner.folder)


def assert_unchanged(path, data):
    assert path.read_bytes() == data


def assert_no_path(path):
    assert not path.exists(), path


def assert_error(report):
    assert report["listFiles"]["error"], report["listFiles"]


def assert_recycle_error(report, path):
    assert path.exists(), path
    error = report["listFiles"]["error"]
    assert "执行回收失败" in error and str(path) in error, error
    import re
    assert re.search(r"错误码 0x[0-9A-F]{8}：\S+", error), error
    assert "系统未提供错误说明" not in error, error


def assert_dirty(report):
    assert report["dirty"]


def assert_idle(report):
    assert not report["listFiles"]["kind"]


def assert_directory(path):
    assert path.is_dir(), path


def assert_no_create(report):
    assert "result-menu-new-folder" not in report["controls"]


def assert_saved(path, text):
    assert json.loads(path.read_text(encoding="utf-8"))[2]["_string"] == text


def assert_root_error(report):
    assert "根目录" in report["status"], report["status"]


if __name__ == "__main__":
    main()
