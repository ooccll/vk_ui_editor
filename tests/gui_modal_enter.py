"""Modal primary actions via real Enter events and disposable editor documents."""
import argparse
import os
from pathlib import Path

from gui_directory_refresh import Runner
from gui_list_files import Inputs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=Path("gui_imgui/build/vk_ui_editor_debug.exe"))
    parser.add_argument("--atlas-only", action="store_true")
    args = parser.parse_args()
    if args.atlas_only:
        atlas_modals(args.exe.resolve())
        return
    runner = Runner(args.exe)
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(runner.folder / "bridge")

    def run(name, setup, verify, readonly=False):
        root, source = runner.project(name)
        before = source.read_bytes()
        a = Inputs()
        setup(a, root, source)
        if readonly:
            source.chmod(0o444)
        try:
            report = runner.run(name, root, source, a.items, frames=a.frame + 10)
        finally:
            if readonly:
                source.chmod(0o666)
        verify(report, root, source, before)

    def delete_dialog(a):
        return a.click("result:Middle").key("del")

    def deleted(r, root, s, before):
        assert not s.exists(), r["listFiles"]
        assert all(not v["current"] or Path(v["current"]) != s for v in r["workspaces"])

    def pending(r, root, s, before):
        assert s.read_bytes() == before
        assert r["listFiles"]["kind"] == "delete"

    for key in ("enter", "keypad-enter"):
        run("modal_delete_" + key, lambda a, root, s: delete_dialog(a).key(key), deleted)
        run("modal_create_" + key,
            lambda a, root, s: a.tree().click("result-dir:A", button=1).click("result-menu-new-folder")
                .text("回车新建").key(key),
            lambda r, root, s, b: assert_created(r, root / "A/回车新建"))

    def opening_press(a, root, source):
        a.add("list-file-action", kind="delete", path=str(source))
        a.items.append(dict(frame=a.items[-1]["frame"], op="key", key="enter", down=True))
        a.add("key", key="enter", down=False)
    run("modal_opening_press_ignored", opening_press, pending)

    def dirty_hold(a, root, source):
        a.add("set", id=2, path="/_string", value="Keep unsaved")
        delete_dialog(a).add("key", key="enter", down=True).add("wait", ms=700)
    def dirty_pending(r, root, s, b):
        pending(r, root, s, b)
        assert r["dirty"] and "result-delete-save" in r["controls"]
    run("modal_hold_does_not_save_next_prompt", dirty_hold, dirty_pending)

    def dirty_save(a, root, s):
        dirty_hold(a, root, s)
        a.add("key", key="enter", down=False).key("enter")
    run("modal_second_press_saves_then_deletes", dirty_save, deleted)

    def close_unsaved(a, root, s):
        a.add("set", id=2, path="/_string", value="Saved using Enter").add("close-tab", tab=1).key("enter")
    def saved_and_closed(r, root, s, before):
        import json
        assert json.loads(s.read_text(encoding="utf-8"))[2]["_string"] == "Saved using Enter"
        assert not r["unsavedPopup"] and all(not v["current"] or Path(v["current"]) != s for v in r["workspaces"])
    run("modal_unsaved_save_primary", close_unsaved, saved_and_closed)

    run("modal_ime_delete_ignored", lambda a, root, s: delete_dialog(a)
        .add("ai-test-ime", phase="start").key("enter"), pending)

    def ime_name(a, root, s, finish):
        a.tree().click("result-dir:A", button=1).click("result-menu-new-folder")
        a.text("中文选词").add("ai-test-ime", phase="start").key("enter")
        if finish:
            a.add("ai-test-ime", phase="end").add("wait", ms=200).key("enter")
    def name_pending(r, root, s, before):
        assert r["listFiles"]["kind"] == "create" and not (root / "A/中文选词").exists()
    run("modal_ime_name_ignored", lambda a, r, s: ime_name(a, r, s, False), name_pending)
    run("modal_name_after_ime", lambda a, r, s: ime_name(a, r, s, True),
        lambda r, root, s, b: assert_created(r, root / "A/中文选词"))

    run("modal_about_close", lambda a, root, s: a.click("menu-help").click("menu-about").key("enter"),
        lambda r, root, s, b: assert_about_closed(r))

    from gui_app_update import RELEASE
    def disabled_about(a, root, s):
        a.add("update-state", release=RELEASE).click("menu-help").click("menu-about").click("about-check-update")
        a.add("update-state", release=RELEASE, checkSucceeded=True, downloading=True).key("enter")
    def disabled_check(r, root, s, before):
        assert r["update"]["downloadStarts"] == 0
        assert "about-install-update" in r["controls"] and "about-close" in r["controls"]
    run("modal_disabled_primary_no_fallback", disabled_about, disabled_check)

    def save_error(a, root, s):
        a.add("set", id=2, path="/_string", value="Read-only save fails").key("ctrl+s").key("enter")
    def error_closed(r, root, s, before):
        assert not r["saveErrorPopup"] and r["dirty"] and s.read_bytes() == before
        assert any("保存失败" in line for line in r["log"])
    run("modal_save_error_close", save_error, error_closed, readonly=True)

    # A real reference picker must still search on Enter while its search input
    # is focused; after a result is clicked, Enter confirms the same selection.
    import gui_reference_search as reference
    import gui_inspector_edit as ui
    data = reference.setup()
    for key in ("enter", "keypad-enter"):
        a = Inputs()
        a.items = reference.open_field(2, "13:/_defaultClip", 0) + ui.text_edit(32, "reference-search", "Jump", enter=False)
        a.frame = 54
        a.key(key).key(key)
        report, before, after = ui.run(args.exe.resolve(), "modal_search_" + key, a.items, data=data, frames=a.frame + 6)
        reference.filtered_jump(report)
        assert before == after and not report["dirty"]
        a.click("asset-choice:" + reference.CLIP_B).key(key)
        report, before, after = ui.run(args.exe.resolve(), "modal_picker_confirm_" + key, a.items, data=data, frames=a.frame + 6)
        assert not report["picker"]["open"] and report["dirty"] and before == after
        assert report["document"][13]["_defaultClip"] == {"__uuid__": reference.CLIP_B}
    print("PASS modal Enter GUI cases", runner.folder, flush=True)


def assert_created(report, path):
    assert path.is_dir(), report["listFiles"]
    assert not report["listFiles"]["kind"]


def assert_about_closed(report):
    assert "about-close" not in report["controls"]


def atlas_modals(exe):
    import uuid
    import gui_atlas_tools as atlas
    atlas.OUT = atlas.ROOT / "tests/out/gui_modal_enter_atlas" / uuid.uuid4().hex[:8]
    atlas.GAME = atlas.OUT / "中文工程"
    atlas.TOOLS = atlas.GAME / "tools/CocosCreator/project/Tools"
    atlas.PROJECT = atlas.TOOLS.parent
    atlas.MUI = atlas.GAME / "client/mui"
    atlas.SOURCE = atlas.OUT / "输入图片"
    atlas.PREFABS = atlas.PROJECT / "assets/Prefab"
    atlas.fixture()
    root = atlas.MUI / "Texture"
    root.mkdir(parents=True)
    for index, key in enumerate(("enter", "keypad-enter")):
        folder = root / f"Enter{index}"
        a = Inputs().add("atlas-editor-open", directory=str(root)).add("atlas-browser-wait")
        a.add("atlas-new-directory", path=str(root), confirm=False).click("atlas-new-directory-name")
        a.key("ctrl+a").text(folder.name).key(key)
        report = atlas.run(exe, "create_" + key, a.items, frames=a.frame + 8)
        assert folder.is_dir() and Path(str(folder) + ".meta").is_file(), report["atlas"]
        assert "atlas-new-directory-name" not in report["controls"] and report["atlas"]["starts"] == 0
        renamed = root / f"Renamed{index}"
        a = Inputs().add("atlas-editor-open", directory=str(root)).add("atlas-browser-wait")
        a.add("atlas-rename", path=str(folder)).click("atlas-rename-name").key("ctrl+a").text(renamed.name).key(key)
        report = atlas.run(exe, "rename_" + key, a.items, frames=a.frame + 8)
        assert renamed.is_dir() and Path(str(renamed) + ".meta").exists() and not folder.exists(), report["atlas"]
        assert "atlas-rename-name" not in report["controls"] and report["atlas"]["starts"] == 0
    print("PASS atlas name dialogs accept main and keypad Enter", atlas.OUT)


if __name__ == "__main__":
    main()
