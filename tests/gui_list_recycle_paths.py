"""Real Shell recycling of nested Unicode paths, always in disposable fixtures."""
import argparse
import os
from pathlib import Path

from gui_directory_refresh import Runner, write, document
from gui_list_files import Inputs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=Path("gui_imgui/build/vk_ui_editor_debug.exe"))
    parser.add_argument("--case")
    args = parser.parse_args()
    runner = Runner(args.exe)
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(runner.folder / "bridge")

    def wanted(name):
        return not args.case or args.case in name

    def create(a, parent, name):
        return a.click("result-dir:" + parent, button=1).click("result-menu-new-folder").text(name).key("enter")

    def delete(a, relative, key):
        if key:
            a.click("result-dir:" + relative).key("del")
        else:
            a.click("result-dir:" + relative, button=1).click("result-menu-delete")
        return a.click("result-file-confirm")

    def checked(report, path):
        assert not report["listFiles"]["error"], report["listFiles"]
        assert not path.exists(), path
        assert not Path(str(path) + ".meta").exists(), path

    # Reproduce the user's sequence through actual menus, including the tree's
    # mixed-separator absoluteDirectory rather than an injected normalized path.
    relative = "A/新建文件夹/新建文件夹2"
    for timing in ("immediate", "refreshed", "restart"):
        for key in (False, True):
            name = f"nested_{timing}_{'key' if key else 'menu'}"
            if not wanted(name):
                continue
            root, source = runner.project(name)
            target = root / relative
            a = Inputs().tree()
            create(a, "A", "新建文件夹")
            create(a, "A/新建文件夹", "新建文件夹2")
            if timing == "refreshed":
                a.add("wait-directory-refresh", idle=True)
            if timing == "restart":
                result = runner.run(name + "_create", root, source, a.items, frames=a.frame + 6)
                assert target.is_dir() and not result["listFiles"]["error"]
                a = Inputs().tree().click("result-dir:A").click("result-dir:A/新建文件夹")
            delete(a, relative, key)
            result = runner.run(name, root, source, a.items, frames=a.frame + 8)
            checked(result, target)
            assert target.parent.is_dir() and (root / "A/Existing.prefab").exists()
            assert Path(result["current"]) == source

    for style in ("backslash", "slash", "mixed"):
        for folder in (False, True):
            name = f"path_{style}_{'folder' if folder else 'file'}"
            if not wanted(name):
                continue
            root, source = runner.project(name)
            target = root / "中文父目录/含 空格/待删除"
            if folder:
                write(target / "子目录/预制.prefab", document())
                (target / "保留内容.txt").write_text("随目录回收", encoding="utf-8")
            else:
                target = target.with_suffix(".prefab")
                write(target, document())
            write(Path(str(target) + ".meta"), {"uuid": "recycle-with-owner"})
            if style == "backslash":
                path = str(target)
            elif style == "slash":
                path = target.as_posix()
            else:
                path = str(root) + "/" + target.relative_to(root).as_posix()
            a = Inputs().add("list-file-action", kind="delete", path=path).click("result-file-confirm")
            result = runner.run(name, root, source, a.items, frames=a.frame + 8)
            checked(result, target)
            assert source.exists() and (root / "A/Existing.prefab").exists()
    print("PASS all selected nested recycling cases", runner.folder, flush=True)


if __name__ == "__main__":
    main()
