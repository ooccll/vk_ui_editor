"""New/save menus and shortcuts, using isolated prefabs and injected native dialog results."""
import argparse
import ctypes
import json
import os
from contextlib import contextmanager
from pathlib import Path

import gui_workspace_tabs as tabs
from gui_inspector_edit import text_edit


@contextmanager
def deny_replace(path):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32,
                                   ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
    kernel.CreateFileW.restype = ctypes.c_void_p
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    handle = kernel.CreateFileW(str(path), 0x80000000, 1, None, 3, 0, None)
    assert handle != ctypes.c_void_p(-1).value, ctypes.get_last_error()
    try:
        yield
    finally:
        kernel.CloseHandle(handle)

ROOT = Path(__file__).resolve().parents[1]
tabs.OUT = ROOT / "tests/out/gui_new_prefab"
tabs.PREFABS = tabs.OUT / "中文工程/assets/Prefab"
tabs.OTHER_ROOT = tabs.OUT / "其他工程/assets/Prefab"
tabs.WORKING = tabs.PREFABS / "Working.prefab"
tabs.OTHER = tabs.PREFABS / "Other.prefab"
tabs.REMOTE = tabs.OTHER_ROOT / "Working.prefab"


def menu(frame, action):
    return tabs.click(frame, "menu-file") + tabs.click(frame + 4, "menu-" + action + "-prefab")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe
    tabs.OUT.mkdir(parents=True, exist_ok=True)
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(tabs.OUT / "clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(tabs.OUT / "bridge")
    target = tabs.PREFABS / "保存中文预制.prefab"

    def run(name, actions, clean_target=True, **kwargs):
        if clean_target:
            target.unlink(missing_ok=True)
        kwargs.setdefault("root", tabs.PREFABS)
        kwargs.setdefault("source", tabs.WORKING)
        return tabs.run(exe, name, actions, frames=kwargs.pop("frames", 38), **kwargs)

    def choose(frame, path="", **kwargs):
        return {"frame": frame, "op": "save-dialog", "path": str(path), **kwargs}

    created = run("menu_new", menu(3, "new"))
    pages = tabs.pages(created)
    assert len(pages) == 2 and created["activeWorkspace"] == 2
    assert pages[2]["untitled"] and pages[2]["dirty"] and not pages[2]["current"]
    assert pages[2]["document_name"] == "未命名 1" and len(pages[2]["document"]) == 3
    assert pages[2]["document"][1]["_components"] == [] and not target.exists()
    assert pages[1]["document"][2]["_string"] == "Original"

    entries = run("menu_entries", tabs.key(3, "ctrl+n") + tabs.click(9, "menu-file"))
    controls = entries["controls"]
    assert controls["menu-open-directory"][1] < controls["menu-new-prefab"][1] < controls["menu-save-prefab"][1]

    multiple = run("shortcut_new_distinct", tabs.key(3, "ctrl+n") + tabs.key(9, "ctrl+n"))
    assert len(tabs.pages(multiple)) == 3
    assert [page["document_name"] for page in multiple["workspaces"]][1:] == ["未命名 1", "未命名 2"]
    held = run("held_shortcut", [{"frame": 3, "op": "key", "key": "ctrl+n", "down": True},
        {"frame": 14, "op": "key", "key": "ctrl+n", "down": False}])
    assert len(tabs.pages(held)) == 2

    copied = run("untitled_copy_and_paste", tabs.key(3, "ctrl+n") + tabs.click(7, "back") +
        tabs.click(11, "node:1") + tabs.key(15, "ctrl+c") + tabs.key(19, "ctrl+v"))
    assert not copied["nodeClipboard"]["error"] and copied["nodeClipboard"]["latest"] == "NewPrefab"
    assert len(copied["document"][1]["_children"]) == 1 and copied["dirty"] and not copied["current"]

    saved = run("first_save_menu", tabs.key(3, "ctrl+n") + [
        {"frame": 7, "op": "set", "id": 1, "path": "/_name", "value": "保存根节点"}, choose(8, target)] + menu(10, "save"))
    assert Path(saved["current"]) == target and not saved["dirty"] and saved["canUndo"]
    assert json.loads(target.read_text(encoding="utf-8"))[1]["_name"] == "保存根节点"
    assert not tabs.pages(saved)[2]["untitled"] and tabs.pages(saved)[2]["document_name"] == target.stem

    # This minimal project has no Creator exporter. Finish the first generation and
    # acknowledge its expected failure before exercising a second save.
    later = run("save_twice_and_share", tabs.key(3, "ctrl+n") + [choose(7, target)] + tabs.key(8, "ctrl+s") + [
        {"frame": 11, "op": "wait-ccreator"}] + tabs.click(14, "save-error-ok") + [
        {"frame": 18, "op": "set", "id": 1, "path": "/_name", "value": "再次保存"}] + tabs.key(20, "ctrl+s") + [
        {"frame": 23, "op": "wait-ccreator"}] + tabs.click(26, "save-error-ok") + [
        {"frame": 30, "op": "new-tab", "path": str(target)}])
    assert not later["dirty"] and json.loads(target.read_text(encoding="utf-8"))[1]["_name"] == "再次保存"
    assert all(page["document"][1]["_name"] == "再次保存" for page in later["workspaces"][1:])

    button = run("first_save_existing_button", tabs.key(3, "ctrl+n") + [choose(7, target)] + tabs.click(9, "save"))
    assert not button["dirty"] and target.exists()

    cancelled = run("cancel_first_save", tabs.key(3, "ctrl+n") + [choose(7)] + tabs.key(8, "ctrl+s"))
    assert cancelled["dirty"] and not cancelled["current"] and not target.exists()
    failed = run("failed_first_save", tabs.key(3, "ctrl+n") + [choose(7, target.parent / "missing/Failed.prefab")] + tabs.key(8, "ctrl+s"))
    assert failed["dirty"] and not failed["current"] and failed["saveErrorPopup"]
    assert "保存失败" in "\n".join(tabs.pages(failed)[2]["log"])

    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(b"locked target")
    locked_before = target.read_bytes()
    with deny_replace(target):
        locked = run("locked_first_save", tabs.key(3, "ctrl+n") +
                     [choose(7, target, overwrite=True)] + tabs.key(10, "ctrl+s"), clean_target=False)
    assert locked["saveErrorPopup"] and "目标文件正被其他程序占用" in locked["saveError"]
    assert "save-error-ok" in locked["controls"]
    assert tabs.pages(locked)[2]["dirty"] and not tabs.pages(locked)[2]["current"]
    assert target.read_bytes() == locked_before

    tabs.reset_files()
    source_before_lock = tabs.WORKING.read_bytes()
    with deny_replace(tabs.WORKING):
        locked_regular = run("locked_regular_save", tabs.key(3, "ctrl+s") +
                             [{"frame": 5, "op": "wait-ccreator"}] + tabs.click(8, "save-error-ok") +
                             [{"frame": 12, "op": "set", "id": 2, "path": "/_string", "value": "占用时修改"}] +
                             tabs.key(16, "ctrl+s"), reset=False)
    assert locked_regular["saveErrorPopup"] and "目标文件正被其他程序占用" in locked_regular["saveError"]
    assert "save-error-ok" in locked_regular["controls"]
    assert tabs.pages(locked_regular)[1]["dirty"] and tabs.WORKING.read_bytes() == source_before_lock

    root_field = "1:/_name"
    draft = run("save_active_input", tabs.key(3, "ctrl+n") + text_edit(7, root_field, "输入根节点", enter=False) +
        [choose(15, target)] + tabs.key(16, "ctrl+s"))
    assert not draft["dirty"] and not draft["drafts"]
    assert json.loads(target.read_text(encoding="utf-8"))[1]["_name"] == "输入根节点"
    invalid = run("invalid_input_kept", tabs.key(3, "ctrl+n") + text_edit(7, "1:/_contentSize/width", "1.2.3", enter=False) +
        [choose(15, target)] + tabs.key(16, "ctrl+s"))
    assert invalid["dirty"] and invalid["drafts"] and not invalid["current"] and not target.exists()

    new_draft = run("new_preserves_source_input", text_edit(3, "1:/_contentSize/width", "1.2.3", enter=False) + tabs.key(12, "ctrl+n"))
    assert len(tabs.pages(new_draft)) == 2 and tabs.pages(new_draft)[1]["drafts"] and tabs.pages(new_draft)[2]["untitled"]

    working = run("save_named_collapsed", [{"frame": 3, "op": "set", "id": 2, "path": "/_string", "value": "Saved"}] +
        tabs.click(5, "node-panel-toggle") + tabs.key(10, "ctrl+s"))
    assert not working["dirty"] and json.loads(tabs.WORKING.read_text(encoding="utf-8"))[2]["_string"] == "Saved"

    for response in ("cancel", "discard", "save"):
        actions = tabs.key(3, "ctrl+n") + [{"frame": 7, "op": "close-tab"}]
        if response == "save":
            actions.append(choose(9, target))
        closed = run("close_" + response, actions + tabs.click(11, "confirm-" + response))
        assert len(tabs.pages(closed)) == (2 if response == "cancel" else 1)
        assert target.exists() == (response == "save")

    existing = run("opened_target_protected", tabs.key(3, "ctrl+n") + [choose(7, tabs.WORKING, overwrite=True)] + tabs.key(8, "ctrl+s"))
    assert not existing["current"] and existing["dirty"] and "已在工具中打开" in existing["error"]
    assert json.loads(tabs.WORKING.read_text(encoding="utf-8"))[2]["_string"] == "Original"
    modal = run("modal_blocks_new", tabs.key(3, "ctrl+n") + [{"frame": 7, "op": "close-tab"}] +
        tabs.key(10, "ctrl+n") + tabs.click(14, "confirm-cancel"))
    assert len(tabs.pages(modal)) == 2 and modal["dirty"]
    save_cancel = run("close_save_dialog_cancel", tabs.key(3, "ctrl+n") + [{"frame": 7, "op": "close-tab"}, choose(9)] +
        tabs.click(11, "confirm-save") + tabs.click(17, "confirm-cancel"))
    assert len(tabs.pages(save_cancel)) == 2 and save_cancel["dirty"] and not save_cancel["unsavedPopup"]
    exited = run("exit_saves_untitled", tabs.key(3, "ctrl+n") + [{"frame": 7, "op": "close"}, choose(9, target)] + tabs.click(11, "confirm-save"))
    assert not exited["running"] and target.exists() and not tabs.pages(exited)[2]["dirty"]
    for scale in (1.5, 2):
        result = run("menu_dpi_" + str(scale), menu(3, "new"), scale=scale)
        assert tabs.pages(result)[2]["untitled"]
    print("All new/save prefab GUI checks passed.")


if __name__ == "__main__":
    main()
