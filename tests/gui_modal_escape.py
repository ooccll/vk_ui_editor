"""Real Escape routing through modal cancellation and existing cleanup paths."""
import argparse
import os
import uuid
from pathlib import Path
from gui_directory_refresh import Runner
from gui_list_files import Inputs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=Path("gui_imgui/build/vk_ui_editor_debug.exe"))
    parser.add_argument("--atlas-only", action="store_true")
    args = parser.parse_args()
    if args.atlas_only:
        atlas_cases(args.exe.resolve())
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
        assert source.read_bytes() == before, "Escape must not save or delete the source"
        verify(report, root, source)

    def unsaved(a, root, source):
        a.add("set", id=2, path="/_string", value="Keep this edit").add("close-tab", tab=1).key("escape")
    def kept(r, root, source):
        assert r["dirty"] and r["document"][2]["_string"] == "Keep this edit"
        assert not r["unsavedPopup"] and Path(r["current"]) == source
    run("escape_unsaved_cancel", unsaved, kept)
    run("escape_unsaved_reopen", reopen_unsaved, kept)

    def delete(a, root, source):
        a.click("result:Middle").key("del").key("escape")
    run("escape_delete_cancel", delete,
        lambda r, root, s: require(not r["listFiles"]["kind"]))
    run("escape_about_close", lambda a, r, s: a.click("menu-help").click("menu-about").key("escape"),
        lambda r, root, s: require("about-close" not in r["controls"]))
    run("escape_error_close", lambda a, r, s: a.add("set", id=2, path="/_string", value="unsaved")
        .key("ctrl+s").key("escape"), lambda r, root, s: require(r["dirty"] and not r["saveErrorPopup"]), True)
    run("escape_ime_retains_dialog", lambda a, r, s: a.click("result:Middle").key("del")
        .add("ai-test-ime", phase="start").key("escape"),
        lambda r, root, s: require(r["listFiles"]["kind"] == "delete"))

    import gui_reference_search as reference
    import gui_inspector_edit as ui
    data = reference.setup()
    a = Inputs()
    a.items = reference.open_field(2, "13:/_defaultClip", 0) + ui.text_edit(32, "reference-search", "Jump", enter=False)
    a.frame = 54
    a.key("escape")
    report, before, after = ui.run(args.exe.resolve(), "escape_picker_focused_cancel", a.items, data=data, frames=a.frame + 6)
    assert not report["picker"]["open"] and not report["dirty"] and before == after
    assert report["document"][13]["_defaultClip"] == {"__uuid__": reference.CLIP_A}
    a.items += reference.open_field(a.frame + 4, "13:/_defaultClip", 0)
    a.frame += 30
    a.key("escape")
    report, before, after = ui.run(args.exe.resolve(), "escape_picker_reopen_cancel", a.items, data=data, frames=a.frame + 6)
    assert not report["picker"]["open"] and not report["dirty"] and before == after
    print("PASS Escape reference picker focus and reopen", flush=True)


def reopen_unsaved(a, root, source):
    a.add("set", id=2, path="/_string", value="Keep this edit").add("close-tab", tab=1).key("escape")
    a.add("close-tab", tab=1).key("escape")


def require(condition):
    assert condition


def atlas_cases(exe):
    import gui_atlas_tools as atlas
    atlas.OUT = atlas.ROOT / "tests/out/gui_modal_escape_atlas" / uuid.uuid4().hex[:8]
    atlas.GAME = atlas.OUT / "中文工程"
    atlas.TOOLS = atlas.GAME / "tools/CocosCreator/project/Tools"
    atlas.PROJECT = atlas.TOOLS.parent
    atlas.MUI = atlas.GAME / "client/mui"
    atlas.SOURCE = atlas.OUT / "输入图片"
    atlas.PREFABS = atlas.PROJECT / "assets/Prefab"
    atlas.fixture()
    root = atlas.MUI / "Texture"
    root.mkdir(parents=True)
    a = Inputs().add("atlas-editor-open", directory=str(root)).add("atlas-browser-wait")
    a.add("atlas-new-directory", path=str(root), confirm=False).click("atlas-new-directory-name")
    a.text("CancelMe").add("key", key="escape", down=True).add("wait", ms=700)
    report = atlas.run(exe, "escape_child_hold", a.items, frames=a.frame + 8)
    assert not (root / "CancelMe").exists() and "atlas-new-directory-name" not in report["controls"]
    assert "atlas-close" in report["controls"] and report["atlas"]["starts"] == 0
    a.add("key", key="escape", down=False).add("atlas-new-directory", path=str(root), confirm=False)
    a.click("atlas-new-directory-name").text("CancelAgain").key("escape").key("escape")
    report = atlas.run(exe, "escape_reopen_then_parent_close", a.items, frames=a.frame + 8)
    assert not (root / "CancelAgain").exists() and "atlas-close" not in report["controls"]
    assert report["atlas"]["starts"] == 0
    print("PASS Escape atlas input, nesting, hold, reopen and parent close", flush=True)


if __name__ == "__main__":
    main()
